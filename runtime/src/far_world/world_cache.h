#pragma once

// Far World W-A: the native world cache - whole-stage landscape residency for far visibility
// (docs/far-world/ARCHITECTURE.md 2.1, 2.6; design as built: docs/far-world/WA_NOTES.md).
//
// The guest streams its landscape through TBlockManage (distance-streaming-re/03): a mask of the BDT boxes around
// one point, 32 slots, one archive read in flight, everything in the guest heap. With Far World on, this cache is an
// ADDITIONAL, host-only copy of the stage's landscape: every block the stage's BDT names is known at stage start,
// read from the disc on host worker threads (the ONE container and PRS through the native importer,
// runtime/lift/assets), parsed into native meshes, handed to the native renderer, and kept or evicted by a priority
// (projected size from every camera, view and travel direction) under a memory budget. The guest's TBlockManage, its
// mask, slots, heap and task tree are never written: the cache only READS the guest's BDT, mask and slot states (the
// caller passes them in as plain values, FrameInput) so it can leave the blocks the guest draws itself to the guest.
//
// Block parsing follows the guest's own rules (03 section 10.2): per display layer the FIRST member (archive order)
// whose name contains the layer's tag, the collision world the first member containing "_COLI", the stage's common
// texture dictionary the first ".TXD" member of stgNNNN_texCM.one; `_TEXnn` texture sets (only the test stage
// stg9900 has them, and the guest's own path for them is broken, 03 5.6) are not used: their materials resolve against
// texCM like everything else (WA_NOTES.md).
//
// Thread use: update(), the accessors and the GPU sink run on the game thread; the parse functions run on the
// cache's workers and touch nothing shared but their job and result queues.

#include <array>
#include <atomic>
#include <bitset>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "assets/geometry_import.h"
#include "assets/texture_dictionary.h"
#include "far_world/backdrop_class.h"
#include "far_world/memory_budget.h"
#include "far_world/patterns.h"
#include "far_world/region_vis.h"
#include "far_world/spaces.h"
#include "far_world/types.h"
#include "far_world/void_zones.h"
#include "far_world/world_collision.h"

