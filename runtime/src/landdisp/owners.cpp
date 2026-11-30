// The installed owners of the land display / culling (landdisp/install.h), faithful to the guest stack.
//
// The stack below a caller's r1 is dead, but the gate's state digest covers it (and later frames may read words they
// never wrote): so every owner leaves the stack exactly as the original would - its prologue (back chain, the LR save
// word in the caller's frame, the saved registers), its locals, and the frames of every callee it runs natively. Callees
// that are other owners' work are the game's own code, entered as `bl` enters them (guest_bl: r1 unchanged, LR the
// original return address, the non-volatile registers holding what the original holds there). The arithmetic is the
// proven one (culling.h, land_display.h); runtime/tests/landdisp_tests.cpp compares these owners with the originals
// including the stack and the registers.
//
// Frames (VERIFIED from the listings, docs/distance-streaming/landdisp/README.md section 3):
//   0x8004620C exec          0x10, stmw r30 at +8           0x800471BC layer draw   0x30, stmw r23 at +0xC
//   0x80463180 AddCamera     0x10, r30 +8, r31 +0xC          0x80046D80 recipe       0x20, stmw r29 at +0x14
//   0x80460FAC RpWorldRender 0x10, r31 +0xC                  0x80463538 ForAll       0x20, _savegpr_27 (r27 at +0xC)
//   0x804603E0 sector loop   0x20, r28..r31 at +0x10         0x80460318 sector draw  0x10, LR only
//   0x80457720 sphere        0x10, r30 +8, r31 +0xC          0x804882E8 GetLTM       0x10, r31 +0xC
//   0x80483390 _rwSqrt       0x10, no LR, the float at +8    0x80461BF4 sync hook    0x20, r29..r31 at +0x14
//   0x804626A8 sector walk   0x170, _savegpr_23 (r23 at +0x14C), locals +8..+0x3C, traversal stack +0x40
//   leaves without a frame: 0x804631D4, 0x8048827C, 0x80487D40, 0x804834A8, 0x80486718.

#include "landdisp/install.h"

#include "gekko/cpu.h"
#include "gekko/native_guest_call.h"
#include "landdisp/cpu_port.h"
#include "landdisp/culling.h"
#include "landdisp/land_display.h"

#include <array>
#include <vector>

