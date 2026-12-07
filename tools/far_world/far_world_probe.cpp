// Far World Stage Scene probe: the scene of one stage, or of every stage, straight from the disc files, without the
// game (docs/visibility-layer/W1_NOTES.md "Memory per stage"). It reads each stage's BDT from stgNNNN_dat.one
// (little-endian on the disc, 03 section 10.1), runs the scene's inventory and its whole build on the scene's own
// workers, completes it (the barrier), publishes the collision and prints the stage's memory and build time; then
// releases it and checks that every renderer handle came back. Renderer handles are stand-in counters (no GPU here);
// everything else is the production code path.
//
//   far_world_probe <files folder> <stage | all> [workers] [repeats]
//
// "all": every folder stgNNNN with a BDT, one TSV row each (stage, blocks, built, failed, layers, triangles, textures,
// missing, geometry / texture / collision / total MiB, build ms, worker ms); the first build of a stage in the process
// is the "cold" one (the OS file cache may hold the files from an earlier run), repeats > 1 adds warm builds of the
// same stage. Exit 0: every block built, every handle given back.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <regex>
#include <string>
#include <vector>

#include "far_world/stage_scene.h"

namespace fs = std::filesystem;
namespace assets = shadow::assets;

namespace {

std::vector<std::uint8_t> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

fs::path find_case_insensitive(const fs::path& root, const std::string& relative) {
    fs::path direct = root / relative;
    if (fs::exists(direct))
        return direct;
    fs::path at = root;
    std::string rest = relative;
    for (;;) {
        const std::size_t slash = rest.find('/');
        const std::string part = rest.substr(0, slash);
        bool found = false;
        if (fs::is_directory(at))
            for (const auto& e : fs::directory_iterator(at)) {
                std::string a = e.path().filename().string(), b = part;
                for (char& ch : a) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                for (char& ch : b) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (a == b) {
                    at = e.path();
                    found = true;
                    break;
                }
            }
        if (!found)
            return {};
        if (slash == std::string::npos)
            return at;
        rest = rest.substr(slash + 1);
    }
}

bool read_archive(const fs::path& files, const std::string& path, far_world::ArchiveBytes* out) {
    const fs::path p = find_case_insensitive(files, path);
    if (p.empty())
        return false;
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(read_file(p));
    out->data = bytes->data();
    out->size = bytes->size();
    out->owner = bytes;
    return true;
}

struct Counters {
    std::size_t meshes_live = 0, textures_live = 0;
};

// One stage's scene: build, complete, publish, report, release. False: a block failed or a handle leaked.
bool probe_stage(const fs::path& files, const std::string& stage, unsigned workers, bool verbose, bool tsv,
                 const char* run) {
    far_world::FrameInput input;
    input.has_stage = true;
    input.stage = stage;
    {
        far_world::ArchiveBytes dat;
        if (!read_archive(files, far_world::dat_archive_path(stage), &dat) ||
            !far_world::parse_stage_bdt(dat, &input.records)) {
            if (verbose)
                std::fprintf(stderr, "no BDT for %s under %s\n", stage.c_str(), files.string().c_str());
            return true;  // not a stage with land
        }
    }
    far_world::Sources sources;
    sources.exists = [&files](const std::string& path) { return !find_case_insensitive(files, path).empty(); };
    sources.read = [&files](const std::string& path, far_world::ArchiveBytes* out) {
        return read_archive(files, path, out);
    };
    std::uint32_t next_handle = 1u;
    Counters n;
    far_world::GpuSink sink;
    sink.mesh = [&](assets::MeshData&&) {
        ++n.meshes_live;
        return next_handle++;
    };
    sink.texture = [&](const assets::TextureRecord&) {
        ++n.textures_live;
        return next_handle++;
    };
    sink.release_mesh = [&](std::uint32_t) { --n.meshes_live; };
    sink.release_texture = [&](std::uint32_t) { --n.textures_live; };

    far_world::Options options;
    options.enabled = true;
    options.workers = workers;
    auto scene = std::make_unique<far_world::StageScene>(options, sources, sink);
    // Frame 1: the BDT appears (inventory: the whole build queued). Frame 2: the guest's first area is ready - the
    // barrier and the collision publication (the game reaches complete() at its first land layer, earlier).
    input.frame = 1;
    scene->update(input);
    input.stage_ready = true;
    input.frame = 2;
    scene->update(input);
    bool ok = scene->ready() && !scene->records().empty();
    const far_world::SceneRecord rec = ok ? scene->records().back() : far_world::SceneRecord{};
    ok = ok && rec.blocks_failed == 0u && rec.blocks_built == rec.blocks_with_archive;
    const far_world::WorldCollision* coll = scene->collision();
    if (tsv) {
        std::printf("%s\t%s\t%u\t%u\t%u\t%llu\t%llu\t%llu\t%llu\t%.3f\t%.3f\t%.3f\t%.3f\t%.1f\t%.1f\t%u\t%zu\n", run,
                    stage.c_str(), rec.blocks_with_archive, rec.blocks_built, rec.blocks_failed,
                    static_cast<unsigned long long>(rec.layers), static_cast<unsigned long long>(rec.triangles),
                    static_cast<unsigned long long>(rec.textures), static_cast<unsigned long long>(rec.textures_missing),
                    static_cast<double>(rec.geometry_bytes) / 1048576.0, static_cast<double>(rec.texture_bytes) / 1048576.0,
                    static_cast<double>(rec.collision_bytes) / 1048576.0, static_cast<double>(rec.total_bytes) / 1048576.0,
                    rec.build_ms, rec.worker_ms, rec.workers, coll != nullptr ? coll->triangle_count() : std::size_t{0});
    }
    if (verbose) {
        std::printf("summary: %s\n", scene->summary().c_str());
        for (const far_world::BlockInfo& b : scene->blocks()) {
            std::string layers;
            for (int l = 0; l < far_world::kLayerCount; ++l)
                if (b.layers[static_cast<std::size_t>(l)].mesh != 0u)
                    layers += std::string(far_world::kLayerTags[l]) + " ";
            std::printf("  block %3d %-9s bytes %8zu triangles %7llu backdrop %d wide %d bounds (%.0f %.0f %.0f)-(%.0f "
                        "%.0f %.0f) %s\n",
                        b.id,
                        b.state == far_world::BlockState::Resident    ? "built"
                        : b.state == far_world::BlockState::NoArchive ? "none"
                        : b.state == far_world::BlockState::Failed    ? "FAILED"
                                                                      : "not built",
                        b.bytes, static_cast<unsigned long long>(b.triangles), b.backdrop_only ? 1 : 0,
                        b.stage_wide ? 1 : 0, b.bounds.lo[0], b.bounds.lo[1], b.bounds.lo[2], b.bounds.hi[0],
                        b.bounds.hi[1], b.bounds.hi[2], layers.c_str());
        }
        std::printf("collision: %s, %zu triangles\n", coll != nullptr ? "published" : "NOT published",
                    coll != nullptr ? coll->triangle_count() : std::size_t{0});
    }
    scene.reset();  // release_all: every handle back
    if (n.meshes_live != 0u || n.textures_live != 0u) {
        std::fprintf(stderr, "%s: after release meshes live %zu, textures live %zu\n", stage.c_str(), n.meshes_live,
                     n.textures_live);
        ok = false;
    }
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: far_world_probe <files folder> <stage | all> [workers] [repeats]\n");
        return 2;
    }
    const fs::path files = argv[1];
    const std::string which = argv[2];
    const unsigned workers = argc > 3 ? static_cast<unsigned>(std::strtoul(argv[3], nullptr, 10)) : 0u;
    const int repeats = argc > 4 ? std::max(1, std::atoi(argv[4])) : 1;
    if (which != "all")
        return probe_stage(files, which, workers, true, true, "cold") ? 0 : 1;
    std::vector<std::string> stages;
    const std::regex stage_name(R"(stg\d{4})", std::regex::icase);
    for (const auto& e : fs::directory_iterator(files))
        if (e.is_directory() && std::regex_match(e.path().filename().string(), stage_name))
            stages.push_back(e.path().filename().string());
    std::sort(stages.begin(), stages.end());
    std::printf("run\tstage\tblocks\tbuilt\tfailed\tlayers\ttriangles\ttextures\tmissing\tgeo_mib\ttex_mib\tcoll_mib\t"
                "total_mib\tbuild_ms\tworker_ms\tworkers\tcoll_triangles\n");
    unsigned failures = 0;
    for (const std::string& stage : stages)
        for (int r = 0; r < repeats; ++r)
            failures += probe_stage(files, stage, workers, false, true, r == 0 ? "cold" : "warm") ? 0u : 1u;
    std::fprintf(stderr, "stages %zu, failures %u\n", stages.size(), failures);
    return failures == 0u ? 0 : 1;
}
