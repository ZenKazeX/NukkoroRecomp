// Far World FW-T1: texture-pattern (flip-book) animation of the cached land (runtime/src/far_world/patterns.h,
// docs/far-world/REGION_VIS.md section 4c).
//
//   far_world_pattern_tests <main.dol>
//
// 1. Unit cases: FrameAt 0x8004F0FC's key choice (the local time t - period x (int)(t / period), the last key whose
//    start <= local, -1 before the first), the frame an entry shows (the material's own texture until a key other than
//    key 0 has been applied in the first cycle; before the first key of a later cycle the previous cycle's last key),
//    0x8004FC8C's matching (materials in order, ADBs in list order, case-sensitive names, at most 31 pairs per world,
//    the last listed pair of a material wins), "%s.%d" frame names.
// 2. The shipped data: for every stage next to the DOL, the stage's ADB members (stgNNNN_dat.one, little-endian on the
//    disc, swapped as 0x8004FEE0 swaps them) and its texCM dictionary; every block archive is parsed by the world
//    cache's own parser and each layer's world materials are matched as the guest matches them. Checks: Mad Matrix's
//    data streams (s0403_knp1..4) are matched on its glare layers, and every matched ADB's frames are in the stage's
//    texCM (so the cache can draw every frame); a per-stage table of matched materials is printed.

#include <algorithm>
#include <cmath>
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
#include "far_world/patterns.h"
#include "far_world/stage_scene.h"

namespace fs = std::filesystem;
namespace assets = shadow::assets;
using far_world::PatternAdb;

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

