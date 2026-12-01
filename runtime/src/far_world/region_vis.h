#pragma once

// Far World region visibility: the BDT boxes as an exclusion map (docs/far-world/REGION_VIS.md; the record:
// distance-streaming-re/r3-01-madmatrix-live README sections 2, 6 and 8, rules V1-V4).
//
// The original shows exactly the blocks of its current mask: TBlockManage::BuildMask (0x8003A8D4) tests ONE point,
// player 0's position, against every BDT box (PointInBox 0x8003A578, half-open [min, max) per axis), then applies the
// BlockChange overrides of the last frame (+0x2E8: 1 force in, 2 force out); LandDispManager draws "resident AND in the
// current mask" (0x800471BC). Some stages put two areas into the same space and let the boxes choose which one exists
// (Mad Matrix: the hub's central tower, blocks 55-57, stands where the corridor arena of blocks 62-65 is; the boxes are
// split at y = -100 and z = 12,300). A host that draws "every block the guest does not draw" shows the other area's
// land inside the current one.
//
// The rule, as implemented here (V1/V2):
//   * Two blocks are EXCLUSIVE when no box of one meets a box of the other: no point of the stage has both in its box
//     mask, so the original never shows them together.
//   * A triangle of block B is FOREIGN to block A when its centroid lies in one of A's region boxes, in none of B's own
//     boxes, and A and B are exclusive. Its "foreign set" is every such A (whole-stage boxes are not region evidence:
//     they hold every point and separate nothing).
//   * The eye region is the guest's current mask (player 0's point plus the overrides: the original's own input; the
//     camera does not enter it, see REGION_VIS.md "The eye") without its backdrop-only blocks (backdrop_class.h rule
//     1: such a block's boxes say where its skyline is shown from, not where land is; REGION_VIS.md section 3). A block
//     outside the current mask draws every triangle except those whose foreign set meets the eye region. Decided per
//     eye mask, every pass: the same triangle is far scenery from one region and foreign from another.
// V5 (co-located areas) and V6 (placeless glare) below extend this to whole blocks and to glare.
// What it leaves alone, by construction: geometry inside its own block's boxes (all of it, always); geometry of a block
// whose region meets the eye's (nested or overlapping regions are seen together in the original - a tall tower poking
// out of its own small box into the big open region around it stays); every block of the current mask.
//
// Granularity: one triangle (by its centroid), grouped once per block load into submeshes of equal foreign set, so the
// draw decision is one 168-bit AND per submesh. Pure functions and values: no guest memory, no state.

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "far_world/types.h"

