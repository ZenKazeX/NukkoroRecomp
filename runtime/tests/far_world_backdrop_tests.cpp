// Far World's backdrop rule by geometry (runtime/src/far_world/backdrop_class.h, docs/distance-streaming/backdrop).
//
//   far_world_backdrop_tests <main.dol> <backdrop_layers.tsv>
//
// 1. Unit cases of the rule: the area-weighted median, the backdrop-only block, the 1000-unit line.
// 2. The shipped data: every block archive of every stage folder on the disc next to the DOL (`<dol>/../../files`) is
//    parsed by the world cache's own parser (far_world::parse_block_geometry, the guest's member rule) and classified
//    by far_world::classify_block against the block's own BDT boxes (stgNNNN_dat.one); every `_N_` / `_D_` world found
//    must be in r2-06's census (distance-streaming-re/r2-06-render-backdrop-routes/_scratch/backdrop_layers.tsv, copied
//    to test_data/far_world) with the same class, and every census row must be found. The census was made from the
//    same disc by an independent decoder (Python, the prepared-data plugin read directly).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "assets/archive.h"
#include "assets/bytes.h"
#include "far_world/backdrop_class.h"
#include "far_world/world_cache.h"

namespace fs = std::filesystem;
namespace assets = shadow::assets;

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
bool read_bdt(const fs::path& dat, std::vector<std::pair<int, far_world::Box>>* records) {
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
            far_world::Box box;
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

void unit_cases() {
    using far_world::Box;
    using far_world::LayerClass;
    // Two triangles: a small one inside the box, a large one 2000 units out on x. The large one holds most of the
    // area, so the median is its distance.
    const float positions[] = {0, 0, 0, 1, 0, 0, 0, 0, 1,                       // inside, area 0.5
                               2100, 0, 0, 2130, 0, 0, 2100, 0, 30};            // centroid x 2110, area 450
    const std::uint32_t indices[] = {0, 1, 2, 3, 4, 5};
    const Box box{{-10, -10, -10}, {100, 10, 10}};
    const far_world::LayerTriangles tris{positions, 6, indices, 6};
    const double d = far_world::region_median_distance(tris, &box, 1);
    check(std::fabs(d - 2010.0) < 1e-3, "median = distance of the larger triangle's centroid to the box");
    // Swap the sizes: the inside triangle dominates, the median is 0.
    const float positions2[] = {0, 0, 0, 30, 0, 0, 0, 0, 30, 2100, 0, 0, 2101, 0, 0, 2100, 0, 1};
    const far_world::LayerTriangles tris2{positions2, 6, indices, 6};
    check(far_world::region_median_distance(tris2, &box, 1) == 0.0, "median inside the region is 0");
    check(std::isinf(far_world::region_median_distance(tris2, nullptr, 0)), "no region: +inf");
    // Degenerate (zero-area) triangles carry no weight.
    const float positions3[] = {5000, 0, 0, 5000, 0, 0, 5000, 0, 0, 0, 0, 0, 30, 0, 0, 0, 0, 30};
    const far_world::LayerTriangles tris3{positions3, 6, indices, 6};
    check(far_world::region_median_distance(tris3, &box, 1) == 0.0, "zero-area triangles do not count");

    // The rules on stand-in medians.
    using Present = std::array<bool, far_world::kLayerCount>;
    const auto classify = [](const Present& present, bool coli, std::map<int, double> medians) {
        return far_world::classify_block_layers(present, coli, [medians](int layer) {
            const auto m = medians.find(layer);
            return m != medians.end() ? m->second : 0.0;
        });
    };
    constexpr int kOS = 2, kO = 4, kP = 7;
    Present dg{};
    dg[far_world::kLayerD] = dg[far_world::kLayerG] = true;
    auto c = classify(dg, false, {});
    check(c[far_world::kLayerD] == LayerClass::Backdrop && c[far_world::kLayerG] == LayerClass::Backdrop,
          "rule 1: D + G, no COLI, even inside the region: every layer is backdrop");
    check(c[kO] == LayerClass::Absent, "absent layer");
    c = classify(dg, true, {{far_world::kLayerD, 999.0}, {far_world::kLayerG, 5000.0}});
    check(c[far_world::kLayerD] == LayerClass::LocalDetail && c[far_world::kLayerG] == LayerClass::Scene,
          "with COLI: D at 999 is local; G far but no backdrop D: scene");
    c = classify(dg, true, {{far_world::kLayerD, 1000.0}, {far_world::kLayerG, 5000.0}});
    check(c[far_world::kLayerD] == LayerClass::Backdrop && c[far_world::kLayerG] == LayerClass::Backdrop,
          "rule 2 at exactly 1000; rule 3: the far glow of a backdrop D");
    c = classify(dg, true, {{far_world::kLayerD, 3000.0}, {far_world::kLayerG, 400.0}});
    check(c[far_world::kLayerG] == LayerClass::Scene, "rule 3: a near glow stays scene");
    Present dgop = dg;
    dgop[kO] = dgop[kP] = true;
    c = classify(dgop, false, {{far_world::kLayerD, 9000.0}, {kO, 8000.0}, {kP, 1000.0}});
    check(c[kO] == LayerClass::Backdrop && c[kP] == LayerClass::Backdrop, "rule 1: no COLI and O / P far: backdrop block");
    c = classify(dgop, false, {{far_world::kLayerD, 9000.0}, {far_world::kLayerG, 3000.0}, {kO, 0.0}, {kP, 8000.0}});
    check(c[kO] == LayerClass::Scene && c[kP] == LayerClass::Scene && c[far_world::kLayerD] == LayerClass::Backdrop &&
              c[far_world::kLayerG] == LayerClass::Backdrop,
          "no COLI but O inside its region: D and its glow backdrop, O and P scene");
    Present nos{};
    nos[far_world::kLayerN] = nos[kOS] = true;
    c = classify(nos, false, {{far_world::kLayerN, 0.0}, {kOS, 0.0}});
    check(c[far_world::kLayerN] == LayerClass::LocalDetail && c[kOS] == LayerClass::Scene, "N beside OS: local, OS scene");
    Present g_only{};
    g_only[far_world::kLayerG] = true;
    c = classify(g_only, false, {{far_world::kLayerG, 9000.0}});
    check(c[far_world::kLayerG] == LayerClass::Scene, "a block without N / D is never a backdrop");
    int asked = 0;
    far_world::classify_block_layers(nos, true, [&asked](int) {
        ++asked;
        return 0.0;
    });
    check(asked == 1, "only the N world's median is computed for an N + OS block with COLI");
}

struct Expected {
    std::string cls;
    std::string median;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: far_world_backdrop_tests <main.dol> <backdrop_layers.tsv>\n");
        return 2;
    }
    unit_cases();

    const fs::path files = fs::path(argv[1]).parent_path().parent_path() / "files";
    std::map<std::tuple<std::string, int, std::string>, Expected> expected;
    {
        std::ifstream in(argv[2]);
        std::string line;
        bool header = true;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (header || line.empty()) {
                header = false;
                continue;
            }
            std::vector<std::string> col;
            std::stringstream ss(line);
            std::string cell;
            while (std::getline(ss, cell, '\t'))
                col.push_back(cell);
            if (col.size() < 14u) {
                std::printf("FAIL: census row with %zu columns\n", col.size());
                ++g_failures;
                continue;
            }
            expected[{col[0], std::atoi(col[1].c_str()), col[2]}] = Expected{col[13], col[8]};
        }
    }
    check(expected.size() == 106u, "census has 106 _N_/_D_ worlds");
    if (!fs::is_directory(files)) {
        std::printf("FAIL: no game files at %s\n", files.string().c_str());
        return 1;
    }

    std::map<std::tuple<std::string, int, std::string>, std::string> found;
    std::map<std::tuple<std::string, int, std::string>, double> medians;
    std::map<std::pair<std::string, int>, std::array<far_world::LayerClass, far_world::kLayerCount>> all_classes;
    const std::regex archive_name(R"((stg\d{4})_(\d+)\.one)", std::regex::icase);
    std::vector<fs::path> stage_dirs;
    for (const auto& e : fs::directory_iterator(files))
        if (e.is_directory())
            stage_dirs.push_back(e.path());
    std::sort(stage_dirs.begin(), stage_dirs.end());
    unsigned archives = 0;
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
            continue;  // no landscape blocks (stg6000 has only a _dat.one without a BDT)
        std::sort(blocks.begin(), blocks.end());
        std::vector<std::pair<int, far_world::Box>> records;
        const fs::path dat = dir / (stage + "_dat.one");
        if (!fs::exists(dat) || !read_bdt(dat, &records)) {
            std::printf("FAIL: %s: no readable BDT\n", stage.c_str());
            ++g_failures;
        }
        for (const fs::path& path : blocks) {
            std::smatch m;
            const std::string name = path.filename().string();
            if (!std::regex_match(name, m, archive_name) || m[1].str() != stage)
                continue;
            const int block = std::atoi(m[2].str().c_str());
            std::vector<far_world::Box> boxes;
            for (const auto& [id, box] : records)
                if (id == block)
                    boxes.push_back(box);
            auto bytes = std::make_shared<std::vector<std::uint8_t>>(read_file(path));
            far_world::ArchiveBytes archive;
            archive.data = bytes->data();
            archive.size = bytes->size();
            archive.owner = bytes;
            far_world::BlockGeometry geometry;
            if (!far_world::parse_block_geometry(archive, block, &geometry)) {
                std::printf("FAIL: %s: %s\n", name.c_str(), geometry.error.c_str());
                ++g_failures;
                continue;
            }
            ++archives;
            const auto classes = far_world::classify_block(geometry, boxes);
            all_classes[{stage, block}] = classes;
            if (classes[far_world::kLayerN] == far_world::LayerClass::Absent &&
                classes[far_world::kLayerD] == far_world::LayerClass::Absent)
                for (const far_world::LayerClass c : classes)
                    if (c == far_world::LayerClass::Backdrop) {
                        std::printf("FAIL: %s: a backdrop layer in a block without _N_ / _D_\n", name.c_str());
                        ++g_failures;
                        break;
                    }
            for (const int layer : {far_world::kLayerN, far_world::kLayerD}) {
                const auto l = static_cast<std::size_t>(layer);
                if (classes[l] == far_world::LayerClass::Absent)
                    continue;
                const std::string tag = layer == far_world::kLayerN ? "N" : "D";
                const char* cls = classes[l] == far_world::LayerClass::Backdrop ? "backdrop" : "local";
                found[{stage, block, tag}] = cls;
                const far_world::LayerGeometry& lg = *geometry.layers[l];
                const far_world::LayerTriangles t{lg.mesh.positions.data(), lg.mesh.positions.size() / 3u,
                                                  lg.mesh.indices.data(), lg.mesh.indices.size()};
                medians[{stage, block, tag}] = far_world::region_median_distance(t, boxes.data(), boxes.size());
            }
        }
    }

    unsigned agree = 0, backdrops = 0, locals = 0;
    for (const auto& [key, cls] : found) {
        const auto& [stage, block, tag] = key;
        const double md = medians[key];
        (cls == "backdrop" ? backdrops : locals) += 1;
        const auto e = expected.find(key);
        if (e == expected.end()) {
            std::printf("FAIL: %s block %d %s: %s (median %.0f) is not in the census\n", stage.c_str(), block,
                        tag.c_str(), cls.c_str(), md);
            ++g_failures;
            continue;
        }
        if (e->second.cls != cls) {
            std::printf("FAIL: %s block %d %s: %s (median %.0f), census %s (median %s)\n", stage.c_str(), block,
                        tag.c_str(), cls.c_str(), md, e->second.cls.c_str(), e->second.median.c_str());
            ++g_failures;
            continue;
        }
        ++agree;
        std::printf("  %s %3d %s %-8s median %9.0f (census %s)\n", stage.c_str(), block, tag.c_str(), cls.c_str(), md,
                    e->second.median.c_str());
    }
    for (const auto& [key, e] : expected)
        if (found.count(key) == 0u) {
            std::printf("FAIL: census row %s block %d %s (%s) not found on the disc\n", std::get<0>(key).c_str(),
                        std::get<1>(key), std::get<2>(key).c_str(), e.cls.c_str());
            ++g_failures;
        }
    std::printf("%u archives, %zu _N_/_D_ worlds (%u backdrop, %u local), %u agree with the census of %zu\n", archives,
                found.size(), backdrops, locals, agree, expected.size());
    check(found.size() == 106u && backdrops == 77u && locals == 29u, "106 worlds: 77 backdrop, 29 local");

    // The other layers of the blocks that hold an _N_ / _D_ world (rules 1 and 3 beyond r2-06's census). Expected
    // classes from r2-06's decoded geometry (_scratch/geo.pkl, medians of every layer to the block's own BDT boxes):
    // the collision-less backdrop scenes are backdrop throughout; Westopolis 19's _O_ (median 0) is real land while its
    // _D_ (4598) and _G_ (3519) are its skyline; GUN Fortress 24's _G_ (342) stays scene beside its backdrop _N_ (1086).
    std::printf("other layers of the _N_ / _D_ blocks:\n");
    for (const auto& [key, classes] : all_classes) {
        if (classes[far_world::kLayerN] == far_world::LayerClass::Absent &&
            classes[far_world::kLayerD] == far_world::LayerClass::Absent)
            continue;
        std::string line;
        for (int l = 0; l < far_world::kLayerCount; ++l) {
            const far_world::LayerClass c = classes[static_cast<std::size_t>(l)];
            if (c == far_world::LayerClass::Absent || l == far_world::kLayerN || l == far_world::kLayerD)
                continue;
            line += std::string(" ") + far_world::kLayerTags[l] +
                    (c == far_world::LayerClass::Backdrop ? "backdrop" : "scene");
        }
        std::printf("  %s %3d%s\n", key.first.c_str(), key.second, line.c_str());
    }
    using LC = far_world::LayerClass;
    const auto expect = [&](const char* stage, int block, int layer, LC want) {
        const auto it = all_classes.find({stage, block});
        const bool ok = it != all_classes.end() && it->second[static_cast<std::size_t>(layer)] == want;
        if (!ok) {
            std::printf("FAIL: %s block %d layer %s\n", stage, block, far_world::kLayerTags[layer]);
            ++g_failures;
        }
    };
    const auto expect_all_backdrop = [&](const char* stage, int block) {
        const auto it = all_classes.find({stage, block});
        bool ok = it != all_classes.end();
        for (int l = 0; ok && l < far_world::kLayerCount; ++l) {
            const LC c = it->second[static_cast<std::size_t>(l)];
            ok = c == LC::Absent || c == LC::Backdrop;
        }
        if (!ok) {
            std::printf("FAIL: %s block %d is not backdrop throughout\n", stage, block);
            ++g_failures;
        }
    };
    constexpr int kOS = 2, kO = 4, kAF = 8, kA = 9;
    for (int b = 60; b <= 66; ++b)
        expect_all_backdrop("stg0201", b);
    for (int b = 20; b <= 22; ++b)
        expect_all_backdrop("stg0202", b);
    expect_all_backdrop("stg0500", 20);
    expect_all_backdrop("stg0503", 48);
    expect_all_backdrop("stg0504", 45);
    expect_all_backdrop("stg0603", 2);
    expect_all_backdrop("stg0603", 30);
    expect_all_backdrop("stg0100", 20);
    expect_all_backdrop("stg0100", 23);
    expect("stg0100", 19, kO, LC::Scene);
    expect("stg0100", 19, far_world::kLayerG, LC::Backdrop);
    expect("stg0100", 1, far_world::kLayerG, LC::Backdrop);
    expect("stg0100", 1, kO, LC::Scene);
    expect("stg0100", 1, kOS, LC::Scene);
    expect("stg0100", 18, far_world::kLayerG, LC::Backdrop);
    expect("stg0600", 24, far_world::kLayerG, LC::Scene);
    expect("stg0600", 24, kO, LC::Scene);
    expect("stg0600", 24, kOS, LC::Scene);
    expect("stg0600", 24, kA, LC::Scene);
    expect("stg0600", 6, far_world::kLayerG, LC::Scene);
    expect("stg0600", 6, kAF, LC::Scene);
    expect("stg0210", 1, far_world::kLayerG, LC::Scene);
    expect("stg0300", 40, far_world::kLayerG, LC::Backdrop);
    expect("stg0300", 40, kO, LC::Scene);
    expect("stg0503", 2, kOS, LC::Scene);
    if (g_failures != 0) {
        std::printf("FAILED: %d\n", g_failures);
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
