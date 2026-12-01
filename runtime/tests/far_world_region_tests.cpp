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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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
#include "far_world/world_cache.h"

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
                for (std::size_t j = 0; j < lg.mesh.submeshes.size(); ++j) {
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
    std::printf("%s (%d failure(s))\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
