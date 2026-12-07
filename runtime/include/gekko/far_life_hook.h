#pragma once

// Far World persistent far entities (docs/far-world/ACTIVATION.md): the seam between the entity range
// (far_world/entity_range.cpp) and the native owners an entity's construction, activation, deactivation and
// destruction pass through.
//
// A layout entry of a far class has ONE real guest object of its class, built by the class's own factory and
// constructor from its own entry when the camera first comes within its far range, and kept for as long as the stage
// keeps the entry: it is INACTIVE while the original game would not have the object (no slot binding, no task-tree
// link, no collider, no layout-state write, no sound) and ACTIVE exactly while it would (bound, linked, registered,
// updated - the original game's object). The entity range activates it at orig_seen (in the original pass, in place of
// the factory's create) and deactivates it at the original range leave (in place of its destructor).
//
// A far-built entity's constructor and an inactive entity's destructor run while `active` is true; the owners below
// test it:
//   * the OS heap (gekko/native_os_heap.h) and MSL malloc / free: allocations come from the far arena; a pointer inside
//     the arena is freed there, whoever frees it;
//   * the layout manager (gekko/native_set_manager.h): Gadget::Gadget does not bind the slot and links the task under
//     no parent; Gadget::~Gadget releases no slot; the entry, misc, aux and switch writers write nothing (the writes
//     are reported to `write_observed` and made at the activation);
//   * the SE manager (gekko/native_se_manager.h): a request made inside such a run is not made.
// The original game's own objects never run with `active` set, so for them every owner behaves as the original.
//
// Off (the default, and always without --far-world): `active` is false, the arena range is empty and the callbacks
// are null; each owner pays one load and compare.

#include "gekko/types.h"

namespace gekko {

class Cpu;

namespace far_life_hook {

// True while an inactive entity's constructor or destructor runs (game thread only).
inline bool active = false;

// The slot whose entity is being built far, the object Gadget::Gadget made for it (0 until then) and the task parent
// the original construction would have linked it under (its activation links it there).
inline u32 constructing_slot = 0u;
inline u32 constructed_object = 0u;
inline u32 constructed_parent = 0u;

// The far arena's guest range [arena_base, arena_end): empty while Far World is off.
inline u32 arena_base = 0u;
inline u32 arena_end = 0u;
inline bool in_arena(u32 address) noexcept { return address - arena_base < arena_end - arena_base; }

// The arena's allocator (set with the range). alloc returns 0 when the arena is full; free takes a pointer alloc
// returned (anything else is ignored).
using Alloc = u32 (*)(u32 size);
using Free = void (*)(u32 pointer);
inline Alloc alloc = nullptr;
inline Free free = nullptr;

// Told by Gadget::~Gadget (native_set_manager) that an ACTIVE object was destroyed for good and released its slot,
// with the entry's flags as they were before the release: the entity range may build the entry's entity far again.
// Null while Far World is off.
using SlotReleased = void (*)(Cpu& cpu, u32 slot, u32 flags_before);
inline SlotReleased slot_released = nullptr;

// Told by the savestate loader (gekko/savestate.cpp) after a state was restored: the entity range starts its records
// over (the far arena's bookkeeping, every entity / holder record; the next layout pass salvages what the restored
// timeline still holds in the arena). Null while Far World is off.
using StateLoaded = void (*)(Cpu& cpu);
inline StateLoaded state_loaded = nullptr;

// SHADOW_HEAP_LOG (measurement, both modes): told of every OS heap allocation and free the game itself makes (never
// an inactive entity's), after it is served. Null otherwise.
using HeapObserver = void (*)(Cpu& cpu, char kind, u32 size, u32 pointer);
inline HeapObserver heap_observer = nullptr;

// Told by the layout manager before it makes every live object leave or resets the layout (AllLeave, Restart,
// FullReset, Unload): the entity range ends every inactive entity first. Null while Far World is off.
using LayoutReset = void (*)(Cpu& cpu);
inline LayoutReset layout_reset = nullptr;

// A layout-state write (entry flags set / clear, aux, misc; the writer's guest address and r3..r6) made by a
// construction: held (not made) inside a far construction, or made by an original construction while `recording` is
// set. The entity range makes them again at every activation - the original game makes them at every spawn.
using WriteObserved = void (*)(Cpu& cpu, u32 address, u32 r3, u32 r4, u32 r5, u32 r6, bool held);
inline WriteObserved write_observed = nullptr;
inline bool recording = false;

// Measuring (SHADOW_FAR_WORLD_HANDOVER=<file>): the renderer's first model draw of each frame, and every model draw as
// the renderer made it. Null otherwise.
using HandoverFrame = u32 (*)(Cpu& cpu);
inline HandoverFrame handover_frame = nullptr;
struct DrawnModel {
    u32 atomic = 0;
    u64 render_frame = 0;      // the renderer's frame (what --native-screenshot-frame counts)
    float world[12] = {};      // the atomic's frame LTM, three rows of four (RenderWare's right, up, at, pos columns)
    float alpha = 1.0f;        // the lowest material alpha the draw shows (1 when not modulated by the material colour)
    float uv[2] = {};          // mesh 0's UV translation
};
using HandoverDrawn = void (*)(Cpu& cpu, const DrawnModel& drawn);
inline HandoverDrawn handover_drawn = nullptr;

}  // namespace far_life_hook
}  // namespace gekko
