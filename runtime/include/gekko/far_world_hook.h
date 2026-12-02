#pragma once

// Far World W-A: where the native gameplay scheduler tells the world cache that a landscape layer is drawn
// (docs/far-world/WA_NOTES.md "Drawing").
//
// The 15 LandDispManager tasks (one per display layer, table 0x8051E328; exec 0x8004620C, distance-streaming-re/04
// section 1) each draw their layer's block worlds and object world, at their fixed place in the render-level tree.
// The scheduler calls the hook right before such an execute (`before` true) and once it has returned (`before`
// false); the world cache draws its own blocks of that layer (task +0x30 = the layer index) at one of the two - the
// alpha-blended layers before the guest's (far to near), the others after - so they land in the same layer slot of
// the frame with the same render states.
//
// Off (the default, and always without --far-world): the hook is null and the scheduler only compares one execute
// address it already loaded - nothing else runs, nothing of the guest is read or written.

#include "gekko/types.h"

namespace gekko {

class Cpu;

namespace far_world_hook {

inline constexpr u32 kLandDispExecute = 0x8004620Cu;  // liveness-roots: value-only
using LandLayerHook = void (*)(Cpu& cpu, u32 task, bool before);
// Set by the lifted renderer when Far World is on (game thread, before the game runs); null otherwise.
inline LandLayerHook land_layer_drawn = nullptr;

// Far World region visibility (docs/far-world/REGION_VIS.md, rule V3): the native TBlockManage::Exec owner
// (gekko/native_landstream.cpp) calls this right before its mask build with the per-block overrides that build is about
// to consume (TBlockManage +0x2E8, s32[168]: 1 force in, 2 force out, written by BlockChange in the previous frame and
// zeroed by the build), so the host's drawing obeys the same force-outs as the mask the guest draws by. Read only: the
// owner's own work is unchanged. Null without Far World (one load and compare per frame).
using MaskOverridesHook = void (*)(const s32* overrides, u32 count);
inline MaskOverridesHook mask_overrides = nullptr;

// Far World region rule V7 ("never nearer than the original", docs/far-world/REGION_VIS.md section 4b): the same owner
// reports, right after its mask build, the point that build tested (TBlockManage +0x3C when set, else player 0's
// position as the build fetched it - the very value, no extra guest call), or null when the build tested no point (no
// BDT, or every record forced by an override). Read only. Null without Far World.
using MaskPointHook = void (*)(const float* point);
inline MaskPointHook mask_point = nullptr;

// Far World far-class range R3 (docs/far-world/ACTIVATION.md section 10): whether the land at a world point is drawn
// from the current eye region - some block whose BDT region box holds the point (whole-stage and backdrop-only blocks
// left out) is in the guest's current mask, or is drawn by the host there (not forced out by BlockChange, V3, and not
// co-located with an eye region, V5); a point in no such box is shown. The far-class entity layer asks it, on the game
// thread, from the last pass's masks. Read only. Null without the lifted renderer's Far World (then no region gate).
using PointLandShownHook = bool (*)(const float* point);
inline PointLandShownHook point_land_shown = nullptr;

}  // namespace far_world_hook
}  // namespace gekko
