#pragma once

// The landscape's display layers (distance-streaming-re 04 sections 4.1-4.4, r2-04 3b / 3c), native, on guest memory.
//
// 15 LandDispManager tasks - one per layer _N_ _D_ _OS_ _OSL_ _O_ _OW_ _OL_ _P_ _AF_ _A_ _AL_ _K_ _M_ _G_ _GL_ - each call
// the layer draw 0x800471BC every frame: for the 32 block slots in slot order, the block's world of that layer when the
// slot is resident (state 5) and the block is in the CURRENT BDT mask (area 03's 0x8003AA58 mode 1), then the layer's
// object world when it holds clumps. Each world is one full RenderWare pass with the layer's render states (the recipe
// 0x80046D80). There is no distance test, no LOD and no per-layer far plane anywhere in this path.
//
// The functions call the RenderWare pass steps (RpWorldAddCamera, RwCameraBeginUpdate, ...) through their GUEST entries
// (port.call), not the native culling.h functions directly: the running game hooks some of those entries (the
// renderer's camera begin / end, the native visibility owner of the frustum), and the order of guest calls - which the
// oracle compares - is the contract. A host that owns the whole pass can compose culling.h instead.

#include "landdisp/culling.h"
#include "landdisp/guest_layout.h"
#include "landdisp/guest_port.h"

#include <array>
#include <string_view>

