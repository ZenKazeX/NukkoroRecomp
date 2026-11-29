// The native land display / culling installed as the running game's owner (landdisp/install.h).
#include "landdisp/install.h"

#include "gekko/cpu.h"
#include "landdisp/cpu_port.h"
#include "landdisp/culling.h"
#include "landdisp/land_display.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace landdisp {
namespace {

namespace F = layout::fn;

// The entries owned, and the return addresses the guest calls hand their callees (inside the owned original, as
// native_guest_call.h asks; values only, never entered).
constexpr u32 kExecEntry = 0x8004620Cu;
constexpr u32 kExecLink =
    0x80046248u;  // liveness-roots: value-only
constexpr u32 kRecipeEntry = 0x80046D80u;
constexpr u32 kRecipeLink =
    0x80046DB8u;  // liveness-roots: value-only
constexpr u32 kSyncEntry = 0x80461BF4u;
constexpr u32 kSyncLink =
    0x80461C24u;  // liveness-roots: value-only
constexpr u32 kTestSphere = 0x80486718u;
// The return of 0x804603E0's `bl 0x80486718`: the owner of the test classifies its caller by it (W-E SectorAtomics).
constexpr u32 kSectorLoopTestReturn =
    0x80460454u;  // liveness-roots: value-only

RenderSink g_sink;
bool g_has_sink = false;
InstallStats g_stats;

/// The running game's port for whole-pass owners: the guest calls of the proven orchestration resolve to the native
/// functions of this piece (each proven against its original) or to the renderer's lowered functions where the lifted
/// build lowered the original's call sites; everything else is a guest call.
class GamePort : public CpuPort {
public:
    GamePort(gekko::Cpu& c, u32 link) : CpuPort(c, link), c_(c) {}

    u32 call(u32 fn, std::initializer_list<u32> args) {
        const u32* a = args.begin();
        switch (fn) {
            case F::kRpWorldAddCamera: return world_add_camera(*this, a[0], a[1]);
            case F::kRpWorldRemoveCamera: return world_remove_camera(*this, a[0], a[1]);
            case F::kRpWorldRender: return world_render(*this, a[0]);
            case F::kLayerStates:
                recipe(a[0], a[1], a[2]);
                return 0;
            case F::kGcnSetAlphaCompare:
                if (g_has_sink && g_sink.alpha_compare) return g_sink.alpha_compare(c_, a[0], a[1], a[2], a[3], a[4]);
                break;
            case F::kGcnSetZCompLoc:
                if (g_has_sink && g_sink.alpha_test_mode) return g_sink.alpha_test_mode(c_, a[0]);
                break;
            default:
                // The recipe's RwRenderStateSet dispatch (RwGlobals +0x20): every such site of 0x80046D80 is lowered in
                // the lifted build (extract/lift-sites-r2.txt), so it goes to the lowered function.
                if (g_has_sink && g_sink.render_state_set && args.size() == 2 &&
                    fn == r32(rw_globals(*this) + layout::globals::kRenderStateSet))
                    return g_sink.render_state_set(c_, a[0], a[1]);
                break;
        }
        return CpuPort::call(fn, args);
    }

    void recipe(u32 land, u32 flags, u32 world) {
        ++g_stats.recipe_calls;
        if (g_has_sink && g_sink.land_class) g_sink.land_class(g_sink.ctx, c_, flags);
        layer_states(*this, land, flags, world);
    }

    void land_pass(bool begin, u32 layer, u32 world) {
        if (begin) ++g_stats.layer_passes;
        if (g_has_sink && g_sink.land_pass) g_sink.land_pass(g_sink.ctx, c_, begin, layer, world);
    }

    /// The sector loop's sphere test, by the installed owner of 0x80486718 with the registers it reads; the native
    /// original test when it declines (or nothing owns the entry).
    u32 test_sphere(u32 camera, u32 sphere, u32 atomic) {
        const u32 r3 = c_.gpr[3], r4 = c_.gpr[4], r31 = c_.gpr[31], lr = c_.lr;
        c_.gpr[3] = camera;
        c_.gpr[4] = sphere;
        c_.gpr[31] = atomic;
        c_.lr = kSectorLoopTestReturn;
        u32 verdict;
        if (c_.serve_owner(kTestSphere)) {
            verdict = c_.gpr[3];
            ++g_stats.sphere_owner;
        } else {
            verdict = frustum_test_sphere(*this, camera, sphere);
            ++g_stats.sphere_native;
        }
        c_.gpr[3] = r3;
        c_.gpr[4] = r4;
        c_.gpr[31] = r31;
        c_.lr = lr;
        return verdict;
    }

private:
    gekko::Cpu& c_;
};

bool install_one(gekko::Cpu& cpu, u32 entry, const char* name) {
    if (cpu.is_inlined_leaf(entry)) {
        std::fprintf(stderr, "[landdisp] 0x%08X is inlined into its callers: not installed\n", entry);
        return false;
    }
    (void)name;
    return true;
}

}  // namespace

bool enabled_by_environment() {
    // Opt-in until the tape gate's state digest accepts it: with the owners on, behaviour, audio and screenshots are
    // the original's and every live guest byte too, but the DEAD stack below r1 holds other leftovers (the original's
    // frames of 0x8004620C / 0x800471BC / the walk are not written), and the gate hashes all memory
    // (docs/distance-streaming/landdisp/README.md section 3).
    const char* env = std::getenv("SHADOW_NATIVE_LANDDISP");
    return env != nullptr && std::strcmp(env, "1") == 0;
}

const InstallStats& stats() { return g_stats; }

bool install(gekko::Cpu& cpu, const RenderSink* sink) {
    if (!enabled_by_environment()) return false;
    if (!install_one(cpu, kExecEntry, "exec") || !install_one(cpu, kRecipeEntry, "recipe") ||
        !install_one(cpu, kSyncEntry, "sync"))
        return false;
    g_has_sink = sink != nullptr;
    if (sink) g_sink = *sink;
    cpu.install_hle(
        kExecEntry,
        [](gekko::Cpu& c) {
            GamePort p(c, kExecLink);
            land_disp_exec(p, c.gpr[3]);
            return true;   // a failed guest call has stopped the machine; the original body must not run after it
        },
        "LandDispManager::Exec (native landdisp, whole layer)");
    cpu.install_hle(
        kRecipeEntry,
        [](gekko::Cpu& c) {
            GamePort p(c, kRecipeLink);
            p.recipe(c.gpr[3], c.gpr[4], c.gpr[5]);
            return true;
        },
        "LandLayerStates 0x80046D80 (native landdisp)");
    cpu.install_hle(
        kSyncEntry,
        [](gekko::Cpu& c) {
            GamePort p(c, kSyncLink);
            ++g_stats.syncs;
            const u32 result = world_camera_sync(p, c.gpr[3]);
            if (p.ok()) c.gpr[3] = result;
            return true;
        },
        "world camera sync hook 0x80461BF4 + WorldSyncCamera 0x804626A8 (native landdisp)");
    return true;
}

}  // namespace landdisp
