// Far World V10a: the black-void classifier and the void weight (contract: void_zones.h).

#include "far_world/void_zones.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace far_world {

namespace {

std::uint32_t le32(const std::uint8_t* p) {
    return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8) | (std::uint32_t{p[2]} << 16) | (std::uint32_t{p[3]} << 24);
}
float lef(const std::uint8_t* p) {
    const std::uint32_t w = le32(p);
    float f;
    std::memcpy(&f, &w, sizeof f);
    return f;
}
bool in_mask(const VoidFogEntry& e, int block) {
    return block >= 0 && block < 128 && (e.mask[block >> 5] >> (block & 31) & 1u) != 0u;
}
float box_distance(const Box& b, const float* p) {
    float s = 0.0f;
    for (int k = 0; k < 3; ++k) {
        const float d = std::max({b.lo[k] - p[k], p[k] - b.hi[k], 0.0f});
        s += d * d;
    }
    return std::sqrt(s);
}
// The share of the fogged land area whose centroid lies farther than `far` from every box.
float hidden_share(const std::vector<Box>& boxes, const VoidStage& stage, float far) {
    double total = 0.0, beyond = 0.0;
    const std::size_t n = stage.areas.size();
    for (std::size_t t = 0; t < n; ++t) {
        const float* c = stage.centroids.data() + 3u * t;
        float d = std::numeric_limits<float>::infinity();
        for (const Box& b : boxes)
            d = std::min(d, box_distance(b, c));
        total += stage.areas[t];
        if (d > far)
            beyond += stage.areas[t];
    }
    return total > 0.0 ? static_cast<float>(beyond / total) : 0.0f;
}

}  // namespace

bool parse_fog_file(const std::uint8_t* data, std::size_t size, std::array<VoidFogEntry, kVoidFogEntries>* out) {
    if (data == nullptr || size < kVoidFogEntries * 0x28u)
        return false;
    for (unsigned i = 0; i < kVoidFogEntries; ++i) {
        const std::uint8_t* e = data + 0x28u * i;
        VoidFogEntry& f = (*out)[i];
        for (int k = 0; k < 4; ++k)
            f.mask[k] = le32(e + 4 * k);
        f.far_plane = lef(e + 0x14);
        f.on = le32(e + 0x18);
        f.start = lef(e + 0x1C);
        f.b = e[0x24];
        f.g = e[0x25];
        f.r = e[0x26];
    }
    return true;
}

VoidVerdict classify_void_entry(const VoidFogEntry& entry, const VoidStage& stage) {
    VoidVerdict v;
    v.used = (entry.mask[0] | entry.mask[1] | entry.mask[2] | entry.mask[3]) != 0u;
    v.fog_on = entry.on == 1u;
    v.black = entry.r == 0u && entry.g == 0u && entry.b == 0u;
    for (const int b : stage.horizon_blocks)
        v.horizon = v.horizon || in_mask(entry, b);
    if (!v.used) {
        v.reason = "no area";
        return v;
    }
    if (!v.fog_on) {
        v.reason = "fog off";
        return v;
    }
    // The stage's BDT extent (whole-stage boxes: region_vis.h "region evidence").
    float lo[3] = {std::numeric_limits<float>::infinity(), 0, std::numeric_limits<float>::infinity()};
    float hi[3] = {-std::numeric_limits<float>::infinity(), 0, -std::numeric_limits<float>::infinity()};
    for (const auto& [id, box] : stage.records)
        for (int k = 0; k < 3; k += 2) {
            lo[k] = std::min(lo[k], box.lo[k]);
            hi[k] = std::max(hi[k], box.hi[k]);
        }
    const float ext[3] = {hi[0] - lo[0], 0.0f, hi[2] - lo[2]};
    std::vector<int> blocks;
    std::vector<Box> zone_boxes;
    for (const auto& [id, box] : stage.records)
        if (in_mask(entry, id)) {
            zone_boxes.push_back(box);
            if (std::find(blocks.begin(), blocks.end(), id) == blocks.end())
                blocks.push_back(id);
        }
    std::sort(blocks.begin(), blocks.end());
    std::vector<float> shares;
    for (const int id : blocks) {
        std::vector<Box> own;
        for (const auto& [rid, box] : stage.records) {
            if (rid != id)
                continue;
            const bool whole = box.hi[0] - box.lo[0] >= kVoidWholeStageShare * ext[0] ||
                               box.hi[2] - box.lo[2] >= kVoidWholeStageShare * ext[2];
            if (!whole)
                own.push_back(box);
        }
        if (!own.empty())
            shares.push_back(hidden_share(own, stage, entry.far_plane));
    }
    v.eye_blocks = static_cast<unsigned>(shares.size());
    if (shares.empty()) {
        // Only whole-stage boxes: the union of the zone's boxes.
        const float s = zone_boxes.empty() ? 0.0f : hidden_share(zone_boxes, stage, entry.far_plane);
        v.hidden_median = v.hidden_max = s;
    } else {
        std::vector<float> sorted = shares;
        std::sort(sorted.begin(), sorted.end());
        const std::size_t n = sorted.size();
        v.hidden_median = n % 2u == 1u ? sorted[n / 2u] : 0.5f * (sorted[n / 2u - 1u] + sorted[n / 2u]);
        v.hidden_max = sorted.back();
    }
    const bool hides = !(v.hidden_median <= kVoidHiddenMedianMax && v.hidden_max <= kVoidHiddenMax);
    v.is_void = v.black && !v.horizon && !hides;
    if (!v.black)
        v.reason = "coloured fog";
    else if (v.horizon)
        v.reason = "authored horizon layer in the zone";
    else if (hides)
        v.reason = "the far plane hides authored land";
    else
        v.reason = "black, no horizon, nothing authored beyond the far plane";
    return v;
}

std::array<VoidVerdict, kVoidFogEntries> classify_void_zones(const std::array<VoidFogEntry, kVoidFogEntries>& entries,
                                                             const VoidStage& stage) {
    std::array<VoidVerdict, kVoidFogEntries> out;
    for (unsigned i = 0; i < kVoidFogEntries; ++i)
        out[i] = classify_void_entry(entries[i], stage);
    return out;
}

bool stage_void_census_needed(const std::array<VoidFogEntry, kVoidFogEntries>& entries) {
    for (const VoidFogEntry& e : entries)
        if (e.on == 1u && e.r == 0u && e.g == 0u && e.b == 0u && (e.mask[0] | e.mask[1] | e.mask[2] | e.mask[3]) != 0u)
            return true;
    return false;
}

}  // namespace far_world
