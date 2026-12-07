// Far World: the far arena. Contract: include/far_world/far_arena.h.

#include "far_world/far_arena.h"

#include <algorithm>
#include <iterator>

#include "gekko/guest_memory.h"

namespace gekko::far_world {

bool FarArena::open(GuestMemory& memory) {
    if (memory_ != &memory) {
        if (!memory.map(kBase, kSize, kStackBytes + 0x00100000u, GuestMemory::RegionKind::Arena, "far-world arena"))
            return false;
        memory_ = &memory;
        committed_end_ = kBase + kStackBytes + 0x00100000u;
    }
    top_ = kBase + kStackBytes;
    free_.clear();
    used_.clear();
    const u64 allocs = stats_.allocs, frees = stats_.frees, failed = stats_.failed, foreign = stats_.foreign_frees;
    const u32 peak = stats_.peak_bytes;
    stats_ = Stats{};
    stats_.allocs = allocs;
    stats_.frees = frees;
    stats_.failed = failed;
    stats_.foreign_frees = foreign;
    stats_.peak_bytes = peak;
    stats_.top = top_;
    return true;
}

bool FarArena::after_load(GuestMemory& memory) {
    const GuestMemory::Region* region = memory.region_at(kBase);
    if (region == nullptr || region->base != kBase) {
        memory_ = nullptr;  // the load unmapped it: map it again, empty
        open(memory);
        return false;
    }
    memory_ = &memory;
    committed_end_ = kBase + region->committed;
    top_ = std::max(committed_end_, kBase + kStackBytes);
    free_.clear();
    used_.clear();
    stats_.live_blocks = 0;
    stats_.live_bytes = 0;
    stats_.top = top_;
    return true;
}

bool FarArena::grow_to(u32 end) {
    if (end <= committed_end_) return true;
    if (end - kBase > kSize) return false;
    const u32 granule = GuestMemory::kGranule;
    u32 want = ((end - kBase + 0x003FFFFFu) & ~0x003FFFFFu);  // commit in 4 MiB steps
    want = std::min(want, kSize);
    want = (want + granule - 1u) & ~(granule - 1u);
    if (!memory_->commit(kBase, want)) return false;
    committed_end_ = kBase + want;
    return true;
}

u32 FarArena::alloc(u32 size) {
    if (memory_ == nullptr) return 0u;
    const u64 need64 = (static_cast<u64>(size) + kHeader + kAlign - 1u) & ~static_cast<u64>(kAlign - 1u);
    if (need64 > kSize) {
        ++stats_.failed;
        return 0u;
    }
    const u32 need = static_cast<u32>(need64);
    u32 cell = 0u;
    for (auto it = free_.begin(); it != free_.end(); ++it) {  // first fit, address order
        if (it->second < need) continue;
        cell = it->first;
        const u32 left = it->second - need;
        free_.erase(it);
        if (left != 0u) free_.emplace(cell + need, left);
        break;
    }
    if (cell == 0u) {
        if (!grow_to(top_ + need)) {
            ++stats_.failed;
            return 0u;
        }
        cell = top_;
        top_ += need;
        stats_.top = top_;
    }
    // The header an OS heap cell has: prev, next, size (header included).
    memory_->write32(cell, 0u);
    memory_->write32(cell + 4u, 0u);
    memory_->write32(cell + 8u, need);
    const u32 data = cell + kHeader;
    if (fill >= 0)
        for (u32 o = 0; o < need - kHeader; ++o) memory_->write8(data + o, static_cast<u8>(fill));
    used_.emplace(data, need);
    ++stats_.allocs;
    ++stats_.live_blocks;
    stats_.live_bytes += need;
    stats_.peak_bytes = std::max(stats_.peak_bytes, stats_.live_bytes);
    return data;
}

void FarArena::free(u32 data) {
    const auto it = used_.find(data);
    if (it == used_.end()) {
        ++stats_.foreign_frees;
        return;
    }
    u32 cell = data - kHeader, bytes = it->second;
    used_.erase(it);
    ++stats_.frees;
    --stats_.live_blocks;
    stats_.live_bytes -= bytes;
    // Coalesce with the neighbours in the address-ordered free list.
    auto next = free_.lower_bound(cell);
    if (next != free_.end() && cell + bytes == next->first) {
        bytes += next->second;
        next = free_.erase(next);
    }
    if (next != free_.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second == cell) {
            cell = prev->first;
            bytes += prev->second;
            free_.erase(prev);
        }
    }
    if (cell + bytes == top_) {  // the free block ends at the top: give it back to the top
        top_ = cell;
        stats_.top = top_;
        return;
    }
    free_.emplace(cell, bytes);
}

}  // namespace gekko::far_world
