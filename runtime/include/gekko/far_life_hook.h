#pragma once

// Far World far lives (docs/far-world/ACTIVATION.md): the seam between the entity range (far_world/entity_range.cpp)
// and the native owners a far life's constructor and destructor pass through.
//
// A far life is a real guest object of a far class, built by the class's own factory and constructor from its own
// layout entry, but outside the original game's world: it lives in a separate guest-addressable arena (not the game's
// heap), it is not bound to its slot, not linked into the task tree, has no collider, target or panel-map entry,
// writes no persistent layout state and makes no sound request. Its constructor and destructor run while `active`
// is true; the owners below test it:
//   * the OS heap (gekko/native_os_heap.h) and MSL malloc / free: allocations come from the arena; a pointer inside the
//     arena is freed there, whoever frees it;
//   * the layout manager (gekko/native_set_manager.h): Gadget::Gadget does not bind the slot and links the task under
//     no parent; Gadget::~Gadget releases no slot; the entry, misc, aux and switch writers write nothing;
//   * the SE manager (gekko/native_se_manager.h): a request made inside a far life's construction is not made.
// The original game's own objects never run with `active` set, so for them every owner behaves as the original.
//
// Off (the default, and always without --far-world): `active` is false, the arena range is empty and the callbacks
// are null; each owner pays one load and compare.

#include "gekko/types.h"

namespace gekko {

class Cpu;

namespace far_life_hook {

// True while a far life's constructor or destructor runs (game thread only).
inline bool active = false;

// The slot whose far life is being constructed, and the object Gadget::Gadget made for it (0 until then).
inline u32 constructing_slot = 0u;
inline u32 constructed_object = 0u;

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

// Told by Gadget::~Gadget (native_set_manager) that an ORIGINAL object released its slot, with the entry's flags as
// they were before the release (the release clears the live and leave-request bits): the entity range may rebuild
// the entry's far life at once, so no frame is drawn without the entity. Null while Far World is off.
using SlotReleased = void (*)(Cpu& cpu, u32 slot, u32 flags_before);
inline SlotReleased slot_released = nullptr;

// SHADOW_HEAP_LOG (measurement, both modes): told of every OS heap allocation and free the game itself makes (never
// a far life's), after it is served. Null otherwise.
using HeapObserver = void (*)(Cpu& cpu, char kind, u32 size, u32 pointer);
inline HeapObserver heap_observer = nullptr;

// Told by the layout manager before it makes every live object leave or resets the layout (AllLeave, Restart,
// FullReset, Unload): the entity range ends every far life first. Null while Far World is off.
using LayoutReset = void (*)(Cpu& cpu);
inline LayoutReset layout_reset = nullptr;

}  // namespace far_life_hook
}  // namespace gekko
