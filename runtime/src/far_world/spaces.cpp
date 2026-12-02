#include "far_world/spaces.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <numeric>
#include <set>

namespace far_world {

namespace {

std::uint32_t le32(const std::uint8_t* p) {
    return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8) | (std::uint32_t{p[2]} << 16) | (std::uint32_t{p[3]} << 24);
}
float lef(const std::uint8_t* p) {
    const std::uint32_t u = le32(p);
    float f;
    std::memcpy(&f, &u, sizeof f);
    return f;
}

bool whole_stage_box(const Box& b, const Box& extent) {
    const float sx = extent.hi[0] - extent.lo[0], sz = extent.hi[2] - extent.lo[2];
    return sx > 0.0f && sz > 0.0f && (b.hi[0] - b.lo[0]) >= kStageWideShare * sx &&
           (b.hi[2] - b.lo[2]) >= kStageWideShare * sz;
}

int root_of(std::vector<int>& parent, int x) {
    while (parent[static_cast<std::size_t>(x)] != x) {
        parent[static_cast<std::size_t>(x)] = parent[static_cast<std::size_t>(parent[static_cast<std::size_t>(x)])];
        x = parent[static_cast<std::size_t>(x)];
    }
    return x;
}

}  // namespace

void read_warp_holes(const std::uint8_t* data, std::size_t size, const std::string& file, std::vector<WarpHole>* out) {
    if (data == nullptr || size < 0xCu || std::memcmp(data, "sky2", 4) != 0)
        return;
    const std::uint32_t n = le32(data + 4);
    for (std::uint32_t i = 0; i < n && 0xCu + 0x2Cu * (std::size_t{i} + 1u) <= size; ++i) {
        const std::uint8_t* e = data + 0xC + 0x2C * std::size_t{i};
        const std::uint16_t cls = static_cast<std::uint16_t>(e[0x20] | (e[0x21] << 8));
        if (cls != kWarpHoleClass)
            continue;
        WarpHole h;
        h.link = e[0x22];
        for (int k = 0; k < 3; ++k)
            h.p[k] = lef(e + 4 * k);
        h.file = file;
        h.index = static_cast<int>(i);
        out->push_back(h);
    }
}

std::string layout_file_path(const std::string& stage, const char* kind) {
    return stage + "/" + stage + "_" + kind + ".dat";
}

bool triangle_touches_box(const float a[3], const float b[3], const float c[3], const Box& box) noexcept {
    // Akenine-Moller's separating axis test, in double precision, on the closed box.
    double centre[3], half[3], v[3][3];
    for (int k = 0; k < 3; ++k) {
        centre[k] = 0.5 * (double(box.lo[k]) + double(box.hi[k]));
        half[k] = 0.5 * (double(box.hi[k]) - double(box.lo[k]));
        v[0][k] = double(a[k]) - centre[k];
        v[1][k] = double(b[k]) - centre[k];
        v[2][k] = double(c[k]) - centre[k];
    }
    // The box's axes.
    for (int k = 0; k < 3; ++k) {
        const double mn = std::min({v[0][k], v[1][k], v[2][k]}), mx = std::max({v[0][k], v[1][k], v[2][k]});
        if (mn > half[k] || mx < -half[k])
            return false;
    }
    const double e[3][3] = {{v[1][0] - v[0][0], v[1][1] - v[0][1], v[1][2] - v[0][2]},
                            {v[2][0] - v[1][0], v[2][1] - v[1][1], v[2][2] - v[1][2]},
                            {v[0][0] - v[2][0], v[0][1] - v[2][1], v[0][2] - v[2][2]}};
    // The nine edge x box-axis axes.
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) {
            double axis[3] = {0, 0, 0};
            // unit axis k cross edge i
            const int k1 = (k + 1) % 3, k2 = (k + 2) % 3;
            axis[k1] = -e[i][k2];
            axis[k2] = e[i][k1];
            double mn = std::numeric_limits<double>::infinity(), mx = -mn;
            for (int t = 0; t < 3; ++t) {
                const double d = axis[0] * v[t][0] + axis[1] * v[t][1] + axis[2] * v[t][2];
                mn = std::min(mn, d);
                mx = std::max(mx, d);
            }
            const double r = half[0] * std::fabs(axis[0]) + half[1] * std::fabs(axis[1]) + half[2] * std::fabs(axis[2]);
            if (mn > r || mx < -r)
                return false;
        }
    // The triangle's plane.
    const double n[3] = {e[0][1] * e[1][2] - e[0][2] * e[1][1], e[0][2] * e[1][0] - e[0][0] * e[1][2],
                         e[0][0] * e[1][1] - e[0][1] * e[1][0]};
    const double d = n[0] * v[0][0] + n[1] * v[0][1] + n[2] * v[0][2];
    const double r = half[0] * std::fabs(n[0]) + half[1] * std::fabs(n[1]) + half[2] * std::fabs(n[2]);
    return std::fabs(d) <= r;
}