namespace landdisp {

// ---- the layer table (0x8051E328, 15 x 0x18; VERIFIED dump, 04 section 4.2) ---------------------------------------------

/// Layer flags (table +8), as the recipe 0x80046D80 reads them.
namespace layer_flag {
constexpr u32 kLit = 0x001u;          // lights moved into the world, world flags |= 0x30
constexpr u32 kFog = 0x004u;          // FOGENABLE = land +0x1809 (TFogSet's fog-active byte)
constexpr u32 kFilterLinear = 0x008u; // TEXTUREFILTER 2, else 0
constexpr u32 kNoCull = 0x010u;       // CULLMODE 1 (none), else 2 (back)
constexpr u32 kOpaqueMark = 0x020u;   // not read by the recipe
constexpr u32 kAlphaBlend = 0x040u;   // SRCALPHA / INVSRCALPHA, Z test, no Z write
constexpr u32 kAdditive = 0x080u;     // SRCALPHA / ONE, Z test, no Z write
constexpr u32 kMultiply = 0x100u;     // INVDESTCOLOR / ZERO, Z states inherited (latent order dependence, kept)
constexpr u32 kNoDepth = 0x400u;      // SRCALPHA / INVSRCALPHA, no Z test, no Z write
constexpr u32 kPunch = 0x800u;        // alpha > 200 with Z write
}  // namespace layer_flag

/// Render levels the layers sit in (render-level table 0x804D24EC, 04 section 4.3).
enum class RenderLevel : u32 { OpeqWorld = 1, TransWorld = 5, AddWorld = 7, GlareWorld = 9 };

struct LayerInfo {
    std::string_view suffix;   // member-name tag the land loader matches (`_X_`)
    u32 flags;                 // the disc-time value at table +8 (the code reads the live table)
    RenderLevel level;
};

constexpr u32 kLayerCount = 15;
constexpr std::array<LayerInfo, kLayerCount> kLayers{{
    {"_N_", 0x28u, RenderLevel::OpeqWorld},  {"_D_", 0x28u, RenderLevel::OpeqWorld},
    {"_OS_", 0x2Cu, RenderLevel::OpeqWorld}, {"_OSL_", 0x2Du, RenderLevel::OpeqWorld},
    {"_O_", 0x2Cu, RenderLevel::OpeqWorld},  {"_OW_", 0x3Cu, RenderLevel::OpeqWorld},
    {"_OL_", 0x2Du, RenderLevel::OpeqWorld}, {"_P_", 0x80Cu, RenderLevel::OpeqWorld},
    {"_AF_", 0x5Cu, RenderLevel::TransWorld}, {"_A_", 0x5Cu, RenderLevel::TransWorld},
    {"_AL_", 0x4Du, RenderLevel::TransWorld}, {"_K_", 0x9Cu, RenderLevel::AddWorld},
    {"_M_", 0x11Cu, RenderLevel::AddWorld},  {"_G_", 0x98u, RenderLevel::GlareWorld},
    {"_GL_", 0x99u, RenderLevel::GlareWorld},
}};

/// Skyline layers: the designers' region-specific backdrops. A host that draws blocks the game does not have resident
/// must not draw these for blocks outside the current mask (04 REWRITE SPEC (d) 4).
constexpr bool is_skyline_layer(u32 layer) { return layer == 0 || layer == 1; }

// ---- the recipe as data (the host's look contract, REWRITE SPEC (b) / (d) 3) ---------------------------------------------

/// RenderWare render states the recipe sets (rwRENDERSTATE*).
namespace rw_state {
constexpr u32 kTextureFilter = 9, kZTest = 6, kZWrite = 8, kSrcBlend = 0xA, kDestBlend = 0xB, kFogEnable = 0xE,
              kCullMode = 0x14;
}

/// One render-state set, in order.
struct StateSet {
    u32 state, value;
};

/// What 0x80046D80 does for a flags word, in its order. `fog_from_land` means FOGENABLE takes land +0x1809 (read at the
/// time of the set); alpha_ref1_from_driver means GXSetAlphaCompare's ref1 is the driver's cached byte 0x805E431D.
struct LayerRecipe {
    bool lights_into_world;               // flags 0x1 (only when a world is passed)
    StateSet blend[4];
    u32 blend_count;
    u32 alpha_compare[5];                 // comp0, ref0, op, comp1, ref1 (ref1 replaced by the driver byte when flagged)
    bool alpha_ref1_from_driver;
    u32 z_comp_loc;                       // 0x804987C8 argument: 1 = early Z / alpha test off
    StateSet filter, cull;
    bool fog_from_land;                   // else FOGENABLE 0
};

/// The recipe for a flags word: first matching of 0x40, 0x80, 0x100, 0x800, 0x400, else the opaque default
/// (04 section 4.2 table; order of the state sets as in the listing 0x80046DD8..0x800471A4).
template <Mutation M = Mutation::None>
constexpr LayerRecipe recipe_for(u32 flags) {
    using namespace rw_state;
    LayerRecipe r{};
    r.lights_into_world = (flags & layer_flag::kLit) != 0;
    const auto set4 = [&r](StateSet a, StateSet b, StateSet c, StateSet d) {
        r.blend[0] = a;
        r.blend[1] = b;
        r.blend[2] = c;
        r.blend[3] = d;
        r.blend_count = 4;
    };
    const auto ac = [&r](u32 c0, u32 ref0, u32 op, u32 c1, bool driver, u32 zloc) {
        r.alpha_compare[0] = c0;
        r.alpha_compare[1] = ref0;
        r.alpha_compare[2] = op;
        r.alpha_compare[3] = c1;
        r.alpha_compare[4] = 0;
        r.alpha_ref1_from_driver = driver;
        r.z_comp_loc = zloc;
    };
    if (flags & layer_flag::kAlphaBlend) {
        set4({kSrcBlend, 5}, {kDestBlend, 6}, {kZTest, 1}, {kZWrite, 0});
        ac(7, 0, 0, 7, false, 1);
    } else if (flags & layer_flag::kAdditive) {
        set4({kSrcBlend, 5}, {kDestBlend, 2}, {kZTest, 1}, {kZWrite, 0});
        ac(7, 0, 0, 7, false, 1);
    } else if (flags & layer_flag::kMultiply) {
        r.blend[0] = {kSrcBlend, 0xA};
        r.blend[1] = {kDestBlend, 1};
        r.blend_count = 2;
        ac(7, 0, 0, 7, false, 1);
    } else if (flags & layer_flag::kPunch) {
        if constexpr (M == Mutation::RecipeZOrderSwapped)
            set4({kSrcBlend, 5}, {kDestBlend, 6}, {kZTest, 1}, {kZWrite, 1});
        else
            set4({kSrcBlend, 5}, {kDestBlend, 6}, {kZWrite, 1}, {kZTest, 1});
        ac(4, 200, 0, 7, true, 0);
    } else if (flags & layer_flag::kNoDepth) {
        set4({kSrcBlend, 5}, {kDestBlend, 6}, {kZTest, 0}, {kZWrite, 0});
        ac(7, 0, 0, 7, false, 1);
    } else {
        set4({kSrcBlend, 5}, {kDestBlend, 6}, {kZTest, 1}, {kZWrite, 1});
        ac(4, 1, 0, 7, true, 0);
    }
    r.filter = {kTextureFilter, (flags & layer_flag::kFilterLinear) ? 2u : 0u};
    r.cull = {kCullMode, (flags & layer_flag::kNoCull) ? 1u : 2u};
    r.fog_from_land = (flags & layer_flag::kFog) != 0;
    return r;
}

/// 0x80046D80(land, flags, world): the layer's render states, executed from the recipe through the guest's own
/// setters - lights (light manager 0x800289B0 -> 0x80047E24 with the world or NULL; world flags +8 |= / &= ~0x30), the
/// state sets through RwGlobals +0x20 (re-read per set, as the original), GXSetAlphaCompare through the driver's cached
/// setter 0x80498F74, Z-compare location 0x804987C8. PROVEN: the whole call sequence and the world flag word.
template <Mutation M = Mutation::None, class P>
void layer_states(P& p, u32 land, u32 flags, u32 world) {
    const LayerRecipe r = recipe_for<M>(flags);
    if (world != 0) {
        const u32 old = p.r32(world + L::world::kFlags);
        p.w32(world + L::world::kFlags, r.lights_into_world ? (old | 0x30u) : (old & ~0x30u));
        const u32 mgr = p.call(L::fn::kLightManagerGet, {});
        p.call(L::fn::kLightManagerAttachWorld, {mgr, r.lights_into_world ? world : 0u});
        if (!p.ok()) return;
    }
    const auto set = [&p](StateSet s) { p.call(p.r32(rw_globals(p) + L::globals::kRenderStateSet), {s.state, s.value}); };
    for (u32 i = 0; i < r.blend_count; ++i) set(r.blend[i]);
    const u32 ref1 = r.alpha_ref1_from_driver ? p.r8(L::kGcnDriverState + 0x4Du) : r.alpha_compare[4];
    p.call(L::fn::kGcnSetAlphaCompare, {r.alpha_compare[0], r.alpha_compare[1], r.alpha_compare[2], r.alpha_compare[3], ref1});
    p.call(L::fn::kGcnSetZCompLoc, {r.z_comp_loc});
    set(r.filter);
    set(r.cull);
    set({rw_state::kFogEnable, r.fog_from_land ? static_cast<u32>(p.r8(land + L::land::kFogActive)) : 0u});
}

/// One RenderWare world pass with a layer's states, through the guest entries (0x800471BC's six calls). A port of the
/// running game also announces the pass to the renderer (land_pass begin / end: which layer, which world), which is how
/// the renderer tells land draws from object draws - explicitly, instead of reading the guest call chain.
template <class P>
void layer_world_pass(P& p, u32 land, u32 camera, u32 flags_address, u32 world, u32 layer) {
    if constexpr (requires { p.land_pass(true, 0u, 0u); }) p.land_pass(true, layer, world);
    p.call(L::fn::kRpWorldAddCamera, {world, camera});
    p.call(L::fn::kRwCameraBeginUpdate, {camera});
    p.call(L::fn::kLayerStates, {land, p.r32(flags_address), world});
    p.call(L::fn::kRpWorldRender, {world});
    p.call(L::fn::kRwCameraEndUpdate, {camera});
    p.call(L::fn::kRpWorldRemoveCamera, {world, camera});
    if constexpr (requires { p.land_pass(true, 0u, 0u); }) p.land_pass(false, layer, world);
}

/// LandDrawLayer 0x800471BC(land, camera, layer). Dead test of layer bit 0x200 kept; no TBlockManage -> nothing. Slot i's
/// world = the COLI world when land +0x1808 is set, else the slot's layer record. Block-in-mask queried with mode 1 (the
/// CURRENT mask buffer), its low byte tested. Then the layer's object world when +0x1808 is clear and it holds clumps
/// (numClumps > 0, signed). The flags word is re-read from the table at every pass. PROVEN: the call sequence for
/// random slot tables, masks, COLI mode and object worlds.
template <Mutation M = Mutation::None, class P>
void land_draw_layer(P& p, u32 land, u32 camera, s32 layer) {
    if (static_cast<u32>(layer) & 0x200u) return;
    const u32 bm = p.r32(L::kLandBlockManage);
    if (bm == 0) return;
    const u32 record = L::kLayerTable + static_cast<u32>(layer) * L::layer_record::kStride;
    const u32 layer_offset = static_cast<u32>(layer) * L::land::kSlotLayerStride;
    for (u32 i = 0; i < L::land::kSlotCount; ++i) {
        const u32 slot = land + i * L::land::kSlotStride;
        const u32 world = p.r8(land + L::land::kDrawColi) != 0 ? p.r32(slot + L::land::kSlotColiWorld)
                                                               : p.r32(slot + L::land::kSlotLayers + layer_offset);
        if (static_cast<s32>(p.r32(slot + L::land::kSlotState)) != 5 || world == 0) continue;
        const u32 mode = M == Mutation::LayerMaskModeZero ? 0u : 1u;
        if ((p.call(L::fn::kBlockInMask, {bm, p.r32(slot + L::land::kSlotBlock), mode}) & 0xFFu) == 0) continue;
        layer_world_pass(p, land, camera, record + L::layer_record::kFlags, world, static_cast<u32>(layer));
        if (!p.ok()) return;
    }
    if (p.r8(land + L::land::kDrawColi) != 0) return;
    const u32 objects = p.r32(record + L::layer_record::kObjectWorld);
    if (objects == 0 || static_cast<s32>(p.r32(objects + L::world::kNumClumps)) <= 0) return;
    layer_world_pass(p, land, camera, record + L::layer_record::kFlags, objects, static_cast<u32>(layer));
}

/// LandDispManager::Exec 0x8004620C (every frame, every layer): layer 0 forces the land manager's lazy construction
/// once more (result unused); then camera manager -> its RwCamera, land manager, and the layer draw.
template <Mutation M = Mutation::None, class P>
void land_disp_exec(P& p, u32 task) {
    if (p.r32(task + L::task::kLayer) == 0) p.call(L::fn::kLandManagerGet, {});
    const u32 cameras = p.call(L::fn::kCameraManagerGet, {});
    const u32 land = p.call(L::fn::kLandManagerGet, {});
    if (!p.ok()) return;
    land_draw_layer<M>(p, land, p.r32(cameras), static_cast<s32>(p.r32(task + L::task::kLayer)));
}

/// CameraRender::Exec 0x801D04D4 (the object levels Opeq / Punch / Trans / Add / Sprite3D): the light manager's world
/// joins the camera, begin update, the level's states (0x801D0554 -> 0x80046D80(land, level flags, NULL)), then the
/// light world's flags |= 0x30 and the lights attached to it.
template <class P>
void camera_render_exec(P& p, u32 task) {
    const u32 light_world = p.r32(p.call(L::fn::kLightManagerGet, {}) + L::lightmgr::kWorld);
    if (light_world != 0) p.call(L::fn::kRpWorldAddCamera, {light_world, p.r32(p.call(L::fn::kCameraManagerGet, {}))});
    p.call(L::fn::kRwCameraBeginUpdate, {p.r32(p.call(L::fn::kCameraManagerGet, {}))});
    p.call(L::fn::kCameraRenderStates, {task});
    if (light_world != 0) {
        p.w32(light_world + L::world::kFlags, p.r32(light_world + L::world::kFlags) | 0x30u);
        p.call(L::fn::kLightManagerAttachWorld, {p.call(L::fn::kLightManagerGet, {}), light_world});
    }
}

/// CameraRender_States 0x801D0554: 0x80046D80(land manager, task +0x30, NULL).
template <class P>
void camera_render_states(P& p, u32 task) {
    const u32 land = p.call(L::fn::kLandManagerGet, {});
    p.call(L::fn::kLayerStates, {land, p.r32(task + L::task::kLayer), 0u});
}

/// CameraRenderClose::Exec 0x801D0418: end update, then the light manager's world leaves the camera.
template <class P>
void camera_render_close_exec(P& p) {
    p.call(L::fn::kRwCameraEndUpdate, {p.r32(p.call(L::fn::kCameraManagerGet, {}))});
    const u32 light_world = p.r32(p.call(L::fn::kLightManagerGet, {}) + L::lightmgr::kWorld);
    if (light_world != 0) p.call(L::fn::kRpWorldRemoveCamera, {light_world, p.r32(p.call(L::fn::kCameraManagerGet, {}))});
}

// ---- frame order (render-level tree, 04 section 4.3 and r2-04 3b) as data -------------------------------------------------

/// The 3D part of a frame, in the task tree's order (each runs twice per frame in 2P, viewport A then B, with player 0's
/// block mask and a frustum re-synced per viewport: r2-04 3c).
enum class FrameStep : u32 {
    Clear,                 // PreRender: RenderStart RwCameraClear (clear colour 0x8057E760)
    OpaqueLand,            // OpeqWorld: layers N D OS OSL O OW OL P
    OpaqueObjects,         // Opeq: CameraRender 0x20 (fog off), TFogSet (writes near / far / fog for the NEXT opaque land),
                           // opaque effects, the 13 self-culling objects
    Punch,                 // PunchWorld / Punch
    TranslucentLand,       // TransWorld: AF A AL
    TranslucentObjects,    // Trans
    AdditiveLand,          // AddWorld: K M
    AdditiveObjects,       // Add
    Glare,                 // GlareWorld: PreGlare, global lens flare, glare effects, land G, land GL, lens-flare draw
    PostGlare,             // Glare / PostGlare / Sprite3D / Last
    Hud,                   // Sprite .. SpriteLast (Static viewport)
    Present                // PostRender: RenderStop
};

/// The frame step a land layer is drawn in.
constexpr FrameStep frame_step_of_layer(u32 layer) {
    return layer <= 7 ? FrameStep::OpaqueLand
         : layer <= 10 ? FrameStep::TranslucentLand
         : layer <= 12 ? FrameStep::AdditiveLand
                       : FrameStep::Glare;
}

}  // namespace landdisp
