#pragma once

// Far World Stage Scene: the accounting of its native memory (docs/visibility-layer/W1_NOTES.md "Memory";
// r15 PLAN.md 4.1, decision D3: whole-stage land kept in memory).
//
// Everything the Stage Scene holds lives in host memory outside the guest's heap and window: parsed geometry before it
// is handed to the renderer (staging), the renderer's copies of the block meshes (geometry), the stage's landscape
// textures (textures) and the stage's collision triangles (collision). The Stage Scene has NO budget and NO eviction:
// a stage's land is built whole in the loading screen and kept until the stage is left. These pools only count bytes
// and keep peaks for the telemetry and the per-stage memory record.
//
// Game thread only: the scene's workers never touch it.

#include <array>
#include <cstddef>
#include <cstdint>

namespace far_world {

enum class Pool : std::uint8_t { Staging, Geometry, Textures, Collision, Count };

const char* pool_name(Pool pool) noexcept;

struct PoolStats {
    std::size_t bytes = 0;     // held now
    std::size_t peak = 0;      // the most ever held at once
    std::uint64_t charges = 0, releases = 0;
};

class SceneMemory {
public:
    static constexpr std::size_t kPools = static_cast<std::size_t>(Pool::Count);

    void charge(Pool pool, std::size_t bytes) noexcept;
    void release(Pool pool, std::size_t bytes) noexcept;
    const PoolStats& stats(Pool pool) const noexcept { return at(pool); }
    std::size_t total_bytes() const noexcept;
    std::size_t total_peak() const noexcept { return total_peak_; }

private:
    PoolStats& at(Pool pool) noexcept { return pools_[static_cast<std::size_t>(pool)]; }
    const PoolStats& at(Pool pool) const noexcept { return pools_[static_cast<std::size_t>(pool)]; }
    std::array<PoolStats, kPools> pools_{};
    std::size_t total_peak_ = 0;
};

}  // namespace far_world
