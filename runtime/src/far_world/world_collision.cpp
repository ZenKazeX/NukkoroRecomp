#include "far_world/world_collision.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace far_world {

namespace {

const WorldCollision* g_active = nullptr;

// Moller-Trumbore, both faces. Returns t (or a negative value for no hit).
float intersect(const float o[3], const float d[3], const float* a, const float* b, const float* c, float* u_out,
                float* v_out) {
    const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const float p[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0]};
    const float det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
    if (std::fabs(det) < 1e-12f)
        return -1.0f;
    const float inv = 1.0f / det;
    const float s[3] = {o[0] - a[0], o[1] - a[1], o[2] - a[2]};
    const float u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) * inv;
    if (u < 0.0f || u > 1.0f)
        return -1.0f;
    const float q[3] = {s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2], s[0] * e1[1] - s[1] * e1[0]};
    const float v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) * inv;
    if (v < 0.0f || u + v > 1.0f)
        return -1.0f;
    *u_out = u;
    *v_out = v;
    return (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * inv;
}

}  // namespace

const WorldCollision* active_collision() noexcept { return g_active; }
void set_active_collision(const WorldCollision* collision) noexcept { g_active = collision; }

WorldCollision::WorldCollision(std::vector<BlockCollision> blocks, float cell_size)
    : blocks_(std::move(blocks)), cell_(cell_size > 1.0f ? cell_size : 1.0f) {
    std::sort(blocks_.begin(), blocks_.end(), [](const BlockCollision& x, const BlockCollision& y) {
        return x.block < y.block;
    });
    const float inf = std::numeric_limits<float>::infinity();
    lo_[0] = lo_[1] = lo_[2] = inf;
    hi_[0] = hi_[1] = hi_[2] = -inf;
    for (const BlockCollision& b : blocks_) {
        bytes_ += b.bytes();
        triangle_count_ += b.indices.size() / 3u;
        for (std::size_t i = 0; i + 2 < b.positions.size(); i += 3)
            for (int k = 0; k < 3; ++k) {
                lo_[k] = std::min(lo_[k], b.positions[i + k]);
                hi_[k] = std::max(hi_[k], b.positions[i + k]);
            }
    }
    if (triangle_count_ == 0u) {
        lo_[0] = lo_[1] = lo_[2] = hi_[0] = hi_[1] = hi_[2] = 0.0f;
        return;
    }
    nx_ = std::max(1, static_cast<int>(std::ceil((hi_[0] - lo_[0]) / cell_)));
    nz_ = std::max(1, static_cast<int>(std::ceil((hi_[2] - lo_[2]) / cell_)));
    cells_.resize(static_cast<std::size_t>(nx_) * static_cast<std::size_t>(nz_));
    for (std::size_t bi = 0; bi < blocks_.size(); ++bi) {
        const BlockCollision& b = blocks_[bi];
        for (std::uint32_t t = 0; t * 3u + 2u < b.indices.size(); ++t) {
            float tlo[2] = {inf, inf}, thi[2] = {-inf, -inf};
            for (int corner = 0; corner < 3; ++corner) {
                const float* p = &b.positions[std::size_t{b.indices[t * 3u + corner]} * 3u];
                tlo[0] = std::min(tlo[0], p[0]);
                thi[0] = std::max(thi[0], p[0]);
                tlo[1] = std::min(tlo[1], p[2]);
                thi[1] = std::max(thi[1], p[2]);
            }
            const auto clampi = [](int v, int n) { return v < 0 ? 0 : v >= n ? n - 1 : v; };
            const int x0 = clampi(static_cast<int>(std::floor((tlo[0] - lo_[0]) / cell_)), nx_);
            const int x1 = clampi(static_cast<int>(std::floor((thi[0] - lo_[0]) / cell_)), nx_);
            const int z0 = clampi(static_cast<int>(std::floor((tlo[1] - lo_[2]) / cell_)), nz_);
            const int z1 = clampi(static_cast<int>(std::floor((thi[1] - lo_[2]) / cell_)), nz_);
            const auto ref = static_cast<std::uint32_t>(refs_.size());
            refs_.push_back(TriangleRef{b.block, t});
            ref_slot_.push_back(static_cast<std::uint32_t>(bi));
            for (int z = z0; z <= z1; ++z)
                for (int x = x0; x <= x1; ++x)
                    cells_[static_cast<std::size_t>(z) * static_cast<std::size_t>(nx_) + static_cast<std::size_t>(x)]
                        .refs.push_back(ref);
        }
    }
    seen_.assign(refs_.size(), 0u);
    std::size_t cell_bytes = refs_.size() * (sizeof(TriangleRef) + sizeof(std::uint32_t)) + cells_.size() * sizeof(Cell);
    for (const Cell& c : cells_)
        cell_bytes += c.refs.size() * sizeof(std::uint32_t);
    bytes_ += cell_bytes + seen_.size() * sizeof(std::uint64_t);
}

