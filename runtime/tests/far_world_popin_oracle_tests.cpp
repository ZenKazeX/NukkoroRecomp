// Far World pop-in oracle (docs/far-world/POPIN_ORACLE.md): for every placed object of every stage, from the disc's own
// data, the distance at which the object first exists (its class's rule: the original 100 x range, a far class's
// props_scale x range, or a Land class's host horizon) against the distance at which the land around it is first
// visible with Far World (the host horizon, far_world/far_render.h horizon_of: the farthest corner of the stage's BDT
// extent from the eye). A placement pops in when, from some eye point, its land is drawn and the object is not.
//
// Eye points: every layout entry of the stage (stgNNNN_{cmn,nrm,hrd,ds1}.dat), raised by 60 units (the route oracle's
// convention, far_world_region_tests). Not modelled: occlusion (walls between eye and object: the gap is an upper
// bound), the region rules V5 / V3 (they hide land and a Land entity alike, far_world_hook::point_land_shown), the
// world cache's streaming budget. Entries without the enabled bit at load (made enabled later by an event or a link
// switch) are counted apart: their appearance is the game's own event.
//
// The class table (docs/far-world/popin_classes.tsv, tools/far_world/popin_classes.ps1): class id, name, draws, verdict
// (far / original / unproven / none), evidence. The rule of each class comes from the entity layer itself
// (far_world::far_range_rule), so the oracle follows the code.
//
// Checks: the table's "far" rows are exactly the classes the entity layer gives an entity, and every one follows the
// land (Land rule); no enemy-coupled or local volume class gets one; ZERO pop-in placements for every Land class on every stage; Mad Matrix holds its 14
// ELEC_BARRIER placements. Usage: far_world_popin_oracle_tests <main.dol> <popin_classes.tsv> [rows.tsv]
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "assets/archive.h"
#include "assets/bytes.h"
#include "far_world/entity_range.h"
#include "far_world/far_render.h"
#include "far_world/region_vis.h"

namespace fs = std::filesystem;
namespace assets = shadow::assets;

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

