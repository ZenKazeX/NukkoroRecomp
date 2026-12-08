// Far World's region rule (runtime/src/far_world/region_vis.h, docs/far-world/REGION_VIS.md).
//
//   far_world_region_tests <main.dol> [census.tsv]
//
// 1. Unit cases of the rule on hand-made boxes: PointInBox's half-open test, exclusive regions, the Mad Matrix shape
//    (two areas in one space split by their boxes: foreign from the other area, never from its own), nested regions
//    (a tall tower poking out of its small box into the open region around it: never foreign), whole-stage boxes (no
//    region evidence), the per-eye decision, the foreign-set index.
// 2. The shipped data: every block archive of every stage folder next to the DOL (`<dol>/../../files`) is parsed by the
//    world cache's own parser with the stage's region map (stgNNNN_dat.one), as the cache's workers do. Checks:
//    - Mad Matrix (r3-01): every triangle of the hub's outer structure (blocks 55-57, `_OS_`) inside the corridor
//      arena's slab volume is withheld from the arena's eye mask {62, 63, 64, 65, 89} and from no hub eye mask;
//    - Cosmic Fall: the towers 15 / 17 / 24 (`_OS_` beyond their own boxes, inside region 30 that holds them) are not
//      foreign anywhere: legitimate far scenery stays;
//    - every foreign triangle lies outside its own block's boxes and inside a box of every block of its set.
//    The optional census output lists every (stage, block, layer, foreign set) with its triangles and area.
// 3. Rule V7, "never nearer than the original" (REGION_VIS.md section 4b; distance-streaming-re/r4-01 section 3, the
//    route oracle `route_oracle.py` ported): for EVERY layout entry of EVERY stage (stgNNNN_{cmn,nrm,hrd,ds1}.dat, the
//    point raised by 60 units as the oracle does) the original's mask is built (BuildMask without overrides), the host's
//    whole draw decision is applied to every cached block outside that mask (backdrop layers only with their block, V1
//    foreign sets against the eye regions, V5 co-located blocks, V6 placeless glare and light-only blocks, V7 near
//    clusters, exactly as far_world.cpp decides), and every triangle the host would still draw is checked against
//    d_own, recomputed here in double precision from the BDT: no triangle may be drawn from a point nearer than its
//    d_own (zero rows on every stage). Also: Mad Matrix's warp hole cmn #312 withholds all 16 triangles of block 90's
//    `_O_`, no hub point farther than block 90's largest d_own withholds any of it, and Cosmic Fall / Westopolis lose
//    nothing to V7 from 5,000 units and more.
// 4. Rule V8b, "separate spaces" (REGION_VIS.md section 4f, far_world/spaces.h): for every stage the space map from its
//    BDT, its layout files' WARP_HOLE entries and every block's `_COLI` (the world cache's own parser), the separating
//    pairs pinned (Mad Matrix link 10, Black Comet links 1-3, nowhere else), and the census over every layout point:
//    the blocks V8 withholds from that point (FAR_WORLD_V8_CENSUS=<file> writes the rows). Mad Matrix: from the red
//    tower interior the hub is withheld and nothing of the interior, from the hub, the lanes and terminal 3 the interior;
//    Westopolis, Final Haunt, Cosmic Fall, Glyphic Canyon and Sky Troops lose nothing. The V7 oracle above runs with V8
//    in the draw decision (V8 only withholds, so its zero rows hold with it).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "assets/archive.h"
#include "assets/bytes.h"
#include "far_world/backdrop_class.h"
#include "far_world/region_vis.h"
#include "far_world/spaces.h"
#include "far_world/stage_scene.h"

namespace fs = std::filesystem;
namespace assets = shadow::assets;
using far_world::BlockSet;
using far_world::Box;

namespace {

int g_failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

std::vector<std::uint8_t> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The stage's BDT records {block, box} from stgNNNN_dat.one (little-endian on the disc; as tools/far_world's probe).
bool read_bdt(const fs::path& dat, std::vector<std::pair<int, Box>>* records) {
    const std::vector<std::uint8_t> bytes = read_file(dat);
    const assets::ByteView view{bytes.data(), bytes.size()};
    assets::OneArchive one;
    std::string error;
    if (!assets::parse_one_archive(view, &one, &error))
        return false;
    for (const assets::OneMember& m : one.members) {
        if (m.name.find("BDT") == std::string::npos)
            continue;
        std::vector<std::uint8_t> bdt;
        if (!assets::read_one_member(view, one, m, &bdt, &error) || bdt.size() < 0x44u)
            return false;
        const std::uint32_t count = std::min<std::uint32_t>(assets::load_le32(bdt.data() + 0x40), 168u);
        for (std::uint32_t r = 0; r < count && 0x44u + 0x20u * (r + 1u) <= bdt.size(); ++r) {
            const std::uint8_t* p = bdt.data() + 0x44u + 0x20u * r;
            Box box;
            for (int k = 0; k < 3; ++k) {
                box.lo[k] = assets::load_le_float(p + 4 + 4 * k);
                box.hi[k] = assets::load_le_float(p + 0x10 + 4 * k);
            }
            records->push_back({static_cast<int>(assets::load_le32(p)), box});
        }
        return true;
    }
    return false;
}

Box box(float x0, float y0, float z0, float x1, float y1, float z1) { return Box{{x0, y0, z0}, {x1, y1, z1}}; }

BlockSet set_of(std::initializer_list<int> ids) {
    BlockSet s;
    for (const int id : ids)
        s.set(static_cast<std::size_t>(id));
    return s;
}

// The box mask at a point (BuildMask without overrides): every block one of whose boxes holds it.
BlockSet box_mask(const far_world::RegionMap& map, const float p[3]) {
    BlockSet s;
    for (int b = 0; b < far_world::kRegionBlocks; ++b)
        for (const Box& bx : map.own[static_cast<std::size_t>(b)])
            if (far_world::point_in_box(bx, p)) {
                s.set(static_cast<std::size_t>(b));
                break;
            }
    return s;
}

