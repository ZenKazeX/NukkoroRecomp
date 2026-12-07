#pragma once

// Far World Stage Scene (r15 Visibility Layer W1; PLAN.md 4.1, RC4; docs/visibility-layer/W1_NOTES.md). It replaces
// the W-A world cache's budgeted streaming (docs/far-world/WA_NOTES.md: priority, admission, eviction, 2 workers loading
// while the stage plays).
//
// The guest streams its landscape through TBlockManage (distance-streaming-re/03): a mask of the BDT boxes around
// one point, 32 slots, one archive read in flight, everything in the guest heap; a block draws only once its COLI world
// has loaded (slot state 5) and only while it is in the CURRENT mask. With Far World on, the Stage Scene is an
// ADDITIONAL, host-only copy of the whole stage's landscape:
//   * built at stage load: when the stage's BDT appears (TBlockManage +0x34, during the loading screen) every block's
//     15 layer worlds, its collision world, the stage's texture dictionary (texCM, with the ADB pattern frames and the
//     MatFX DUAL textures in it), the V10a void classifier and the V8 space map are queued at once on the scene's
//     workers (the ONE container and PRS through the native importer, runtime/lift/assets; files through the mounted
//     asset system, never the guest heap);
//   * complete before its first draw: complete() is the barrier - the game thread waits there for every job, then
//     integrates the results in a fixed order (textures, then blocks in ascending id), so the renderer handles and the
//     picture never depend on worker speed. It is called before the first land layer of the stage is drawn and at the
//     guest's stage-ready latch (+0x979), so no gameplay frame ever sees a partial scene;
//   * kept for the whole stage: no budget, no priority, no eviction (decision D3); a restart / checkpoint continue /
//     warp of the same stage keeps it (the BDT is the same); freed when the stage is left (another stage's BDT, or no
//     TBlockManage for kStageGraceFrames frames).
// Layer worlds are drawable as soon as the scene is complete - they never wait for the guest's COLI. The guest's
// TBlockManage, its mask, slots, readiness bytes (+0x40 / +0x978 / +0x979), heap and task tree are never written: the
// scene only READS the guest's BDT and readiness latch (the caller passes them in as plain values, FrameInput).
//
// Block parsing follows the guest's own rules (03 section 10.2): per display layer the FIRST member (archive order)
// whose name contains the layer's tag, the collision world the first member containing "_COLI", the stage's common
// texture dictionary the first ".TXD" member of stgNNNN_texCM.one; `_TEXnn` texture sets (only the test stage
// stg9900 has them, and the guest's own path for them is broken, 03 5.6) are not used: their materials resolve against
// texCM like everything else (WA_NOTES.md). Land has no UV animation (r4-02 census: 612 UV-animated materials, none on
// land) and no MatFX effect but DUAL (FW-T2), so the scene carries every land material effect the guest draws.
//
// Thread use: update(), complete(), the accessors and the GPU sink run on the game thread; the parse functions run on
// the scene's workers and touch nothing shared but their job and result queues.

#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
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
#include "far_world/patterns.h"
#include "far_world/region_vis.h"
#include "far_world/scene_memory.h"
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
    unsigned workers = 0;          // host loader threads; 0: default_workers()
    bool spaces = true;            // V8b: compute the stage's space map (spaces.h; SHADOW_FAR_WORLD_V8=0 turns it off)
};

// The scene's default worker count: half the hardware threads, at least 2, at most 4 (the build is a burst in the
// loading screen; the workers run below the game thread's priority).
unsigned default_workers() noexcept;

// A stage's BDT records {block, box} from the bytes of its stgNNNN_dat.one (the first member naming "BDT"; the disc
// stores it little-endian, 03 section 10.1); at most 168 records, as TBlockManage's clamp. False: no BDT member.
bool parse_stage_bdt(const ArchiveBytes& dat_one, std::vector<std::pair<int, Box>>* records);
std::string dat_archive_path(const std::string& stage);                   // "stg0100/stg0100_dat.one"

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

// The guest's stage identity this frame, read by the caller from guest memory (read only).
struct FrameInput {
    std::uint64_t frame = 0;
    bool has_stage = false;                       // TBlockManage exists and has its BDT
    std::string stage;                            // the BDT's name ("stg0100")
    std::vector<std::pair<int, Box>> records;     // BDT records in file order {block, box}
    bool stage_ready = false;                     // TBlockManage +0x979: the current area was fully resident once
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

// ---- the scene --------------------------------------------------------------------------------------------------------

// NoArchive: the BDT names the block but the disc has no archive (the guest's exists gate gives it an empty slot);
// Queued: its job is queued or running (the scene is being built); Resident: built; Failed: its parse failed (never
// drawn by the scene; counted in the telemetry and printed). Absent is not used once the scene is built.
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
    std::uint32_t triangles = 0;  // of the plain set (the V7 pieces repeat them)
};