std::string upper(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

PatternAdb adb(const char* name, const char* base, std::int32_t period, std::vector<std::int32_t> starts,
               std::vector<std::int32_t> frames) {
    PatternAdb a;
    a.name = name;
    a.base = base;
    a.period = period;
    a.starts = std::move(starts);
    a.frames = std::move(frames);
    return a;
}

void unit_cases() {
    const PatternAdb a = adb("s0403_knp1.1", "s0403_knp1", 32, {0, 8, 16, 24}, {1, 2, 3, 4});
    check(far_world::pattern_key(a, 0.0f) == 0 && far_world::pattern_key(a, 7.99f) == 0, "key 0 from its start");
    check(far_world::pattern_key(a, 8.0f) == 1 && far_world::pattern_key(a, 31.9f) == 3, "keys by their starts");
    check(far_world::pattern_key(a, 32.0f) == 0 && far_world::pattern_key(a, 40.0f) == 1, "the period wraps");
    check(far_world::pattern_key(a, 32.0f * 1000.0f + 17.0f) == 2, "a long-running clock");
    const PatternAdb late = adb("x.1", "x", 32, {4, 12}, {1, 2});
    check(far_world::pattern_key(late, 2.0f) == -1, "before the first key: none");
    const PatternAdb zero = adb("z.1", "z", 0, {0, 8}, {1, 2});
    check(far_world::pattern_key(zero, 5.0f) == 0 && far_world::pattern_key(zero, 500.0f) == 1,
          "period 0: fctiwz saturates, the product is 0, local = t (no wrap)");
    // The float rule: fdivs, fctiwz toward zero, the product converted back (32 x 3 = 96 exactly).
    check(far_world::pattern_key(a, 95.99999f) == 3 && far_world::pattern_key(a, 96.0f) == 0, "the float rule");
    // What an entry shows.
    check(far_world::pattern_shown_key(a, 3.0f) == -1, "first cycle, key 0: the material's own texture");
    check(far_world::pattern_shown_key(a, 9.0f) == 1, "first cycle, key 1 applied");
    check(far_world::pattern_shown_key(a, 33.0f) == 0, "a later cycle's key 0 is applied");
    check(far_world::pattern_shown_key(late, 2.0f) == -1, "first cycle before the first key: own texture");
    check(far_world::pattern_shown_key(late, 34.0f) == 1, "later cycle before the first key: the last key stays");
    check(far_world::pattern_shown_key(zero, 5.0f) == -1 && far_world::pattern_shown_key(zero, 50.0f) == 1,
          "period 0: own texture before key 1, then key 1 for good");
    const PatternAdb single = adb("o.1", "o", 16, {0}, {1});
    check(far_world::pattern_shown_key(single, 100.0f) == -1, "one key: never applied, the own texture");
    const PatternAdb beyond = adb("b.1", "b", 16, {2, 8, 20}, {1, 2, 3});
    check(far_world::pattern_shown_key(beyond, 17.0f) == 1, "a key starting beyond the period is never the last reached");
    check(far_world::pattern_frame_name(a, 2) == "s0403_knp1.3" && far_world::pattern_frame_name(a, 9).empty(),
          "frame names \"%s.%d\"");
    // Matching (0x8004FC8C).
    const std::vector<PatternAdb> list = {adb("a.1", "a", 8, {0}, {1}), adb("b.1", "b", 8, {0}, {1}),
                                          adb("a.1", "a", 16, {0}, {1})};
    const std::vector<int> m = far_world::match_world_patterns({"a.1", "", "b.1", "a.1", "A.1", "c.1"}, list);
    check(m.size() == 6u && m[0] == 2 && m[1] == -1 && m[2] == 1 && m[3] == 2 && m[4] == -1 && m[5] == -1,
          "materials in order, ADBs in list order, the last pair wins, names case-sensitive");
    std::vector<std::string> many(40, "b.1");
    const std::vector<int> capped = far_world::match_world_patterns(many, list);
    check(std::count(capped.begin(), capped.end(), 1) == 31 && capped[30] == 1 && capped[31] == -1,
          "at most 31 pairs per world");
    // Two ADBs on one name: 15 materials take 30 pairs, the 16th gets only its first (the 31st pair).
    std::vector<std::string> pairs(16, "a.1");
    const std::vector<int> two = far_world::match_world_patterns(pairs, list);
    check(two[14] == 2 && two[15] == 0, "the cap counts pairs, not materials");
}

// The stage's ADB members (disc order) as 0x8004FEE0 leaves them: little-endian words swapped.
std::vector<PatternAdb> read_adbs(const fs::path& dat) {
    std::vector<PatternAdb> out;
    const std::vector<std::uint8_t> bytes = read_file(dat);
    const assets::ByteView view{bytes.data(), bytes.size()};
    assets::OneArchive one;
    std::string error;
    if (!assets::parse_one_archive(view, &one, &error))
        return out;
    for (const assets::OneMember& member : one.members) {
        if (upper(member.name).find(".ADB") == std::string::npos)
            continue;
        std::vector<std::uint8_t> b;
        if (!assets::read_one_member(view, one, member, &b, &error) || b.size() < 0x4Cu)
            continue;
        PatternAdb a;
        a.period = static_cast<std::int32_t>(assets::load_le32(b.data()));
        a.name.assign(reinterpret_cast<const char*>(b.data() + 4), strnlen(reinterpret_cast<const char*>(b.data() + 4), 0x20));
        a.base.assign(reinterpret_cast<const char*>(b.data() + 0x24),
                      strnlen(reinterpret_cast<const char*>(b.data() + 0x24), 0x20));
        const std::uint32_t keys = assets::load_le32(b.data() + 0x48);
        for (std::uint32_t k = 0; k < keys && 0x4Cu + 8u * (k + 1u) <= b.size(); ++k) {
            a.starts.push_back(static_cast<std::int32_t>(assets::load_le32(b.data() + 0x4C + 8 * k)));
            a.frames.push_back(static_cast<std::int32_t>(assets::load_le32(b.data() + 0x50 + 8 * k)));
        }
        out.push_back(std::move(a));
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: far_world_pattern_tests <main.dol>\n");
        return 2;
    }
    unit_cases();
    std::printf("unit cases: %d failure(s)\n", g_failures);
    const fs::path files = fs::path(argv[1]).parent_path().parent_path() / "files";
    if (!fs::is_directory(files)) {
        std::printf("FAIL: no game files at %s\n", files.string().c_str());
        return 1;
    }
    const std::regex archive_name(R"((stg\d{4})_(\d+)\.one)", std::regex::icase);
    std::vector<fs::path> stage_dirs;
    for (const auto& e : fs::directory_iterator(files))
        if (e.is_directory())
            stage_dirs.push_back(e.path());
    std::sort(stage_dirs.begin(), stage_dirs.end());
    unsigned stages_with_patterns = 0, frames_missing = 0, capped_worlds = 0;
    std::uint64_t matched_total = 0;
    unsigned mm_matched = 0, mm_not_glare = 0, mm_not_knp = 0;
    for (const fs::path& dir : stage_dirs) {
        const std::string stage = dir.filename().string();
        const fs::path dat = dir / (stage + "_dat.one");
        if (!fs::exists(dat))
            continue;
        const std::vector<PatternAdb> adbs = read_adbs(dat);
        if (adbs.empty())
            continue;
        // The stage's texCM dictionary: upper-case name -> the dictionary's spelling.
        std::map<std::string, std::string> dictionary;
        const fs::path texcm = dir / (stage + "_texCM.one");
        if (fs::exists(texcm)) {
            auto bytes = std::make_shared<std::vector<std::uint8_t>>(read_file(texcm));
            far_world::ArchiveBytes archive;
            archive.data = bytes->data();
            archive.size = bytes->size();
            archive.owner = bytes;
            far_world::TextureSet set;
            if (far_world::parse_texture_set(archive, &set))
                for (const assets::TextureRecord& r : set.records)
                    dictionary.emplace(upper(r.name), r.name);
        }
        std::set<int> used;
        unsigned matched = 0;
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
            for (int layer = 0; layer < far_world::kLayerCount; ++layer) {
                const auto& lg = geometry.layers[static_cast<std::size_t>(layer)];
                if (!lg)
                    continue;
                std::vector<std::string> names;
                for (const std::string& t : lg->world_textures) {
                    const auto found = dictionary.find(upper(t));
                    names.push_back(t.empty() ? t : found != dictionary.end() ? found->second : t);
                }
                const std::vector<int> match = far_world::match_world_patterns(names, adbs);
                unsigned pairs = 0;
                for (std::size_t w = 0; w < names.size(); ++w)
                    for (const PatternAdb& a : adbs)
                        pairs += !names[w].empty() && names[w] == a.name ? 1u : 0u;
                capped_worlds += pairs > far_world::kPatternPairsPerWorld ? 1u : 0u;
                // Count the submeshes of the plain set that draw a matched material (what the cache animates).
                for (std::size_t j = 0; j < lg->split_first && j < lg->materials.size(); ++j) {
                    const std::uint32_t wm = lg->materials[j].world_material;
                    if (wm >= match.size() || match[wm] < 0)
                        continue;
                    ++matched;
                    used.insert(match[wm]);
                    if (stage == "stg0403") {
                        ++mm_matched;
                        mm_not_glare += layer == far_world::kLayerG || layer == far_world::kLayerG + 1 ? 0u : 1u;
                        mm_not_knp += names[wm].rfind("s0403_knp", 0) == 0 ? 0u : 1u;
                    }
                }
            }
        }
        unsigned missing = 0;
        for (const int i : used) {
            const PatternAdb& a = adbs[static_cast<std::size_t>(i)];
            for (std::size_t k = 0; k < a.frames.size(); ++k)
                missing += dictionary.count(upper(far_world::pattern_frame_name(a, static_cast<std::int32_t>(k)))) ? 0u : 1u;
        }
        frames_missing += missing;
        matched_total += matched;
        if (matched != 0u) {
            ++stages_with_patterns;
            std::printf("  %s: %zu ADBs, %zu used by land, %u cached submeshes on a pattern, %u frame textures not in "
                        "texCM\n",
                        stage.c_str(), adbs.size(), used.size(), matched, missing);
        }
    }
    std::printf("%u stages with land patterns, %llu cached submeshes on a pattern; %u worlds over the 31-pair limit; "
                "Mad Matrix: %u submeshes (%u not on a glare layer, %u not s0403_knp*)\n",
                stages_with_patterns, static_cast<unsigned long long>(matched_total), capped_worlds, mm_matched,
                mm_not_glare, mm_not_knp);
    check(stages_with_patterns >= 10u, "land patterns on the stages of the census (r4-02 E3)");
    check(mm_matched > 0u && mm_not_glare == 0u && mm_not_knp == 0u,
          "Mad Matrix: the data streams s0403_knp1..4 on the glare layers");
    check(frames_missing == 0u, "every frame of a land pattern is in its stage's texCM");
    std::printf("%s (%d failure(s))\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