void unit_cases() {
    // PointInBox: min inclusive, max exclusive.
    const Box b = box(0, 0, 0, 10, 10, 10);
    const float on_min[3] = {0, 0, 0}, on_max[3] = {10, 5, 5}, inside[3] = {5, 5, 5};
    check(far_world::point_in_box(b, on_min), "PointInBox: min is inside");
    check(!far_world::point_in_box(b, on_max), "PointInBox: max is outside");
    check(far_world::point_in_box(b, inside), "PointInBox: inside");
    check(!far_world::boxes_meet(b, box(10, 0, 0, 20, 10, 10)), "boxes touching at a face share no point");
    check(far_world::boxes_meet(b, box(9, 9, 9, 20, 20, 20)), "overlapping boxes meet");

    // The Mad Matrix shape (03 bdt_boxes.tsv records 73-88, simplified): hub 55 above y = -100, corridor 62 / 63 below
    // y = -200 in the same x / z, the stage-wide collision block 89.
    const std::vector<std::pair<int, Box>> records = {
        {55, box(-12000, -100, -15000, 12000, 10000, 15000)},
        {55, box(-7350, -10000, -4000, 7350, 0, 12300)},
        {62, box(-700, -10000, 12300, 700, -200, 16000)},
        {63, box(-700, -10000, 14000, 700, -200, 18000)},
        {89, box(-17000, -10000, -25000, 41000, 13000, 25000)},
        // Cosmic Fall shape: an open region 30 around a small tower region 15.
        {30, box(20000, -9000, -9000, 40000, 13000, 9000)},
        {15, box(25000, -1400, -2000, 28000, 3000, 2000)},
    };
    const far_world::RegionMap map = far_world::build_region_map(records);
    check(map.exclusive[55].test(62) && map.exclusive[62].test(55), "hub and corridor are exclusive");
    check(!map.exclusive[62].test(63), "neighbouring corridor blocks are not exclusive");
    check(!map.exclusive[55].test(89) && !map.exclusive[62].test(89), "a whole-stage block is never exclusive");
    check(!map.exclusive[30].test(15), "a nested region is not exclusive with its container");
    bool evidence_89 = false;
    for (const auto& [id, bx] : map.evidence)
        evidence_89 = evidence_89 || id == 89;
    check(!evidence_89, "a whole-stage box is no region evidence");

    // The hub tower's foot in the corridor arena: foreign to 62 and 63.
    const float foot[3] = {0, -1100, 15000};
    const BlockSet f = far_world::foreign_regions(map, 55, foot);
    check(f == set_of({62, 63}), "tower foot is foreign to the corridor blocks holding it");
    const BlockSet arena = box_mask(map, foot);
    check(arena == set_of({62, 63, 89}), "the arena's eye mask");
    check(far_world::region_hides(f, arena), "withheld from the arena's eye mask");
    const float hub_eye[3] = {0, 500, 14000};
    check(!far_world::region_hides(f, box_mask(map, hub_eye)), "drawn from the hub's eye mask");
    // The tower's upper part is in its own region: never foreign.
    const float top[3] = {0, 800, 15000};
    check(far_world::foreign_regions(map, 55, top).none(), "geometry in its own boxes is never foreign");
    // Past the corridor's own boxes (z 18,000+), in the stage-wide box only: no evidence, not foreign.
    const float beyond[3] = {0, -1100, 20000};
    check(far_world::foreign_regions(map, 55, beyond).none(), "only a whole-stage box: not foreign");
    // The corridor's geometry seen from the hub, where it lies under the hub's own lower box (y < 0, z < 12,300).
    const float corridor_under_hub[3] = {0, -1100, 12250};
    check(far_world::foreign_regions(map, 62, corridor_under_hub) == set_of({55}), "the rule is symmetric");
    // The tower poking out of region 15 into the open region 30 around it.
    const float tower_top[3] = {26000, 9000, 0};
    check(far_world::foreign_regions(map, 15, tower_top).none(), "a tower beyond its nested box is never foreign");

    far_world::RegionGroups groups;
    check(groups.intern(BlockSet{}) == 0u, "the empty set is group 0");
    const std::uint16_t g1 = groups.intern(set_of({62, 63}));
    const std::uint16_t g2 = groups.intern(set_of({62}));
    check(g1 == 1u && g2 == 2u && groups.intern(set_of({62, 63})) == g1, "equal sets share an index");
    check(groups.sets().size() == 3u && groups.sets()[0].none(), "the groups table");

    // V5: C's scene inside B's, B foreign to C.
    const Box hub_scene = box(-12000, -2500, -15000, 12000, 8000, 15000);
    const Box arena_scene = box(-400, -2200, 14600, 400, -400, 14990);
    const Box tower_scene = box(25000, -4000, -2000, 28000, 9000, 2000);
    BlockSet hub_foreign = set_of({62, 63});
    check(far_world::box_inside(arena_scene, hub_scene), "box inside");
    check(far_world::colocated(hub_scene, hub_foreign, 62, arena_scene), "V5: the arena inside the hub is co-located");
    check(!far_world::colocated(hub_scene, hub_foreign, 30, arena_scene), "V5: no foreign geometry, not co-located");
    check(!far_world::colocated(tower_scene, set_of({30}), 30, box(20000, -9000, -9000, 40000, 13000, 9000)),
          "V5: an open region around a tower is not inside the tower");
    // V6: placeless points.
    const float nowhere[3] = {50000, 0, 0};
    check(far_world::placeless(map, nowhere), "V6: a point in no region box");
    check(!far_world::placeless(map, foot), "V6: a point in a region box");
    check(far_world::placeless(map, beyond), "V6: a point in the whole-stage box only");

    // V7: d_own, its buckets, the cluster test.
    const std::vector<Box> own = {box(0, 0, 0, 100, 100, 100), box(500, 0, 0, 600, 100, 100)};
    const float in_own[3] = {50, 50, 50}, face[3] = {100, 50, 50}, off[3] = {130, 50, 90}, above[3] = {50, 140, 50};
    check(far_world::own_distance(own, in_own) == 0.0f && far_world::own_distance(own, face) == 0.0f,
          "V7: d_own is 0 inside and on a box");
    check(std::fabs(far_world::own_distance(own, off) - 30.0f) < 1e-4f, "V7: d_own to the nearest box");
    check(std::fabs(far_world::own_distance(own, above) - 40.0f) < 1e-4f, "V7: d_own above a box");
    check(far_world::own_distance({}, off) == 0.0f, "V7: a block without boxes has d_own 0");
    check(far_world::near_bucket(0.5f) == 0u && far_world::near_bucket(1.0f) == 1u, "V7: buckets start at 1 unit");
    bool monotone = true;
    for (float d = 1.0f; d < 20000.0f; d *= 1.07f)
        monotone = monotone && far_world::near_bucket(d * 1.07f) >= far_world::near_bucket(d);
    check(monotone, "V7: buckets grow with d_own");
    check(far_world::near_bucket(400.0f) != far_world::near_bucket(500.0f), "V7: 400 and 500 in different buckets");
    check(far_world::near_cell(far_world::near_bucket(50.0f)) == far_world::kNearCellMin &&
              far_world::near_cell(far_world::near_bucket(4000.0f)) > 800.0f,
          "V7: cells follow the bucket's scale");
    far_world::NearLimit panel;  // block 90's panel (r4-01 2.1): x -80..80, y 190..290, z -11,565; d_own up to 423
    panel.lo[0] = -80, panel.lo[1] = 190, panel.lo[2] = -11565;
    panel.hi[0] = 80, panel.hi[1] = 290, panel.hi[2] = -11565;
    panel.d_own = 423.0f;
    const float warp_312[3] = {0, 205, -11400};   // cmn #312 raised 60
    const float hub_far[3] = {0, 240, -11000};    // 565 units in front of the panel
    check(far_world::near_hides(panel, warp_312), "V7: the panel is withheld at the warp hole");
    check(!far_world::near_hides(panel, hub_far), "V7: the panel is drawn from 565 units");
    const float edge_in[3] = {0, 240, -11565 + 422.5f}, edge_out[3] = {0, 240, -11565 + 423.5f};
    check(far_world::near_hides(panel, edge_in) && !far_world::near_hides(panel, edge_out),
          "V7: the cluster's limit is its largest d_own");
    far_world::NearLimit all;
    far_world::NearLimit small;
    small.lo[0] = small.hi[0] = 5000, small.d_own = 10.0f;
    far_world::near_merge(all, panel);
    far_world::near_merge(all, small);
    check(all.d_own == 423.0f && all.lo[0] == -80.0f && all.hi[0] == 5000.0f, "V7: the layer's union");
    // The grouped test: a grid of clusters of mixed d_own, every point of a coarse lattice, against one by one.
    std::vector<far_world::NearLimit> grid(1);
    for (int i = 0; i < 40; ++i)
        for (int j = 0; j < 40; ++j) {
            far_world::NearLimit n;
            n.lo[0] = 150.0f * i, n.lo[1] = 0.0f, n.lo[2] = 150.0f * j;
            n.hi[0] = n.lo[0] + 100.0f, n.hi[1] = 50.0f, n.hi[2] = n.lo[2] + 100.0f;
            n.d_own = 2.0f + static_cast<float>((i * 7 + j * 13) % 900);
            grid.push_back(n);
        }
    std::vector<far_world::NearGroup> ngroups;
    std::vector<std::uint16_t> order;
    far_world::build_near_groups(grid, &ngroups, &order);
    bool every_once = order.size() == grid.size() - 1u;
    std::vector<int> seen(grid.size(), 0);
    for (const std::uint16_t n : order)
        every_once = every_once && n >= 1u && n < grid.size() && ++seen[n] == 1;
    check(every_once && ngroups.size() > 1u && ngroups.size() < grid.size() - 1u,
          "V7: every cluster in exactly one group, fewer groups than clusters");
    unsigned grouped_mismatch = 0, points_with_hidden = 0;
    std::vector<std::uint8_t> hidden;
    for (float x = -1000.0f; x <= 7000.0f; x += 97.0f)
        for (float z = -1000.0f; z <= 7000.0f; z += 89.0f) {
            const float p[3] = {x, 25.0f, z};
            const bool any_hidden = far_world::near_withheld(grid, ngroups, order, p, &hidden);
            points_with_hidden += any_hidden ? 1u : 0u;
            for (std::size_t n = 1; n < grid.size(); ++n)
                grouped_mismatch += far_world::near_hides(grid[n], p) != (any_hidden && hidden[n] != 0u) ? 1u : 0u;
        }
    check(grouped_mismatch == 0u && points_with_hidden > 0u, "V7: the grouped test equals the one-by-one test");

    // ---- V8b, separate spaces (far_world/spaces.h). The Mad Matrix shape, simplified: a hub (two walkable boxes of
    // blocks 1 / 2), a walkable puzzle room 3 at the hub's edge, a tube of three free boxes 4 / 5 / 6 (no collision), the
    // interior 7 / 8, a warp-pad block 9 with one box at each warp hole, the stage-wide block 89. Warp link 10 joins the
    // hub's hole (inside 9's hub box) to the interior's (inside 9's interior box); link 12 joins two hub holes.
    {
        const std::vector<std::pair<int, Box>> recs = {
            {1, box(-10000, -1000, -10000, 0, 5000, 10000)},       // 0
            {2, box(-100, -1000, -10000, 10000, 5000, 10000)},     // 1
            {3, box(-500, -1000, -12000, 500, 5000, -9900)},       // 2 puzzle room, meets the hub
            {4, box(-500, -1000, -13000, 500, 5000, -11900)},      // 3 tube mouth (free), meets 3
            {5, box(-2000, -1000, -15000, 2000, 5000, -12900)},    // 4 tube (free)
            {6, box(-2000, -1000, -17000, 2000, 5000, -14900)},    // 5 tube end (free), meets 7
            {7, box(-3000, -1000, -22000, 3000, 5000, -16900)},    // 6 interior
            {8, box(-3000, -1000, -22000, 3000, 5000, -18000)},    // 7 interior
            {9, box(-300, -1000, -11500, 300, 5000, -11000)},      // 8 warp pad, hub end (meets 3 / the hub? no: z)
            {9, box(-200, 800, -19300, 200, 5000, -18800)},        // 9 warp pad, interior end
            {89, box(-50000, -10000, -50000, 50000, 10000, 50000)},  // 10 whole stage
        };
        std::vector<std::uint8_t> walk = {1, 1, 1, 0, 0, 0, 1, 1, 1, 1, 1};
        std::vector<far_world::WarpHole> holes(4);
        holes[0].link = 10, holes[0].p[0] = 0, holes[0].p[1] = 145, holes[0].p[2] = -11400, holes[0].file = "cmn",
        holes[0].index = 312;
        holes[1].link = 10, holes[1].p[0] = 0, holes[1].p[1] = 860, holes[1].p[2] = -19280, holes[1].file = "cmn",
        holes[1].index = 324;
        holes[2].link = 12, holes[2].p[0] = -5000, holes[2].p[1] = 0, holes[2].p[2] = 0;
        holes[3].link = 12, holes[3].p[0] = 5000, holes[3].p[1] = 0, holes[3].p[2] = 0;
        const far_world::SpaceMap sm = far_world::build_space_map(recs, walk, holes);
        check(sm.spaces == 2 && sm.pairs.size() == 1u && sm.pairs[0].link == 10, "V8: one separating pair (link 10)");
        check(sm.space[0] == sm.space[1] && sm.space[1] == sm.space[2] && sm.space[2] == sm.space[8] &&
                  sm.space[6] == sm.space[7] && sm.space[7] == sm.space[9] && sm.space[0] != sm.space[6],
              "V8: the hub, the room and the pad's hub box are one space, the interior and its pad box another");
        check(sm.space[3] < 0 && sm.space[4] < 0 && sm.space[5] < 0 && sm.space[10] < 0,
              "V8: free boxes and the whole-stage box are in no space");
        const std::uint32_t a = 1u, b = 2u;
        check(sm.code[3] == a && sm.code[4] == 0u && sm.code[5] == b,
              "V8: the tube's mouth on the hub's side, its middle the portal, its end on the interior's side");
        check(sm.code[10] == 0u, "V8: the whole-stage box has no side");
        check(sm.passage == set_of({4, 5, 6}), "V8c: the blocks whose region boxes are all free are the passage");
        const float hub_eye[3] = {-3000, 100, 2000}, interior_eye[3] = {0, 100, -20000}, tube_eye[3] = {0, 500, -14000};
        const float pad_hub[3] = {0, 145, -11400};
        check(far_world::eye_withholds(sm, hub_eye) == b && far_world::eye_withholds(sm, interior_eye) == a,
              "V8: the hub withholds the interior's side, the interior the hub's");
        check(far_world::eye_withholds(sm, tube_eye) == 0u, "V8: the portal withholds nothing");
        check(far_world::eye_withholds(sm, pad_hub) == b, "V8: the hub's warp hole is on the hub's side");
        // Block codes from the geometry's nearest own boxes: the pad's geometry at the hub end only -> the hub's side.
        check(far_world::block_space_code(sm, 9, 0x1u) == a && far_world::block_space_code(sm, 9, 0x3u) == 0u,
              "V8: a block with boxes in both spaces goes by where its triangles are");
        check(far_world::block_space_code(sm, 7, 0x1u) == b && far_world::block_space_code(sm, 5, 0x1u) == 0u &&
                  far_world::block_space_code(sm, 89, 0x1u) == 0u && far_world::block_space_code(sm, 7, 0u) == 0u,
              "V8: block codes (interior, portal, whole stage, no geometry)");
        check(far_world::space_hides(far_world::block_space_code(sm, 7, 1u), far_world::eye_withholds(sm, hub_eye)) &&
                  !far_world::space_hides(far_world::block_space_code(sm, 1, 1u), far_world::eye_withholds(sm, hub_eye)) &&
                  far_world::space_hides(far_world::block_space_code(sm, 1, 1u), far_world::eye_withholds(sm, interior_eye)),
              "V8: the draw decision");
        // Without collision every box is free: nothing separates (a stage whose warp holes stand in no walkable box).
        const far_world::SpaceMap none = far_world::build_space_map(recs, {}, holes);
        check(!none.active, "V8: no walkable box, no space");
        // A warp shortcut inside one space separates nothing.
        std::vector<far_world::WarpHole> shortcut(holes.begin() + 2, holes.end());
        check(!far_world::build_space_map(recs, walk, shortcut).active, "V8: a shortcut separates nothing");
        // The nearest own boxes.
        const std::vector<Box> own2 = {box(0, 0, 0, 10, 10, 10), box(20, 0, 0, 30, 10, 10)};
        const float near_first[3] = {12, 5, 5}, mid[3] = {15, 5, 5}, in_second[3] = {25, 5, 5};
        check(far_world::nearest_own_boxes(own2, near_first) == 1u && far_world::nearest_own_boxes(own2, mid) == 3u &&
                  far_world::nearest_own_boxes(own2, in_second) == 2u,
              "V8: nearest own boxes (ties keep both)");
        // Triangle against box.
        const Box unit = box(0, 0, 0, 10, 10, 10);
        const float t_in[9] = {1, 1, 1, 2, 1, 1, 1, 2, 1};
        const float t_across[9] = {-100, 5, -100, 100, 5, -100, 0, 5, 100};  // a big floor through the box
        const float t_above[9] = {-100, 11, -100, 100, 11, -100, 0, 11, 100};
        const float t_corner[9] = {11, -5, 5, 25, 5, 5, 11, 5, 15};  // its bounds meet the box, the triangle does not
        check(far_world::triangle_touches_box(t_in, t_in + 3, t_in + 6, unit) &&
                  far_world::triangle_touches_box(t_across, t_across + 3, t_across + 6, unit) &&
                  !far_world::triangle_touches_box(t_above, t_above + 3, t_above + 6, unit),
              "V8: triangle-box overlap");
        (void)t_corner;
        // Walkable: a triangle counts only where its own block's region box holds the point (03 section 6), never
        // through a whole-stage box.
        {
            const std::vector<std::pair<int, Box>> wr = {{1, box(0, 0, 0, 100, 100, 100)},
                                                         {2, box(500, 0, 0, 600, 100, 100)},
                                                         {89, box(-10000, -10000, -10000, 10000, 10000, 10000)}};
            const std::vector<float> floor_in_1 = {10, 50, 10, 90, 50, 10, 50, 50, 90};
            check(far_world::box_walkable(wr, floor_in_1, {1})[0] == 1u, "V8: a block's own collision in its box");
            check(far_world::box_walkable(wr, floor_in_1, {2})[0] == 0u,
                  "V8: another block's collision outside that block's boxes does not answer there");
            check(far_world::box_walkable(wr, floor_in_1, {89})[0] == 0u,
                  "V8: collision active only through a whole-stage box makes no place");
        }
        // A layout file with one WARP_HOLE (class 0x001F, link 10) and one RING.
        std::vector<std::uint8_t> dat(0xC + 2 * 0x2C, 0u);
        std::memcpy(dat.data(), "sky2", 4);
        dat[4] = 2;
        const float pos[3] = {0.0f, 145.0f, -11400.0f};
        std::memcpy(dat.data() + 0xC + 0x2C, pos, sizeof pos);  // little-endian host
        dat[0xC + 0x2C + 0x20] = 0x1F;
        dat[0xC + 0x2C + 0x22] = 10;
        dat[0xC + 0x20] = 0x10;
        std::vector<far_world::WarpHole> read;
        far_world::read_warp_holes(dat.data(), dat.size(), "cmn", &read);
        check(read.size() == 1u && read[0].link == 10 && read[0].index == 1 && read[0].p[2] == -11400.0f,
              "V8: WARP_HOLE entries of a layout file");
    }
}