namespace far_world {

namespace assets = shadow::assets;

inline constexpr int kMaxBlocks = 168;  // TBlockManage's arrays (03 section 9)
static_assert(kMaxBlocks == kRegionBlocks);
// The display layers' member tags in the order of the layer table 0x8051E328 (03 4.2, 04 4.2). kLayerCount and the
// layer indices are in far_world/backdrop_class.h, which also decides which layers are region backdrops.
extern const char* const kLayerTags[kLayerCount];

// ---- inputs ---------------------------------------------------------------------------------------------------------

struct Options {
    bool enabled = false;
    std::size_t geometry_budget = std::size_t{512} << 20;  // bytes of block meshes the renderer may hold; 0 unbounded
    unsigned workers = 2;          // host loader threads
    unsigned max_in_flight = 4;    // geometry loads queued or running at once
    bool spaces = true;            // V8b: compute the stage's space map (spaces.h; SHADOW_FAR_WORLD_V8=0 turns it off)
};

struct Sources {
    // Whether the game's file namespace has this path (the guest's "exists" gate; game thread).
    std::function<bool(const std::string& path)> exists;
    // The file's bytes (any thread).
    std::function<bool(const std::string& path, ArchiveBytes* out)> read;
};

// Renderer handles as plain values (the renderer's generational 32-bit handles; 0 = none). Game thread.
struct GpuSink {
    std::function<std::uint32_t(assets::MeshData&& mesh)> mesh;
    std::function<std::uint32_t(const assets::TextureRecord& record)> texture;
    std::function<void(std::uint32_t mesh)> release_mesh;
    std::function<void(std::uint32_t texture)> release_texture;
};

// What the guest shows this frame, read by the caller from guest memory (read only).
struct FrameInput {
    std::uint64_t frame = 0;
    bool has_stage = false;                       // TBlockManage exists and has its BDT
    std::string stage;                            // the BDT's name ("stg0100")
    std::vector<std::pair<int, Box>> records;     // BDT records in file order {block, box}
    std::bitset<kMaxBlocks> current_mask;         // the guest's CURRENT mask buffer
    std::bitset<kMaxBlocks> either_mask;          // either buffer (the guest requests / keeps these)
    std::bitset<kMaxBlocks> guest_drawn;          // resident (slot state 5) AND current: the guest draws them
    bool stage_ready = false;                     // TBlockManage +0x979: the current area was fully resident once
    std::vector<Camera> cameras;                  // every viewport drawn this frame (none: priorities keep)
};

// ---- worker products ------------------------------------------------------------------------------------------------

struct SubmeshMaterial {
    std::uint8_t colour[4] = {255, 255, 255, 255};
    bool textured = false;
    std::string texture;           // name in the stage's texture dictionary
    std::uint32_t filter_address = 0;
    float ka = 1.0f;
    std::uint16_t region_group = 0;  // index into LayerGeometry::region_groups (0: drawn from every eye region)
    bool placeless = false;          // glare in no region box (region_vis.h V6): drawn only with its block current
    std::uint16_t cluster = 0;          // index into LayerGeometry::clusters (V7 cluster; 0: never withheld by V7)
    // V7, plain submeshes only: its pieces by near cluster in the split set (submeshes [piece_first, +pieces)); 0
    // pieces: it holds no cluster and is always drawn whole.
    std::uint32_t piece_first = 0, pieces = 0;
    // FW-T1 (patterns.h): the world material the submesh's triangles use (index into LayerGeometry::world_textures).
    std::uint32_t world_material = 0xFFFFFFFFu;
    // FW-T2: the MatFX DUAL second pass the game draws for these triangles (their sector runs the MatFX pipeline and
    // the material has a DUAL / DUALUVTRANSFORM effect: pipelines.cpp matfx_layers): the second texture's name in the
    // stage's dictionary (empty: none), its filter / addressing word and the blend pair (the asset's RW enumeration).
    bool dual = false;
    std::string dual_texture;
    std::uint32_t dual_filter = 0, dual_src = 0, dual_dst = 0;
};

// One display layer of one block: every atomic sector of its world merged into one mesh, one submesh per material and
// foreign set (far_world/region_vis.h: the triangles a region of another area holds are split off by the eye regions
// that hide them; a block without such triangles keeps one submesh per material).
//
// V7 (region_vis.h "never nearer than the original"): a plain submesh that holds triangles of a near cluster gets
// PIECES after the first `split_first` submeshes: its triangles again, one piece per near cluster (cluster 0: the rest),
// with their own copy of the indices (appended after `base_index_count`). The draw uses the plain submesh unless one of
// its clusters is nearer to the mask point than its d_own; then it draws the other pieces instead. Elsewhere the
// picture and draw order are step 16's.
struct LayerGeometry {
    assets::MeshData mesh;
    std::vector<SubmeshMaterial> materials;  // per submesh
    std::vector<BlockSet> region_groups = std::vector<BlockSet>(1);  // foreign sets; [0] is empty
    std::uint32_t foreign_triangles = 0;     // triangles with a non-empty foreign set
    std::uint32_t placeless_triangles = 0;   // glare triangles in no region box (V6)
    std::uint32_t split_first = 0;           // submeshes [0, split_first): the plain set; [split_first, n): split (V7)
    std::size_t base_index_count = 0;        // indices of the plain set (the split set's copies follow)
    std::vector<NearLimit> clusters = std::vector<NearLimit>(1);  // V7 clusters; [0] is the empty one
    NearLimit near_all;                      // union of the clusters (the layer's pre-test); d_own 0: none
    std::vector<NearGroup> near_groups;      // the clusters by bucket and coarse cell (region_vis.h near_withheld)
    std::vector<std::uint16_t> near_order;
    std::uint32_t near_triangles = 0;        // triangles in a cluster (d_own >= kOwnDistanceMin)
    // V8b (spaces.h): bit i = own BDT box i of the block is the nearest own box of some triangle (bit 63: past 62).
    std::uint64_t own_used = 0;
    // FW-T1 (patterns.h): each world material's texture name in material order ("" without a texture), the input of
    // 0x8004FC8C's matching.
    std::vector<std::string> world_textures;
    // FW-T2 census: the world's materials with a DUAL effect, its sectors with MatFX on.
    std::uint32_t dual_materials = 0, matfx_sectors = 0;
    std::uint32_t world_format = 0;          // RpWorld flags: 0x08 prelit, 0x40 modulate, 0x04 / 0x80 textured
    std::uint32_t sectors = 0;
    std::uint32_t light_slot_vertices = 0;   // assets/light_slots.h, as the guest's sector import applies it
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
};

struct BlockGeometry {
    int block = -1;
    std::array<std::unique_ptr<LayerGeometry>, kLayerCount> layers;
    bool coli_member = false;     // the archive has a "_COLI" member
    std::array<LayerClass, kLayerCount> classes{};  // classify_block's answer (the cache's worker fills it)
    std::size_t member_bytes = 0; // expanded bytes of the members parsed
    std::string error;
};

struct TextureSet {
    std::vector<std::uint8_t> member;              // the dictionary member's bytes (the records point into it)
    std::vector<assets::TextureRecord> records;
    std::string error;
};

// The worker-side parsers (exposed for the probe tool and the tests). With `regions` (the stage's map) each layer's
// triangles are grouped by their foreign set; without it every triangle is in group 0.
bool parse_block_geometry(const ArchiveBytes& archive, int block, BlockGeometry* out,
                          const RegionMap* regions = nullptr);
bool parse_block_collision(const ArchiveBytes& archive, int block, BlockCollision* out, std::string* error);
bool parse_texture_set(const ArchiveBytes& archive, TextureSet* out);
// V10a (void_zones.h): a parsed block's share of the classifier's input - its fogged land triangles (every layer but
// _N_, _D_, _G_, _GL_, the plain set) and whether it has a backdrop-class _N_ / _D_ layer (`classes`: classify_block's).
void add_void_census(const BlockGeometry& geometry, int block, const std::array<LayerClass, kLayerCount>& classes,
                     VoidStage* out);
std::string fog_file_path(const std::string& stage);                     // stg0100/stg0100.fog
// A parsed block's layer classes (far_world/backdrop_class.h) against its own BDT region boxes.
std::array<LayerClass, kLayerCount> classify_block(const BlockGeometry& geometry, const std::vector<Box>& region_boxes);
std::string block_archive_path(const std::string& stage, int block);    // "stg0100/stg0100_05.one"
std::string texcm_archive_path(const std::string& stage);               // "stg0100/stg0100_texCM.one"
// Bytes the renderer holds for a mesh (its vertex streams and indices as stored).
std::size_t mesh_bytes(const assets::MeshData& mesh) noexcept;
// A sphere against a camera's view (the side planes from the view window, widened by `margin`, and the near plane);
// `pixels` gets the sphere's projected radius. Far distance is the host's (W-C): not tested here.
bool sphere_in_view(const Camera& camera, const float centre[3], float radius, float margin, float* pixels) noexcept;

// ---- the cache --------------------------------------------------------------------------------------------------------

enum class BlockState : std::uint8_t { NoArchive, Absent, Queued, Resident, Failed };

struct DrawMaterial {
    float colour[4] = {1, 1, 1, 1};
    std::uint32_t texture = 0;     // renderer handle (0: untextured or not found)
    bool has_alpha = false;        // the texture's has-alpha word: the layer's alpha cut-off applies
    std::uint32_t filter_address = 0;
    float ka = 1.0f;
    std::uint16_t region_group = 0;  // ResidentLayer::region_groups
    bool placeless = false;          // SubmeshMaterial::placeless
    std::uint32_t world_material = 0xFFFFFFFFu;  // SubmeshMaterial (FW-T1)
    std::uint8_t dual = 0;  // FW-T2: 1 + index into ResidentLayer::duals (0: no second pass)
};

// FW-T2: a submesh's MatFX DUAL second pass as the renderer draws it (render::ExtraPass::Kind::Dual).
struct DualPass {
    std::uint32_t texture = 0;  // renderer handle (0: the material names none, or the dictionary lacks it)
    bool has_alpha = false;     // the second texture's has-alpha word: the layer's cut-off applies to the pass
    std::uint32_t filter_address = 0;
    std::uint32_t src = 0, dst = 0;  // the RW blend enumeration (1..10)
};

// V7's draw data of a layer that has a split set (LayerGeometry): held apart from ResidentLayer so that the draw's hot
// path (the plain submeshes of every other layer) reads step 16's structures.
struct NearLayer {
    std::uint32_t split_first = 0;  // [0, split_first) the plain submeshes, [split_first, n) the pieces
    std::vector<NearLimit> clusters = std::vector<NearLimit>(1);
    NearLimit near_all;
    std::vector<NearGroup> near_groups;
    std::vector<std::uint16_t> near_order;
    std::vector<std::uint32_t> piece_first, pieces;  // per plain submesh: its pieces (0: none)
    std::vector<std::uint16_t> piece_cluster;        // per piece (index - split_first): its near cluster
};

struct ResidentLayer {
    std::uint32_t mesh = 0;  // renderer handle; 0 = this block has no world for the layer
    std::vector<DrawMaterial> materials;     // per submesh
    // The submeshes' foreign sets (region_vis.h; [0] is empty: always drawn).
    std::vector<BlockSet> region_groups = std::vector<BlockSet>(1);
    // V7 (LayerGeometry): the split set and its clusters; null when the layer has none (materials are then all plain).
    std::unique_ptr<NearLayer> near_layer;
    // FW-T1 (LayerGeometry::world_textures) and the driver's draw-time match of it against the stage's ADB list: per
    // submesh the ADB index or -1, valid for the list epoch it was made for.
    std::vector<std::string> world_textures;
    std::vector<DualPass> duals;  // FW-T2 (DrawMaterial::dual)
    std::vector<std::int16_t> patterns;
    std::uint32_t patterns_epoch = 0;
    std::uint32_t world_format = 0;
    float centre[3] = {0, 0, 0};
    float radius = 0.0f;
    std::size_t bytes = 0;
};

struct BlockInfo {
    int id = -1;
    std::string archive;
    std::vector<Box> boxes;          // the BDT region boxes (where the guest shows the block)
    Box region;                      // their union
    BlockState state = BlockState::Absent;
    bool backdrop_only = false;      // every layer is a region backdrop (backdrop_class.h rule 1)
    bool classified = false;         // layer_class is set (at the block's first load of the stage)
    std::array<LayerClass, kLayerCount> layer_class{};  // backdrop_class.h: which layers are region backdrops
    bool stage_wide = false;         // its region spans the whole stage: always resident
    bool has_bounds = false;         // geometry bounds known (after the first load)
    Box bounds;                      // geometry bounds (all layers)
    double priority = 0.0;
    std::uint64_t last_drawn = 0;
    std::uint64_t loaded_frame = 0;
    std::size_t bytes = 0;           // geometry pool bytes while resident
    std::size_t measured_bytes = 0;  // bytes of the last load (eviction / admission estimate)
    std::uint32_t loads = 0, evictions = 0;
    std::uint64_t foreign_triangles = 0;  // of the resident layers (region_vis.h)
    std::uint64_t near_triangles = 0;     // of the resident layers, in a V7 cluster
    // Region rule V5 (region_vis.h "co-located areas"), from the block's first load: the blocks its scene geometry is
    // foreign to (union of its non-backdrop layers' foreign sets) and the bounds of that geometry without glare.
    BlockSet scene_foreign;
    bool light_only = false;         // every layer is glare (region_vis.h V6: the light of its own region)
    bool has_scene_bounds = false;
    Box scene_bounds;
    // Region rule V8b (spaces.h "separate spaces"): which own boxes its non-backdrop geometry lies nearest to (from its
    // load), and the space code the draw computed from them once the stage's space map was ready.
    std::uint64_t own_used = 0;
    std::uint32_t space_code = 0;
    bool space_coded = false;
    std::array<ResidentLayer, kLayerCount> layers;
};

struct Telemetry {
    std::string stage;
    std::size_t resident_bytes = 0;    // all pools
    std::size_t geometry_bytes = 0, texture_bytes = 0, collision_bytes = 0, staging_bytes = 0;
    std::size_t geometry_budget = 0, peak_bytes = 0;
    unsigned blocks = 0, blocks_with_archive = 0, blocks_resident = 0;
    unsigned loads_in_flight = 0;      // geometry, texture and collision jobs queued or running
    std::uint64_t loads_done = 0, load_failures = 0, evictions = 0;
    std::uint64_t misses_frame = 0, misses_total = 0;  // in-view blocks not resident (draw path)
    std::uint64_t drawn_blocks_frame = 0, draws_frame = 0, draws_total = 0;
    std::uint64_t textures = 0, textures_missing = 0;
    std::uint64_t foreign_triangles = 0;  // resident triangles with a foreign set (region_vis.h)
    std::uint64_t region_hidden_frame = 0, region_hidden_total = 0;  // submesh draws the eye region withheld
    std::uint64_t colocated_hidden_total = 0;  // block-layer draws withheld as a co-located area (V5)
    std::uint64_t placeless_hidden_total = 0;  // glare submesh draws withheld as placeless (V6)
    std::uint64_t near_triangles = 0;          // resident triangles in a V7 cluster
    std::uint64_t near_split_layers_total = 0; // plain submesh draws replaced by their pieces (a cluster near the point)
    std::uint64_t near_hidden_total = 0;       // submesh draws withheld as nearer than the original (V7)
    std::uint64_t space_hidden_total = 0;      // block-layer draws withheld as another space (V8b)
    std::uint64_t forced_out_frame = 0, forced_out_total = 0;        // block draws withheld by a BlockChange force-out
    bool collision_ready = false;
    std::size_t collision_triangles = 0;
    std::uint64_t collision_wait_us = 0;  // the game thread's wait at the publication point
    std::uint64_t stages = 0;             // stage inventories made
    double load_ms_total = 0.0;           // worker time over all jobs
};

class WorldCache {
public:
    WorldCache(Options options, Sources sources, GpuSink sink);
    ~WorldCache();
    WorldCache(const WorldCache&) = delete;
    WorldCache& operator=(const WorldCache&) = delete;