namespace far_world {

inline constexpr int kRegionBlocks = 168;  // TBlockManage's arrays (03 section 9)
using BlockSet = std::bitset<kRegionBlocks>;

// A box spanning at least this share of the stage's BDT extent on both ground axes is whole-stage.
inline constexpr float kStageWideShare = 0.9f;

// PointInBox 0x8003A578: min <= p < max on every axis.
bool point_in_box(const Box& box, const float p[3]) noexcept;
// Two half-open boxes share a point.
bool boxes_meet(const Box& a, const Box& b) noexcept;

struct RegionMap {
    std::array<std::vector<Box>, kRegionBlocks> own;          // every BDT box of each block
    std::vector<std::pair<int, Box>> evidence;                // the region boxes that are not whole-stage, file order
    std::array<BlockSet, kRegionBlocks> exclusive;            // exclusive[b]: blocks never in one box mask with b
    std::array<std::vector<std::uint32_t>, kRegionBlocks> foreign_boxes;  // indices into `evidence` of exclusive[b]
};

// The stage's map from its BDT records (file order {block, box}; ids outside 0..167 are ignored).
RegionMap build_region_map(const std::vector<std::pair<int, Box>>& records);

// The blocks to which a point of block `block`'s geometry is foreign (empty: drawn from every eye region).
BlockSet foreign_regions(const RegionMap& map, int block, const float p[3]);

// Region rule V6, placeless glare. Whether a point lies in no region box of any block (whole-stage boxes do not
// count). A glare world (`_G_`, `_GL_`: the bloom sources of the glare pass) is the light of its block's region; a card
// that stands in no region at all is a light placed for the view from inside its own block (Mad Matrix's hub glow, 54 /
// 55; Final Haunt's 1 / 3 / 20): the host draws such triangles only while their block is in the current mask, like a
// region backdrop. The same holds for a block that is nothing but glare (Mad Matrix 54, the hub's sky glow, whose region
// is the hub's upper space; Digital Circuit 45-48, Central City 29): it is the light of its own region. Other glare
// inside some region stays far scenery under V1.
bool placeless(const RegionMap& map, const float p[3]);

// Region rule V5, co-located areas. Block B and block C are CO-LOCATED when C's area lies inside B's structure and B
// reaches into it: B has scene geometry foreign to C (so the two are exclusive and B intrudes into C's region) and the
// bounds of C's scene geometry lie inside the bounds of B's (both without region backdrops and glare). The designers
// built C's area inside B and let the boxes choose which one exists (Mad Matrix: the corridors inside the hub's outer
// structure 55-59; Air Fleet's areas inside the carrier 1; Cryptic Castle's 9 / 10 / 22 / 33 inside the variant 44).
// While C is an eye region, B does not exist at all - not even its parts outside C's boxes (the hub's underside and
// glow around the corridor tubes); from everywhere else B stays far scenery.
bool colocated(const Box& b_scene, const BlockSet& b_foreign, int c, const Box& c_scene) noexcept;
// Whether box `inner` lies inside box `outer` (closed bounds).
bool box_inside(const Box& inner, const Box& outer) noexcept;

// Equal foreign sets under one small index; index 0 is the empty set (a layer has a few at most).
class RegionGroups {
public:
    RegionGroups() : sets_(1) {}
    std::uint16_t intern(const BlockSet& set);
    const std::vector<BlockSet>& sets() const noexcept { return sets_; }

private:
    std::vector<BlockSet> sets_;
};

// The draw decision for a submesh of a block outside the eye mask: hidden when its foreign set meets the eye mask.
inline bool region_hides(const BlockSet& foreign, const BlockSet& eye_mask) noexcept { return (foreign & eye_mask).any(); }

// ---- Region rule V7, "never nearer than the original" (REGION_VIS.md section 4b; record
// distance-streaming-re/r4-01-madmatrix-session section 2.1) ------------------------------------------------------------
//
// The original shows a triangle of block B only while the mask point (TBlockManage +0x3C when set, else player 0:
// BuildMask 0x8003A8D4) lies in one of B's own BDT boxes. Let d_own(c) be the distance from the triangle's centroid c to
// the nearest of B's boxes (0 inside one). From a mask point nearer to c than d_own(c) the original therefore never shows
// the triangle - B is not in that point's mask. The host follows: while B is outside the current mask, a triangle is
// not drawn when |mask point - c| < d_own(c). Mad Matrix's red tower entrance (block 90's `_O_` panel, d_own 346-423)
// is the case that showed it: a facade the hub sees from its own band and the original removes on approach.
//
// Granularity: at load, triangles with d_own >= kOwnDistanceMin are grouped into "near clusters" by a quantised d_own
// (kNearBucketsPerOctave buckets per doubling) and a spatial cell of the cluster's scale; a cluster keeps the bounds of
// its centroids and its largest d_own. At the draw a cluster is withheld when the mask point is nearer to its centroid
// bounds than that largest d_own: no triangle the rule withholds is ever drawn (|p - c| >= distance(p, bounds)), and a
// triangle withheld with it lies within 1.19 d_own plus the cell diagonal (measured worst 2.28 d_own). The constants
// are one value for every stage (no stage lists, no per-stage tuning).
inline constexpr float kOwnDistanceMin = 1.0f;   // below: on its own box's face (the r4-01 oracle's d >= 1 filter)
inline constexpr int kNearBucketsPerOctave = 4;  // d_own buckets: ratio 2^(1/4) = 1.19
inline constexpr float kNearCellShare = 0.25f;   // a cluster's cell edge: this share of its bucket's lower d_own...
inline constexpr float kNearCellMin = 128.0f;    // ...but at least this many units

// d_own: the distance from p to the nearest box (closed bounds; 0 inside or on one). No boxes: 0 (nothing withheld).
float own_distance(const std::vector<Box>& own, const float p[3]) noexcept;
// The d_own bucket: 0 below kOwnDistanceMin (never withheld), else 1 + floor(kNearBucketsPerOctave * log2(d)).
std::uint32_t near_bucket(float d_own) noexcept;
// The bucket's spatial cell edge.
float near_cell(std::uint32_t bucket) noexcept;

// One near cluster: the bounds of its triangles' centroids and the largest d_own among them. Index 0 of a layer's
// table is the empty cluster (never withheld).
struct NearLimit {
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    float d_own = 0.0f;
};
// Whether the cluster is withheld from mask point p: p is nearer to its centroid bounds than its largest d_own.
inline bool near_hides(const NearLimit& n, const float p[3]) noexcept {
    float s = 0.0f;
    for (int k = 0; k < 3; ++k) {
        const float d = p[k] < n.lo[k] ? n.lo[k] - p[k] : p[k] > n.hi[k] ? p[k] - n.hi[k] : 0.0f;
        s += d * d;
    }
    return s < n.d_own * n.d_own;
}
// Grows `into` by `n` (bounds union, largest d_own): a layer's pre-test, which no cluster passes unless it does.
void near_merge(NearLimit& into, const NearLimit& n) noexcept;

// The draw's cluster test in two levels (speed only; the answer is the per-cluster test's). At load the clusters of a
// layer are grouped by d_own bucket and a coarse cell (kNearGroupCells cluster cells per edge); a group keeps the union
// of its clusters' bounds and their largest d_own, so a group the point is not nearer to than its d_own holds no
// withheld cluster, and its clusters are not tested. `order` lists the cluster indices group by group.
inline constexpr float kNearGroupCells = 8.0f;
struct NearGroup {
    NearLimit limit;
    std::uint32_t first = 0, count = 0;  // into the layer's `order`
};
// Builds the groups of a layer's clusters ([0] is the empty cluster and belongs to no group).
void build_near_groups(const std::vector<NearLimit>& clusters, std::vector<NearGroup>* groups,
                       std::vector<std::uint16_t>* order);
// The withheld clusters from mask point p: hidden[n] = near_hides(clusters[n], p) for every n >= 1 (hidden is resized
// and cleared only when a cluster is withheld); returns whether any is. Equal to testing every cluster (unit test and
// the route oracle).
inline bool near_withheld(const std::vector<NearLimit>& clusters, const std::vector<NearGroup>& groups,
                          const std::vector<std::uint16_t>& order, const float p[3],
                          std::vector<std::uint8_t>* hidden) {
    bool any = false;
    for (const NearGroup& g : groups) {
        if (!near_hides(g.limit, p))
            continue;
        for (std::uint32_t i = g.first; i < g.first + g.count; ++i) {
            const std::uint16_t n = order[i];
            if (!near_hides(clusters[n], p))
                continue;
            if (!any) {
                hidden->assign(clusters.size(), 0u);
                any = true;
            }
            (*hidden)[n] = 1u;
        }
    }
    return any;
}

}  // namespace far_world
