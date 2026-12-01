#include "far_world/region_vis.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace far_world {

bool point_in_box(const Box& box, const float p[3]) noexcept {
    for (int k = 0; k < 3; ++k)
        if (!(p[k] >= box.lo[k]) || !(p[k] < box.hi[k]))
            return false;
    return true;
}

bool boxes_meet(const Box& a, const Box& b) noexcept {
    for (int k = 0; k < 3; ++k)
        if (!(std::max(a.lo[k], b.lo[k]) < std::min(a.hi[k], b.hi[k])))
            return false;
    return true;
}

RegionMap build_region_map(const std::vector<std::pair<int, Box>>& records) {
    RegionMap map;
    const float inf = std::numeric_limits<float>::infinity();
    Box extent{{inf, inf, inf}, {-inf, -inf, -inf}};
    for (const auto& [id, box] : records) {
        if (id < 0 || id >= kRegionBlocks)
            continue;
        map.own[static_cast<std::size_t>(id)].push_back(box);
        for (int k = 0; k < 3; ++k) {
            extent.lo[k] = std::min(extent.lo[k], box.lo[k]);
            extent.hi[k] = std::max(extent.hi[k], box.hi[k]);
        }
    }
    const float sx = extent.hi[0] - extent.lo[0], sz = extent.hi[2] - extent.lo[2];
    for (const auto& [id, box] : records) {
        if (id < 0 || id >= kRegionBlocks)
            continue;
        const bool stage_wide = sx > 0.0f && sz > 0.0f && (box.hi[0] - box.lo[0]) >= kStageWideShare * sx &&
                                (box.hi[2] - box.lo[2]) >= kStageWideShare * sz;
        if (!stage_wide)
            map.evidence.emplace_back(id, box);
    }
    // Exclusive pairs: no box of one meets a box of the other (every box counts here, whole-stage ones too: a block
    // with a whole-stage box meets every block and is never exclusive).
    std::vector<int> ids;
    for (int b = 0; b < kRegionBlocks; ++b)
        if (!map.own[static_cast<std::size_t>(b)].empty())
            ids.push_back(b);
    for (std::size_t i = 0; i < ids.size(); ++i)
        for (std::size_t j = i + 1; j < ids.size(); ++j) {
            const auto a = static_cast<std::size_t>(ids[i]), b = static_cast<std::size_t>(ids[j]);
            bool meet = false;
            for (const Box& x : map.own[a]) {
                for (const Box& y : map.own[b])
                    if (boxes_meet(x, y)) {
                        meet = true;
                        break;
                    }
                if (meet)
                    break;
            }
            if (!meet) {
                map.exclusive[a].set(b);
                map.exclusive[b].set(a);
            }
        }
    for (std::size_t e = 0; e < map.evidence.size(); ++e) {
        const auto a = static_cast<std::size_t>(map.evidence[e].first);
        for (const int b : ids)
            if (map.exclusive[static_cast<std::size_t>(b)].test(a))
                map.foreign_boxes[static_cast<std::size_t>(b)].push_back(static_cast<std::uint32_t>(e));
    }
    return map;
}

BlockSet foreign_regions(const RegionMap& map, int block, const float p[3]) {
    BlockSet out;
    if (block < 0 || block >= kRegionBlocks)
        return out;
    const auto b = static_cast<std::size_t>(block);
    for (const Box& box : map.own[b])
        if (point_in_box(box, p))
            return out;  // inside its own region: never foreign
    for (const std::uint32_t e : map.foreign_boxes[b]) {
        const auto& [a, box] = map.evidence[e];
        if (point_in_box(box, p))
            out.set(static_cast<std::size_t>(a));
    }
    return out;
}

bool placeless(const RegionMap& map, const float p[3]) {
    for (const auto& [id, box] : map.evidence)
        if (point_in_box(box, p))
            return false;
    return true;
}

bool box_inside(const Box& inner, const Box& outer) noexcept {
    for (int k = 0; k < 3; ++k)
        if (!(inner.lo[k] >= outer.lo[k]) || !(inner.hi[k] <= outer.hi[k]))
            return false;
    return true;
}

bool colocated(const Box& b_scene, const BlockSet& b_foreign, int c, const Box& c_scene) noexcept {
    if (c < 0 || c >= kRegionBlocks || !b_foreign.test(static_cast<std::size_t>(c)))
        return false;
    return box_inside(c_scene, b_scene);
}

float own_distance(const std::vector<Box>& own, const float p[3]) noexcept {
    if (own.empty())
        return 0.0f;
    float best = std::numeric_limits<float>::infinity();
    for (const Box& b : own) {
        float s = 0.0f;
        for (int k = 0; k < 3; ++k) {
            const float d = p[k] < b.lo[k] ? b.lo[k] - p[k] : p[k] > b.hi[k] ? p[k] - b.hi[k] : 0.0f;
            s += d * d;
        }
        best = std::min(best, s);
    }
    return std::sqrt(best);
}

std::uint32_t near_bucket(float d_own) noexcept {
    if (!(d_own >= kOwnDistanceMin))
        return 0u;
    const float b = std::floor(static_cast<float>(kNearBucketsPerOctave) * std::log2(d_own));
    return 1u + static_cast<std::uint32_t>(std::clamp(b, 0.0f, 1000.0f));
}

float near_cell(std::uint32_t bucket) noexcept {
    if (bucket == 0u)
        return kNearCellMin;
    const float lower = std::exp2(static_cast<float>(bucket - 1u) / static_cast<float>(kNearBucketsPerOctave));
    return std::max(kNearCellMin, kNearCellShare * lower);
}

void near_merge(NearLimit& into, const NearLimit& n) noexcept {
    if (into.d_own <= 0.0f) {
        into = n;
        return;
    }
    for (int k = 0; k < 3; ++k) {
        into.lo[k] = std::min(into.lo[k], n.lo[k]);
        into.hi[k] = std::max(into.hi[k], n.hi[k]);
    }
    into.d_own = std::max(into.d_own, n.d_own);
}

std::uint16_t RegionGroups::intern(const BlockSet& set) {
    if (set.none())
        return 0;
    for (std::size_t i = 1; i < sets_.size(); ++i)
        if (sets_[i] == set)
            return static_cast<std::uint16_t>(i);
    if (sets_.size() >= 0xFFFFu) {
        // Never reached by the shipped stages (a few sets per layer): the last set takes the union (hides more, never
        // shows a foreign triangle).
        sets_.back() |= set;
        return static_cast<std::uint16_t>(sets_.size() - 1u);
    }
    sets_.push_back(set);
    return static_cast<std::uint16_t>(sets_.size() - 1u);
}

}  // namespace far_world
