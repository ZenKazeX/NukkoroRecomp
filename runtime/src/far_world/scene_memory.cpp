#include "far_world/scene_memory.h"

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

void SceneMemory::charge(Pool pool, std::size_t bytes) noexcept {
    PoolStats& p = at(pool);
    p.bytes += bytes;
    p.peak = std::max(p.peak, p.bytes);
    ++p.charges;
    total_peak_ = std::max(total_peak_, total_bytes());
}

void SceneMemory::release(Pool pool, std::size_t bytes) noexcept {
    PoolStats& p = at(pool);
    p.bytes = bytes <= p.bytes ? p.bytes - bytes : 0u;
    ++p.releases;
}

std::size_t SceneMemory::total_bytes() const noexcept {
    std::size_t sum = 0;
    for (const PoolStats& p : pools_)
        sum += p.bytes;
    return sum;
}

}  // namespace far_world