struct BlockInfo {
    int id = -1;
    std::string archive;
    std::vector<Box> boxes;          // the BDT region boxes (where the guest shows the block)
    Box region;                      // their union
    BlockState state = BlockState::Absent;
    bool backdrop_only = false;      // every layer is a region backdrop (backdrop_class.h rule 1)
    bool classified = false;         // layer_class is set (when the scene is built)
    std::array<LayerClass, kLayerCount> layer_class{};  // backdrop_class.h: which layers are region backdrops
    bool stage_wide = false;         // its region spans the whole stage (region_vis.h kStageWideShare)
    bool has_bounds = false;         // geometry bounds known (built)
    Box bounds;                      // geometry bounds (all layers)
    std::size_t bytes = 0;           // geometry pool bytes
    std::uint64_t triangles = 0;     // of its layers' plain sets
    std::uint64_t foreign_triangles = 0;  // of its layers (region_vis.h)
    std::uint64_t near_triangles = 0;     // of its layers, in a V7 cluster
    // Region rule V5 (region_vis.h "co-located areas"), from the build: the blocks its scene geometry is foreign to
    // (union of its non-backdrop layers' foreign sets) and the bounds of that geometry without glare.
    BlockSet scene_foreign;
    bool light_only = false;         // every layer is glare (region_vis.h V6: the light of its own region)
    bool has_scene_bounds = false;
    Box scene_bounds;
    // Region rule V8b (spaces.h "separate spaces"): which own boxes its non-backdrop geometry lies nearest to (from the
    // build), and the space code the Visibility Service computed from them once the stage's space map was ready.
    std::uint64_t own_used = 0;
    std::uint32_t space_code = 0;
    bool space_coded = false;
    std::array<ResidentLayer, kLayerCount> layers;
};

// One stage's built scene: its memory and build figures (the per-stage record, docs/visibility-layer/W1_NOTES.md).
struct SceneRecord {
    std::string stage;
    unsigned blocks = 0, blocks_with_archive = 0, blocks_built = 0, blocks_failed = 0;
    std::uint64_t layers = 0, triangles = 0, submeshes = 0;
    std::uint64_t textures = 0, textures_missing = 0;
    std::size_t geometry_bytes = 0, texture_bytes = 0, collision_bytes = 0;  // collision: its staged parts at build
    std::size_t total_bytes = 0;
    double build_ms = 0.0;        // wall time from the inventory to the end of complete()
    double wait_ms = 0.0;         // of it, the game thread's wait inside complete() (the load time the scene adds)
    double worker_ms = 0.0;       // the jobs' summed worker time
    unsigned workers = 0;
    std::uint64_t reuses = 0;     // the same stage's BDT seen again (restart / continue / rebuilt TBlockManage)
};

struct Telemetry {
    std::string stage;
    bool scene_ready = false;          // complete() has run for the stage
    std::size_t resident_bytes = 0;    // all pools
    std::size_t geometry_bytes = 0, texture_bytes = 0, collision_bytes = 0, staging_bytes = 0;
    std::size_t peak_bytes = 0;
    unsigned blocks = 0, blocks_with_archive = 0, blocks_resident = 0;
    unsigned jobs_in_flight = 0;       // jobs queued or running (only while the scene is being built)
    std::uint64_t loads_done = 0, load_failures = 0;
    // Land pop-in telemetry (the draw path): blocks in a view this frame that the scene does not hold and the guest does
    // not draw. 0 once the scene is complete, by construction; counted to prove it on every run.
    std::uint64_t misses_frame = 0, misses_total = 0;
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
    std::uint64_t stages = 0;             // stage scenes built
    double load_ms_total = 0.0;           // worker time over all jobs
    double wait_ms_total = 0.0;           // the game thread's waits in complete(), all stages
};

class StageScene {
public:
    StageScene(Options options, Sources sources, GpuSink sink);
    ~StageScene();
    StageScene(const StageScene&) = delete;
    StageScene& operator=(const StageScene&) = delete;

