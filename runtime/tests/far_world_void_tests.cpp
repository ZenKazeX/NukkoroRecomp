// Far World V10a: the black-void classifier of the stage fog zones (runtime/src/far_world/void_zones.h,
// docs/far-world/REGION_VIS.md section 4e; record distance-streaming-re\r4-02-stage-specific-visibility README 7.2-7.4).
//
//   far_world_void_tests <main.dol>
//
// Every stage next to the DOL with a .fog: its 24 entries (the file as the loader reads it), its BDT, every block
// archive parsed by the world cache's own parser and classified (backdrop_class.h); the fogged land (every layer but
// _N_, _D_, _G_, _GL_) as triangle centroids and areas. Each entry is classified (black / no horizon / far plane hides
// nothing) and the verdict table of r4-02 section 7.3 is pinned: void = Mad Matrix 0403 e0, the arenas 0610 / 0611 /
// 0614 / 0617 / 0618 e0, 2P 0800 / 0802 e0; every other fog-on entry is a limit zone, each with r4-02's reason.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include "assets/archive.h"
#include "assets/bytes.h"
#include "far_world/backdrop_class.h"
#include "far_world/region_vis.h"
#include "far_world/void_zones.h"
#include "far_world/stage_scene.h"

namespace fs = std::filesystem;
namespace assets = shadow::assets;
using far_world::Box;

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

std::vector<std::uint8_t> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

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

// r4-02 README section 7.3: the expected verdict of every fog-on entry with areas ("void", else the limit reason).
struct Expected {
    const char* stage;
    unsigned entry;
    const char* verdict;  // "void", "coloured", "horizon", "hides"
};
const Expected kExpected[] = {
    {"stg0100", 0, "coloured"}, {"stg0100", 1, "coloured"}, {"stg0100", 2, "coloured"}, {"stg0100", 3, "coloured"},
    {"stg0200", 0, "hides"},    {"stg0201", 0, "coloured"}, {"stg0201", 1, "horizon"},  {"stg0210", 0, "coloured"},
    {"stg0301", 0, "coloured"}, {"stg0302", 0, "horizon"},  {"stg0400", 0, "coloured"}, {"stg0402", 0, "coloured"},
    {"stg0402", 1, "horizon"},  {"stg0403", 0, "void"},     {"stg0501", 0, "hides"},    {"stg0501", 1, "hides"},
    {"stg0600", 0, "coloured"}, {"stg0600", 1, "coloured"}, {"stg0600", 2, "coloured"}, {"stg0601", 0, "hides"},
    {"stg0601", 1, "horizon"},  {"stg0602", 0, "hides"},    {"stg0602", 2, "hides"},    {"stg0604", 0, "horizon"},
    {"stg0604", 1, "hides"},    {"stg0610", 0, "void"},     {"stg0611", 0, "void"},     {"stg0612", 0, "horizon"},
    {"stg0613", 0, "horizon"},  {"stg0614", 0, "void"},     {"stg0617", 0, "void"},     {"stg0618", 0, "void"},
    {"stg0700", 0, "horizon"},  {"stg0800", 0, "void"},     {"stg0801", 0, "coloured"}, {"stg0802", 0, "void"},
};