// The BDT records {block, box} of stgNNNN_dat.one (as far_world_region_tests reads them).
bool read_bdt(const fs::path& dat, std::vector<std::pair<int, far_world::Box>>* records) {
    const std::vector<std::uint8_t> bytes = read_file(dat);
    const assets::ByteView view{bytes.data(), bytes.size()};
    assets::OneArchive one;
    std::string error;
    if (!assets::parse_one_archive(view, &one, &error)) return false;
    for (const assets::OneMember& m : one.members) {
        if (m.name.find("BDT") == std::string::npos) continue;
        std::vector<std::uint8_t> bdt;
        if (!assets::read_one_member(view, one, m, &bdt, &error) || bdt.size() < 0x44u) return false;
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

// A layout entry (stgNNNN_<file>.dat: "sky2", u32 N, u32 M, then N 0x2C entries, little-endian: position +0, rotation
// +0xC, flags +0x18, saved flags +0x1C, u16 class id +0x20, u8 link +0x22, u8 range +0x23; distance-streaming-re 01).
struct Entry {
    std::string file;
    int index = 0;
    float p[3] = {0, 0, 0};
    std::uint32_t flags = 0;
    std::uint16_t class_id = 0;
    std::uint8_t link = 0, range = 0;
};

std::vector<Entry> read_entries(const fs::path& dir, const std::string& stage) {
    std::vector<Entry> out;
    for (const char* kind : {"cmn", "nrm", "hrd", "ds1"}) {
        const std::vector<std::uint8_t> d = read_file(dir / (stage + "_" + kind + ".dat"));
        if (d.size() < 0xCu || std::memcmp(d.data(), "sky2", 4) != 0) continue;
        const std::uint32_t n = assets::load_le32(d.data() + 4);
        for (std::uint32_t i = 0; i < n && 0xCu + 0x2Cu * (i + 1u) <= d.size(); ++i) {
            const std::uint8_t* e = d.data() + 0xC + 0x2C * i;
            Entry r;
            r.file = kind;
            r.index = static_cast<int>(i);
            for (int k = 0; k < 3; ++k) r.p[k] = assets::load_le_float(e + 4 * k);
            r.flags = assets::load_le32(e + 0x18);
            r.class_id = static_cast<std::uint16_t>(e[0x20] | (e[0x21] << 8));
            r.link = e[0x22];
            r.range = e[0x23];
            out.push_back(r);
        }
    }
    return out;
}

struct ClassRow {
    std::string name, draws, verdict, evidence;
};

std::map<std::uint16_t, ClassRow> read_classes(const fs::path& tsv) {
    std::map<std::uint16_t, ClassRow> out;
    std::ifstream in(tsv);
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        std::vector<std::string> f;
        std::stringstream s(line);
        std::string cell;
        while (std::getline(s, cell, '\t')) f.push_back(cell);
        if (f.size() < 4u) continue;
        const auto id = static_cast<std::uint16_t>(std::stoul(f[0], nullptr, 16));
        out[id] = ClassRow{f[1], f[2], f[3], f.size() > 4u ? f[4] : std::string()};
    }
    return out;
}

double distance(const float a[3], const float b[3]) {
    const double x = double(a[0]) - b[0], y = double(a[1]) - b[1], z = double(a[2]) - b[2];
    return std::sqrt(x * x + y * y + z * z);
}

const char* rule_name(gekko::far_world::FarRangeRule r) {
    switch (r) {
        case gekko::far_world::FarRangeRule::Land: return "land";
        case gekko::far_world::FarRangeRule::Authored: return "authored_x8";
        default: return "original";
    }
}

struct ClassTotals {
    std::set<std::string> stages;
    std::uint64_t placements = 0, popin = 0, event_enabled = 0, always = 0;
    std::vector<double> gaps;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: far_world_popin_oracle_tests <main.dol> <popin_classes.tsv> [rows.tsv]\n");
        return 2;
    }
    namespace fw = gekko::far_world;
    const fs::path files = fs::path(argv[1]).parent_path().parent_path() / "files";
    if (!fs::is_directory(files)) {
        std::printf("FAIL: no game files at %s\n", files.string().c_str());
        return 1;
    }
    const std::map<std::uint16_t, ClassRow> classes = read_classes(argv[2]);
    check(classes.size() > 150u, "the class table is not readable");
    std::FILE* rows = argc >= 4 ? std::fopen(argv[3], "w") : nullptr;
    if (rows != nullptr)
        std::fprintf(rows, "stage\tclass_id\tclass\tverdict\trule\tplacements\tpopin\tevent_enabled\tgap_median\tgap_max\n");

    // The table and the code agree: "far" rows are exactly the classes with an entity; none of them is an enemy or a
    // local volume.
    for (const auto& [id, c] : classes) {
        const bool entity = fw::far_range_rule(c.name) != fw::FarRangeRule::None;
        check(entity == (c.verdict == "far"), "table verdict and entity layer disagree: " + c.name);
        // Every far class follows the land (ACTIVATION.md 10.6): a finite multiple of the authored range still pops in
        // under a land drawn to the horizon, so no far class may keep it.
        if (entity)
            check(fw::far_range_rule(c.name) == fw::FarRangeRule::Land, "a far class does not follow the land: " + c.name);
        const fw::Category cat = fw::class_category(c.name);
        if (cat == fw::Category::EnemyCoupled || cat == fw::Category::LocalVolume)
            check(!entity && c.verdict == "original", "an enemy-coupled / local class is not original: " + c.name);
    }

    const float props = fw::config().props_scale;
    const std::regex stage_name(R"(stg\d{4})", std::regex::icase);
    std::map<std::string, ClassTotals> totals;  // by class name
    std::uint64_t stages = 0, placements = 0, popin_total = 0, land_popin = 0, mm_barriers = 0;
    std::vector<fs::path> dirs;
    for (const auto& e : fs::directory_iterator(files))
        if (e.is_directory() && std::regex_match(e.path().filename().string(), stage_name)) dirs.push_back(e.path());
    std::sort(dirs.begin(), dirs.end());
    for (const fs::path& dir : dirs) {
        const std::string stage = dir.filename().string();
        std::vector<std::pair<int, far_world::Box>> records;
        if (!read_bdt(dir / (stage + "_dat.one"), &records) || records.empty()) continue;
        const std::vector<Entry> entries = read_entries(dir, stage);
        if (entries.empty()) continue;
        ++stages;
        // The stage's extent (far_render.h StageExtent: the box around every BDT box).
        far_world::StageExtent extent;
        extent.valid = true;
        extent.min = {1e30f, 1e30f, 1e30f};
        extent.max = {-1e30f, -1e30f, -1e30f};
        for (const auto& [block, b] : records) {
            (void)block;
            extent.min = {std::min(extent.min.x, b.lo[0]), std::min(extent.min.y, b.lo[1]), std::min(extent.min.z, b.lo[2])};
            extent.max = {std::max(extent.max.x, b.hi[0]), std::max(extent.max.y, b.hi[1]), std::max(extent.max.z, b.hi[2])};
        }
        std::vector<std::array<float, 3>> eyes;
        for (const Entry& e : entries) eyes.push_back({e.p[0], e.p[1] + 60.0f, e.p[2]});
        std::vector<float> horizons;
        for (const auto& e : eyes)
            horizons.push_back(far_world::horizon_of(extent, far_world::Vec3{e[0], e[1], e[2]}, 30000.0f));

        struct StageClass {
            std::uint64_t placements = 0, popin = 0, event_enabled = 0, land_popin = 0;
            std::vector<double> gaps;
        };
        std::map<std::uint16_t, StageClass> per_class;
        for (const Entry& e : entries) {
            const auto it = classes.find(e.class_id);
            if (it == classes.end()) continue;
            const ClassRow& c = it->second;
            ++placements;
            StageClass& sc = per_class[e.class_id];
            ClassTotals& t = totals[c.name];
            ++sc.placements;
            ++t.placements;
            t.stages.insert(stage);
            if (c.name == "ELEC_BARRIER" && stage == "stg0403") ++mm_barriers;
            if (c.draws != "yes") continue;
            if ((e.flags & 1u) == 0u) {  // enabled later by the game's own event
                ++sc.event_enabled;
                ++t.event_enabled;
                continue;
            }
            if ((e.flags & 0x800u) != 0u) {  // always in range: exists from the stage's start
                ++t.always;
                continue;
            }
            fw::FarRangeRule rule = fw::far_range_rule(c.name);
            // ART GADGET (ZONE) entries with a link id keep the original rule (entity_range.cpp switch_driven).
            if ((c.name == "ART GADGET" || c.name == "ART GADGET ZONE") && e.link != 0u) {
                rule = fw::FarRangeRule::None;
            }
            const double authored = 100.0 * e.range;
            double gap = 0.0;
            for (std::size_t k = 0; k < eyes.size(); ++k) {
                const double d = distance(e.p, eyes[k].data());
                if (d > horizons[k]) continue;  // the land there is beyond the horizon too
                double appear = authored;
                if (rule == fw::FarRangeRule::Authored) appear = authored * props;
                else if (rule == fw::FarRangeRule::Land) appear = horizons[k];
                gap = std::max(gap, d - appear);
            }
            if (gap > 0.0) {
                ++sc.popin;
                ++t.popin;
                ++popin_total;
                sc.gaps.push_back(gap);
                t.gaps.push_back(gap);
                if (rule == fw::FarRangeRule::Land) {
                    ++land_popin;
                    ++sc.land_popin;
                }
            }
        }
        for (auto& [id, sc] : per_class) {
            const ClassRow& c = classes.at(id);
            std::sort(sc.gaps.begin(), sc.gaps.end());
            const double median = sc.gaps.empty() ? 0.0 : sc.gaps[sc.gaps.size() / 2];
            const double worst = sc.gaps.empty() ? 0.0 : sc.gaps.back();
            if (rows != nullptr)
                std::fprintf(rows, "%s\t0x%04X\t%s\t%s\t%s\t%llu\t%llu\t%llu\t%.0f\t%.0f\n", stage.c_str(), id,
                             c.name.c_str(), c.verdict.c_str(), rule_name(fw::far_range_rule(c.name)),
                             static_cast<unsigned long long>(sc.placements), static_cast<unsigned long long>(sc.popin),
                             static_cast<unsigned long long>(sc.event_enabled), median, worst);
            if (fw::far_range_rule(c.name) == fw::FarRangeRule::Land)
                check(sc.land_popin == 0u, "a Land class pops in: " + stage + " " + c.name);
        }
    }
    if (rows != nullptr) std::fclose(rows);

    // The summary by class, most pop-in placements first.
    std::vector<std::pair<std::string, const ClassTotals*>> order;
    for (const auto& [name, t] : totals) order.push_back({name, &t});
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
        return a.second->popin != b.second->popin ? a.second->popin > b.second->popin : a.first < b.first;
    });
    std::printf("class\tstages\tplacements\tpopin\tgap_median\tgap_max\trule\n");
    for (const auto& [name, t] : order) {
        if (t->popin == 0u) continue;
        std::vector<double> g = t->gaps;
        std::sort(g.begin(), g.end());
        std::printf("%s\t%zu\t%llu\t%llu\t%.0f\t%.0f\t%s\n", name.c_str(), t->stages.size(),
                    static_cast<unsigned long long>(t->placements), static_cast<unsigned long long>(t->popin),
                    g[g.size() / 2], g.back(), rule_name(fw::far_range_rule(name)));
    }
    check(stages >= 40u, "fewer stages than expected");
    check(mm_barriers == 14u, "Mad Matrix (stg0403) does not hold 14 ELEC_BARRIER placements");
    check(land_popin == 0u, "a Land class pops in");
    std::printf("pop-in oracle: %llu stages, %llu placements, %llu pop-in placements (Land classes: %llu); %d failure(s)\n",
                static_cast<unsigned long long>(stages), static_cast<unsigned long long>(placements),
                static_cast<unsigned long long>(popin_total), static_cast<unsigned long long>(land_popin), g_failures);
    return g_failures == 0 ? 0 : 1;
}
