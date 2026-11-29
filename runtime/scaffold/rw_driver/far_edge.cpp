// SCAFFOLDING (R2): Far World W-E - the guest-resident world drawn to the host horizon from the translated RenderWare objects - deleted by R6 with the rest of this layer: a lifted world renderer culls with the host view itself
//
// docs/far-world/WE_NOTES.md; the seam: far_world/far_edge.h.
//
// The game culls what it submits against its camera's far plane (distance-streaming-re 04 4.5): the world-sector walk
// 0x804626A8 lists the sectors whose box passes the six planes (plane 0 = far), the sector loop 0x804603E0 runs an
// atomic's render callback only when its world sphere passes RwCameraFrustumTestSphere. Every verdict stays the guest's
// (the sector array's heap growth, the stamps +0x60, the sphere cache and the render callbacks are guest memory and
// guest code). What those verdicts drop and the host view (far_world::HostView, to the horizon) holds is drawn here,
// from guest data read only:
//
//   far_edge_begin   a bracket of the in-stage camera opened by a land layer draw (0x800471BC: one resident block's
//                    layer world in the CURRENT mask, or the layer's object world): its world is noted;
//   far_edge_flush   at the pass's first draw (or its end): the host walk of that world's BSP against the host view;
//                    every leaf the guest did not list is drawn like pipeline_sector draws it, then the atomics tied to
//                    those leaves that no listed sector carries;
//   far_edge_rejected an atomic the guest's sphere test rejected in the sector loop (forwarded by the native frustum
//                    test): drawn when the host view holds it. Self-cull draws and ElecCoreWall are counted only.
//
// Nothing here writes guest memory: no stamp, no sphere cache, no lock / interpolator flag, no light frame, no render
// state. The only words touched are this layer's own handle words (sector_mesh / geometry_mesh), which the guest does
// not read and the state digest leaves out (savestate.cpp with_renderer_words_cleared).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

#include "gekko/cpu.h"
#include "gekko/game_memory_end.h"
#include "rw_driver.h"

