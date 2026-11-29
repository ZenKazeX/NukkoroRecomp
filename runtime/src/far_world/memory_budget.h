#pragma once

// Far World W-A: the native memory pools of the world cache (docs/far-world/ARCHITECTURE.md 2.6,
// docs/far-world/WA_NOTES.md "Memory").
//
// Everything the world cache holds lives in host memory outside the guest's heap and window: parsed geometry before
// it is handed to the renderer (staging), the renderer's copies of the block meshes (geometry) and the stage's
// landscape textures (textures), and the far entities' collision triangles (collision). Each pool counts its bytes
// against an optional budget (0 = unbounded) and keeps its peak, its charges, releases and evictions for the
// telemetry. Only the geometry pool is evicted under pressure (choose_victims: lowest priority first, then least
// recently drawn); textures are shared by every block of the stage and collision is never evicted, so the set a far
// entity collides with is the same in every run with the same inputs (WA_NOTES.md "Determinism").
//
// Game thread only: the loader's workers never touch it.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace far_world {

enum class Pool : std::uint8_t { Staging, Geometry, Textures, Collision, Count };

const char* pool_name(Pool pool) noexcept;

struct PoolStats {
    std::size_t bytes = 0;     // held now
    std::size_t peak = 0;      // the most ever held at once
    std::size_t budget = 0;    // 0: unbounded
    std::uint64_t charges = 0, releases = 0, evictions = 0;
};

// One candidate of an eviction round.
struct EvictionCandidate {
    int id = -1;
    double priority = 0.0;            // higher = more wanted
    std::uint64_t last_used = 0;      // frame it was last drawn (0 never)
    std::size_t bytes = 0;
    bool protected_ = false;          // never chosen (the guest's current area, the stage-wide blocks)
};

class MemoryBudget {
public:
    static constexpr std::size_t kPools = static_cast<std::size_t>(Pool::Count);

    void set_budget(Pool pool, std::size_t bytes) noexcept { at(pool).budget = bytes; }
    std::size_t budget(Pool pool) const noexcept { return at(pool).budget; }
    void charge(Pool pool, std::size_t bytes) noexcept;
    void release(Pool pool, std::size_t bytes) noexcept;
    void note_eviction(Pool pool) noexcept { ++at(pool).evictions; }
    // Whether `extra` more bytes keep the pool inside its budget (always true for an unbounded pool).
    bool fits(Pool pool, std::size_t extra) const noexcept;
    // Bytes held above the budget (0 when inside it or unbounded).
    std::size_t over(Pool pool) const noexcept;
    const PoolStats& stats(Pool pool) const noexcept { return at(pool); }
    std::size_t total_bytes() const noexcept;
    std::size_t total_peak() const noexcept { return total_peak_; }
    // Back to empty, budgets and lifetime counters kept (a stage change releases everything through release()).
    void reset_peaks() noexcept;

    // Which candidates to evict to free at least `need` bytes: unprotected ones in ascending priority, ties by the
    // oldest last use, then by id (a fixed order). Returns their ids; fewer bytes than `need` when the unprotected
    // ones do not hold that much.
    static std::vector<int> choose_victims(std::vector<EvictionCandidate> candidates, std::size_t need);

private:
    PoolStats& at(Pool pool) noexcept { return pools_[static_cast<std::size_t>(pool)]; }
    const PoolStats& at(Pool pool) const noexcept { return pools_[static_cast<std::size_t>(pool)]; }
    std::array<PoolStats, kPools> pools_{};
    std::size_t total_peak_ = 0;
};

}  // namespace far_world
