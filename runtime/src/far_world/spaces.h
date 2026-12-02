#pragma once

// Far World region rule V8b, "separate spaces" (docs/far-world/REGION_VIS.md section 4f; record
// distance-streaming-re/r4-01-madmatrix-session README section 2.2, D2 / D3; user decision 2026-12-02: V8b).
//
// The original shows exactly the blocks of its current mask (BuildMask 0x8003A8D4 tests the player's point against the
// BDT boxes with PointInBox 0x8003A578; LandDispManager 0x800471BC draws resident mask blocks). The point moves
// continuously while the player walks, so two areas whose boxes are joined by a chain of meeting boxes are entered one
// from the other through the masks along that chain. A warp hole is different: WarpHole::ManagerTask 0x80129A28 fades to
// black, moves the player to the partner hole (the other enabled WARP_HOLE layout entry with the same link id), waits for
// the block manager to rebuild around the new point and fades in: the mask jumps, no box chain is walked.
//
// "Space" from the stage data only (no stage list, no fitted threshold):
//   * The box graph: every BDT box that is not whole-stage (region_vis.h kStageWideShare; such a box holds every point
//     and joins nothing), edges between boxes that meet (half-open: they share a point, so BuildMask can hold both).
//   * Walkable boxes: a box where collision can hold the point - a `_COLI` triangle of a block touches the part of the
//     box that also lies in one of that block's own boxes (the original's collision is the COLI worlds of the blocks in
//     the mask, 03 section 6, so a block's triangles answer only at points inside its own boxes; closed bounds, exact
//     triangle-box test; a whole-stage box does not count: collision active through it is the same at every point,
//     like Mad Matrix 89's plane under the stage). BuildMask sees the point in a box where no active collision can hold
//     it only while something carries the player through (the circuit rides of ELEC_ENTRANCE, a fall). Such a FREE box
//     is a passage, not a place.
//   * A space is a connected component of the walkable boxes (the box graph without the free boxes).
//   * A warp-hole pair separates two spaces when its two holes lie in walkable boxes of different spaces: the only ways
//     between them are the warp (a teleport, never an edge) and free passages. Pairs whose holes lie in one space (a
//     shortcut inside an area) separate nothing.
//   * A free box that meets walkable boxes of one separated space only belongs to that space (the passage's mouth); one
//     that meets both, or neither, is the portal and belongs to none.
// Mad Matrix (stg0403): the hub and the red tower interior (blocks 97 / 98, the warp-pad box of 69) are two spaces
// joined only by the warp pair cmn #312 / #324 (link 10) and the circuit tube 93-96, whose boxes 94-96 hold no collision
// (the ride's path701 / 702 runs through them). Black Comet's three areas are separate box components joined only by
// their warp pairs. No other stage on the disc has a separating pair (far_world_region_tests' census).
//
// The rule (host draw only): while the eye's point lies in a box of space S (and in no box of a space separated from S),
// a cached block whose geometry belongs to a space separated from S is not drawn; blocks of the current mask, blocks of
// no separated space, and every layer the backdrop rule handles are untouched. A block's geometry belongs to a space when
// every triangle's nearest own BDT box is a box of that space (a block with boxes in two spaces - the warp pad 69 - goes
// by where its triangles are). Codes: bit 2p = side a of separating pair p, bit 2p+1 = side b.
//
// Pure functions and values: no guest memory, no state.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "far_world/region_vis.h"
#include "far_world/types.h"