    // Once per game frame (game thread): the stage identity (a new stage: the old scene is released and the new one's
    // build is queued), the scene's completion at the stage-ready latch, the collision publication.
    void update(const FrameInput& input);
    // The barrier: wait for every job of the stage's build and integrate the results in a fixed order. No-op when the
    // scene is complete (or there is no stage). Game thread.
    void complete();
    bool ready() const noexcept { return ready_; }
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
    void note_frame_draws(std::uint64_t blocks, std::uint64_t draws, std::uint64_t misses) noexcept;
    void note_region_frame(std::uint64_t hidden, std::uint64_t forced_out, std::uint64_t colocated = 0,
                           std::uint64_t placeless = 0, std::uint64_t near_split = 0,
                           std::uint64_t near_hidden = 0, std::uint64_t space_hidden = 0) noexcept;
    // A texture of the stage's dictionary as the scene resolved it (looked up without regard to case, like the scene's
    // material resolution). False: not in the dictionary (or not uploaded).
    bool find_texture(const std::string& name, std::uint32_t* handle, bool* has_alpha) const;
    // The dictionary's spelling of a texture name (the name a guest material's resolved texture carries), or the name
    // itself when the dictionary does not hold it.
    const std::string& dictionary_name(const std::string& name) const;
    // V10a: the classifier's void flags of the stage's 24 .fog entries (void_zones.h), computed by a job of the build.
    // `stage` must be the scene's stage (else false). Completes the scene first (the flags never depend on worker
    // speed). False without a result.
    bool void_zones(const std::string& stage, std::array<std::uint8_t, kVoidFogEntries>* flags);
    // V8b (spaces.h): the stage's space map, computed by a job of the build (the layout files' warp holes; every
    // block's _COLI). Completes the scene first. Null without a job (Options::spaces off) or for another stage.
    const SpaceMap* spaces(const std::string& stage);
    // The stage's region map (far_world/region_vis.h; null before the stage's inventory).
    const RegionMap* regions() const noexcept { return regions_.get(); }
    const Telemetry& telemetry() const noexcept { return telemetry_; }
    const Options& options() const noexcept { return options_; }
    unsigned workers() const noexcept { return static_cast<unsigned>(workers_.size()); }
    const WorldCollision* collision() const noexcept { return collision_.get(); }
    // Every stage scene built in this process, in build order (a stage built twice appears twice).
    const std::vector<SceneRecord>& records() const noexcept { return scene_records_; }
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
        std::string error;
        std::size_t staging_bytes = 0;
    };

    void worker_main();
    void submit(Job job);
    void inventory(const FrameInput& input);
    void integrate(Result& result);
    void integrate_textures(Result& result);
    void integrate_geometry(Result& result);
    void release_block(BlockInfo& block);
    void publish_collision();
    void refresh_telemetry();
    BlockInfo* block_by_id(int id) noexcept;

    Options options_;
    Sources sources_;
    GpuSink sink_;
    SceneMemory memory_;
    Telemetry telemetry_;

    std::string stage_;
    std::vector<std::pair<int, Box>> records_;
    std::shared_ptr<const RegionMap> regions_;
    std::vector<BlockInfo> blocks_;
    std::uint64_t epoch_ = 0;
    std::uint64_t frame_ = 0;
    std::uint64_t frames_without_stage_ = 0;
    // The build: jobs of this stage not yet integrated; the scene is ready once complete() has integrated all of them.
    unsigned jobs_left_ = 0;
    bool ready_ = false;
    std::chrono::steady_clock::time_point build_start_{};
    double build_worker_ms_ = 0.0;
    // The stage's textures: upper-case name -> handle.
    struct StageTexture {
        std::uint32_t handle = 0;
        bool has_alpha = false;
        std::size_t bytes = 0;
        std::string name;  // as the dictionary spells it (the RwTexture's +0x10 name the guest's materials carry)
    };
    std::map<std::string, StageTexture> textures_;
    // V10a: the classifier's result for this stage.
    bool void_ready_ = false;
    std::array<std::uint8_t, kVoidFogEntries> void_flags_{};
    // V8b: the stage's space map.
    bool spaces_ready_ = false;
    std::unique_ptr<SpaceMap> spaces_;
    // Collision: every block's `_COLI` world, published whole once at the stage-ready latch (world_collision.h
    // "Determinism"), in ascending block order.
    std::vector<BlockCollision> collision_parts_;
    std::unique_ptr<WorldCollision> collision_;
    std::size_t collision_charged_ = 0;
    std::vector<SceneRecord> scene_records_;

    // Worker side.
    std::mutex mutex_;
    std::condition_variable work_cv_, done_cv_;
    std::deque<Job> jobs_;
    std::deque<std::unique_ptr<Result>> results_;
    unsigned running_ = 0;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
};

}  // namespace far_world
