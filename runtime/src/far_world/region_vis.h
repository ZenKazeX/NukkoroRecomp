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
//     1: such a block's boxes say where its skyline is shown from, not where land is - Glyphic Canyon 60-66 select the
//     canyon's skyline per area and are exclusive with terrain blocks they stand in for; REGION_VIS.md section 3). A block outside the current mask draws
//     every triangle except those whose foreign set meets the eye region. Decided per eye mask, every pass: the same triangle is far scenery from one region and
//     foreign from another.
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

}  // namespace far_world
