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

}  // namespace far_world_hook
}  // namespace gekko
