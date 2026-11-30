#pragma once

// The native land display / culling as the running game's owner of its guest entries (docs/distance-streaming/landdisp).
//
// Whole-pass owners (one boundary per pass, not one per small function):
//   0x8004620C  LandDispManager::Exec - the whole layer: 32 block slots and the object world, each a full world pass
//               (RpWorldAddCamera, RwCameraBeginUpdate, the recipe, RpWorldRender with the sector loop, the sphere
//               cache and stamps, RwCameraEndUpdate, RpWorldRemoveCamera) - native, with guest calls only where the
//               work is another owner's (RW camera begin / end and frame sync, the sector / atomic draw callbacks,
//               area 03's mask query and getters).
//   0x80046D80  the layer recipe for its other callers (CameraRender_States 0x801D0554).
//   0x80461BF4  the world plugin's camera sync hook (the original sync, then the BSP sector walk 0x804626A8 with its
//               heap growth, then the device hint) - reached from every world camera's BeginUpdate.
//
// The sphere test of the sector loop is served by the installed owner of 0x80486718 (System's native visibility)
// with the registers it reads; when that owner declines, the native original test decides.
//
// The renderer (a lifted build's RwDriver) is told explicitly where land passes begin and end and which recipe flags
// apply (RenderSink), and receives the recipe's render states through the same functions its lowered sites call.
// Without a sink (the legacy renderer) the recipe calls the guest's own setters, as the original.
//
// The owners leave the guest stack as the originals do (runtime/src/landdisp/owners.cpp): every frame they replace is
// written word for word at the original depth, and the game's callees are entered with guest_bl and the original's
// registers. Switch: SHADOW_NATIVE_LANDDISP=0 leaves the guest functions translated (default: on).

#include "gekko/types.h"

namespace gekko {
class Cpu;
}

namespace landdisp {

/// The renderer's side of the land passes and the recipe (a lifted build's RwDriver fills it).
struct RenderSink {
    void* ctx = nullptr;
    /// A land layer's world pass begins (before RpWorldAddCamera) or ends (after RpWorldRemoveCamera).
    void (*land_pass)(void* ctx, gekko::Cpu& c, bool begin, gekko::u32 layer, gekko::u32 world) = nullptr;
    /// The recipe 0x80046D80 runs with this flags word (what the renderer read from r31 before).
    void (*land_class)(void* ctx, gekko::Cpu& c, gekko::u32 flags) = nullptr;
    /// The lowered recipe sites: RwRenderStateSet, GXSetAlphaCompare through the driver cache, the Z-compare location.
    gekko::u32 (*render_state_set)(gekko::Cpu& c, gekko::u32 state, gekko::u32 value) = nullptr;
    gekko::u32 (*alpha_compare)(gekko::Cpu& c, gekko::u32 cmp0, gekko::u32 ref0, gekko::u32 op, gekko::u32 cmp1,
                                gekko::u32 ref1) = nullptr;
    gekko::u32 (*alpha_test_mode)(gekko::Cpu& c, gekko::u32 off) = nullptr;
};

struct InstallStats {
    gekko::u64 layer_passes = 0, recipe_calls = 0, syncs = 0, sphere_owner = 0, sphere_native = 0;
};

/// Whether SHADOW_NATIVE_LANDDISP leaves the owners on (default: on; 0 turns them off).
bool enabled_by_environment();

/// Installs the owners (no-op when disabled); `sink` may be null. Returns whether they were installed.
bool install(gekko::Cpu& cpu, const RenderSink* sink);

const InstallStats& stats();

/// The owners' bodies, as the HLE handlers run them (registers of the `bl` that reached the entry; r1, LR and the
/// non-volatile registers left as the original's epilogue leaves them). Exposed for runtime/tests/landdisp_tests.cpp.
namespace owner {
void set_sink(const RenderSink* sink);
bool exec(gekko::Cpu& c);           // 0x8004620C
bool recipe_entry(gekko::Cpu& c);   // 0x80046D80
bool sync(gekko::Cpu& c);           // 0x80461BF4
}  // namespace owner

}  // namespace landdisp