const char* verdict_of(const far_world::VoidVerdict& v) {
    if (v.is_void)
        return "void";
    if (!v.black)
        return "coloured";
    if (v.horizon)
        return "horizon";
    return "hides";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: far_world_void_tests <main.dol>\n");
        return 2;
    }
    // Unit cases of the classifier on a hand-made stage: one block of boxes, land inside / beyond a far plane.
    {
        far_world::VoidStage s;
        s.records = {{1, Box{{0, 0, 0}, {1000, 1000, 1000}}}, {2, Box{{0, 0, 0}, {100000, 1000, 100000}}}};
        const float c_near[3] = {500, 500, 500}, c_far[3] = {50000, 500, 500};
        s.centroids.insert(s.centroids.end(), c_near, c_near + 3);
        s.centroids.insert(s.centroids.end(), c_far, c_far + 3);
        s.areas = {99.0f, 1.0f};
        far_world::VoidFogEntry e;
        e.mask[0] = 1u << 1;
        e.on = 1;
        e.far_plane = 30000.0f;
        far_world::VoidVerdict v = far_world::classify_void_entry(e, s);
        check(v.is_void && v.eye_blocks == 1u && std::fabs(v.hidden_max - 0.01f) < 1e-6f,
              "1 % beyond the far plane: void");
        s.areas = {90.0f, 10.0f};
        v = far_world::classify_void_entry(e, s);
        check(!v.is_void && std::string(verdict_of(v)) == "hides", "10 % beyond the far plane from the only block: limit");
        e.r = 1;
        check(std::string(verdict_of(far_world::classify_void_entry(e, s))) == "coloured", "a coloured entry");
        e.r = 0;
        s.areas = {99.0f, 1.0f};
        s.horizon_blocks = {1};
        check(std::string(verdict_of(far_world::classify_void_entry(e, s))) == "horizon", "a horizon layer in the zone");
        s.horizon_blocks.clear();
        e.mask[0] = 1u << 2;  // block 2: a whole-stage box only -> the union of the zone's boxes
        v = far_world::classify_void_entry(e, s);
        check(v.is_void && v.eye_blocks == 0u && v.hidden_max == 0.0f, "whole-stage boxes only: the union, 0");
        e.on = 0;
        check(!far_world::classify_void_entry(e, s).is_void, "fog off: nothing to keep");
    }
    std::printf("unit cases: %d failure(s)\n", g_failures);

    const fs::path files = fs::path(argv[1]).parent_path().parent_path() / "files";
    if (!fs::is_directory(files)) {
        std::printf("FAIL: no game files at %s\n", files.string().c_str());
        return 1;
    }
    std::map<std::pair<std::string, unsigned>, std::string> expected;
    for (const Expected& e : kExpected)
        expected[{e.stage, e.entry}] = e.verdict;
    std::set<std::pair<std::string, unsigned>> seen;
    const std::regex archive_name(R"((stg\d{4})_(\d+)\.one)", std::regex::icase);
    std::vector<fs::path> stage_dirs;
    for (const auto& e : fs::directory_iterator(files))
        if (e.is_directory())
            stage_dirs.push_back(e.path());
    std::sort(stage_dirs.begin(), stage_dirs.end());
    std::printf("stage\tentry\tcolour\tfar\tstart\thorizon\teye_blocks\tbeyond_far_median\tbeyond_far_max\tverdict\treason\n");
    for (const fs::path& dir : stage_dirs) {
        const std::string stage = dir.filename().string();
        const fs::path fog = dir / (stage + ".fog");
        const fs::path dat = dir / (stage + "_dat.one");
        if (!fs::exists(fog) || !fs::exists(dat))
            continue;
        const std::vector<std::uint8_t> fog_bytes = read_file(fog);
        std::array<far_world::VoidFogEntry, far_world::kVoidFogEntries> entries;
        if (!far_world::parse_fog_file(fog_bytes.data(), fog_bytes.size(), &entries)) {
            check(false, stage + ": .fog unreadable");
            continue;
        }
        far_world::VoidStage vs;
        if (!read_bdt(dat, &vs.records)) {
            check(false, stage + ": no BDT");
            continue;
        }
        const far_world::RegionMap map = far_world::build_region_map(vs.records);
        if (far_world::stage_void_census_needed(entries))
            for (const auto& e : fs::directory_iterator(dir)) {
                std::smatch m;
                const std::string name = e.path().filename().string();
                if (!std::regex_match(name, m, archive_name) || m[1].str() != stage)
                    continue;
                const int block = std::atoi(m[2].str().c_str());
                auto bytes = std::make_shared<std::vector<std::uint8_t>>(read_file(e.path()));
                far_world::ArchiveBytes archive;
                archive.data = bytes->data();
                archive.size = bytes->size();
                archive.owner = bytes;
                far_world::BlockGeometry geometry;
                if (!far_world::parse_block_geometry(archive, block, &geometry, nullptr))
                    continue;
                const std::vector<Box>& own = block >= 0 && block < far_world::kRegionBlocks
                                                  ? map.own[static_cast<std::size_t>(block)]
                                                  : std::vector<Box>{};
                const std::size_t before = vs.areas.size();
                far_world::add_void_census(geometry, block, far_world::classify_block(geometry, own), &vs);
                if (std::getenv("FAR_WORLD_VOID_DEBUG") != nullptr && stage == std::getenv("FAR_WORLD_VOID_DEBUG")) {
                    double area = 0.0;
                    for (std::size_t t = before; t < vs.areas.size(); ++t)
                        area += vs.areas[t];
                    std::printf("debug %s block %d: %zu fogged triangles, area %.0f; layers", stage.c_str(), block,
                                vs.areas.size() - before, area);
                    for (int l = 0; l < far_world::kLayerCount; ++l)
                        if (geometry.layers[static_cast<std::size_t>(l)])
                            std::printf(" %s:%zu", far_world::kLayerTags[l],
                                        geometry.layers[static_cast<std::size_t>(l)]->base_index_count / 3u);
                    std::printf("\n");
                }
            }
        const auto verdicts = far_world::classify_void_zones(entries, vs);
        for (unsigned i = 0; i < far_world::kVoidFogEntries; ++i) {
            const far_world::VoidVerdict& v = verdicts[i];
            if (!v.used || !v.fog_on)
                continue;
            const far_world::VoidFogEntry& e = entries[i];
            std::printf("%s\t%u\t%u,%u,%u\t%.0f\t%.0f\t%s\t%u\t%.3f\t%.3f\t%s\t%s\n", stage.c_str(), i, e.r, e.g, e.b,
                        static_cast<double>(e.far_plane), static_cast<double>(e.start), v.horizon ? "yes" : "no",
                        v.eye_blocks, static_cast<double>(v.hidden_median), static_cast<double>(v.hidden_max),
                        v.is_void ? "VOID" : "limit", v.reason.c_str());
            const auto want = expected.find({stage, i});
            seen.insert({stage, i});
            if (want == expected.end()) {
                check(false, stage + " e" + std::to_string(i) + ": a fog-on entry not in r4-02's table 7.3");
                continue;
            }
            check(want->second == verdict_of(v), stage + " e" + std::to_string(i) + ": " + verdict_of(v) +
                                                     ", r4-02 table 7.3 says " + want->second);
        }
    }
    for (const Expected& e : kExpected)
        check(seen.count({e.stage, e.entry}) != 0u,
              std::string(e.stage) + " e" + std::to_string(e.entry) + ": in r4-02's table but not found on the disc");
    std::printf("%s (%d failure(s))\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
