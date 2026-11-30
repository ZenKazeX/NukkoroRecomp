#include "far_world/backdrop_class.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

namespace far_world {

namespace {

double box_distance(const double p[3], const Box& box) noexcept {
    double s = 0.0;
    for (int k = 0; k < 3; ++k) {
        const double below = static_cast<double>(box.lo[k]) - p[k];
        const double above = p[k] - static_cast<double>(box.hi[k]);
        const double q = std::max(0.0, below) + std::max(0.0, above);
        s += q * q;
    }
    return std::sqrt(s);
}

}  // namespace

double region_median_distance(const LayerTriangles& triangles, const Box* boxes, std::size_t box_count) {
    const double inf = std::numeric_limits<double>::infinity();
    if (box_count == 0u || triangles.positions == nullptr || triangles.indices == nullptr)
        return inf;
    std::vector<std::pair<double, double>> by_distance;  // {distance, area}
    by_distance.reserve(triangles.index_count / 3u);
    double total = 0.0;
    for (std::size_t t = 0; t + 2u < triangles.index_count; t += 3u) {
        const std::uint32_t i[3] = {triangles.indices[t], triangles.indices[t + 1u], triangles.indices[t + 2u]};
        if (i[0] >= triangles.vertex_count || i[1] >= triangles.vertex_count || i[2] >= triangles.vertex_count)
            continue;
        double v[3][3];
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < 3; ++k)
                v[c][k] = static_cast<double>(triangles.positions[std::size_t{i[c]} * 3u + static_cast<std::size_t>(k)]);
        const double e1[3] = {v[1][0] - v[0][0], v[1][1] - v[0][1], v[1][2] - v[0][2]};
        const double e2[3] = {v[2][0] - v[0][0], v[2][1] - v[0][1], v[2][2] - v[0][2]};
        const double cx = e1[1] * e2[2] - e1[2] * e2[1];
        const double cy = e1[2] * e2[0] - e1[0] * e2[2];
        const double cz = e1[0] * e2[1] - e1[1] * e2[0];
        const double area = 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
        const double centroid[3] = {(v[0][0] + v[1][0] + v[2][0]) / 3.0, (v[0][1] + v[1][1] + v[2][1]) / 3.0,
                                    (v[0][2] + v[1][2] + v[2][2]) / 3.0};
        double d = inf;
        for (std::size_t b = 0; b < box_count; ++b)
            d = std::min(d, box_distance(centroid, boxes[b]));
        by_distance.emplace_back(d, area);
        total += area;
    }
    if (!(total > 0.0))
        return inf;
    std::sort(by_distance.begin(), by_distance.end());
    double running = 0.0;
    for (const auto& [d, area] : by_distance) {
        running += area;
        if (running / total >= 0.5)
            return d;
    }
    return by_distance.back().first;
}

std::array<LayerClass, kLayerCount> classify_block_layers(const std::array<bool, kLayerCount>& present,
                                                          bool has_collision,
                                                          const std::function<double(int layer)>& median_distance) {
    std::array<LayerClass, kLayerCount> out{};
    std::array<double, kLayerCount> medians{};
    std::array<bool, kLayerCount> known{};
    const auto far = [&](int layer) {
        const auto l = static_cast<std::size_t>(layer);
        if (!known[l]) {
            medians[l] = median_distance(layer);
            known[l] = true;
        }
        return medians[l] >= kBackdropDistance;
    };
    const auto is_ndg = [](int layer) { return layer == kLayerN || layer == kLayerD || layer == kLayerG; };
    const bool has_nd = present[kLayerN] || present[kLayerD];
    // Rule 1: a backdrop block.
    bool backdrop_block = has_nd && !has_collision;
    for (int layer = 0; backdrop_block && layer < kLayerCount; ++layer)
        if (present[static_cast<std::size_t>(layer)] && !is_ndg(layer) && !far(layer))
            backdrop_block = false;
    bool backdrop_nd = false;
    for (int layer = 0; layer < kLayerCount; ++layer) {
        const auto l = static_cast<std::size_t>(layer);
        if (!present[l]) {
            out[l] = LayerClass::Absent;
        } else if (backdrop_block) {
            out[l] = LayerClass::Backdrop;
        } else if (layer == kLayerN || layer == kLayerD) {
            // Rule 2.
            out[l] = far(layer) ? LayerClass::Backdrop : LayerClass::LocalDetail;
            backdrop_nd = backdrop_nd || out[l] == LayerClass::Backdrop;
        } else {
            out[l] = LayerClass::Scene;
        }
    }
    // Rule 3: the glow of the block's backdrop (N and D come before G in the table, so backdrop_nd is final here).
    if (!backdrop_block && backdrop_nd && present[kLayerG] && far(kLayerG))
        out[kLayerG] = LayerClass::Backdrop;
    return out;
}

}  // namespace far_world
