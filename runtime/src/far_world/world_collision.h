#pragma once

// Far World W-A: collision against the cached landscape, for far entities only (docs/far-world/ARCHITECTURE.md 2.1
// "Collision", decision 4 of distance-streaming-re/INDEX.md; docs/far-world/WA_NOTES.md "Collision API").
//
// Far entities (W-B) need ground outside the player's block masks. The original collision queries (0x80021934,
// 0x80021CA4, 0x80021E24, 0x80021FE4) keep reaching the guest's own block set through TBlockManage - nothing here is
// visible to them. This is a separate, host-only triangle set: every `_COLI` world of the stage (the member the
// guest's loader picks: the first whose name contains "_COLI"), in world coordinates, indexed by a uniform grid over
// the ground plane (x, z; y is up).
//
// Determinism: the set is published whole, once per stage, at a game-visible point (the first presented frame after
// TBlockManage's "current area fully resident" latch, +0x979; world_cache.h), and never evicted until the stage
// changes, so a query gives the same answer in every run with the same inputs. Before that point ready() is false and
// every query misses.
//
// Thread use: built on the cache's workers, published and queried on the game thread.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace far_world {

// The `_COLI` triangles of one block, world space.
struct BlockCollision {
    int block = -1;
    std::vector<float> positions;          // 3 per vertex
    std::vector<std::uint32_t> indices;    // 3 per triangle
    std::size_t bytes() const noexcept {
        return positions.size() * sizeof(float) + indices.size() * sizeof(std::uint32_t);
    }
};

struct RayHit {
    float t = 0.0f;              // distance along the (unit) direction
    float point[3] = {0, 0, 0};
    float normal[3] = {0, 1, 0};  // unit, facing the ray's origin
    int block = -1;
    std::uint32_t triangle = 0;  // within the block
};

class WorldCollision {
public:
    // Builds the grid over every block's triangles (blocks in ascending id order: a fixed triangle order).
    explicit WorldCollision(std::vector<BlockCollision> blocks, float cell_size = 512.0f);

    std::size_t triangle_count() const noexcept { return triangle_count_; }
    std::size_t block_count() const noexcept { return blocks_.size(); }
    std::size_t bytes() const noexcept { return bytes_; }
    void bounds(float lo[3], float hi[3]) const noexcept;

    // The nearest triangle the ray (origin + t * direction, direction of unit length, 0 <= t <= max_t) crosses, from
    // either side. False when none.
    bool ray_cast(const float origin[3], const float direction[3], float max_t, RayHit* hit) const;
    // The ground under a point: the nearest triangle straight below it (direction -y) within `max_drop`.
    bool ground_below(const float point[3], float max_drop, RayHit* hit) const;
    // Every triangle whose box meets the sphere's box (a broad phase: the caller tests what it needs). Returns how
    // many were appended as {block, triangle} pairs, each once, in a fixed order.
    struct TriangleRef {
        int block;
        std::uint32_t triangle;
    };
    std::size_t triangles_near(const float centre[3], float radius, std::vector<TriangleRef>* out) const;
    // A triangle's corners (world space).
    void triangle(const TriangleRef& ref, float a[3], float b[3], float c[3]) const;

    struct Stats {
        std::uint64_t rays = 0, ray_hits = 0, grounds = 0, ground_hits = 0, sphere_queries = 0, triangle_tests = 0;
    };
    const Stats& stats() const noexcept { return stats_; }

private:
    struct Cell {
        std::vector<std::uint32_t> refs;  // indices into refs_
    };
    bool cell_of(float x, float z, int* cx, int* cz) const noexcept;
    bool test_cell(int cx, int cz, const float origin[3], const float direction[3], float max_t, RayHit* best,
                   std::uint64_t stamp) const;

    std::vector<BlockCollision> blocks_;
    std::vector<TriangleRef> refs_;
    std::vector<std::uint32_t> ref_slot_;  // per ref: its block's index in blocks_
    std::vector<Cell> cells_;
    mutable std::vector<std::uint64_t> seen_;  // per ref: the query stamp that last tested it
    mutable std::uint64_t stamp_ = 0;
    float lo_[3] = {0, 0, 0}, hi_[3] = {0, 0, 0};
    float cell_ = 512.0f;
    int nx_ = 0, nz_ = 0;
    std::size_t triangle_count_ = 0, bytes_ = 0;
    mutable Stats stats_;
};

// The active stage's collision for far entities (game thread): null while Far World is off, before the stage's
// publication point, or between stages. Owned by the world cache; valid until the next frame's cache update.
const WorldCollision* active_collision() noexcept;
void set_active_collision(const WorldCollision* collision) noexcept;

}  // namespace far_world