std::vector<std::uint8_t> box_walkable(const std::vector<std::pair<int, Box>>& records, const std::vector<float>& triangles,
                                       const std::vector<int>& triangle_blocks) {
    std::vector<std::uint8_t> out(records.size(), 0u);
    const std::size_t n = std::min(triangles.size() / 9u, triangle_blocks.size());
    // A block's collision answers only while the block is in the mask (03 section 6: the COLI worlds of the blocks in
    // either mask), i.e. at points inside one of its own boxes. A whole-stage box holds every point: collision active
    // through it is the same everywhere (Mad Matrix 89: one plane under the whole stage at y -1,500) and tells no place
    // from another, as such a box separates nothing in the box graph - only region boxes count.
    const float inf = std::numeric_limits<float>::infinity();
    Box extent{{inf, inf, inf}, {-inf, -inf, -inf}};
    for (const auto& [id, box] : records) {
        if (id < 0 || id >= kRegionBlocks)
            continue;
        for (int k = 0; k < 3; ++k) {
            extent.lo[k] = std::min(extent.lo[k], box.lo[k]);
            extent.hi[k] = std::max(extent.hi[k], box.hi[k]);
        }
    }
    std::map<int, std::vector<Box>> own;
    for (const auto& [id, box] : records)
        if (id >= 0 && id < kRegionBlocks && !whole_stage_box(box, extent))
            own[id].push_back(box);
    // Triangle bounds once; per box a bounds pre-test, then the exact test.
    std::vector<float> lo(n * 3u), hi(n * 3u);
    for (std::size_t t = 0; t < n; ++t)
        for (int k = 0; k < 3; ++k) {
            const float* p = triangles.data() + 9u * t + static_cast<std::size_t>(k);
            lo[3u * t + static_cast<std::size_t>(k)] = std::min({p[0], p[3], p[6]});
            hi[3u * t + static_cast<std::size_t>(k)] = std::max({p[0], p[3], p[6]});
        }
    for (std::size_t i = 0; i < records.size(); ++i) {
        const Box& b = records[i].second;
        for (std::size_t t = 0; t < n && out[i] == 0u; ++t) {
            bool overlap = true;
            for (int k = 0; k < 3 && overlap; ++k)
                overlap = lo[3u * t + static_cast<std::size_t>(k)] <= b.hi[k] &&
                          hi[3u * t + static_cast<std::size_t>(k)] >= b.lo[k];
            if (!overlap)
                continue;
            const auto found = own.find(triangle_blocks[t]);
            if (found == own.end())
                continue;  // a block in no region box: never in a mask, or in every one
            const float* p = triangles.data() + 9u * t;
            for (const Box& ob : found->second) {
                // Where the record and one of the triangle's block's own boxes both hold a point (closed bounds).
                Box x;
                bool empty = false;
                for (int k = 0; k < 3; ++k) {
                    x.lo[k] = std::max(b.lo[k], ob.lo[k]);
                    x.hi[k] = std::min(b.hi[k], ob.hi[k]);
                    empty = empty || x.lo[k] > x.hi[k];
                }
                if (!empty && triangle_touches_box(p, p + 3, p + 6, x)) {
                    out[i] = 1u;
                    break;
                }
            }
        }
    }
    return out;
}