struct Row {
    std::uint64_t triangles = 0;
    double area = 0.0;
};

double triangle_area(const float* a, const float* b, const float* c) {
    const double e1[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
    const double e2[3] = {double(c[0]) - a[0], double(c[1]) - a[1], double(c[2]) - a[2]};
    const double x = e1[1] * e2[2] - e1[2] * e2[1], y = e1[2] * e2[0] - e1[0] * e2[2], z = e1[0] * e2[1] - e1[1] * e2[0];
    return 0.5 * std::sqrt(x * x + y * y + z * z);
}

std::string set_text(const BlockSet& s) {
    std::string out;
    for (int b = 0; b < far_world::kRegionBlocks; ++b)
        if (s.test(static_cast<std::size_t>(b)))
            out += (out.empty() ? "" : ",") + std::to_string(b);
    return out;
}

// ---- the route oracle (V7) -------------------------------------------------------------------------------------------

// A layout entry's point: stgNNNN_{cmn,nrm,hrd,ds1}.dat ("sky2", u32 N, u32 M, then N 0x2C entries with the position
// first; little-endian; distance-streaming-re/01 section 7.1), raised by `lift` as route_oracle.py does.
struct RoutePoint {
    std::string file;
    int index = 0;
    float p[3] = {0, 0, 0};
};

std::vector<RoutePoint> read_layout_points(const fs::path& dir, const std::string& stage, float lift) {
    std::vector<RoutePoint> out;
    for (const char* kind : {"cmn", "nrm", "hrd", "ds1"}) {
        const std::vector<std::uint8_t> d = read_file(dir / (stage + "_" + kind + ".dat"));
        if (d.size() < 0xCu || std::memcmp(d.data(), "sky2", 4) != 0)
            continue;
        const std::uint32_t n = assets::load_le32(d.data() + 4);
        for (std::uint32_t i = 0; i < n && 0xCu + 0x2Cu * (i + 1u) <= d.size(); ++i) {
            RoutePoint r;
            r.file = kind;
            r.index = static_cast<int>(i);
            for (int k = 0; k < 3; ++k)
                r.p[k] = assets::load_le_float(d.data() + 0xC + 0x2C * i + 4 * k);
            r.p[1] += lift;
            out.push_back(r);
        }
    }
    return out;
}

// d_own recomputed independently (double precision) from the block's boxes: the distance to the nearest closed box.
double own_distance_d(const std::vector<Box>& own, const float c[3]) {
    double best = std::numeric_limits<double>::infinity();
    for (const Box& b : own) {
        double s2 = 0.0;
        for (int k = 0; k < 3; ++k) {
            const double lo = b.lo[k], hi = b.hi[k], v = c[k];
            const double d = v < lo ? lo - v : v > hi ? v - hi : 0.0;
            s2 += d * d;
        }
        best = std::min(best, s2);
    }
    return own.empty() ? 0.0 : std::sqrt(best);
}

double distance_d(const float a[3], const float b[3]) {
    const double x = double(a[0]) - b[0], y = double(a[1]) - b[1], z = double(a[2]) - b[2];
    return std::sqrt(x * x + y * y + z * z);
}

// One cached layer as the draw path sees it: per triangle of the set the draw would use when split (the split set when
// the layer has one, else the plain set) its centroid, foreign group, placeless flag and near cluster.
struct OracleLayer {
    int block = -1;
    int layer = -1;
    far_world::LayerClass cls = far_world::LayerClass::Absent;
    std::vector<BlockSet> groups;
    std::vector<far_world::NearLimit> clusters;
    far_world::NearLimit near_all;
    std::vector<far_world::NearGroup> near_groups;
    std::vector<std::uint16_t> near_order;
    bool has_split = false;
    std::vector<float> centroid;  // 3 per triangle
    std::vector<double> d_own;    // recomputed here
    std::vector<std::uint16_t> group, near_of;
    std::vector<std::uint8_t> placeless;
    double d_max = 0.0;           // the largest recomputed d_own (a prefilter only)
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};  // bounds of the centroids with d_own >= 1
};