    // Once per game frame (game thread): the stage identity, finished loads, the collision publication, priorities,
    // eviction and new loads.
    void update(const FrameInput& input);
    // Everything released (stage left, shutdown): renderer handles given back, pools emptied.
    void release_all();
    // The workers stop (queued jobs dropped); with `keep_gpu_handles` the renderer sink is dropped too, for a renderer
    // that is destroyed with all its handles (shutdown). Telemetry stays readable.
    void stop(bool keep_gpu_handles);

    bool has_stage() const noexcept { return !stage_.empty(); }
    const std::string& stage() const noexcept { return stage_; }
    // The stage's blocks in ascending id order.
    const std::vector<BlockInfo>& blocks() const noexcept { return blocks_; }
    std::vector<BlockInfo>& blocks() noexcept { return blocks_; }
    // The draw path's per-frame figures.
    void note_drawn(BlockInfo& block, std::uint64_t frame) noexcept { block.last_drawn = frame; }
    void note_frame_draws(std::uint64_t blocks, std::uint64_t draws, std::uint64_t misses) noexcept;
    void note_region_frame(std::uint64_t hidden, std::uint64_t forced_out, std::uint64_t colocated = 0,
                           std::uint64_t placeless = 0, std::uint64_t near_split = 0,
                           std::uint64_t near_hidden = 0, std::uint64_t space_hidden = 0) noexcept;
    // A texture of the stage's dictionary as the cache resolved it (looked up without regard to case, like the cache's
    // material resolution). False: not in the dictionary (or not uploaded).
    bool find_texture(const std::string& name, std::uint32_t* handle, bool* has_alpha) const;
    // The dictionary's spelling of a texture name (the name a guest material's resolved texture carries), or the name
    // itself when the dictionary does not hold it.
    const std::string& dictionary_name(const std::string& name) const;
    // V10a: the classifier's void flags of the stage's 24 .fog entries (void_zones.h), computed by a worker job at the
    // stage's inventory. `stage` must be the cache's stage (else false). While the job runs the game thread waits for
    // it (as publish_collision does): the flags never depend on how fast the workers were. False without a job.
    bool void_zones(const std::string& stage, std::array<std::uint8_t, kVoidFogEntries>* flags);
    // V8b (spaces.h): the stage's space map, computed by a worker job at the stage's inventory (the layout files' warp
    // holes; only when a link has two holes, every block's _COLI). The game thread waits for the job here, as for the
    // void zones: the map never depends on how fast the workers were. Null without a job (Options::spaces off) or for
    // another stage.
    const SpaceMap* spaces(const std::string& stage);
    // The stage's region map (far_world/region_vis.h; null before the stage's inventory).
    const RegionMap* regions() const noexcept { return regions_.get(); }
    const Telemetry& telemetry() const noexcept { return telemetry_; }
    const Options& options() const noexcept { return options_; }
    const WorldCollision* collision() const noexcept { return collision_.get(); }
    // One line for the HUD and the logs.
    std::string summary() const;

private:
    enum class JobKind : std::uint8_t { Textures, Collision, Geometry, Void, Spaces };
    struct Job {
        JobKind kind = JobKind::Geometry;
        int block = -1;
        std::string path;
        std::uint64_t epoch = 0;
        std::vector<Box> boxes;  // geometry: the block's BDT boxes, for its layer classes (backdrop_class.h)
        std::shared_ptr<const RegionMap> regions;  // geometry: the stage's region map, for the foreign sets
        // void (V10a): the stage's BDT records and every block archive {id, path}; `path` is the .fog.
        std::vector<std::pair<int, Box>> records;
        std::vector<std::pair<int, std::string>> archives;
    };
    struct Result {
        Job job;
        bool ok = false;
        double ms = 0.0;
        std::unique_ptr<BlockGeometry> geometry;
        std::unique_ptr<BlockCollision> collision;
        std::unique_ptr<TextureSet> textures;
        std::unique_ptr<std::array<VoidVerdict, kVoidFogEntries>> verdicts;  // void (V10a)
        std::unique_ptr<SpaceMap> spaces;                                      // spaces (V8b)
        double spaces_ms = 0.0;
        std::string error;
        std::size_t staging_bytes = 0;
    };