SpaceMap build_space_map(const std::vector<std::pair<int, Box>>& records, const std::vector<std::uint8_t>& walkable,
                         const std::vector<WarpHole>& holes) {
    SpaceMap m;
    m.records = records;
    const std::size_t n = records.size();
    m.whole_stage.assign(n, 0u);
    m.walkable.assign(n, 0u);
    m.space.assign(n, -1);
    m.code.assign(n, 0u);
    const float inf = std::numeric_limits<float>::infinity();
    Box extent{{inf, inf, inf}, {-inf, -inf, -inf}};
    for (const auto& [id, box] : records) {
        if (id < 0 || id >= kRegionBlocks)
            continue;
        for (int k = 0; k < 3; ++k) {
            extent.lo[k] = std::min(extent.lo[k], box.lo[k]);
            extent.hi[k] = std::max(extent.hi[k], box.hi[k]);
        }
    }
    std::vector<int> parent(n);
    std::iota(parent.begin(), parent.end(), 0);
    for (std::size_t i = 0; i < n; ++i) {
        const int id = records[i].first;
        m.whole_stage[i] = id >= 0 && id < kRegionBlocks && whole_stage_box(records[i].second, extent) ? 1u : 0u;
        m.walkable[i] = i < walkable.size() && walkable[i] != 0u && id >= 0 && id < kRegionBlocks ? 1u : 0u;
    }
    const auto node = [&](std::size_t i) { return m.walkable[i] != 0u && m.whole_stage[i] == 0u; };
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = i + 1; j < n; ++j)
            if (node(i) && node(j) && boxes_meet(records[i].second, records[j].second))
                parent[static_cast<std::size_t>(root_of(parent, static_cast<int>(i)))] = root_of(parent, static_cast<int>(j));
    std::map<int, int> label;  // root -> component, in file order of the first box
    for (std::size_t i = 0; i < n; ++i) {
        if (!node(i))
            continue;
        const int r = root_of(parent, static_cast<int>(i));
        const auto found = label.find(r);
        m.space[i] = found != label.end() ? found->second : (label[r] = m.spaces++);
    }
    // The warp links: every two holes of one link (the WarpHole partner: the other enabled entry with its link id).
    std::map<int, std::vector<const WarpHole*>> links;
    for (const WarpHole& h : holes)
        links[h.link].push_back(&h);
    std::set<std::pair<int, int>> seen;
    const auto spaces_of = [&](const float p[3]) {
        std::set<int> s;
        for (std::size_t i = 0; i < n; ++i)
            if (m.space[i] >= 0 && point_in_box(records[i].second, p))
                s.insert(m.space[i]);
        return s;
    };
    const auto name = [](const WarpHole* h) { return h->file + "#" + std::to_string(h->index); };
    for (const auto& [link, ends] : links) {
        if (ends.size() < 2u) {
            m.notes.push_back("link " + std::to_string(link) + ": one hole (" + name(ends[0]) + "), no pair");
            continue;
        }
        for (std::size_t x = 0; x < ends.size(); ++x)
            for (std::size_t y = x + 1; y < ends.size(); ++y) {
                const std::set<int> sa = spaces_of(ends[x]->p), sb = spaces_of(ends[y]->p);
                std::string note = "link " + std::to_string(link) + ": " + name(ends[x]) + " / " + name(ends[y]) + ": ";
                if (sa.empty() || sb.empty()) {
                    m.notes.push_back(note + "a hole in no walkable box, separates nothing");
                    continue;
                }
                bool shared = false;
                for (const int s : sa)
                    shared = shared || sb.count(s) != 0u;
                if (shared) {
                    m.notes.push_back(note + "one space (space " + std::to_string(*sa.begin()) + "), separates nothing");
                    continue;
                }
                // Holes in boxes that hold one point meet each other: one space per end.
                const int a = *sa.begin(), b = *sb.begin();
                const std::pair<int, int> key{std::min(a, b), std::max(a, b)};
                if (seen.count(key) != 0u) {
                    m.notes.push_back(note + "spaces " + std::to_string(a) + " / " + std::to_string(b) + " (already separated)");
                    continue;
                }
                if (m.pairs.size() >= kMaxSeparatingPairs) {
                    m.notes.push_back(note + "spaces " + std::to_string(a) + " / " + std::to_string(b) +
                                      ": more than 16 separating pairs, not used");
                    continue;
                }
                seen.insert(key);
                m.pairs.push_back({link, a, b, name(ends[x]), name(ends[y])});
                m.notes.push_back(note + "SEPARATES space " + std::to_string(a) + " / space " + std::to_string(b));
            }
    }
    m.active = !m.pairs.empty();
    // V8c: passage blocks (every region box free, no whole-stage box). Only with collision data (walkable known).
    if (!walkable.empty()) {
        BlockSet has_region, has_walkable, has_whole;
        for (std::size_t i = 0; i < n; ++i) {
            const int id = records[i].first;
            if (id < 0 || id >= kRegionBlocks)
                continue;
            const auto b = static_cast<std::size_t>(id);
            if (m.whole_stage[i] != 0u) {
                has_whole.set(b);
                continue;
            }
            has_region.set(b);
            if (m.walkable[i] != 0u)
                has_walkable.set(b);
        }
        // A stage whose collision acts only through whole-stage boxes (boss arenas, 2P stages) holds the player
        // everywhere by that collision: "free" says nothing there, so only a stage with region collision has passages.
        if (has_walkable.any())
            m.passage = has_region & ~has_walkable & ~has_whole;
    }
    if (!m.active)
        return m;
    // Codes: the walkable boxes by their space; a free box by the separated spaces whose walkable boxes it meets (one
    // side only: that side; both or neither: the portal, no code).
    for (std::size_t i = 0; i < n; ++i) {
        if (m.whole_stage[i] != 0u)
            continue;
        for (std::size_t p = 0; p < m.pairs.size(); ++p) {
            bool on_a = false, on_b = false;
            if (m.space[i] >= 0) {
                on_a = m.space[i] == m.pairs[p].space_a;
                on_b = m.space[i] == m.pairs[p].space_b;
            } else if (m.walkable[i] == 0u) {
                for (std::size_t j = 0; j < n; ++j) {
                    if (m.space[j] < 0 || !boxes_meet(records[i].second, records[j].second))
                        continue;
                    on_a = on_a || m.space[j] == m.pairs[p].space_a;
                    on_b = on_b || m.space[j] == m.pairs[p].space_b;
                }
                if (on_a && on_b)
                    on_a = on_b = false;
            }
            if (on_a)
                m.code[i] |= 1u << (2u * p);
            if (on_b)
                m.code[i] |= 1u << (2u * p + 1u);
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        const int id = records[i].first;
        if (id < 0 || id >= kRegionBlocks)
            continue;
        m.own_code[static_cast<std::size_t>(id)].push_back(m.whole_stage[i] != 0u ? 0u : m.code[i]);
        if (m.code[i] != 0u)
            m.coded.push_back(static_cast<std::uint32_t>(i));
    }
    return m;
}