namespace far_world {

inline constexpr std::uint16_t kWarpHoleClass = 0x001Fu;  // WARP_HOLE (01 range_census.tsv; SetWarpHole 0x8012A9F0)
inline constexpr unsigned kMaxSeparatingPairs = 16u;      // 2 bits each in a 32-bit code (the disc has at most 3)

// One WARP_HOLE layout entry: its link id and position.
struct WarpHole {
    int link = 0;
    float p[3] = {0, 0, 0};
    std::string file;  // "cmn", "nrm", "hrd", "ds1" (reports)
    int index = 0;
};
// The WARP_HOLE entries of a layout file (stgNNNN_{cmn,nrm,hrd,ds1}.dat: "sky2", u32 N, u32 misc size, then N 0x2C
// entries, little-endian: position f32[3] at +0x00, class id u16 at +0x20, link id u8 at +0x22; 01 section 4.1).
void read_warp_holes(const std::uint8_t* data, std::size_t size, const std::string& file, std::vector<WarpHole>* out);
std::string layout_file_path(const std::string& stage, const char* kind);  // "stg0403/stg0403_cmn.dat"
inline constexpr const char* kLayoutKinds[4] = {"cmn", "nrm", "hrd", "ds1"};

// Whether a triangle touches a closed box (separating axis test).
bool triangle_touches_box(const float a[3], const float b[3], const float c[3], const Box& box) noexcept;

struct SpaceMap {
    struct Pair {
        int link = 0;
        int space_a = -1, space_b = -1;  // components
        std::string hole_a, hole_b;      // "cmn#312" (reports)
    };
    bool active = false;                       // at least one separating pair
    std::vector<std::pair<int, Box>> records;  // the BDT in file order
    std::vector<std::uint8_t> whole_stage, walkable;
    std::vector<int> space;                    // per record: its component (-1: whole-stage or free)
    int spaces = 0;                            // components
    std::vector<Pair> pairs;                   // the separating pairs (at most kMaxSeparatingPairs)
    std::vector<std::string> notes;            // every warp link and what it did (reports)
    std::vector<std::uint32_t> code;           // per record: side bits
    std::array<std::vector<std::uint32_t>, kRegionBlocks> own_code;  // per block, its boxes in file order (= RegionMap::own)
    // The records with a non-zero code (the eye test's list).
    std::vector<std::uint32_t> coded;
    // Passage blocks (V8c, REGION_VIS.md 4g): blocks with at least one region box whose region boxes are all free (no
    // active collision can hold the point in any of them) and that have no whole-stage box. The player is in such a
    // block's boxes only while something carries him through; the original shows its land only from those boxes (its
    // mask), so the host never draws it outside the current mask. Only on a stage with region collision (some walkable
    // region box): where all collision acts through a whole-stage box, a free region box can still hold the player.
    BlockSet passage;
};

// Whether the map has anything for the draw: a separating pair (V8b) or a passage block (V8c).
inline bool spaces_in_use(const SpaceMap& map) noexcept { return map.active || map.passage.any(); }

// The stage's spaces: `records` the BDT, `walkable[i]` whether record i touches collision (see box_walkable), `holes`
// every WARP_HOLE of the stage's layout files.
SpaceMap build_space_map(const std::vector<std::pair<int, Box>>& records, const std::vector<std::uint8_t>& walkable,
                         const std::vector<WarpHole>& holes);
// Per record: whether collision can hold a point in it - a triangle of `triangles` (9 floats each; `triangle_blocks`
// its block) touches the part of the record that also lies in one of its own block's region boxes (closed bounds; not
// a whole-stage box). A block's `_COLI` answers only while the block is in the mask (03 section 6), i.e. at points
// inside its own boxes.
std::vector<std::uint8_t> box_walkable(const std::vector<std::pair<int, Box>>& records, const std::vector<float>& triangles,
                                       const std::vector<int>& triangle_blocks);

// The eye: the sides of the boxes holding the mask point, as the bits it withholds (side b's bit for an eye on side a of
// a pair, side a's for side b; nothing for a pair the point is on neither side of).
std::uint32_t eye_withholds(const SpaceMap& map, const float p[3]) noexcept;
// A block's geometry code from its triangles' nearest own boxes (`used`: bit i = own box i is the nearest box of some
// triangle; bit 63 = an own box past 62). 0: the block belongs to no separated space (never withheld).
std::uint32_t block_space_code(const SpaceMap& map, int block, std::uint64_t used) noexcept;
inline bool space_hides(std::uint32_t block_code, std::uint32_t eye) noexcept { return (block_code & eye) != 0u; }

// The nearest own boxes of a point (closed boxes; every box at the smallest distance), as used-bits (bit 63: index > 62).
std::uint64_t nearest_own_boxes(const std::vector<Box>& own, const float p[3]) noexcept;

// One line per pair / note for logs.
std::string describe_spaces(const SpaceMap& map);

}  // namespace far_world