OracleLayer oracle_layer(const far_world::LayerGeometry& lg, int block, int layer, far_world::LayerClass cls,
                         const std::vector<Box>& own, unsigned* split_mismatch) {
    OracleLayer o;
    o.block = block;
    o.layer = layer;
    o.cls = cls;
    o.groups = lg.region_groups;
    o.clusters = lg.clusters;
    o.near_all = lg.near_all;
    o.near_groups = lg.near_groups;
    o.near_order = lg.near_order;
    o.has_split = lg.split_first < lg.materials.size();
    // What the draw can show: every plain submesh, or, for one with pieces, its pieces (one per near cluster).
    std::vector<std::size_t> drawn;
    for (std::size_t j = 0; j < lg.split_first; ++j) {
        const far_world::SubmeshMaterial& pm = lg.materials[j];
        if (pm.pieces == 0u) {
            drawn.push_back(j);
            continue;
        }
        std::uint64_t in_pieces = 0;
        for (std::uint32_t k = pm.piece_first; k < pm.piece_first + pm.pieces && k < lg.materials.size(); ++k) {
            drawn.push_back(k);
            in_pieces += lg.mesh.submeshes[k].index_count / 3u;
            if (lg.materials[k].region_group != pm.region_group || lg.materials[k].placeless != pm.placeless)
                ++*split_mismatch;
        }
        if (in_pieces != lg.mesh.submeshes[j].index_count / 3u)
            ++*split_mismatch;  // the pieces hold exactly the plain submesh's triangles
    }
    const float inf = std::numeric_limits<float>::infinity();
    for (int k = 0; k < 3; ++k)
        o.lo[k] = inf, o.hi[k] = -inf;
    for (const std::size_t j : drawn) {
        const auto& sub = lg.mesh.submeshes[j];
        const far_world::SubmeshMaterial& sm = lg.materials[j];
        for (std::uint32_t i = 0; i + 2u < sub.index_count; i += 3u) {
            const std::uint32_t* t = lg.mesh.indices.data() + sub.first_index + i;
            const float* a = lg.mesh.positions.data() + std::size_t{t[0]} * 3u;
            const float* b = lg.mesh.positions.data() + std::size_t{t[1]} * 3u;
            const float* c = lg.mesh.positions.data() + std::size_t{t[2]} * 3u;
            const float ce[3] = {(a[0] + b[0] + c[0]) / 3.0f, (a[1] + b[1] + c[1]) / 3.0f, (a[2] + b[2] + c[2]) / 3.0f};
            const double d = own_distance_d(own, ce);
            o.centroid.insert(o.centroid.end(), ce, ce + 3);
            o.d_own.push_back(d);
            o.group.push_back(sm.region_group);
            o.near_of.push_back(sm.cluster);
            o.placeless.push_back(sm.placeless ? 1 : 0);
            if (d >= far_world::kOwnDistanceMin) {
                o.d_max = std::max(o.d_max, d);
                for (int k = 0; k < 3; ++k) {
                    o.lo[k] = std::min(o.lo[k], ce[k]);
                    o.hi[k] = std::max(o.hi[k], ce[k]);
                }
            }
        }
    }
    return o;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: far_world_region_tests <main.dol> [census.tsv]\n");
        return 2;
    }
    unit_cases();
    std::printf("unit cases: %d failure(s)\n", g_failures);

    const fs::path files = fs::path(argv[1]).parent_path().parent_path() / "files";
    if (!fs::is_directory(files)) {
        std::printf("FAIL: no game files at %s\n", files.string().c_str());
        return 1;
    }
    std::FILE* census = argc >= 3 ? std::fopen(argv[2], "w") : nullptr;
    if (census != nullptr)
        std::fprintf(census, "stage\tblock\tlayer\tclass\tforeign_to\tforeign_to_land\tin_game\ttriangles\tarea\t"
                             "layer_triangles\n");

    const std::regex archive_name(R"((stg\d{4})_(\d+)\.one)", std::regex::icase);
    std::vector<fs::path> stage_dirs;
    for (const auto& e : fs::directory_iterator(files))
        if (e.is_directory())
            stage_dirs.push_back(e.path());
    std::sort(stage_dirs.begin(), stage_dirs.end());
    unsigned archives = 0;
    std::uint64_t foreign_total = 0, triangles_total = 0;
    // Mad Matrix and Cosmic Fall findings.
    std::uint64_t slab_triangles = 0, slab_withheld = 0, slab_hub_withheld = 0;
    std::uint64_t towers_foreign = 0, towers_triangles = 0;
    // V5 / V6.
    std::set<std::pair<int, int>> madmatrix_colocated;
    std::set<std::string> v5_stages;
    std::uint64_t placeless_total = 0;
    unsigned membership_errors = 0;
    // V7 route oracle.
    std::uint64_t oracle_points = 0, oracle_rows = 0, oracle_violations = 0, near_triangles_total = 0;
    std::uint64_t v7_withheld = 0, v7_withheld_beyond = 0;  // withheld by V7; of them farther than their d_own
    double v7_worst_ratio = 0.0;                             // max |p - c| / d_own over the withheld triangles
    std::uint64_t v7_far_withheld = 0;                       // Cosmic Fall / Westopolis: withheld from >= 5,000
    std::uint64_t v7_far_checked = 0;
    unsigned split_mismatch = 0, near_cluster_errors = 0, near_cluster_missing = 0;
    std::uint64_t near_group_mismatch = 0, near_tests_brute = 0, near_tests_grouped = 0;  // near_withheld vs each cluster
    std::uint64_t mm312_withheld = ~std::uint64_t{0}, mm312_total = 0, mm_hub_points = 0, mm_hub_withheld = 0;
    // FAR_WORLD_ORACLE_NO_V7=1 (validation of the oracle itself): V7 ignored and rows limited to 1,500 units, as
    // route_oracle.py lists them for step 16's drawing (r4-01: 2,866 rows); the V7 check then fails by design.
    const bool oracle_no_v7 = std::getenv("FAR_WORLD_ORACLE_NO_V7") != nullptr;
    std::FILE* oracle_out = std::getenv("FAR_WORLD_ORACLE_TSV") != nullptr
                                ? std::fopen(std::getenv("FAR_WORLD_ORACLE_TSV"), "w")
                                : nullptr;
    // V8b census.
    std::FILE* v8_out = std::getenv("FAR_WORLD_V8_CENSUS") != nullptr ? std::fopen(std::getenv("FAR_WORLD_V8_CENSUS"), "w")
                                                                     : nullptr;
    if (v8_out != nullptr)
        std::fprintf(v8_out, "stage\tfile\tindex\tpoint\tmask\tv8_withheld_blocks\tv8_withheld_triangles\n");
    unsigned v8_stages = 0;
    std::map<std::string, std::size_t> v8_pairs;
    std::map<std::string, std::uint64_t> v8_tris;
    std::uint64_t v8_points_total = 0;
    std::map<int, std::uint32_t> mm_code;
    std::size_t mm_pairs = 0;
    std::map<std::string, std::set<int>> mm_v8;
    std::map<std::string, std::string> passage_stages;  // V8c
    BlockSet mm_passage;
    if (oracle_out != nullptr)
        std::fprintf(oracle_out, "stage\tfile\tindex\tpoint\tmask\tblock\tlayer\ttris\tnearest\td_own_at_nearest\n");
    for (const fs::path& dir : stage_dirs) {
        const std::string stage = dir.filename().string();
        std::vector<fs::path> blocks;
        for (const auto& e : fs::directory_iterator(dir)) {
            std::smatch m;
            const std::string name = e.path().filename().string();
            if (std::regex_match(name, m, archive_name) && m[1].str() == stage)
                blocks.push_back(e.path());
        }
        if (blocks.empty())
            continue;
        std::sort(blocks.begin(), blocks.end());
        std::vector<std::pair<int, Box>> records;
        const fs::path dat = dir / (stage + "_dat.one");
        if (!fs::exists(dat) || !read_bdt(dat, &records)) {
            std::printf("FAIL: %s: no readable BDT\n", stage.c_str());
            ++g_failures;
            continue;
        }
        const far_world::RegionMap map = far_world::build_region_map(records);
        std::uint64_t stage_foreign = 0;
        // Census rows of this stage, written once every block's class is known (the eye regions leave out the
        // backdrop-only blocks: region_vis.h).
        struct CensusRow {
            int block;
            int layer;
            far_world::LayerClass cls;
            BlockSet set;
            Row row;
            std::uint64_t layer_triangles;
        };
        std::vector<CensusRow> stage_rows;
        BlockSet backdrop_blocks;
        struct Scene {
            bool has = false;
            Box bounds;
            BlockSet foreign;
        };
        std::map<int, Scene> scenes;
        std::vector<OracleLayer> oracle;
        BlockSet light_only_blocks;
        // V8b: every block's collision triangles (9 floats each) and its geometry's nearest own boxes.
        std::vector<float> coli_triangles;
        std::vector<int> coli_block;  // per collision triangle (FAR_WORLD_V8_DIAG)
        std::map<int, std::uint64_t> own_used;
        for (const fs::path& path : blocks) {
            std::smatch m;
            const std::string name = path.filename().string();
            if (!std::regex_match(name, m, archive_name) || m[1].str() != stage)
                continue;
            const int block = std::atoi(m[2].str().c_str());
            auto bytes = std::make_shared<std::vector<std::uint8_t>>(read_file(path));
            far_world::ArchiveBytes archive;
            archive.data = bytes->data();
            archive.size = bytes->size();
            archive.owner = bytes;
            far_world::BlockGeometry geometry;
            if (!far_world::parse_block_geometry(archive, block, &geometry, &map)) {
                std::printf("FAIL: %s: %s\n", name.c_str(), geometry.error.c_str());
                ++g_failures;
                continue;
            }
            ++archives;
            {
                far_world::BlockCollision coli;
                std::string coli_error;
                if (far_world::parse_block_collision(archive, block, &coli, &coli_error)) {
                    for (std::size_t t = 0; t + 2u < coli.indices.size(); t += 3u) {
                        coli_block.push_back(block);
                        for (int v = 0; v < 3; ++v) {
                            const std::size_t at = std::size_t{coli.indices[t + static_cast<std::size_t>(v)]} * 3u;
                            for (int k = 0; k < 3; ++k)
                                coli_triangles.push_back(at + 2u < coli.positions.size()
                                                             ? coli.positions[at + static_cast<std::size_t>(k)]
                                                             : 0.0f);
                        }
                    }
                } else {
                    std::printf("FAIL: %s: collision: %s\n", name.c_str(), coli_error.c_str());
                    ++g_failures;
                }
            }
            const std::vector<Box>& own = block >= 0 && block < far_world::kRegionBlocks
                                              ? map.own[static_cast<std::size_t>(block)]
                                              : std::vector<Box>{};
            const auto classes = far_world::classify_block(geometry, own);
            bool backdrop_only = false;
            for (const far_world::LayerClass c : classes) {
                if (c == far_world::LayerClass::Backdrop) {
                    backdrop_only = true;
                } else if (c != far_world::LayerClass::Absent) {
                    backdrop_only = false;
                    break;
                }
            }
            if (backdrop_only && block >= 0 && block < far_world::kRegionBlocks)
                backdrop_blocks.set(static_cast<std::size_t>(block));
            // V8b: as stage_scene.cpp integrate_geometry: the non-backdrop layers' nearest own boxes.
            for (int layer = 0; layer < far_world::kLayerCount; ++layer)
                if (geometry.layers[static_cast<std::size_t>(layer)] &&
                    classes[static_cast<std::size_t>(layer)] != far_world::LayerClass::Backdrop)
                    own_used[block] |= geometry.layers[static_cast<std::size_t>(layer)]->own_used;
            {
                // V6's light-only block (stage_scene.cpp integrate_geometry) and the oracle's layers.
                bool any = false, other = false;
                for (int layer = 0; layer < far_world::kLayerCount; ++layer) {
                    if (!geometry.layers[static_cast<std::size_t>(layer)])
                        continue;
                    any = true;
                    other = other || (layer != far_world::kLayerG && layer != far_world::kLayerG + 1);
                }
                if (any && !other && block >= 0 && block < far_world::kRegionBlocks)
                    light_only_blocks.set(static_cast<std::size_t>(block));
                for (int layer = 0; layer < far_world::kLayerCount; ++layer) {
                    const auto l = static_cast<std::size_t>(layer);
                    if (!geometry.layers[l])
                        continue;
                    const far_world::LayerGeometry& lg = *geometry.layers[l];
                    near_triangles_total += lg.near_triangles;
                    // Every cluster's recorded bounds and d_own cover its triangles (the draw test's premise).
                    oracle.push_back(oracle_layer(lg, block, layer, classes[l], own, &split_mismatch));
                    const OracleLayer& o = oracle.back();
                    for (std::size_t t = 0; t < o.d_own.size(); ++t) {
                        const std::uint16_t n = o.near_of[t];
                        const bool should = o.d_own[t] >= double(far_world::kOwnDistanceMin) * 1.001;
                        if (should && n == 0u)
                            ++near_cluster_missing;
                        if (n != 0u) {
                            const far_world::NearLimit& nl = o.clusters[n];
                            const float* ce = o.centroid.data() + 3u * t;
                            bool inside = double(nl.d_own) >= o.d_own[t] * (1.0 - 1e-5) - 1e-3;
                            for (int k = 0; k < 3; ++k)
                                inside = inside && ce[k] >= nl.lo[k] && ce[k] <= nl.hi[k];
                            if (!inside)
                                ++near_cluster_errors;
                        }
                    }
                }
            }
            for (int layer = 0; layer < far_world::kLayerCount; ++layer) {
                const auto l = static_cast<std::size_t>(layer);
                if (!geometry.layers[l])
                    continue;
                const far_world::LayerGeometry& lg = *geometry.layers[l];
                placeless_total += lg.placeless_triangles;
                if (classes[l] == far_world::LayerClass::Scene || classes[l] == far_world::LayerClass::LocalDetail) {
                    Scene& sc = scenes[block];
                    for (std::size_t gi = 1; gi < lg.region_groups.size(); ++gi)
                        sc.foreign |= lg.region_groups[gi];
                    if (layer != far_world::kLayerG && layer != far_world::kLayerG + 1) {
                        if (!sc.has) {
                            sc.bounds = Box{{lg.lo[0], lg.lo[1], lg.lo[2]}, {lg.hi[0], lg.hi[1], lg.hi[2]}};
                            sc.has = true;
                        } else {
                            for (int k = 0; k < 3; ++k) {
                                sc.bounds.lo[k] = std::min(sc.bounds.lo[k], lg.lo[k]);
                                sc.bounds.hi[k] = std::max(sc.bounds.hi[k], lg.hi[k]);
                            }
                        }
                    }
                }
                const float* pos = lg.mesh.positions.data();
                std::map<std::uint16_t, Row> rows;
                std::uint64_t layer_triangles = 0, layer_foreign = 0;
                // The plain submesh set (the V7 split set repeats the same triangles: checked by the oracle below).
                for (std::size_t j = 0; j < lg.split_first; ++j) {
                    const auto& sub = lg.mesh.submeshes[j];
                    const std::uint16_t group = lg.materials[j].region_group;
                    const BlockSet& fs_ = lg.region_groups[group];
                    for (std::uint32_t i = 0; i + 2u < sub.index_count; i += 3u) {
                        const std::uint32_t* t = lg.mesh.indices.data() + sub.first_index + i;
                        const float* a = pos + std::size_t{t[0]} * 3u;
                        const float* b = pos + std::size_t{t[1]} * 3u;
                        const float* c = pos + std::size_t{t[2]} * 3u;
                        const float centroid[3] = {(a[0] + b[0] + c[0]) / 3.0f, (a[1] + b[1] + c[1]) / 3.0f,
                                                   (a[2] + b[2] + c[2]) / 3.0f};
                        ++layer_triangles;
                        // The stored group is the rule's answer for this triangle.
                        if (far_world::foreign_regions(map, block, centroid) != fs_)
                            ++membership_errors;
                        if (group != 0u) {
                            ++layer_foreign;
                            Row& row = rows[group];
                            ++row.triangles;
                            row.area += triangle_area(a, b, c);
                        }
                        if (stage == "stg0403" && layer == 2 && block >= 55 && block <= 57 &&
                            std::fabs(centroid[0]) < 300.0f && centroid[1] > -1500.0f && centroid[1] < -200.0f &&
                            centroid[2] > 14600.0f && centroid[2] < 16400.0f) {
                            ++slab_triangles;
                            const float arena_eye[3] = {-75.0f, -1115.0f, 15666.0f};  // r3-01 section 5
                            const BlockSet arena = box_mask(map, arena_eye);
                            if (arena == set_of({62, 63, 64, 65, 89}) && far_world::region_hides(fs_, arena))
                                ++slab_withheld;
                            // Hub eyes: the box centres of 55-57's boxes above the split.
                            for (const int hb : {55, 56, 57})
                                for (const Box& bx : map.own[static_cast<std::size_t>(hb)]) {
                                    const float e[3] = {0.5f * (bx.lo[0] + bx.hi[0]), std::max(bx.lo[1], 0.0f),
                                                        0.5f * (bx.lo[2] + bx.hi[2])};
                                    const BlockSet hub = box_mask(map, e);
                                    if (!hub.test(static_cast<std::size_t>(block)) && far_world::region_hides(fs_, hub))
                                        ++slab_hub_withheld;
                                }
                        }
                    }
                }
                if (stage == "stg0603" && layer == 2 && (block == 15 || block == 17 || block == 24)) {
                    towers_triangles += layer_triangles;
                    towers_foreign += layer_foreign;
                }
                triangles_total += layer_triangles;
                foreign_total += layer_foreign;
                stage_foreign += layer_foreign;
                for (const auto& [group, row] : rows)
                    stage_rows.push_back({block, layer, classes[l], lg.region_groups[group], row, layer_triangles});
            }
        }
        // In the game: a scene / local layer (a backdrop layer is drawn only with its block in the current mask, where
        // nothing is withheld) whose foreign set holds a block that is not backdrop-only.
        std::uint64_t in_game = 0;
        double in_game_area = 0.0;
        for (const CensusRow& r : stage_rows) {
            const BlockSet land = r.set & ~backdrop_blocks;
            const bool effective = land.any() && r.cls != far_world::LayerClass::Backdrop;
            if (effective) {
                in_game += r.row.triangles;
                in_game_area += r.row.area;
            }
            if (census != nullptr)
                std::fprintf(census, "%s\t%d\t%s\t%s\t%s\t%s\t%d\t%llu\t%.0f\t%llu\n", stage.c_str(), r.block,
                             far_world::kLayerTags[r.layer],
                             r.cls == far_world::LayerClass::Backdrop      ? "backdrop"
                             : r.cls == far_world::LayerClass::LocalDetail ? "local"
                                                                           : "scene",
                             set_text(r.set).c_str(), set_text(land).c_str(), effective ? 1 : 0,
                             static_cast<unsigned long long>(r.row.triangles), r.row.area,
                             static_cast<unsigned long long>(r.layer_triangles));
        }
        // V5 pairs of this stage (C a land region: not backdrop-only).
        std::string pairs;
        for (const auto& [b, sc] : scenes) {
            if (!sc.has)
                continue;
            for (const auto& [c, cs] : scenes) {
                if (c == b || !cs.has || backdrop_blocks.test(static_cast<std::size_t>(c)))
                    continue;
                if (far_world::colocated(sc.bounds, sc.foreign, c, cs.bounds)) {
                    pairs += " " + std::to_string(b) + ">" + std::to_string(c);
                    v5_stages.insert(stage);
                    if (stage == "stg0403")
                        madmatrix_colocated.insert({b, c});
                }
            }
        }
        if (!pairs.empty())
            std::printf("  %s: co-located (V5):%s\n", stage.c_str(), pairs.c_str());

        // ---- V8b: the stage's spaces (as the world cache's Spaces job builds them).
        std::vector<far_world::WarpHole> holes;
        for (const char* kind : far_world::kLayoutKinds) {
            const std::vector<std::uint8_t> d = read_file(dir / (stage + "_" + kind + ".dat"));
            far_world::read_warp_holes(d.data(), d.size(), kind, &holes);
        }
        const far_world::SpaceMap spaces =
            far_world::build_space_map(records, far_world::box_walkable(records, coli_triangles, coli_block), holes);
        if (const char* diag = std::getenv("FAR_WORLD_V8_DIAG"); diag != nullptr && stage == diag) {
            // Diagnostics: per BDT record, the collision triangles that touch it by block and by facing (|n.y| of the
            // unit normal: floor-like > 0.5 up, ceiling-like < -0.5, else wall-like) and their bounds.
            for (std::size_t i = 0; i < records.size(); ++i) {
                std::map<int, std::array<unsigned, 3>> per;
                float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
                for (std::size_t t = 0; t < coli_block.size(); ++t) {
                    const float* q = coli_triangles.data() + 9u * t;
                    if (!far_world::triangle_touches_box(q, q + 3, q + 6, records[i].second))
                        continue;
                    const float e1[3] = {q[3] - q[0], q[4] - q[1], q[5] - q[2]}, e2[3] = {q[6] - q[0], q[7] - q[1], q[8] - q[2]};
                    const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
                    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    const float ny = len > 0.0f ? n[1] / len : 0.0f;
                    ++per[coli_block[t]][ny > 0.5f ? 0 : ny < -0.5f ? 2 : 1];
                    for (int v = 0; v < 3; ++v)
                        for (int k = 0; k < 3; ++k) {
                            lo[k] = std::min(lo[k], q[3 * v + k]);
                            hi[k] = std::max(hi[k], q[3 * v + k]);
                        }
                }
                std::string text;
                for (const auto& [b, c] : per)
                    text += " " + std::to_string(b) + ":" + std::to_string(c[0]) + "/" + std::to_string(c[1]) + "/" +
                            std::to_string(c[2]);
                std::printf("  V8DIAG %s record %zu block %d: walkable %d space %d code %u; touching up/wall/down by block:%s; "
                            "bounds (%.0f,%.0f,%.0f)-(%.0f,%.0f,%.0f)\n",
                            stage.c_str(), i, records[i].first, spaces.walkable[i], spaces.space[i],
                            spaces.code.empty() ? 0u : spaces.code[i], text.c_str(), lo[0], lo[1], lo[2], hi[0], hi[1],
                            hi[2]);
            }
        }
        std::map<int, std::uint32_t> space_code;
        for (const auto& [b, used] : own_used)
            space_code[b] = far_world::block_space_code(spaces, b, used);
        if (!holes.empty() || far_world::spaces_in_use(spaces))
            std::printf("  %s: V8 %s\n", stage.c_str(), far_world::describe_spaces(spaces).c_str());
        if (spaces.active) {
            ++v8_stages;
            v8_pairs[stage] = spaces.pairs.size();
            for (std::size_t q = 0; q < spaces.pairs.size(); ++q) {
                std::string sa, sb;
                for (const auto& [b, code] : space_code) {
                    if ((code >> (2u * q)) & 1u)
                        sa += (sa.empty() ? "" : ",") + std::to_string(b);
                    if ((code >> (2u * q + 1u)) & 1u)
                        sb += (sb.empty() ? "" : ",") + std::to_string(b);
                }
                std::printf("  %s: V8 link %d (%s / %s): side a blocks {%s}, side b blocks {%s}\n", stage.c_str(),
                            spaces.pairs[q].link, spaces.pairs[q].hole_a.c_str(), spaces.pairs[q].hole_b.c_str(),
                            sa.c_str(), sb.c_str());
            }
            if (stage == "stg0403") {
                mm_code = space_code;
                mm_pairs = spaces.pairs.size();
            }
        }
        if (spaces.passage.any())
            passage_stages[stage] = set_text(spaces.passage);
        if (stage == "stg0403")
            mm_passage = spaces.passage;
        std::uint64_t v8_points_stage = 0, v8_tris_stage = 0;
        std::set<int> v8_blocks_stage;

        // ---- V7 route oracle: every layout point of the stage, the host's whole draw decision, d_own per triangle.
        const std::vector<RoutePoint> points = read_layout_points(dir, stage, 60.0f);
        const bool far_stage = stage == "stg0603" || stage == "stg0100";
        std::uint64_t oracle_stage_rows = 0;
        double block90_dmax = 0.0;
        std::vector<const OracleLayer*> block90;
        if (stage == "stg0403")
            for (const OracleLayer& o : oracle)
                if (o.block == 90) {
                    block90.push_back(&o);
                    for (const double d : o.d_own)
                        block90_dmax = std::max(block90_dmax, d);
                }
        for (const RoutePoint& rp : points) {
            ++oracle_points;
            const BlockSet mask = box_mask(map, rp.p);
            const BlockSet eye = mask & ~backdrop_blocks;
            // V5 as far_world_read_guest decides it.
            BlockSet colocated;
            for (const auto& [b, sc] : scenes) {
                if (!sc.has || b < 0 || b >= far_world::kRegionBlocks || mask.test(static_cast<std::size_t>(b)))
                    continue;
                const BlockSet cand = sc.foreign & eye;
                for (std::size_t c = 0; c < cand.size(); ++c) {
                    if (!cand.test(c))
                        continue;
                    const auto found = scenes.find(static_cast<int>(c));
                    if (found != scenes.end() && found->second.has &&
                        far_world::colocated(sc.bounds, sc.foreign, static_cast<int>(c), found->second.bounds)) {
                        colocated.set(static_cast<std::size_t>(b));
                        break;
                    }
                }
            }
            const bool mm312 = stage == "stg0403" && rp.file == "cmn" && rp.index == 312;
            // V8b: the space bits this point withholds; per point the blocks and triangles V8 takes away.
            const std::uint32_t space_eye = far_world::eye_withholds(spaces, rp.p);
            std::set<int> v8_here;
            std::uint64_t v8_tris_here = 0;
            for (const OracleLayer& o : oracle) {
                const auto id = static_cast<std::size_t>(o.block);
                if (o.block < 0 || o.block >= far_world::kRegionBlocks || mask.test(id))
                    continue;  // in the mask: the guest's (or drawn whole), as the original
                if (o.cls == far_world::LayerClass::Backdrop || colocated.test(id))
                    continue;  // backdrop layers only with their block current; V5
                const bool glare_layer = o.layer == far_world::kLayerG || o.layer == far_world::kLayerG + 1;
                {
                    const auto code = space_code.find(o.block);
                    const bool v8b = space_eye != 0u && code != space_code.end() &&
                                     far_world::space_hides(code->second, space_eye);
                    if (v8b || spaces.passage.test(id)) {
                        v8_here.insert(o.block);
                        v8_tris_here += o.d_own.size();
                        continue;  // V8b: the whole layer
                    }
                }
                if (light_only_blocks.test(id) && glare_layer)
                    continue;  // V6: a light-only block outside the mask
                // The draw's two-level cluster test (region_vis.h near_withheld) against every cluster tested alone.
                if (o.has_split) {
                    std::vector<std::uint8_t> grouped;
                    const bool any = far_world::near_withheld(o.clusters, o.near_groups, o.near_order, rp.p, &grouped);
                    bool brute_any = false;
                    for (std::size_t n = 1; n < o.clusters.size(); ++n) {
                        const bool h = far_world::near_hides(o.clusters[n], rp.p);
                        brute_any = brute_any || h;
                        if (h != (any && grouped[n] != 0u))
                            ++near_group_mismatch;
                    }
                    if (any != brute_any)
                        ++near_group_mismatch;
                    near_tests_brute += o.clusters.size() - 1u;
                    near_tests_grouped += o.near_groups.size();
                    for (const far_world::NearGroup& g : o.near_groups)
                        if (far_world::near_hides(g.limit, rp.p))
                            near_tests_grouped += g.count;
                }
                // The prefilter: no triangle of the layer can be nearer than its d_own when p is farther than the
                // largest d_own from the bounds of all its outside-box centroids; the same for the far check.
                double pre = 0.0;
                for (int k = 0; k < 3; ++k) {
                    const double v = rp.p[k], d = v < o.lo[k] ? o.lo[k] - v : v > o.hi[k] ? v - o.hi[k] : 0.0;
                    pre += d * d;
                }
                const bool check_far = far_stage && o.has_split;
                if (o.d_max < far_world::kOwnDistanceMin || (std::sqrt(pre) >= o.d_max && !check_far && !mm312))
                    continue;
                // far_world.cpp: the split set when a cluster is nearer than its d_own, else the plain set.
                bool split = false;
                if (o.has_split && far_world::near_hides(o.near_all, rp.p))
                    for (std::size_t n = 1; n < o.clusters.size() && !split; ++n)
                        split = far_world::near_hides(o.clusters[n], rp.p);
                std::uint64_t tris = 0, withheld_here = 0;
                double nearest = std::numeric_limits<double>::infinity(), d_at = 0.0;
                for (std::size_t t = 0; t < o.d_own.size(); ++t) {
                    const float* ce = o.centroid.data() + 3u * t;
                    if (o.group[t] != 0u && far_world::region_hides(o.groups[o.group[t]], eye))
                        continue;  // V1
                    if (o.placeless[t] != 0u)
                        continue;  // V6
                    const double dist = distance_d(rp.p, ce);
                    const bool v7 = !oracle_no_v7 && split && o.near_of[t] != 0u && far_world::near_hides(o.clusters[o.near_of[t]], rp.p);
                    if (v7) {
                        ++v7_withheld;
                        ++withheld_here;
                        if (dist >= o.d_own[t]) {
                            ++v7_withheld_beyond;
                            v7_worst_ratio = std::max(v7_worst_ratio, dist / o.d_own[t]);
                        }
                        if (far_stage && dist >= 5000.0)
                            ++v7_far_withheld;
                        continue;
                    }
                    if (far_stage && dist >= 5000.0)
                        ++v7_far_checked;
                    if (o.d_own[t] >= far_world::kOwnDistanceMin && dist < o.d_own[t] && (!oracle_no_v7 || dist < 1500.0)) {
                        ++tris;
                        if (dist < nearest)
                            nearest = dist, d_at = o.d_own[t];
                    }
                }
                if (mm312 && o.block == 90 && o.layer == 4) {
                    mm312_withheld = withheld_here;
                    mm312_total = o.d_own.size();
                }
                if (tris != 0u) {
                    ++oracle_stage_rows;
                    oracle_violations += tris;
                    if (oracle_out != nullptr)
                        std::fprintf(oracle_out, "%s\t%s\t%d\t(%.0f,%.0f,%.0f)\t%s\t%d\t%s\t%llu\t%.0f\t%.0f\n",
                                     stage.c_str(), rp.file.c_str(), rp.index, rp.p[0], rp.p[1], rp.p[2],
                                     set_text(mask).c_str(), o.block, far_world::kLayerTags[o.layer],
                                     static_cast<unsigned long long>(tris), nearest, d_at);
                }
            }
            if (!v8_here.empty()) {
                ++v8_points_stage;
                v8_tris_stage += v8_tris_here;
                v8_blocks_stage.insert(v8_here.begin(), v8_here.end());
                std::string list;
                for (const int b : v8_here)
                    list += (list.empty() ? "" : ",") + std::to_string(b);
                if (v8_out != nullptr)
                    std::fprintf(v8_out, "%s\t%s\t%d\t(%.0f,%.0f,%.0f)\t%s\t%s\t%llu\n", stage.c_str(), rp.file.c_str(),
                                 rp.index, rp.p[0], rp.p[1], rp.p[2], set_text(mask).c_str(), list.c_str(),
                                 static_cast<unsigned long long>(v8_tris_here));
            }
            if (stage == "stg0403")
                mm_v8[rp.file + "#" + std::to_string(rp.index)] = v8_here;
            // Mad Matrix hub points: block 90 outside the mask and every centroid of 90 farther than its largest
            // d_own - nothing of block 90 may be withheld by V7 (the host draws it as far scenery).
            if (stage == "stg0403" && !mask.test(90) && !block90.empty()) {
                bool far_from_all = true;
                for (const OracleLayer* o : block90)
                    for (std::size_t t = 0; t < o->d_own.size() && far_from_all; ++t)
                        far_from_all = distance_d(rp.p, o->centroid.data() + 3u * t) > block90_dmax;
                if (far_from_all) {
                    ++mm_hub_points;
                    for (const OracleLayer* o : block90)
                        for (std::size_t n = 1; n < o->clusters.size(); ++n)
                            if (far_world::near_hides(o->clusters[n], rp.p))
                                ++mm_hub_withheld;
                }
            }
        }
        oracle_rows += oracle_stage_rows;
        v8_points_total += v8_points_stage;
        v8_tris[stage] = v8_tris_stage;
        if (!points.empty() && (spaces.active || v8_points_stage != 0u)) {
            std::string list;
            for (const int b : v8_blocks_stage)
                list += (list.empty() ? "" : ",") + std::to_string(b);
            std::printf("  %s: V8 census: %llu of %zu points withhold blocks {%s}, %llu triangle-points\n", stage.c_str(),
                        static_cast<unsigned long long>(v8_points_stage), points.size(), list.c_str(),
                        static_cast<unsigned long long>(v8_tris_stage));
        }
        if (!points.empty())
            std::printf("  %s: V7 oracle %zu points, %llu rows\n", stage.c_str(), points.size(),
                        static_cast<unsigned long long>(oracle_stage_rows));
        if (stage_foreign != 0u)
            std::printf("  %s: %llu foreign triangles, %llu of them withheld in the game (area %.3g)\n", stage.c_str(),
                        static_cast<unsigned long long>(stage_foreign), static_cast<unsigned long long>(in_game),
                        in_game_area);
    }
    if (census != nullptr)
        std::fclose(census);
    std::printf("%u archives, %llu triangles, %llu foreign (%.3f %%)\n", archives,
                static_cast<unsigned long long>(triangles_total), static_cast<unsigned long long>(foreign_total),
                triangles_total ? 100.0 * double(foreign_total) / double(triangles_total) : 0.0);
    std::printf("Mad Matrix slab: %llu triangles of 55-57 _OS_, %llu withheld from the arena, %llu withheld from a hub "
                "eye\n",
                static_cast<unsigned long long>(slab_triangles), static_cast<unsigned long long>(slab_withheld),
                static_cast<unsigned long long>(slab_hub_withheld));
    std::printf("Cosmic Fall towers 15/17/24 _OS_: %llu triangles, %llu foreign\n",
                static_cast<unsigned long long>(towers_triangles), static_cast<unsigned long long>(towers_foreign));
    check(archives > 700u, "the disc's block archives were parsed");
    check(membership_errors == 0u, "every triangle's group is the rule's answer for its centroid");
    check(slab_triangles >= 10u, "the arena volume below the split holds the hub structure's triangles");
    check(slab_withheld == slab_triangles, "the whole slab is withheld from the arena");
    check(slab_hub_withheld == 0u, "nothing of 55-57 is withheld from a hub eye");
    check(towers_triangles > 0u && towers_foreign == 0u, "Cosmic Fall's towers stay far scenery");
    std::printf("V5: %zu stages with co-located areas; V6: %llu placeless glare triangles\n", v5_stages.size(),
                static_cast<unsigned long long>(placeless_total));
    // The hub structure is co-located with the arena of rec-play1 (r3-01) and the rest of the south corridor.
    for (const int hub : {55, 56, 57})
        for (const int arena : {63, 65})
            if (madmatrix_colocated.count({hub, arena}) == 0u)
                std::printf("FAIL: stg0403 %d not co-located with %d\n", hub, arena), ++g_failures;
    check(v5_stages.count("stg0100") == 0u && v5_stages.count("stg0604") == 0u && v5_stages.count("stg0603") == 0u &&
              v5_stages.count("stg0402") == 0u && v5_stages.count("stg0201") == 0u,
          "no co-located areas in Westopolis, Final Haunt, Cosmic Fall, Sky Troops, Glyphic Canyon");
    // V7.
    if (oracle_out != nullptr)
        std::fclose(oracle_out);
    std::printf("V7: %llu triangles in near clusters; route oracle %llu points, %llu rows (%llu triangles drawn nearer "
                "than their d_own); V7 withheld %llu triangle-points, %llu of them from farther than their d_own "
                "(worst %.2f x d_own); Mad Matrix #312: %llu of %llu of block 90 _O_ withheld; %llu hub points beyond "
                "%s, %llu cluster draws of 90 withheld there; Cosmic Fall + Westopolis from >= 5,000: %llu withheld, %llu "
                "drawn\n",
                static_cast<unsigned long long>(near_triangles_total), static_cast<unsigned long long>(oracle_points),
                static_cast<unsigned long long>(oracle_rows), static_cast<unsigned long long>(oracle_violations),
                static_cast<unsigned long long>(v7_withheld), static_cast<unsigned long long>(v7_withheld_beyond),
                v7_worst_ratio, static_cast<unsigned long long>(mm312_withheld),
                static_cast<unsigned long long>(mm312_total), static_cast<unsigned long long>(mm_hub_points),
                "block 90's largest d_own", static_cast<unsigned long long>(mm_hub_withheld),
                static_cast<unsigned long long>(v7_far_withheld), static_cast<unsigned long long>(v7_far_checked));
    check(oracle_points > 20000u, "the layout entries of every stage were read");
    check(split_mismatch == 0u, "V7: the pieces of a plain submesh hold exactly its triangles, with its group and flags");
    std::printf("V7 cluster checks: %u triangles with d_own >= 1 outside a cluster, %u outside their cluster's limits\n",
                near_cluster_missing, near_cluster_errors);
    check(near_cluster_missing == 0u, "V7: every triangle with d_own >= 1 is in a cluster");
    check(near_cluster_errors == 0u, "V7: every triangle with d_own >= 1 is in a cluster whose bounds and d_own cover it");
    std::printf("V7 grouped cluster test: %llu mismatches; %llu cluster tests one by one, %llu with the groups\n",
                static_cast<unsigned long long>(near_group_mismatch), static_cast<unsigned long long>(near_tests_brute),
                static_cast<unsigned long long>(near_tests_grouped));
    check(near_group_mismatch == 0u, "V7: the grouped cluster test withholds exactly the clusters tested one by one");
    check(oracle_rows == 0u, "V7 route oracle: no triangle drawn nearer than its d_own, on every stage");
    check(mm312_total == 16u && mm312_withheld == 16u, "V7: Mad Matrix #312 withholds all 16 triangles of block 90 _O_");
    check(mm_hub_points > 0u && mm_hub_withheld == 0u, "V7: no hub point beyond 90's d_own withholds any of block 90");
    check(v7_far_checked > 0u && v7_far_withheld == 0u, "V7: Cosmic Fall and Westopolis lose nothing from 5,000 units");
    // V8b.
    if (v8_out != nullptr)
        std::fclose(v8_out);
    std::string pair_list;
    for (const auto& [st, n] : v8_pairs)
        pair_list += " " + st + ":" + std::to_string(n);
    std::printf("V8: %u stage(s) with separating warp pairs:%s; %llu layout points withhold another space\n", v8_stages,
                pair_list.c_str(), static_cast<unsigned long long>(v8_points_total));
    check(v8_pairs.size() == 2u && v8_pairs.count("stg0403") == 1u && v8_pairs["stg0403"] == 1u &&
              v8_pairs.count("stg0601") == 1u && v8_pairs["stg0601"] == 3u,
          "V8: separating pairs on Mad Matrix (link 10) and Black Comet (links 1-3) only");
    for (const char* st : {"stg0100", "stg0604", "stg0603", "stg0201", "stg0402"}) {
        const auto found = v8_tris.find(st);
        if (found == v8_tris.end() || found->second != 0u)
            std::printf("FAIL: V8 withholds on %s (or the stage is missing)\n", st), ++g_failures;
    }
    // Mad Matrix: the sides of link 10 (a = the hub's hole #312, b = the interior's #324).
    {
        const auto code = [&](int b) {
            const auto f = mm_code.find(b);
            return f != mm_code.end() ? f->second : 0u;
        };
        bool hub_a = true;
        for (int b = 1; b <= 35; ++b)
            hub_a = hub_a && (code(b) == 0u || code(b) == 1u);
        for (const int b : {55, 56, 57, 58, 59, 69, 90, 91})
            hub_a = hub_a && code(b) == 1u;
        check(mm_pairs == 1u && hub_a, "V8: Mad Matrix hub blocks (and the warp pad 69 by its geometry) on the hub's side");
        check(code(97) == 2u && code(98) == 2u, "V8: Mad Matrix 97 / 98 on the interior's side");
        check(code(95) == 0u, "V8: Mad Matrix tube block 95 is the portal (no side)");
        const auto withheld = [&](const char* point) {
            const auto f = mm_v8.find(point);
            return f != mm_v8.end() ? f->second : std::set<int>{};
        };
        const std::set<int> at324 = withheld("cmn#324"), at68 = withheld("cmn#68"), at312 = withheld("cmn#312"),
                            at67 = withheld("cmn#67");
        // (Changed deliberately by V8c: the tube 95 / 96 is a passage and is withheld from the interior too.)
        check(at324.count(55) == 1u && at324.count(57) == 1u && at324.count(97) == 0u && at324.count(98) == 0u &&
                  at324.count(96) == 1u && at324.count(95) == 1u,
              "V8: from the interior's warp hole the hub and the tube (V8c) are withheld, the interior is not");
        check(at68.count(55) == 1u && at68.count(97) == 0u, "V8: from terminal 4 (interior) the hub is withheld");
        check(at312.count(97) == 1u && at312.count(98) == 1u && at312.count(55) == 0u,
              "V8: from the red tower entrance the interior is withheld, the hub is not");
        check(at67.count(97) == 1u && at67.count(98) == 1u, "V8: from terminal 3's room the interior is withheld");
        // V8c: the tube 94-96 is a passage (no active collision in any of its boxes); from the goal it is not drawn,
        // from its own boxes it is the guest's (in the mask).
        check(mm_passage.test(94) && mm_passage.test(95) && mm_passage.test(96) && !mm_passage.test(97) &&
                  !mm_passage.test(93),
              "V8c: Mad Matrix's tube blocks 94-96 are passage blocks");
        const std::set<int> at88 = withheld("nrm#88");
        check(at88.count(95) == 1u && at88.count(96) == 1u && at88.count(97) == 0u,
              "V8c: from the goal (nrm #88) the tube 95 / 96 is withheld, the interior is not");
    }
    {
        std::string list;
        for (const auto& [st, blocks] : passage_stages)
            list += " " + st + ":{" + blocks + "}";
        std::printf("V8c: passage blocks:%s\n", list.c_str());
        // Only Mad Matrix (and Black Comet's V8b) withhold anything at a layout point; every other stage keeps its view.
        for (const auto& [st, tris] : v8_tris)
            if (tris != 0u && st != "stg0403" && st != "stg0601")
                std::printf("FAIL: V8 / V8c withhold %llu triangle-points on %s\n", static_cast<unsigned long long>(tris),
                            st.c_str()), ++g_failures;
    }
    std::printf("%s (%d failure(s))\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