void WorldCollision::bounds(float lo[3], float hi[3]) const noexcept {
    for (int k = 0; k < 3; ++k) {
        lo[k] = lo_[k];
        hi[k] = hi_[k];
    }
}

bool WorldCollision::cell_of(float x, float z, int* cx, int* cz) const noexcept {
    if (cells_.empty())
        return false;
    const int ix = static_cast<int>(std::floor((x - lo_[0]) / cell_));
    const int iz = static_cast<int>(std::floor((z - lo_[2]) / cell_));
    if (ix < 0 || iz < 0 || ix >= nx_ || iz >= nz_)
        return false;
    *cx = ix;
    *cz = iz;
    return true;
}

void WorldCollision::triangle(const TriangleRef& ref, float a[3], float b[3], float c[3]) const {
    for (const BlockCollision& blk : blocks_) {
        if (blk.block != ref.block)
            continue;
        float* out[3] = {a, b, c};
        for (int corner = 0; corner < 3; ++corner) {
            const float* p = &blk.positions[std::size_t{blk.indices[ref.triangle * 3u + corner]} * 3u];
            out[corner][0] = p[0];
            out[corner][1] = p[1];
            out[corner][2] = p[2];
        }
        return;
    }
}

bool WorldCollision::test_cell(int cx, int cz, const float origin[3], const float direction[3], float max_t,
                               RayHit* best, std::uint64_t stamp) const {
    bool any = false;
    const Cell& cell = cells_[static_cast<std::size_t>(cz) * static_cast<std::size_t>(nx_) + static_cast<std::size_t>(cx)];
    for (const std::uint32_t r : cell.refs) {
        if (seen_[r] == stamp)
            continue;
        seen_[r] = stamp;
        const TriangleRef& ref = refs_[r];
        const BlockCollision* blk = &blocks_[ref_slot_[r]];
        ++stats_.triangle_tests;
        const float* a = &blk->positions[std::size_t{blk->indices[ref.triangle * 3u]} * 3u];
        const float* b = &blk->positions[std::size_t{blk->indices[ref.triangle * 3u + 1u]} * 3u];
        const float* c = &blk->positions[std::size_t{blk->indices[ref.triangle * 3u + 2u]} * 3u];
        float u = 0, v = 0;
        const float t = intersect(origin, direction, a, b, c, &u, &v);
        if (t < 0.0f || t > max_t || (best->block >= 0 && t >= best->t))
            continue;
        best->t = t;
        best->block = ref.block;
        best->triangle = ref.triangle;
        for (int k = 0; k < 3; ++k)
            best->point[k] = origin[k] + t * direction[k];
        const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (len > 0.0f)
            for (float& x : n)
                x /= len;
        if (n[0] * direction[0] + n[1] * direction[1] + n[2] * direction[2] > 0.0f)
            for (float& x : n)
                x = -x;
        for (int k = 0; k < 3; ++k)
            best->normal[k] = n[k];
        any = true;
    }
    return any;
}