namespace landdisp::owner {
namespace {

using gekko::Cpu;
namespace F = layout::fn;
namespace C = layout::camera;
namespace X = layout::camext;

const RenderSink* g_sink = nullptr;

// ---- the original's stack ------------------------------------------------------------------------------------------

/// stwu r1,-size(r1) (+ mflr r0; stw r0,size+4(r1) when the function saves LR). Restores r1 and LR on exit.
class Frame {
public:
    Frame(Cpu& c, u32 size, bool saves_lr = true) : c_(c), sp0_(c.gpr[1]), lr_(c.lr) {
        c.mem_write32(sp0_ - size, sp0_);
        if (saves_lr) c.mem_write32(sp0_ + 4u, lr_);
        c.gpr[1] = sp0_ - size;
    }
    ~Frame() {
        c_.gpr[1] = sp0_;
        c_.lr = lr_;
    }
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;
    u32 sp() const { return sp0_ - (sp0_ - c_.gpr[1]); }

private:
    Cpu& c_;
    u32 sp0_, lr_;
};

/// rN..r31 stored at `at` (stmw / _savegpr_N / single stw's in order), restored on exit.
class Gprs {
public:
    Gprs(Cpu& c, u32 first, u32 at) : c_(c), first_(first) {
        for (u32 r = first; r < 32u; ++r) {
            saved_[r - first] = c.gpr[r];
            c.mem_write32(at + 4u * (r - first), c.gpr[r]);
        }
    }
    ~Gprs() {
        for (u32 r = first_; r < 32u; ++r) c_.gpr[r] = saved_[r - first_];
    }
    Gprs(const Gprs&) = delete;
    Gprs& operator=(const Gprs&) = delete;

private:
    Cpu& c_;
    u32 first_;
    u32 saved_[32] = {};
};

bool bl(Cpu& c, u32 target, u32 link) { return gekko::guest_bl(c, target, link); }

u32 globals(Cpu& c) { return c.mem_read32(layout::kRwEngineInstance); }

// ---- RwFrameGetLTM 0x804882E8 (r1 = the caller's) ------------------------------------------------------------------
bool get_ltm(Cpu& c, u32 frame, u32 link, u32& ltm) {
    c.lr = link;
    Frame f(c, 0x10u);
    Gprs g(c, 31u, c.gpr[1] + 0xCu);
    c.gpr[31] = frame;
    const u32 root = c.mem_read32(frame + layout::frame::kRoot);
    if (c.mem_read8(root + layout::frame::kPrivate) & 1u) {
        c.gpr[3] = root;
        if (!bl(c, F::kFrameSyncHierarchyLTM, 0x80488310u)) return false;
    }
    ltm = frame + layout::frame::kLtm;
    return true;
}

// ---- _rwSqrt 0x80483390: stwu -0x10 (no LR save), the float's word at +8 ending as the result ----------------------
float rw_sqrt_frame(Cpu& c, float x) {
    CpuPort port(c, 0u);
    const float r = rw_sqrt(port, x);
    const u32 sp0 = c.gpr[1];
    c.mem_write32(sp0 - 0x10u, sp0);
    c.mem_write32(sp0 - 0x10u + 8u, std::bit_cast<u32>(r));
    return r;
}

// ---- RpAtomicGetWorldBoundingSphere 0x80457720 ----------------------------------------------------------------------
bool sphere(Cpu& c, u32 atomic, u32 link, u32& out) {
    namespace A = layout::atomic;
    CpuPort p(c, 0u);
    c.lr = link;
    Frame f(c, 0x10u);
    Gprs g(c, 30u, c.gpr[1] + 8u);
    c.gpr[30] = atomic;
    const u32 frame = p.r32(atomic + A::kFrame);
    c.gpr[31] = frame;
    const u32 geometry = p.r32(atomic + A::kGeometry);
    if ((p.r32(atomic + A::kInterpFlags) & 2u) && geometry != 0) {
        const s32 start = static_cast<s16>(p.r16(atomic + A::kStartMorph));
        const s32 end = static_cast<s16>(p.r16(atomic + A::kEndMorph));
        const s32 targets = static_cast<s32>(p.r32(geometry + layout::geometry::kNumMorphTargets));
        const u32 base = p.r32(geometry + layout::geometry::kMorphTargets);
        const auto sphere_of = [&](s32 i) { return base + static_cast<u32>(i) * layout::geometry::kMorphStride + 4u; };
        if (start != end && start < targets && end < targets) {
            const float t = p.rf(atomic + A::kRecipTime) * p.rf(atomic + A::kPosition);
            const u32 s0 = sphere_of(start), s1 = sphere_of(end);
            const float r0 = p.rf(s0 + 12u);
            p.wf(atomic + A::kLocalSphere + 12u, fmadds(t, p.rf(s1 + 12u) - r0, r0));
            for (u32 a = 0; a < 3u; ++a) p.wf(atomic + A::kLocalSphere + 4u * a, p.rf(s1 + 4u * a) - p.rf(s0 + 4u * a));
            for (u32 a = 0; a < 3u; ++a) p.wf(atomic + A::kLocalSphere + 4u * a, p.rf(atomic + A::kLocalSphere + 4u * a) * t);
            for (u32 a = 0; a < 3u; ++a)
                p.wf(atomic + A::kLocalSphere + 4u * a, p.rf(atomic + A::kLocalSphere + 4u * a) + p.rf(s0 + 4u * a));
        } else {
            const u32 src = (start < targets && end < targets) ? sphere_of(start) : sphere_of(0);
            for (u32 w = 0; w < 4u; ++w) p.w32(atomic + A::kLocalSphere + 4u * w, p.r32(src + 4u * w));
        }
        p.w32(atomic + A::kInterpFlags, p.r32(atomic + A::kInterpFlags) & ~2u);
        p.w8(atomic + A::kPrivate, static_cast<u8>(p.r8(atomic + A::kPrivate) | 1u));
    }
    const u32 root = p.r32(frame + layout::frame::kRoot);
    if ((p.r8(root + layout::frame::kPrivate) & 3u) != 0 || (p.r8(atomic + A::kPrivate) & 1u)) {
        c.gpr[3] = frame;
        u32 m = 0;
        if (!get_ltm(c, frame, 0x804578D8u, m)) return false;
        c.gpr[31] = m;   // mr r31,r0 (0x804578E0)
        const float lx = p.rf(atomic + A::kLocalSphere + 0u), ly = p.rf(atomic + A::kLocalSphere + 4u),
                    lz = p.rf(atomic + A::kLocalSphere + 8u);
        for (u32 a = 0; a < 3u; ++a) {
            const float v = fmadds(lz, p.rf(m + 0x20u + 4u * a),
                                   fmadds(ly, p.rf(m + 0x10u + 4u * a), fmadds(lx, p.rf(m + 4u * a), p.rf(m + 0x30u + 4u * a))));
            p.wf(atomic + A::kWorldSphere + 4u * a, v);
        }
        if ((p.r32(m + 0xCu) & 3u) == 3u) {
            p.wf(atomic + A::kWorldSphere + 12u, p.rf(atomic + A::kLocalSphere + 12u));
        } else {
            const auto len2 = [&](u32 row) {
                const float xx = p.rf(m + row) * p.rf(m + row);
                const float yy = p.rf(m + row + 4u) * p.rf(m + row + 4u);
                const float zz = p.rf(m + row + 8u) * p.rf(m + row + 8u);
                return zz + (xx + yy);
            };
            const float right = len2(0x00u), up = len2(0x10u), at = len2(0x20u);
            const float up_or_at = up >= at ? up : at;
            p.wf(atomic + A::kWorldSphere + 12u,
                 p.rf(atomic + A::kLocalSphere + 12u) * rw_sqrt_frame(c, right >= up_or_at ? right : up_or_at));
        }
        p.w8(atomic + A::kPrivate, static_cast<u8>(p.r8(atomic + A::kPrivate) & 0xFEu));
    }
    out = atomic + A::kWorldSphere;
    return true;
}

// ---- the sector loop's sphere test: the installed owner of 0x80486718, else the native original -----------------------
u32 test_sphere(Cpu& c, u32 camera, u32 sphere_address) {
    const u32 lr = c.lr;
    c.gpr[3] = camera;
    c.gpr[4] = sphere_address;
    c.lr = 0x80460454u;   // the loop's return: the owner classifies its caller by it (W-E SectorAtomics)
    u32 verdict;
    if (c.serve_owner(0x80486718u)) {
        verdict = c.gpr[3];
    } else {
        CpuPort p(c, 0u);
        verdict = frustum_test_sphere(p, camera, sphere_address);
    }
    c.lr = lr;
    return verdict;
}

// ---- 0x80460318 + 0x804603E0 -----------------------------------------------------------------------------------------
bool sector_loop(Cpu& c, u32 sector, u32 link, u32& result) {
    namespace A = layout::atomic;
    CpuPort p(c, 0u);
    c.lr = link;
    Frame f(c, 0x20u);
    Gprs g(c, 28u, c.gpr[1] + 0x10u);
    c.gpr[28] = sector;
    result = sector;
    u32 drawn = 0;
    {
        c.lr = 0x80460404u;
        Frame f2(c, 0x10u);
        const u32 world = p.r32(globals(c) + layout::globals::kCurWorld);
        c.gpr[3] = sector;
        c.gpr[4] = world;
        if (!bl(c, p.r32(world + layout::world::kSectorRenderCallBack), 0x80460338u)) return false;
        drawn = c.gpr[3];
    }
    if (drawn == 0) return true;
    const u32 head = sector + layout::sector::kAtomicTies;
    c.gpr[30] = head;
    for (u32 t = p.r32(head); t != head; t = p.r32(t + layout::tie::kNext)) {
        c.gpr[29] = t;
        const u32 atomic = p.r32(t + layout::tie::kAtomic);
        c.gpr[31] = atomic;
        if (!(p.r8(atomic + A::kFlags) & 4u)) continue;
        if (p.r16(atomic + A::kRenderStamp) == p.r16(globals(c) + layout::globals::kRenderFrame)) continue;
        u32 s = 0;
        c.gpr[3] = atomic;
        if (!sphere(c, atomic, 0x80460444u, s)) return false;
        const u32 verdict = test_sphere(c, p.r32(globals(c) + layout::globals::kCurCamera), s);
        if (verdict != 0) {
            c.gpr[3] = atomic;
            if (!bl(c, p.r32(atomic + A::kRenderCallBack), 0x8046046Cu)) return false;
        }
        p.w16(atomic + A::kRenderStamp, p.r16(globals(c) + layout::globals::kRenderFrame));
    }
    return true;
}

// ---- RpWorldRender 0x80460FAC -> RwCameraForAllSectorsInFrustum 0x80463538 ------------------------------------------
bool world_render(Cpu& c, u32 world, u32 link) {
    CpuPort p(c, 0u);
    c.lr = link;
    Frame f(c, 0x10u);
    Gprs g(c, 31u, c.gpr[1] + 0xCu);
    c.gpr[31] = world;
    const u32 camera = p.r32(globals(c));
    c.lr = 0x80460FD8u;
    Frame f2(c, 0x20u);
    Gprs g2(c, 27u, c.gpr[1] + 0x20u - 0x14u);
    c.gpr[27] = camera;
    c.gpr[28] = F::kSectorRenderAtomics;
    c.gpr[29] = world;
    const u32 ext = camera + p.r32(layout::kCameraWorldExtOffset);
    c.gpr[31] = p.r32(ext + X::kSectors);
    c.gpr[30] = p.r32(ext + X::kCount);
    while (c.gpr[30] != 0) {
        c.gpr[3] = p.r32(c.gpr[31]);
        c.gpr[4] = world;
        u32 r = 0;
        if (!sector_loop(c, c.gpr[3], 0x80463580u, r)) return false;
        if (r == 0) break;
        c.gpr[31] += 4u;
        c.gpr[30] -= 1u;
    }
    return true;
}

// ---- RpWorldAddCamera 0x80463180 --------------------------------------------------------------------------------------
void add_camera(Cpu& c, u32 world, u32 camera, u32 link) {
    CpuPort p(c, 0u);
    c.lr = link;
    Frame f(c, 0x10u);
    Gprs g(c, 30u, c.gpr[1] + 8u);
    c.gpr[30] = world;
    c.gpr[31] = camera + p.r32(layout::kCameraWorldExtOffset);
    world_add_camera(p, world, camera);
}

// ---- the recipe 0x80046D80 --------------------------------------------------------------------------------------------
struct RecipeLinks {
    u32 states[4], ac, z;
};
// The return addresses of the recipe's calls, per branch (0x80046DD8..0x800471A8).
constexpr RecipeLinks kLinks[6] = {
    {{0x80046DF8u, 0x80046E10u, 0x80046E28u, 0x80046E40u}, 0x80046E58u, 0x80046E60u},  // 0x40
    {{0x80046E84u, 0x80046E9Cu, 0x80046EB4u, 0x80046ECCu}, 0x80046EE4u, 0x80046EECu},  // 0x80
    {{0x80046F10u, 0x80046F28u, 0u, 0u}, 0x80046F40u, 0x80046F48u},                    // 0x100
    {{0x80046F6Cu, 0x80046F84u, 0x80046F9Cu, 0x80046FB4u}, 0x80046FD4u, 0x80046FDCu},  // 0x800
    {{0x80047000u, 0x80047018u, 0x80047030u, 0x80047048u}, 0x80047060u, 0x80047068u},  // 0x400
    {{0x80047084u, 0x8004709Cu, 0x800470B4u, 0x800470CCu}, 0x800470ECu, 0x800470F4u},  // default
};

bool recipe(Cpu& c, u32 land, u32 flags, u32 world, u32 link) {
    CpuPort p(c, 0u);
    if (g_sink && g_sink->land_class) g_sink->land_class(g_sink->ctx, c, flags);
    c.lr = link;
    Frame f(c, 0x20u);
    Gprs g(c, 29u, c.gpr[1] + 0x14u);
    c.gpr[29] = world;
    c.gpr[30] = land;
    c.gpr[31] = flags;
    const LayerRecipe r = recipe_for(flags);
    if (world != 0) {
        const u32 old = p.r32(world + layout::world::kFlags);
        const bool lit = r.lights_into_world;
        p.w32(world + layout::world::kFlags, lit ? (old | 0x30u) : (old & ~0x30u));
        c.gpr[3] = lit ? (old | 0x30u) : (old & ~0x30u);
        if (!bl(c, F::kLightManagerGet, lit ? 0x80046DB8u : 0x80046DD0u)) return false;
        c.gpr[4] = lit ? world : 0u;
        if (!bl(c, F::kLightManagerAttachWorld, lit ? 0x80046DC0u : 0x80046DD8u)) return false;
    }
    const u32 branch = (flags & layer_flag::kAlphaBlend) ? 0u
                     : (flags & layer_flag::kAdditive)   ? 1u
                     : (flags & layer_flag::kMultiply)   ? 2u
                     : (flags & layer_flag::kPunch)      ? 3u
                     : (flags & layer_flag::kNoDepth)    ? 4u
                                                         : 5u;
    const auto state = [&](StateSet s, u32 site) {
        if (g_sink && g_sink->render_state_set) {
            g_sink->render_state_set(c, s.state, s.value);
            return true;
        }
        c.gpr[3] = s.state;
        c.gpr[4] = s.value;
        return bl(c, p.r32(globals(c) + layout::globals::kRenderStateSet), site);
    };
    for (u32 i = 0; i < r.blend_count; ++i)
        if (!state(r.blend[i], kLinks[branch].states[i])) return false;
    const u32 ref1 = r.alpha_ref1_from_driver ? p.r8(layout::kGcnDriverState + 0x4Du) : r.alpha_compare[4];
    if (g_sink && g_sink->alpha_compare) {
        g_sink->alpha_compare(c, r.alpha_compare[0], r.alpha_compare[1], r.alpha_compare[2], r.alpha_compare[3], ref1);
        g_sink->alpha_test_mode(c, r.z_comp_loc);
    } else {
        c.gpr[3] = r.alpha_compare[0], c.gpr[4] = r.alpha_compare[1], c.gpr[5] = r.alpha_compare[2];
        c.gpr[6] = r.alpha_compare[3], c.gpr[7] = ref1;
        if (!bl(c, F::kGcnSetAlphaCompare, kLinks[branch].ac)) return false;
        c.gpr[3] = r.z_comp_loc;
        if (!bl(c, F::kGcnSetZCompLoc, kLinks[branch].z)) return false;
    }
    if (!state(r.filter, (flags & layer_flag::kFilterLinear) ? 0x80047114u : 0x80047130u)) return false;
    if (!state(r.cull, (flags & layer_flag::kNoCull) ? 0x80047150u : 0x8004716Cu)) return false;
    const StateSet fog{rw_state::kFogEnable, r.fog_from_land ? static_cast<u32>(p.r8(land + layout::land::kFogActive)) : 0u};
    return state(fog, r.fog_from_land ? 0x8004718Cu : 0x800471A8u);
}

// ---- the layer draw 0x800471BC -----------------------------------------------------------------------------------------
struct PassLinks {
    u32 add, begin, states, render, end;
};
constexpr PassLinks kSlotPass{0x80047264u, 0x8004726Cu, 0x8004727Cu, 0x80047284u, 0x8004728Cu};
constexpr PassLinks kObjectPass{0x800472E4u, 0x800472ECu, 0x80047308u, 0x80047310u, 0x80047318u};

bool pass(Cpu& c, u32 land, u32 camera, u32 flags_address, u32 world, u32 layer, const PassLinks& l) {
    CpuPort p(c, 0u);
    if (g_sink && g_sink->land_pass) g_sink->land_pass(g_sink->ctx, c, true, layer, world);
    c.gpr[3] = world;
    c.gpr[4] = camera;
    add_camera(c, world, camera, l.add);
    c.gpr[3] = camera;
    if (!bl(c, F::kRwCameraBeginUpdate, l.begin)) return false;
    c.gpr[3] = land;
    c.gpr[4] = p.r32(flags_address);
    c.gpr[5] = world;
    if (!recipe(c, land, c.gpr[4], world, l.states)) return false;
    c.gpr[3] = world;
    if (!world_render(c, world, l.render)) return false;
    c.gpr[3] = camera;
    if (!bl(c, F::kRwCameraEndUpdate, l.end)) return false;
    world_remove_camera(p, world, camera);   // a leaf: no frame
    if (g_sink && g_sink->land_pass) g_sink->land_pass(g_sink->ctx, c, false, layer, world);
    return true;
}

bool draw_layer(Cpu& c, u32 land, u32 camera, u32 layer) {
    CpuPort p(c, 0u);
    c.lr = 0x80046248u;
    Frame f(c, 0x30u);
    Gprs g(c, 23u, c.gpr[1] + 0xCu);
    c.gpr[29] = land;
    c.gpr[30] = camera;
    if (layer & 0x200u) return true;
    const u32 bm = p.r32(layout::kLandBlockManage);
    c.gpr[25] = bm;
    if (bm == 0) return true;
    const u32 r31 = layer * 0x18u;
    c.gpr[31] = r31;
    c.gpr[24] = 0;
    c.gpr[28] = 0;
    c.gpr[27] = layer * 0xCu;
    const u32 record = layout::kLayerTable + r31;
    c.gpr[26] = record + 8u;
    for (u32 i = 0; i < 32u; ++i) {
        c.gpr[24] = i;
        c.gpr[28] = i * 0xC0u;
        const u32 slot = land + i * 0xC0u;
        const u32 world = p.r8(land + layout::land::kDrawColi) != 0 ? p.r32(slot + layout::land::kSlotColiWorld)
                                                                    : p.r32(slot + 4u + layer * 0xCu);
        c.gpr[23] = world;
        if (static_cast<s32>(p.r32(slot)) != 5 || world == 0) continue;
        c.gpr[3] = bm;
        c.gpr[4] = p.r32(slot + layout::land::kSlotBlock);
        c.gpr[5] = 1;
        if (!bl(c, F::kBlockInMask, 0x80047250u)) return false;
        if ((c.gpr[3] & 0xFFu) == 0) continue;
        if (!pass(c, land, camera, record + 8u, world, layer, kSlotPass)) return false;
    }
    c.gpr[24] = 32u;
    c.gpr[28] = 32u * 0xC0u;
    if (p.r8(land + layout::land::kDrawColi) != 0) return true;
    const u32 objects = p.r32(record + layout::layer_record::kObjectWorld);
    c.gpr[28] = objects;
    if (objects == 0 || static_cast<s32>(p.r32(objects + layout::world::kNumClumps)) <= 0) return true;
    return pass(c, land, camera, record + 8u, objects, layer, kObjectPass);
}

// ---- the world camera sync hook 0x80461BF4 and WorldSyncCamera 0x804626A8 ---------------------------------------------
bool walk(Cpu& c, u32 world, u32 camera) {
    CpuPort p(c, 0u);
    c.lr = 0x80461C4Cu;
    Frame f(c, 0x170u);
    const u32 sp = c.gpr[1];
    Gprs g(c, 23u, sp + 0x170u - 0x24u);
    const u32 ext = camera + p.r32(layout::kCameraWorldExtOffset);
    c.gpr[30] = camera;
    c.gpr[24] = world;
    c.gpr[28] = ext;
    c.gpr[26] = 0;
    c.gpr[25] = 0;
    c.gpr[23] = 0;
    c.gpr[3] = p.r32(camera + C::kFrame);
    u32 ltm = 0;
    if (!get_ltm(c, c.gpr[3], 0x804626E0u, ltm)) return false;
    c.gpr[29] = camera + C::kPlanes;
    const bool back_to_front = p.r32(world + layout::world::kRenderOrder) == 2u;
    c.gpr[27] = back_to_front ? 1u : 0u;
    // the locals the walk copies (0x8046271C..0x80462740): eye +0x34, inf +0x28, sup +0x1C
    u32 eye[3], inf[3], sup[3];
    for (u32 a = 0; a < 3u; ++a) {
        eye[a] = p.r32(ltm + 0x30u + 4u * a);
        inf[a] = p.r32(camera + C::kBBoxInf + 4u * a);
        sup[a] = p.r32(camera + C::kBBoxSup + 4u * a);
        c.mem_write32(sp + 0x34u + 4u * a, eye[a]);
        c.mem_write32(sp + 0x28u + 4u * a, inf[a]);
        c.mem_write32(sp + 0x1Cu + 4u * a, sup[a]);
    }
    u32 s = p.r32(p.r32(ext + X::kWorld) + layout::world::kRootSector);
    c.gpr[30] = s;
    s32 top = 0;
    s32 count = 0;
    u32 offset = 0;
    const u32 planes = camera + C::kPlanes;
    const auto f32 = [](u32 w) { return std::bit_cast<float>(w); };
    for (;;) {
        c.gpr[30] = s;
        const s32 type = static_cast<s32>(p.r32(s));
        bool pop = false;
        if (type < 0) {
            bool rejected = false;
            const u32 box = s + layout::sector::kBBox;
            for (u32 i = 0; i < 6u && !rejected; ++i) {
                const u32 pl = planes + i * C::kPlaneStride;
                const u32 cx = p.r8(pl + 0x10u), cy = p.r8(pl + 0x11u), cz = p.r8(pl + 0x12u);
                const float d = plane_dot(p.rf(box + cx * 12u), p.rf(box + cy * 12u + 4u), p.rf(box + cz * 12u + 8u),
                                          p.rf(pl), p.rf(pl + 4u), p.rf(pl + 8u)) - p.rf(pl + 12u);
                c.mem_write32(sp + 0x10u, std::bit_cast<u32>(d));
                rejected = float_word(d) > 0;
            }
            if (!rejected) {
                bool room = count < static_cast<s32>(p.r32(ext + X::kCapacity));
                if (!room) {
                    const u32 capacity = p.r32(ext + X::kCapacity);
                    const u32 bytes = (capacity + X::kGrowStep) * 4u;
                    const u32 array = p.r32(ext + X::kSectors);
                    c.gpr[23] = offset;
                    c.gpr[25] = static_cast<u32>(count);
                    c.gpr[26] = static_cast<u32>(top);
                    c.gpr[31] = bytes;
                    u32 fresh;
                    if (array != 0) {
                        c.gpr[3] = array, c.gpr[4] = bytes, c.gpr[5] = X::kAllocHint;
                        if (!bl(c, p.r32(globals(c) + layout::globals::kRealloc), 0x8046287Cu)) return false;
                    } else {
                        c.gpr[3] = bytes, c.gpr[4] = X::kAllocHint;
                        if (!bl(c, p.r32(globals(c) + layout::globals::kMalloc), 0x8046289Cu)) return false;
                    }
                    fresh = c.gpr[3];
                    if (fresh != 0) {
                        p.w32(ext + X::kSectors, fresh);
                        p.w32(ext + X::kCapacity, p.r32(ext + X::kCapacity) + X::kGrowStep);
                        room = true;
                    } else {
                        c.mem_write32(sp + 0x14u, 2u);
                        c.gpr[3] = 0x80000013u, c.gpr[4] = bytes;
                        c.cr &= ~(1u << (31u - 6u));   // crclr cr1eq: no FPR arguments
                        if (!bl(c, F::kRwError, 0x804628D8u)) return false;
                        c.mem_write32(sp + 0x18u, c.gpr[3]);
                        c.gpr[3] = sp + 0x14u;
                        if (!bl(c, F::kRwErrorSet, 0x804628E4u)) return false;
                    }
                }
                if (!room) {
                    p.w32(ext + X::kCount, static_cast<u32>(count));
                    return true;
                }
                p.w32(p.r32(ext + X::kSectors) + offset, s);
                ++count;
                offset += 4u;
            }
            pop = true;
        } else {
            const u32 axis = static_cast<u32>(type) / 4u;
            const float a = f32(inf[axis]) - p.rf(s + layout::sector::kLeftValue);
            const float b = p.rf(s + layout::sector::kRightValue) - f32(sup[axis]);
            c.mem_write32(sp + 0xCu, std::bit_cast<u32>(a));
            c.mem_write32(sp + 8u, std::bit_cast<u32>(b));
            if (float_word(a) < 0) {
                if (float_word(b) < 0) {
                    const bool gt = f32(eye[axis]) > p.rf(s + layout::sector::kValue);
                    ++top;
                    const bool right_pushed = (back_to_front && gt) || (!back_to_front && !gt);
                    const u32 pushed = p.r32(s + (right_pushed ? layout::sector::kRight : layout::sector::kLeft));
                    c.mem_write32(sp + 0x40u + 4u * static_cast<u32>(top), pushed);
                    s = p.r32(s + (right_pushed ? layout::sector::kLeft : layout::sector::kRight));
                } else {
                    s = p.r32(s + layout::sector::kLeft);
                }
            } else {
                s = p.r32(s + layout::sector::kRight);
            }
        }
        if (pop) {
            s = c.mem_read32(sp + 0x40u + 4u * static_cast<u32>(top));
            --top;
        }
        if (top < 0) break;
    }
    p.w32(ext + X::kCount, static_cast<u32>(count));
    return true;
}

}  // namespace

void set_sink(const RenderSink* sink) { g_sink = sink; }

// The HLE handlers. Each runs with the registers of the `bl` that reached the entry and leaves r1, LR and the
// non-volatile registers as the original's epilogue does.
bool exec(Cpu& c) {
    const u32 task = c.gpr[3];
    CpuPort p(c, 0u);
    {
        Frame f(c, 0x10u);
        Gprs g(c, 30u, c.gpr[1] + 8u);
        c.gpr[30] = task;
        if (p.r32(task + layout::task::kLayer) == 0)
            if (!bl(c, F::kLandManagerGet, 0x80046230u)) return true;
        if (!bl(c, F::kCameraManagerGet, 0x80046234u)) return true;
        const u32 cameras = c.gpr[3];
        c.gpr[31] = cameras;
        if (!bl(c, F::kLandManagerGet, 0x8004623Cu)) return true;
        const u32 land = c.gpr[3];
        const u32 camera = p.r32(cameras);
        const u32 layer = p.r32(task + layout::task::kLayer);
        c.gpr[4] = camera;
        c.gpr[5] = layer;
        draw_layer(c, land, camera, layer);
    }
    return true;
}

bool recipe_entry(Cpu& c) {
    const u32 land = c.gpr[3], flags = c.gpr[4], world = c.gpr[5];
    const u32 lr = c.lr;
    recipe(c, land, flags, world, lr);
    return true;
}

bool sync(Cpu& c) {
    const u32 camera = c.gpr[3];
    CpuPort p(c, 0u);
    u32 result = 0;
    {
        Frame f(c, 0x20u);
        Gprs g(c, 29u, c.gpr[1] + 0x14u);
        c.gpr[29] = camera;
        const u32 ext = camera + p.r32(layout::kCameraWorldExtOffset);
        c.gpr[31] = ext;
        c.gpr[3] = camera;
        if (!bl(c, p.r32(ext + X::kOrigSync), 0x80461C24u)) return true;
        if (c.gpr[3] == 0) {
            result = 0;
        } else {
            const u32 world = p.r32(ext + X::kWorld);
            c.gpr[31] = world;
            if (world != 0) {
                const u32 hint = p.r32(globals(c) + layout::globals::kDeviceHint);
                c.gpr[30] = hint;
                c.gpr[3] = world;
                c.gpr[4] = camera;
                if (!walk(c, world, camera)) return true;
                c.gpr[3] = 0;
                c.gpr[4] = 0;
                c.gpr[5] = p.r32(world + layout::world::kRenderOrder) == 1u ? 1u : 0u;
                if (!bl(c, hint, 0x80461C70u)) return true;
            }
            result = camera;
        }
    }
    c.gpr[3] = result;
    return true;
}

}  // namespace landdisp::owner