std::uint32_t eye_withholds(const SpaceMap& map, const float p[3]) noexcept {
    if (!map.active)
        return 0u;
    std::uint32_t sides = 0u;
    for (const std::uint32_t i : map.coded)
        if (point_in_box(map.records[i].second, p))
            sides |= map.code[i];
    std::uint32_t out = 0u;
    for (std::size_t q = 0; q < map.pairs.size(); ++q) {
        const std::uint32_t a = 1u << (2u * q), b = 1u << (2u * q + 1u);
        const bool on_a = (sides & a) != 0u, on_b = (sides & b) != 0u;
        if (on_a && !on_b)
            out |= b;
        else if (on_b && !on_a)
            out |= a;
    }
    return out;
}

std::uint32_t block_space_code(const SpaceMap& map, int block, std::uint64_t used) noexcept {
    if (!map.active || block < 0 || block >= kRegionBlocks || used == 0u || (used >> 63) != 0u)
        return 0u;
    const std::vector<std::uint32_t>& own = map.own_code[static_cast<std::size_t>(block)];
    std::uint32_t code = ~0u;
    for (std::size_t i = 0; i < 63u; ++i) {
        if (((used >> i) & 1u) == 0u)
            continue;
        if (i >= own.size())
            return 0u;
        code &= own[i];
    }
    return code;
}

std::uint64_t nearest_own_boxes(const std::vector<Box>& own, const float p[3]) noexcept {
    if (own.empty())
        return 0u;
    float best = std::numeric_limits<float>::infinity();
    std::uint64_t bits = 0u;
    for (std::size_t i = 0; i < own.size(); ++i) {
        const Box& b = own[i];
        float s = 0.0f;
        for (int k = 0; k < 3; ++k) {
            const float d = p[k] < b.lo[k] ? b.lo[k] - p[k] : p[k] > b.hi[k] ? p[k] - b.hi[k] : 0.0f;
            s += d * d;
        }
        const std::uint64_t bit = std::uint64_t{1} << std::min<std::size_t>(i, 63u);
        if (s < best) {
            best = s;
            bits = bit;
        } else if (s == best) {
            bits |= bit;
        }
    }
    return bits;
}

std::string describe_spaces(const SpaceMap& map) {
    std::size_t free_boxes = 0, walkable = 0;
    for (std::size_t i = 0; i < map.records.size(); ++i) {
        if (map.whole_stage[i] != 0u)
            continue;
        if (map.walkable[i] != 0u)
            ++walkable;
        else
            ++free_boxes;
    }
    char head[160];
    std::snprintf(head, sizeof head, "%zu boxes: %zu walkable in %d space(s), %zu free; %zu separating pair(s)",
                  map.records.size(), walkable, map.spaces, free_boxes, map.pairs.size());
    std::string out = head;
    std::string passage;
    for (int b = 0; b < kRegionBlocks; ++b)
        if (map.passage.test(static_cast<std::size_t>(b)))
            passage += (passage.empty() ? "" : ",") + std::to_string(b);
    out += "; passage blocks {" + passage + "}";
    for (const std::string& n : map.notes)
        out += "; " + n;
    return out;
}

}  // namespace far_world