namespace gekko::scaffold {

namespace render = shadow::render;

namespace {

// Geometry flags and MatFX kinds as pipelines.cpp reads them (RenderWare 3.7, r2/SITES_PIPELINES.md 2.4).
constexpr u32 kGeometryTextured = 0x04;
constexpr u32 kGeometryPrelit = 0x08;
constexpr u32 kGeometryNormals = 0x10;
constexpr u32 kGeometryLight = 0x20;
constexpr u32 kGeometryModulate = 0x40;
constexpr u32 kGeometryTextured2 = 0x80;
constexpr u32 kGeometryNative = 0x01000000;
constexpr u32 kEffectEnvironment = 2;
constexpr u32 kEffectBumpEnvironment = 3;

// RenderWare's world objects (distance-streaming-re 04 section 5, VERIFIED against 0x804626A8 / 0x804603E0 /
// 0x80460B60 / 0x80457720).
// r13+0x60B0: the camera's world extension offset; r13+0x6238: RwGlobals' pipeline block offset (data words, read).
constexpr u32 kCameraWorldExtOffset =
    0x805F25B0u;  // liveness-roots: value-only
constexpr u32 kPipelineOffsetWord =
    0x805F2738u;  // liveness-roots: value-only
constexpr u32 kDefaultAtomicPipeline = 0x3C;       // ... + 0x3C: the default atomic pipeline (0x80456F24)
constexpr u32 kDefaultSectorPipeline = 0x40;       // ... + 0x40: the default sector pipeline (0x80460BB4)
constexpr u32 kExtSectors = 0x00, kExtCount = 0x08;
constexpr u32 kWorldRoot = 0x1C;
constexpr u32 kWorldSectorRender = 0x68;
constexpr u32 kWorldPipeline = 0x6C;
constexpr u32 kSectorType = 0x00;  // s32: < 0 an atomic sector, else the split axis' byte offset (0 / 4 / 8)
constexpr u32 kPlaneLeft = 0x08, kPlaneRight = 0x0C, kPlaneLeftValue = 0x10, kPlaneRightValue = 0x14;
constexpr u32 kSectorTies = 0x38;  // the circular tie list's head; a tie: +0 next, +8 atomic
constexpr u32 kTieAtomic = 0x08;
constexpr u32 kSectorSup = 0x48, kSectorInf = 0x54;
constexpr u32 kSectorPipeline = 0x7C;
constexpr u32 kSectorPolygons = 0x84;  // u16
constexpr u32 kAtomicFlags = 0x02;     // u8: 0x4 rpATOMICRENDER
constexpr u32 kAtomicRender = 0x04;
constexpr u32 kAtomicLocalSphere = 0x1C;  // centre xyz, radius
constexpr u32 kAtomicRenderCallback = 0x48;
constexpr u32 kSphereDirty = 0x02;        // atomic +0x4C: the local sphere must be rebuilt from the morph targets

// The world's sector render callback that draws a sector's own geometry (0x80460B60; the only one the game sets,
// 04 4.5) and the atomic render callbacks the host may stand in for: those that always draw the atomic through its
// pipeline, with no decision of their own. Values: compared, never entered.
constexpr u32 kSectorDefaultRender =
    0x80460B60u;  // liveness-roots: value-only
constexpr u32 kAtomicDefaultRender =
    0x80456F04u;  // liveness-roots: value-only
// The game's wrapping atomic callbacks (each ends by calling the callback it wrapped, the word at atomic + plugin +
// 0x18 + 4 (0x80037D2C), never skipping the draw; what they change first is read here, not written):
//   0x801645D0  the model holder's (distance-streaming-re 02 4.5): the light group in the low byte of the word at
//               atomic + plugin + 0xC (-1: none), then by its holder (+8) flags (+4): bit 2 (fading) with bit 0 - the
//               materials' colour from holder +9 / +0xA / +0xB / +8 (0x801647AC), with bit 1 - their alpha from holder
//               +0xC (0x80164798) and the geometry modulated, with neither - the geometry not modulated; bit 0 alone -
//               the colour as with bit 2.
//   0x80038304 / 0x800383DC / 0x8003851C  the parameter block's (atomic + plugin + 0x18, its word +0): with no block
//               they only call the wrapped callback; with one they set its light group (+0x24) and recolour the
//               materials per viewport (0x800387A8, 0x80038648, 0x800384AC) - not reproduced here: held.
constexpr u32 kHolderRender =
    0x801645D0u;  // liveness-roots: value-only
constexpr u32 kParamsRenderA =
    0x80038304u;  // liveness-roots: value-only
constexpr u32 kParamsRenderB =
    0x800383DCu;  // liveness-roots: value-only
constexpr u32 kParamsRenderC =
    0x8003851Cu;  // liveness-roots: value-only
constexpr u32 kAtomicPluginOffset =
    0x805E47F8u;  // liveness-roots: value-only
constexpr u32 kPluginHolder = 0x0C, kPluginParams = 0x18, kPluginWrapped = 0x1C;
// The parameter block: +0..+0xC colour overrides (float, < 0 keeps the material's), +0x10 / +0x14 the alpha scale per
// viewport word, +0x18 / +0x1C / +0x20 the R / G / B scales, +0x24 the light group (s8), +0x28 the UV animation time.
constexpr u32 kParamsAlphaScale = 0x10, kParamsScaleR = 0x18, kParamsLightGroup = 0x24;
constexpr u32 kSelectedViewportWord =
    0x805F1218u;  // liveness-roots: value-only
constexpr u32 kUvAnimPluginOffset =
    0x805F2544u;  // liveness-roots: value-only
constexpr u32 kUvAnimFirstSlot = 0x08, kUvAnimSlots = 8;  // 0x80455A2C: any interpolator set = UV-animated
constexpr u32 kMatFxEnvCoefficient = 0x08;              // the environment slot's coefficient (matfx_layers)
constexpr u32 kHolderFlags = 0x04, kHolderAlpha = 0x0C;
constexpr u32 kHolderFading = 1u << 2, kHolderColour = 1u << 0, kHolderAlphaOnly = 1u << 1;
constexpr u32 kLayerTable = 0x8051E328u, kLayerStride = 0x18u, kLayerObjectWorld = 0x10u, kLayers = 15u;

constexpr u32 kMaxWalk = 1u << 16;       // BSP nodes per world (guard against a damaged tree)
constexpr u32 kMaxGuestSectors = 1u << 16;
constexpr u32 kMaxTies = 4096u;

bool guest_pointer(u32 p) { return p >= 0x80000000u && p < gekko::game_memory_end() && (p & 3u) == 0u; }

::far_world::Vec3 add(::far_world::Vec3 a, ::far_world::Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
::far_world::Vec3 scale(::far_world::Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }

}  // namespace

void RwDriver::set_far_edge(bool on) noexcept {
    const char* env = std::getenv("SHADOW_FAR_EDGE");
    edge_on_ = on && !(env != nullptr && env[0] == '0');
    const char* trace = std::getenv("SHADOW_FAR_EDGE_TRACE");
    edge_trace_ = trace != nullptr && trace[0] != '\0' && trace[0] != '0';
    const char* tint = std::getenv("SHADOW_FAR_EDGE_TINT");
    edge_tint_ = tint != nullptr && (tint[0] == '1' || tint[0] == '2');
    edge_tint_xray_ = tint != nullptr && tint[0] == '2';  // ... drawn over everything (no depth test): where they are
    ::far_world::EdgeSink sink;
    if (edge_on_) {
        sink.self = this;
        sink.rejected = &RwDriver::far_edge_rejected;
    }
    ::far_world::set_edge_sink(sink);
}

// At an in-stage bracket's begin: is this a land layer's world pass (RwCameraBeginUpdate from 0x800471BC)? The
// guest's world camera sync (0x80461BF4 -> 0x804626A8) has already listed its sectors.
void RwDriver::far_edge_begin(Cpu& c, u32 camera) {
    edge_world_ = 0u;
    if (!edge_view_valid_ || bracket_camera_.parallel)
        return;
    const u32 world = c.mem_read32(c.mem_read32(layout::kRwGlobals) + layout::kGlobalsCurrentWorld);
    // A land pass: announced by the native land display (land_pass), else found on the guest call chain (0x800471BC).
    const bool land = land_explicit_ ? land_pass_active_ : layer_of_caller(c) == render::EffectLayer::Landscape;
    if (!guest_pointer(world) || !land)
        return;
    edge_world_ = world;
    edge_camera_ = camera;
    edge_pending_ = true;
    edge_drawn_.clear();
    edge_tied_.clear();
}

void RwDriver::far_edge_flush(Cpu& c) {
    edge_pending_ = false;
    const u32 world = edge_world_;
    const u32 globals = c.mem_read32(layout::kRwGlobals);
    if (!edge_view_valid_ || world == 0u || c.mem_read32(globals + layout::kGlobalsCurrentWorld) != world)
        return;
    ++edge_.passes;
    const ::far_world::HostView& v = edge_view_;

    // The guest's list of this pass (the camera's world extension: +0 the array, +8 the count).
    const u32 ext = edge_camera_ + c.mem_read32(kCameraWorldExtOffset);
    const u32 listed = c.mem_read32(ext + kExtSectors);
    const u32 listed_count = std::min(c.mem_read32(ext + kExtCount), kMaxGuestSectors);
    edge_guest_.clear();
    if (guest_pointer(listed))
        for (u32 i = 0; i < listed_count; ++i)
            edge_guest_.push_back(c.mem_read32(listed + 4u * i));
    std::sort(edge_guest_.begin(), edge_guest_.end());

    // The host view's box (its eight corners: near plane and horizon), for the walk's split tests as the guest's
    // walk uses its frustum's box (0x804626A8).
    float lo[3] = {v.eye.x, v.eye.y, v.eye.z}, hi[3] = {v.eye.x, v.eye.y, v.eye.z};
    for (const float d : {v.near_plane, v.horizon}) {
        for (const float sx : {-1.0f, 1.0f}) {
            for (const float sy : {-1.0f, 1.0f}) {
                const ::far_world::Vec3 p = add(add(add(v.eye, scale(v.forward, d)), scale(v.right, sx * v.window_x * d)),
                                                scale(v.up, sy * v.window_y * d));
                const float q[3] = {p.x, p.y, p.z};
                for (int a = 0; a < 3; ++a) {
                    lo[a] = std::min(lo[a], q[a]);
                    hi[a] = std::max(hi[a], q[a]);
                }
            }
        }
    }
    ::far_world::CullQuery to_horizon;
    to_horizon.min_pixels = 0.0f;
    ::far_world::CullQuery unbounded = to_horizon;
    unbounded.use_horizon = false;

    edge_extra_.clear();
    edge_stack_.clear();
    edge_stack_.push_back(c.mem_read32(world + kWorldRoot));
    for (u32 visited = 0; !edge_stack_.empty() && visited < kMaxWalk; ++visited) {
        const u32 s = edge_stack_.back();
        edge_stack_.pop_back();
        if (!guest_pointer(s))
            continue;
        const s32 type = static_cast<s32>(c.mem_read32(s + kSectorType));
        if (type < 0) {
            const ::far_world::Vec3 inf{read_f32(c, s + kSectorInf), read_f32(c, s + kSectorInf + 4u),
                                        read_f32(c, s + kSectorInf + 8u)};
            const ::far_world::Vec3 sup{read_f32(c, s + kSectorSup), read_f32(c, s + kSectorSup + 4u),
                                        read_f32(c, s + kSectorSup + 8u)};
            // Resident content is drawn wherever the view holds it: the horizon (the BDT boxes' extent) bounds the
            // haze, not the geometry (a skyline reaches past its block's box). Counted when past it.
            if (::far_world::classify_box(v, inf, sup, unbounded) != ::far_world::Visibility::Visible)
                continue;
            if (::far_world::classify_box(v, inf, sup, to_horizon) == ::far_world::Visibility::BeyondHorizon)
                ++edge_.sectors_beyond_horizon;
            ++edge_.walked_leaves;
            if (std::binary_search(edge_guest_.begin(), edge_guest_.end(), s))
                ++edge_.guest_listed;
            else
                edge_extra_.push_back(s);
            continue;
        }
        if (type > 8 || (type & 3) != 0)
            continue;
        const int axis = type / 4;
        // The guest's split rule (0x804626A8): the left subtree reaches up to leftValue, the right one down from
        // rightValue; a box between both (neither overlaps) goes right as the guest's does.
        const float a = lo[axis] - read_f32(c, s + kPlaneLeftValue);
        const float b = read_f32(c, s + kPlaneRightValue) - hi[axis];
        const bool left = std::signbit(a), right = std::signbit(b);
        if (left)
            edge_stack_.push_back(c.mem_read32(s + kPlaneLeft));
        if (right || !left)
            edge_stack_.push_back(c.mem_read32(s + kPlaneRight));
    }
    if (edge_extra_.empty())
        return;

    if (!ensure_pass())
        return;
    tag_draws(c, render::EffectLayer::None, true);  // the land layer of this pass (layers.cpp)
    builder_.set_key(0u);
    const render::Recipe level = recipe();
    const float cutoff = alpha_cutoff();
    for (const u32 s : edge_extra_) {
        if (far_edge_sector(c, world, s, level, cutoff))
            ++edge_.extra_sectors;
    }
    // The atomics tied to those sectors. One tied to a sector the guest listed too is the guest's to test (its
    // rejection comes back through far_edge_rejected).
    bool tied_built = false;
    for (const u32 s : edge_extra_) {
        const u32 head = s + kSectorTies;
        u32 node = c.mem_read32(head);
        for (u32 n = 0; node != head && guest_pointer(node) && n < kMaxTies; ++n, node = c.mem_read32(node)) {
            const u32 atomic = c.mem_read32(node + kTieAtomic);
            if (!guest_pointer(atomic) || (c.mem_read8(atomic + kAtomicFlags) & kAtomicRender) == 0u ||
                edge_drawn_.contains(atomic))
                continue;
            if (!tied_built) {
                tied_built = true;
                for (const u32 g : edge_guest_) {
                    if (!guest_pointer(g))
                        continue;
                    const u32 gh = g + kSectorTies;
                    u32 t = c.mem_read32(gh);
                    for (u32 m = 0; t != gh && guest_pointer(t) && m < kMaxTies; ++m, t = c.mem_read32(t))
                        edge_tied_.insert(c.mem_read32(t + kTieAtomic));
                }
            }
            if (edge_tied_.contains(atomic))
                continue;
            ::far_world::Vec3 centre;
            float radius = 0.0f;
            if (!far_edge_sphere(c, atomic, &centre, &radius)) {
                ++edge_.atomics_skipped;
                continue;
            }
            if (::far_world::classify_sphere(v, centre, radius, unbounded) != ::far_world::Visibility::Visible)
                continue;
            if (::far_world::classify_sphere(v, centre, radius, to_horizon) == ::far_world::Visibility::BeyondHorizon)
                ++edge_.atomics_beyond_horizon;
            if (far_edge_atomic(c, atomic))
                ++edge_.atomics_from_extra_sectors;
        }
    }
}

// A sector's static geometry as pipeline_sector draws it (the default / MatFX sector pipelines, 0x80460B60), without
// its writes: the white-raster bind and the alpha-test mode stay the game's (they are re-set by its next draw).
bool RwDriver::far_edge_sector(Cpu& c, u32 world, u32 sector, const render::Recipe& level, float cutoff) {
    if (c.mem_read16(sector + kSectorPolygons) == 0u || c.mem_read16(sector + layout::kSectorVertexCount) == 0u) {
        ++edge_.sectors_empty;  // 0x80460B60 draws nothing for it either
        return false;
    }
    if (c.mem_read32(world + kWorldSectorRender) != kSectorDefaultRender) {
        ++edge_.sectors_not_drawn;
        return false;
    }
    const u32 globals = c.mem_read32(layout::kRwGlobals);
    u32 pipeline = c.mem_read32(sector + kSectorPipeline);
    if (pipeline == 0u)
        pipeline = c.mem_read32(world + kWorldPipeline);
    if (pipeline == 0u)
        pipeline = c.mem_read32(globals + c.mem_read32(kPipelineOffsetWord) + kDefaultSectorPipeline);
    const render::MeshHandle mesh = sector_mesh(c, sector);
    if (!mesh) {
        ++edge_.sectors_not_drawn;
        return false;
    }
    const u32 world_flags = c.mem_read32(world + layout::kGeometryFlags);
    const u32 mesh_header = c.mem_read32(sector + layout::kSectorMesh);
    const u32 mesh_count = c.mem_read16(mesh_header + layout::kMeshHeaderCount);
    const bool textured = (world_flags & (kGeometryTextured | kGeometryTextured2)) != 0u;
    const bool effects = pipeline == c.mem_read32(layout::kMatFxSectorPipeline);
    const u32 effects_offset = c.mem_read32(layout::kMaterialEffectsOffset);
    for (u32 j = 0; j < mesh_count; ++j) {
        const u32 material = c.mem_read32(mesh_header + layout::kMeshFirst + j * layout::kMeshStride + layout::kMeshMaterial);
        const u32 rw_texture = textured && material != 0u ? c.mem_read32(material + layout::kMaterialTexture) : 0u;
        const u32 fx = effects && material != 0u ? c.mem_read32(material + effects_offset) : 0u;
        const u32 fx_kind = fx != 0u ? c.mem_read32(fx + layout::kMatFxFlags) : 0u;
        bool has_alpha = false;
        render::Material m;
        m.combine = render::Combine::OneStage;
        m.vertex_colours = (world_flags & kGeometryPrelit) != 0u;
        m.modulate = (world_flags & kGeometryModulate) != 0u;
        if (material != 0u) {
            const u32 rgba = c.mem_read32(material + layout::kMaterialColour);
            m.colour = render::Float4{static_cast<float>((rgba >> 24) & 0xFFu) / 255.0f,
                                      static_cast<float>((rgba >> 16) & 0xFFu) / 255.0f,
                                      static_cast<float>((rgba >> 8) & 0xFFu) / 255.0f,
                                      static_cast<float>(rgba & 0xFFu) / 255.0f};
            m.ka = read_f32(c, material + layout::kMaterialAmbient);
        }
        if (rw_texture != 0u) {
            m.texture = texture_of(c, rw_texture, &has_alpha);
            m.sampler = sampler_of(c.mem_read32(rw_texture + layout::kTextureFilterAddressing));
        }
        render::Recipe r = level;
        r.alpha_cutoff = has_alpha && fx_kind != kEffectEnvironment && fx_kind != kEffectBumpEnvironment ? cutoff : 0.0f;
        if (fx != 0u)
            matfx_layers(c, fx, fx_kind, world_flags, cutoff, &m);
        if (edge_tint_) {  // measuring: SHADOW_FAR_EDGE_TINT=1 shows the host's sectors flat green
            m.texture = {};
            m.colour = render::Float4{0.0f, 1.0f, 0.0f, 1.0f};
            m.vertex_colours = false;
            m.modulate = true;
            if (edge_tint_xray_)
                r.depth_test = r.depth_write = false;
        }
        builder_.draw(mesh, j, m, render::Float3x4{}, r);
        ++edge_.extra_sector_meshes;
    }
    return true;
}

// An atomic's world sphere from its frame and local sphere (0x80457720's arithmetic, host-side: the cache at +0x2C is
// the guest's and may be stale for an atomic the guest did not test). False when its local sphere is dirty (a morph
// target blend only the guest rebuilds).
bool RwDriver::far_edge_sphere(Cpu& c, u32 atomic, ::far_world::Vec3* centre, float* radius) {
    if ((c.mem_read32(atomic + layout::kAtomicInterpolatorFlags) & kSphereDirty) != 0u)
        return false;
    const u32 frame = c.mem_read32(atomic + layout::kAtomicFrame);
    if (!guest_pointer(frame))
        return false;
    const render::Float3x4 m = frame_ltm(c, frame);
    const float x = read_f32(c, atomic + kAtomicLocalSphere), y = read_f32(c, atomic + kAtomicLocalSphere + 4u),
                z = read_f32(c, atomic + kAtomicLocalSphere + 8u), r = read_f32(c, atomic + kAtomicLocalSphere + 12u);
    centre->x = m.m[0][0] * x + m.m[0][1] * y + m.m[0][2] * z + m.m[0][3];
    centre->y = m.m[1][0] * x + m.m[1][1] * y + m.m[1][2] * z + m.m[1][3];
    centre->z = m.m[2][0] * x + m.m[2][1] * y + m.m[2][2] * z + m.m[2][3];
    float longest = 0.0f;
    for (int j = 0; j < 3; ++j)
        longest = std::max(longest, m.m[0][j] * m.m[0][j] + m.m[1][j] * m.m[1][j] + m.m[2][j] * m.m[2][j]);
    *radius = r * std::sqrt(longest);
    return std::isfinite(centre->x + centre->y + centre->z + *radius) && *radius >= 0.0f;
}

// An atomic as pipeline_atomic draws it through AtomicDefaultRenderCallBack (0x80456F04), without its writes: no lock
// or interpolator flag consumed, no light-frame stamp. Only atomics whose render callback is the default one: another
// callback decides by itself whether and how the atomic is drawn (a fade, a hide rule, a light group), so the host
// cannot stand in for it - those stay where the game's far plane leaves them (counted).
bool RwDriver::far_edge_atomic(Cpu& c, u32 atomic) {
    const u32 callback = c.mem_read32(atomic + kAtomicRenderCallback);
    if (edge_trace_)
        ++edge_callbacks_[callback];
    // What the atomic's render callback would set before its pipeline runs (see kHolderRender above).
    s32 light_group = -2;          // -2: the lights as the world has them now
    struct Tint {                  // the parameter block's recolouring (0x800387A8 / 0x80038648)
        bool active = false, environment = false;
        float colour[4] = {};      // >= 0: replaces the channel (x 255, truncated)
        float scale[4] = {};       // then each channel x scale + 0.5, truncated
    } tint;
    bool colour_override = false;  // every material's RGBA
    u32 colour_rgba = 0u;
    bool alpha_override = false;   // every material's alpha only
    u32 alpha_value = 0u;
    int modulate_override = -1;    // -1 the geometry's flag, 0 off, 1 on
    if (callback != kAtomicDefaultRender) {
        const s32 plugin = static_cast<s32>(c.mem_read32(kAtomicPluginOffset));
        const bool wrapping = callback == kHolderRender || callback == kParamsRenderA || callback == kParamsRenderB ||
                              callback == kParamsRenderC;
        if (!wrapping || plugin <= 0 ||
            c.mem_read32(atomic + static_cast<u32>(plugin) + kPluginWrapped) != kAtomicDefaultRender) {
            ++edge_.atomics_held_by_callback;
            return false;
        }
        if (callback == kHolderRender) {
            const u32 rec = atomic + static_cast<u32>(plugin) + kPluginHolder;
            const u32 group_word = c.mem_read32(rec);
            const s32 group = static_cast<s8>(group_word & 0xFFu);
            if (group_word != 0xFFFFFFFFu && group >= 0 && group < 0x11)  // 0x800483B8's accepted range
                light_group = group;
            const u32 holder = c.mem_read32(rec + 8u);
            if (guest_pointer(holder)) {
                const u32 hf = c.mem_read32(holder + kHolderFlags);
                const u32 rgba = (u32{c.mem_read8(holder + 9u)} << 24) | (u32{c.mem_read8(holder + 0xAu)} << 16) |
                                 (u32{c.mem_read8(holder + 0xBu)} << 8) | u32{c.mem_read8(holder + 8u)};
                if ((hf & kHolderFading) != 0u) {
                    if ((hf & kHolderColour) != 0u) {
                        colour_override = true;
                        colour_rgba = rgba;
                    } else if ((hf & kHolderAlphaOnly) != 0u) {
                        alpha_override = true;
                        alpha_value = c.mem_read8(holder + kHolderAlpha);
                        modulate_override = 1;
                    } else {
                        modulate_override = 0;
                    }
                } else if ((hf & kHolderColour) != 0u) {
                    colour_override = true;
                    colour_rgba = rgba;
                }
            }
        } else if (const u32 block = c.mem_read32(atomic + static_cast<u32>(plugin) + kPluginParams); block != 0u) {
            if (!guest_pointer(block)) {
                ++edge_.atomics_held_by_callback;
                return false;
            }
            const s32 group = static_cast<s8>(c.mem_read8(block + kParamsLightGroup));
            if (group >= 0 && group < 0x11)  // 0x800483B8's accepted range
                light_group = group;
            // The alpha scale is chosen by the selected viewport's word (0x800388DC); two entries.
            const u32 viewport = c.mem_read32(kSelectedViewportWord);
            const u32 geometry_now = c.mem_read32(atomic + layout::kAtomicGeometry);
            if (viewport > 1u || !guest_pointer(geometry_now)) {
                ++edge_.atomics_held_by_callback;
                return false;
            }
            tint.active = true;
            tint.environment = callback != kParamsRenderB;  // 0x80038648 (A, C): the env-map coefficient follows alpha
            for (u32 i = 0; i < 4u; ++i)
                tint.colour[i] = read_f32(c, block + 4u * i);
            tint.scale[0] = read_f32(c, block + kParamsScaleR);
            tint.scale[1] = read_f32(c, block + kParamsScaleR + 4u);
            tint.scale[2] = read_f32(c, block + kParamsScaleR + 8u);
            tint.scale[3] = read_f32(c, block + kParamsAlphaScale + 4u * viewport);
            // A and B set each UV-animated material's animation to the block's time (0x800384AC) and leave it there:
            // the host does not evaluate that per instance, so such a model stays the game's.
            if (callback != kParamsRenderC) {
                const u32 header = c.mem_read32(geometry_now + layout::kGeometryMesh);
                const u32 count = header != 0u ? c.mem_read16(header + layout::kMeshHeaderCount) : 0u;
                const u32 uv_offset = c.mem_read32(kUvAnimPluginOffset);
                for (u32 j = 0; j < count; ++j) {
                    const u32 material =
                        c.mem_read32(header + layout::kMeshFirst + j * layout::kMeshStride + layout::kMeshMaterial);
                    if (material == 0u)
                        continue;
                    for (u32 k = 0; k < kUvAnimSlots; ++k) {
                        if (c.mem_read32(material + uv_offset + kUvAnimFirstSlot + 4u * k) != 0u) {
                            ++edge_.atomics_held_by_callback;
                            return false;
                        }
                    }
                }
            }
        }
    }
    const u32 geometry = c.mem_read32(atomic + layout::kAtomicGeometry);
    if (!guest_pointer(geometry)) {
        ++edge_.atomics_skipped;
        return false;
    }
    const u32 globals = c.mem_read32(layout::kRwGlobals);
    u32 pipeline = c.mem_read32(atomic + layout::kAtomicPipeline);
    if (pipeline == 0u)
        pipeline = c.mem_read32(globals + c.mem_read32(kPipelineOffsetWord) + kDefaultAtomicPipeline);
    const u32 flags = c.mem_read32(geometry + layout::kGeometryFlags);
    const u32 mesh_header = c.mem_read32(geometry + layout::kGeometryMesh);
    const u32 mesh_count = mesh_header != 0u ? c.mem_read16(mesh_header + layout::kMeshHeaderCount) : 0u;
    const bool ptank = pipeline == c.mem_read32(layout::kPtankPipeline);
    if (ptank || (flags & kGeometryNative) != 0u || mesh_count == 0u ||
        c.mem_read32(geometry + layout::kGeometryVertexCount) == 0u) {
        ++edge_.atomics_skipped;  // particle systems are effects, not models; empty geometry draws nothing
        return false;
    }
    const bool skinned = pipeline == c.mem_read32(layout::kSkinPipeline) ||
                         pipeline == c.mem_read32(layout::kSkinMatFxPipeline);
    const bool effects = pipeline == c.mem_read32(layout::kMatFxAtomicPipeline) ||
                         pipeline == c.mem_read32(layout::kSkinMatFxPipeline);
    const u32 skin = skinned ? c.mem_read32(geometry + c.mem_read32(layout::kSkinGeometryOffset)) : 0u;
    if (skinned && skin == 0u) {
        ++edge_.atomics_skipped;
        return false;
    }
    if (!ensure_pass())
        return false;
    // The mesh as the game's last draw left it (a lock the game has not consumed stays its own: no rebuild here).
    u32 dmorph = 0u;
    const render::MeshHandle mesh = geometry_mesh(c, geometry, flags, mesh_header, mesh_count, false, skin, &dmorph);
    if (!mesh || dmorph != 0u) {
        ++edge_.atomics_skipped;  // a delta-morphed shape takes the weights its own render callback applies
        return false;
    }
    render::Float3x4 world;
    render::BoneRange bones;
    if (skinned) {
        if (!skin_palette(c, atomic, skin, &bones)) {
            ++edge_.atomics_skipped;
            return false;
        }
    } else {
        const u32 frame = c.mem_read32(atomic + layout::kAtomicFrame);
        if (frame != 0u)
            world = frame_ltm(c, frame);
    }
    tag_draws(c);
    builder_.set_key(atomic);
    const bool in_world = c.mem_read32(globals + layout::kGlobalsCurrentWorld) != 0u;
    const bool lighting = (flags & kGeometryLight) != 0u && in_world;
    bool lit = false, ambient = false;
    render::LightSetId lights = render::kNoLights;
    if (lighting) {
        // A wrapping callback's light group lights a layer's object world as layer_lights builds it (the manager's
        // lights with the group's colours and direction); otherwise the world's lights as they are.
        const u32 current = c.mem_read32(globals + layout::kGlobalsCurrentWorld);
        s32 layer = -1;
        for (u32 i = 0; i < kLayers && light_group >= 0; ++i)
            if (c.mem_read32(kLayerTable + kLayerStride * i + kLayerObjectWorld) == current)
                layer = static_cast<s32>(i);
        lights = layer >= 0 ? layer_lights(c, layer, light_group, &lit, &ambient) : light_set(c, &lit, &ambient);
    }
    const render::Recipe level = recipe();
    const float cutoff = alpha_cutoff();
    const bool textured = (flags & (kGeometryTextured | kGeometryTextured2)) != 0u;
    const u32 effects_offset = c.mem_read32(layout::kMaterialEffectsOffset);
    (void)kGeometryNormals;
    for (u32 j = 0; j < mesh_count; ++j) {
        const u32 material = c.mem_read32(mesh_header + layout::kMeshFirst + j * layout::kMeshStride + layout::kMeshMaterial);
        const u32 rw_texture = textured && material != 0u ? c.mem_read32(material + layout::kMaterialTexture) : 0u;
        bool has_alpha = false;
        render::Material m;
        if (rw_texture != 0u) {
            m.texture = texture_of(c, rw_texture, &has_alpha);
            m.sampler = sampler_of(c.mem_read32(rw_texture + layout::kTextureFilterAddressing));
        }
        const u32 fx = effects && material != 0u ? c.mem_read32(material + effects_offset) : 0u;
        const u32 fx_kind = fx != 0u ? c.mem_read32(fx + layout::kMatFxFlags) : 0u;
        if (material != 0u) {
            u32 rgba = c.mem_read32(material + layout::kMaterialColour);
            if (colour_override)
                rgba = colour_rgba;
            else if (alpha_override)
                rgba = (rgba & 0xFFFFFF00u) | (alpha_value & 0xFFu);
            if (tint.active) {
                u32 out = 0u;
                for (u32 i = 0; i < 4u; ++i) {
                    u32 b = (rgba >> (24u - 8u * i)) & 0xFFu;
                    if (tint.colour[i] >= 0.0f)
                        b = static_cast<u32>(static_cast<s32>(255.0f * tint.colour[i])) & 0xFFu;
                    b = static_cast<u32>(static_cast<s32>(std::fmaf(static_cast<float>(b), tint.scale[i], 0.5f))) & 0xFFu;
                    out |= b << (24u - 8u * i);
                }
                rgba = out;
            }
            m.colour = render::Float4{static_cast<float>((rgba >> 24) & 0xFFu) / 255.0f,
                                      static_cast<float>((rgba >> 16) & 0xFFu) / 255.0f,
                                      static_cast<float>((rgba >> 8) & 0xFFu) / 255.0f,
                                      static_cast<float>(rgba & 0xFFu) / 255.0f};
            m.ka = read_f32(c, material + layout::kMaterialAmbient);
        }
        m.vertex_colours = (flags & kGeometryPrelit) != 0u;
        m.modulate = modulate_override >= 0 ? modulate_override == 1 : (flags & kGeometryModulate) != 0u;
        m.lit = lit;
        m.ambient = ambient;
        m.combine = effects ? render::Combine::OneStage
                    : (!textured || (m.vertex_colours && m.ambient)) ? render::Combine::TwoStage
                                                                    : render::Combine::OneStage;
        render::Recipe r = level;
        r.alpha_cutoff = has_alpha && fx_kind != kEffectEnvironment && fx_kind != kEffectBumpEnvironment ? cutoff : 0.0f;
        matfx_layers(c, fx, fx_kind, flags, cutoff, &m);
        if (tint.active && tint.environment && fx_kind == kEffectEnvironment) {
            // 0x80038648: coefficient x (the new alpha / 255), set when not negative (matfx_layers caps it at 1).
            const float k = read_f32(c, fx + kMatFxEnvCoefficient) * ((1.0f / 255.0f) * (m.colour.w * 255.0f));
            if (k >= 0.0f)
                m.extra.coefficient = std::min(k, 1.0f);
        }
        if (edge_tint_) {  // measuring: SHADOW_FAR_EDGE_TINT=1 shows the host's atomics flat magenta
            m.texture = {};
            m.colour = render::Float4{1.0f, 0.0f, 1.0f, 1.0f};
            m.vertex_colours = false;
            m.modulate = true;
            m.lit = m.ambient = false;
            if (edge_tint_xray_)
                r.depth_test = r.depth_write = false;
        }
        builder_.draw(mesh, j, m, world, r, lights, bones, {});
        ++edge_.atomic_meshes;
    }
    edge_drawn_.insert(atomic);
    ++edge_.atomics_drawn;
    return true;
}

// From the native frustum test (far_world/far_edge.h): a sphere the GUEST rejected. Its verdict stands; the host draws
// a sector-loop atomic its view holds and counts the others.
void RwDriver::far_edge_rejected(void* self, Cpu& c, ::far_world::FrustumCaller caller, u32 return_address,
                                 u32 atomic, ::far_world::Vec3 centre, float radius) {
    RwDriver& d = *static_cast<RwDriver*>(self);
    const unsigned kind = static_cast<unsigned>(caller);
    ++d.edge_.rejected[kind];
    if (!d.edge_view_valid_ || !d.bracket_valid_) {
        ++d.edge_.no_view;
        return;
    }
    ::far_world::CullQuery q;
    q.min_pixels = 0.0f;
    q.use_horizon = false;  // as far_edge_flush: resident content is not cut at the horizon
    if (::far_world::classify_sphere(d.edge_view_, centre, radius, q) != ::far_world::Visibility::Visible)
        return;
    q.use_horizon = true;
    if (caller == ::far_world::FrustumCaller::SectorAtomics &&
        ::far_world::classify_sphere(d.edge_view_, centre, radius, q) == ::far_world::Visibility::BeyondHorizon)
        ++d.edge_.atomics_beyond_horizon;
    ++d.edge_.rejected_in_view[kind];
    if (caller == ::far_world::FrustumCaller::SelfCullDraw) {
        const int site = ::far_world::self_cull_site(return_address);
        if (site >= 0)
            ++d.edge_.self_cull_in_view[site];
        return;
    }
    if (caller != ::far_world::FrustumCaller::SectorAtomics || atomic == 0u || d.edge_drawn_.contains(atomic))
        return;
    if (d.edge_pending_)
        d.far_edge_flush(c);
    d.far_edge_atomic(c, atomic);
}

std::string RwDriver::far_edge_report() const {
    std::ostringstream out;
    const FarEdgeStats& e = edge_;
    out << "[far-edge] land passes " << e.passes << "; host-view sectors " << e.walked_leaves << " (listed by the game "
        << e.guest_listed << ", drawn by the host " << e.extra_sectors << " / " << e.extra_sector_meshes
        << " meshes, empty " << e.sectors_empty << ", not drawable " << e.sectors_not_drawn << "; past the horizon "
        << e.sectors_beyond_horizon
        << "); atomics drawn by the host " << e.atomics_drawn << " (" << e.atomic_meshes << " meshes, from extra sectors "
        << e.atomics_from_extra_sectors << "; held by their render callback " << e.atomics_held_by_callback
        << ", not drawable " << e.atomics_skipped << ", past the horizon " << e.atomics_beyond_horizon << ")\n";
    static const char* const kKinds[] = {"sector loop", "self-cull draws", "gameplay (ElecCoreWall)", "unknown"};
    out << "[far-edge] guest frustum rejections (in the host view):";
    for (unsigned k = 0; k < ::far_world::kFrustumCallerKinds; ++k)
        out << " " << kKinds[k] << " " << e.rejected[k] << " (" << e.rejected_in_view[k] << ")";
    out << "; outside an in-stage bracket " << e.no_view << "\n";
    out << "[far-edge] self-cull draws in the host view, by site:";
    for (unsigned i = 0; i < ::far_world::kSelfCullSites; ++i)
        out << " " << e.self_cull_in_view[i];
    out << "\n";
    if (!edge_callbacks_.empty()) {
        out << "[far-edge] render callbacks of the atomics in the host view:";
        for (const auto& [callback, count] : edge_callbacks_) {
            char text[32];
            std::snprintf(text, sizeof(text), " %08X x%llu", callback, static_cast<unsigned long long>(count));
            out << text;
        }
        out << "\n";
    }
    return out.str();
}

}  // namespace gekko::scaffold
