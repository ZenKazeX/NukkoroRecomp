#include "far_world/memory_budget.h"

#include <algorithm>

namespace far_world {

const char* pool_name(Pool pool) noexcept {
    switch (pool) {
    case Pool::Staging: return "staging";
    case Pool::Geometry: return "geometry";
    case Pool::Textures: return "textures";
    case Pool::Collision: return "collision";
    default: return "?";
    }
}

void MemoryBudget::charge(Pool pool, std::size_t bytes) noexcept {
    PoolStats& p = at(pool);
    p.bytes += bytes;
    p.peak = std::max(p.peak, p.bytes);
    ++p.charges;
    total_peak_ = std::max(total_peak_, total_bytes());
}

void MemoryBudget::release(Pool pool, std::size_t bytes) noexcept {
    PoolStats& p = at(pool);
    p.bytes = bytes <= p.bytes ? p.bytes - bytes : 0u;
    ++p.releases;
}

bool MemoryBudget::fits(Pool pool, std::size_t extra) const noexcept {
    const PoolStats& p = at(pool);
    return p.budget == 0u || p.bytes + extra <= p.budget;
}

std::size_t MemoryBudget::over(Pool pool) const noexcept {
    const PoolStats& p = at(pool);
    return p.budget != 0u && p.bytes > p.budget ? p.bytes - p.budget : 0u;
}

std::size_t MemoryBudget::total_bytes() const noexcept {
    std::size_t sum = 0;
    for (const PoolStats& p : pools_)
        sum += p.bytes;
    return sum;
}

void MemoryBudget::reset_peaks() noexcept {
    for (PoolStats& p : pools_)
        p.peak = p.bytes;
    total_peak_ = total_bytes();
}

std::vector<int> MemoryBudget::choose_victims(std::vector<EvictionCandidate> candidates, std::size_t need) {
    std::vector<int> out;
    if (need == 0u)
        return out;
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                                    [](const EvictionCandidate& c) { return c.protected_ || c.bytes == 0u; }),
                     candidates.end());
    std::sort(candidates.begin(), candidates.end(), [](const EvictionCandidate& a, const EvictionCandidate& b) {
        if (a.priority != b.priority)
            return a.priority < b.priority;
        if (a.last_used != b.last_used)
            return a.last_used < b.last_used;
        return a.id < b.id;
    });
    std::size_t freed = 0;
    for (const EvictionCandidate& c : candidates) {
        if (freed >= need)
            break;
        out.push_back(c.id);
        freed += c.bytes;
    }
    return out;
}

}  // namespace far_world