bool WorldCollision::ray_cast(const float origin[3], const float direction[3], float max_t, RayHit* hit) const {
    ++stats_.rays;
    if (cells_.empty() || !(max_t > 0.0f))
        return false;
    RayHit best;
    best.block = -1;
    const std::uint64_t stamp = ++stamp_;
    // The part of the ray over the grid (x, z slabs).
    float t0 = 0.0f, t1 = max_t;
    const int axes[2] = {0, 2};
    for (const int k : axes) {
        if (std::fabs(direction[k]) < 1e-12f) {
            if (origin[k] < lo_[k] || origin[k] > hi_[k])
                return false;
            continue;
        }
        float a = (lo_[k] - origin[k]) / direction[k];
        float b = (hi_[k] - origin[k]) / direction[k];
        if (a > b)
            std::swap(a, b);
        t0 = std::max(t0, a);
        t1 = std::min(t1, b);
    }
    if (t0 > t1)
        return false;
    // 2D walk over the cells from t0 to t1 (Amanatides-Woo).
    const float px = origin[0] + t0 * direction[0], pz = origin[2] + t0 * direction[2];
    int cx = std::clamp(static_cast<int>(std::floor((px - lo_[0]) / cell_)), 0, nx_ - 1);
    int cz = std::clamp(static_cast<int>(std::floor((pz - lo_[2]) / cell_)), 0, nz_ - 1);
    const int sx = direction[0] > 0.0f ? 1 : -1, sz = direction[2] > 0.0f ? 1 : -1;
    const float inf = std::numeric_limits<float>::infinity();
    const auto next_boundary = [&](int c, int step, int axis) {
        const float edge = (axis == 0 ? lo_[0] : lo_[2]) + static_cast<float>(c + (step > 0 ? 1 : 0)) * cell_;
        const float d = direction[axis];
        return std::fabs(d) < 1e-12f ? inf : (edge - origin[axis]) / d;
    };
    float tx = next_boundary(cx, sx, 0), tz = next_boundary(cz, sz, 2);
    const float dtx = std::fabs(direction[0]) < 1e-12f ? inf : cell_ / std::fabs(direction[0]);
    const float dtz = std::fabs(direction[2]) < 1e-12f ? inf : cell_ / std::fabs(direction[2]);
    for (int guard = 0; guard < nx_ + nz_ + 4; ++guard) {
        test_cell(cx, cz, origin, direction, max_t, &best, stamp);
        const float leave = std::min(tx, tz);
        if (best.block >= 0 && best.t <= leave)
            break;  // nothing in a later cell can be nearer
        if (leave > t1)
            break;
        if (tx < tz) {
            cx += sx;
            tx += dtx;
        } else {
            cz += sz;
            tz += dtz;
        }
        if (cx < 0 || cz < 0 || cx >= nx_ || cz >= nz_)
            break;
    }
    if (best.block < 0)
        return false;
    ++stats_.ray_hits;
    if (hit != nullptr)
        *hit = best;
    return true;
}

bool WorldCollision::ground_below(const float point[3], float max_drop, RayHit* hit) const {
    ++stats_.grounds;
    const float down[3] = {0.0f, -1.0f, 0.0f};
    RayHit h;
    if (!ray_cast(point, down, max_drop, &h))
        return false;
    ++stats_.ground_hits;
    if (hit != nullptr)
        *hit = h;
    return true;
}

std::size_t WorldCollision::triangles_near(const float centre[3], float radius, std::vector<TriangleRef>* out) const {
    ++stats_.sphere_queries;
    if (cells_.empty() || out == nullptr)
        return 0u;
    const std::uint64_t stamp = ++stamp_;
    const auto clampi = [](int v, int n) { return v < 0 ? 0 : v >= n ? n - 1 : v; };
    const int x0 = clampi(static_cast<int>(std::floor((centre[0] - radius - lo_[0]) / cell_)), nx_);
    const int x1 = clampi(static_cast<int>(std::floor((centre[0] + radius - lo_[0]) / cell_)), nx_);
    const int z0 = clampi(static_cast<int>(std::floor((centre[2] - radius - lo_[2]) / cell_)), nz_);
    const int z1 = clampi(static_cast<int>(std::floor((centre[2] + radius - lo_[2]) / cell_)), nz_);
    std::size_t added = 0;
    std::vector<std::uint32_t> found;
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x)
            for (const std::uint32_t r :
                 cells_[static_cast<std::size_t>(z) * static_cast<std::size_t>(nx_) + static_cast<std::size_t>(x)].refs) {
                if (seen_[r] == stamp)
                    continue;
                seen_[r] = stamp;
                float a[3], b[3], c[3];
                triangle(refs_[r], a, b, c);
                bool overlap = true;
                for (int k = 0; k < 3 && overlap; ++k) {
                    const float mn = std::min({a[k], b[k], c[k]}), mx = std::max({a[k], b[k], c[k]});
                    overlap = mx >= centre[k] - radius && mn <= centre[k] + radius;
                }
                if (overlap)
                    found.push_back(r);
            }
    std::sort(found.begin(), found.end());  // ref order = (block, triangle) order: fixed
    for (const std::uint32_t r : found) {
        out->push_back(refs_[r]);
        ++added;
    }
    return added;
}

}  // namespace far_world