    void worker_main();
    void submit(Job job);
    void inventory(const FrameInput& input);
    void integrate(Result& result);
    void integrate_textures(Result& result);
    void integrate_geometry(Result& result);
    void evict(BlockInfo& block);
    void publish_collision();
    void compute_priorities(const FrameInput& input);
    void schedule_loads(const FrameInput& input);
    void refresh_telemetry();
    BlockInfo* block_by_id(int id) noexcept;

    Options options_;
    Sources sources_;
    GpuSink sink_;
    MemoryBudget budget_;
    Telemetry telemetry_;

    std::string stage_;
    std::vector<std::pair<int, Box>> records_;
    std::shared_ptr<const RegionMap> regions_;
    std::vector<BlockInfo> blocks_;
    std::uint64_t epoch_ = 0;
    std::uint64_t frame_ = 0;
    std::uint64_t frames_without_stage_ = 0;
    // The stage's textures: upper-case name -> handle.
    struct StageTexture {
        std::uint32_t handle = 0;
        bool has_alpha = false;
        std::size_t bytes = 0;
        std::string name;  // as the dictionary spells it (the RwTexture's +0x10 name the guest's materials carry)
    };
    std::map<std::string, StageTexture> textures_;
    // V10a: the classifier's result for this stage (void_job_ while its job is queued or running).
    bool void_job_ = false, void_ready_ = false;
    std::array<std::uint8_t, kVoidFogEntries> void_flags_{};
    // V8b: the stage's space map (spaces_job_ while its job is queued or running).
    bool spaces_job_ = false, spaces_ready_ = false;
    std::unique_ptr<SpaceMap> spaces_;
    bool textures_ready_ = false;
    std::vector<std::unique_ptr<Result>> waiting_for_textures_;
    // Collision: every block's `_COLI` world, published whole once (world_collision.h "Determinism").
    std::vector<BlockCollision> collision_parts_;
    unsigned collision_jobs_left_ = 0;
    std::unique_ptr<WorldCollision> collision_;
    std::size_t collision_charged_ = 0;
    // Travel direction per camera slot.
    std::vector<std::array<float, 3>> last_camera_positions_;
    std::vector<std::array<float, 3>> travel_;

    // Worker side.
    std::mutex mutex_;
    std::condition_variable work_cv_, done_cv_;
    std::deque<Job> jobs_;
    std::deque<std::unique_ptr<Result>> results_;
    unsigned running_ = 0;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
    unsigned geometry_in_flight_ = 0;
    unsigned other_in_flight_ = 0;
};

}  // namespace far_world
