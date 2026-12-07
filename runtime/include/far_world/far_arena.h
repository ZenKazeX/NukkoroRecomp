#pragma once

// Far World: the far arena (docs/far-world/ACTIVATION.md "Heap").
//
// A far life is a real guest object, so its memory must be guest-addressable; it must not come from the game's heap,
// because then every original object allocated after a far spawn would get another address and other stale bytes than
// in the original game (r3-05 E5: ELEC_WALL reads +0x74..+0x7C before writing them). The far arena is a region of its
// own in the guest window, above everything the game maps:
//
//   [kBase, kBase + kStackBytes)       the far lives' private stack: their constructors and destructors run on it, so the
//                                       game's own stack keeps the dead bytes the original leaves there
//   [kBase + kStackBytes, kBase + kSize) the far heap: first fit over an address-ordered free list, blocks 32-byte
//                                       aligned behind a 0x20-byte header shaped like an OS heap cell ({0, 0, size with
//                                       the header}), so code that peeks at a cell header reads a sane size
//
// The bookkeeping is native (host maps); the bytes are guest memory, committed as the heap grows. Deterministic: the
// same requests in the same order give the same addresses.

#include <cstddef>
#include <map>
#include <unordered_map>

#include "gekko/types.h"

namespace gekko {
class GuestMemory;
}

namespace gekko::far_world {

class FarArena {
public:
    static constexpr u32 kBase = 0xA0000000u;      // above the retired native arenas, below the window's 0xC0000000
    static constexpr u32 kSize = 0x08000000u;      // 128 MiB reserved, committed on demand
    static constexpr u32 kStackBytes = 0x00040000u;  // 256 KiB
    static constexpr u32 kHeader = 0x20u;
    static constexpr u32 kAlign = 0x20u;

    // Maps the region (first call) or empties the heap (the region stays). False when the window refuses the range.
    bool open(GuestMemory& memory);
    bool is_open() const noexcept { return memory_ != nullptr; }

    // After a savestate load (docs/far-world/HOLDER_ADOPTION.md 8.5): the load restored (or unmapped) the region with the
    // saved timeline's bytes. The bookkeeping starts over: a missing region is mapped anew (empty, returns false); a
    // restored one keeps every byte (objects of the saved timeline may still live there) and the heap continues above
    // its committed prefix, so nothing of the old content is ever handed out again (returns true).
    bool after_load(GuestMemory& memory);

    // The private stack's top (r1 for a far life's constructor or destructor; 16-byte aligned, back chain 0).
    u32 stack_top() const noexcept { return kBase + kStackBytes - 0x40u; }

    u32 alloc(u32 size);   // 0 when the arena is full
    void free(u32 data);   // a pointer alloc returned; anything else is counted and ignored
    bool owns(u32 address) const noexcept { return address - kBase < kSize; }
    // Whether `data` is a block alloc handed out and nobody freed yet.
    bool live(u32 data) const noexcept { return used_.count(data) != 0u; }

    struct Stats {
        u64 allocs = 0, frees = 0, failed = 0, foreign_frees = 0;
        u32 live_blocks = 0, live_bytes = 0, peak_bytes = 0, top = 0;
    };
    const Stats& stats() const noexcept { return stats_; }

    // Measuring (SHADOW_FAR_ARENA_FILL=<byte>): every block alloc hands out is filled with this byte (-1: left as it
    // is). Two runs with different fills show whether anything built far reads memory it did not write.
    int fill = -1;

private:
    bool grow_to(u32 end);

    GuestMemory* memory_ = nullptr;
    u32 committed_end_ = 0;           // committed prefix end (guest address)
    u32 top_ = 0;                     // the first never-used byte of the heap
    std::map<u32, u32> free_;         // cell -> cell bytes, address order, coalesced
    std::unordered_map<u32, u32> used_;  // data -> cell bytes
    Stats stats_{};
};

}  // namespace gekko::far_world
