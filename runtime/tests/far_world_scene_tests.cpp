// Far World Stage Scene and Visibility Service (r15 W1; runtime/src/far_world/stage_scene.h, visibility_service.h;
// docs/visibility-layer/W1_NOTES.md).
//
//   far_world_scene_tests <main.dol>
//
// Over every stage next to the DOL that has a BDT (stgNNNN_dat.one):
//   * the whole scene is built by complete(): every block with an archive is built (none queued, none failed), the
//     collision is published at the stage-ready latch, and nothing is ever evicted (the scene's blocks stay built
//     through 600 more frames of the same stage);
//   * the build is deterministic: two builds of the stage hand the renderer the same meshes in the same order (block,
//     layer, vertex and index counts per handle), whatever order the workers finished in;
//   * every renderer handle comes back when the stage is left (no TBlockManage for the grace frames) and the scene is
//     empty then; the same stage seen again after a short gap (a restart) keeps its scene;
//   * the Visibility Service's region query: with an empty eye no block of the current mask exists, so every region
//     backdrop layer is withheld (V4) and nothing else is; with the eye at the centre of a block's own BDT box, that
//     block's layers are shown whole (a block of the current mask) and the point query shows the land there.
// Prints one row per stage: blocks, triangles, memory (geometry / textures / collision) and build time.

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <regex>
#include <string>
#include <tuple>
#include <vector>

#include "far_world/stage_scene.h"
#include "far_world/visibility_service.h"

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

fs::path find_case_insensitive(const fs::path& root, const std::string& relative) {
    fs::path at = root;
    std::string rest = relative;
    for (;;) {
        const std::size_t slash = rest.find('/');
        const std::string part = rest.substr(0, slash);
        fs::path next;
        if (fs::is_directory(at))
            for (const auto& e : fs::directory_iterator(at)) {
                std::string a = e.path().filename().string(), b = part;
                for (char& ch : a) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                for (char& ch : b) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (a == b) {
                    next = e.path();
                    break;
                }
            }
        if (next.empty())
            return {};
        at = next;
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

struct Sink {
    std::uint32_t next = 1;
    std::size_t meshes_live = 0, textures_live = 0;
    std::vector<std::tuple<std::size_t, std::size_t, std::size_t>> meshes;  // per handle: vertices, indices, submeshes

    far_world::GpuSink make() {
        far_world::GpuSink s;
        s.mesh = [this](assets::MeshData&& m) {
            ++meshes_live;
            meshes.emplace_back(m.vertex_count, m.indices.size(), m.submeshes.size());
            return next++;
        };
        s.texture = [this](const assets::TextureRecord&) {
            ++textures_live;
            return next++;
        };
        s.release_mesh = [this](std::uint32_t) { --meshes_live; };
        s.release_texture = [this](std::uint32_t) { --textures_live; };
        return s;
    }
};

// The scene's draw order of handles: (block, layer, handle) in block order.
std::vector<std::tuple<int, int, std::uint32_t>> handle_map(const far_world::StageScene& scene) {
    std::vector<std::tuple<int, int, std::uint32_t>> out;
    for (const far_world::BlockInfo& b : scene.blocks())
        for (int l = 0; l < far_world::kLayerCount; ++l)
            if (const std::uint32_t h = b.layers[static_cast<std::size_t>(l)].mesh; h != 0u)
                out.emplace_back(b.id, l, h);
    return out;
}

void test_stage(const fs::path& files, const std::string& stage, const std::vector<std::pair<int, far_world::Box>>& bdt) {
    far_world::Sources sources;
    sources.exists = [&files](const std::string& path) { return !find_case_insensitive(files, path).empty(); };
    sources.read = [&files](const std::string& path, far_world::ArchiveBytes* out) {
        return read_archive(files, path, out);
    };
    far_world::FrameInput input;
    input.has_stage = true;
    input.stage = stage;
    input.records = bdt;

    std::vector<std::tuple<std::size_t, std::size_t, std::size_t>> first_meshes;
    std::vector<std::tuple<int, int, std::uint32_t>> first_handles;
    for (int build = 0; build < 2; ++build) {
        Sink sink;
        far_world::Options options;
        options.enabled = true;
        options.workers = build == 0 ? 2u : 6u;  // a different worker count: a different finishing order
        far_world::StageScene scene(options, sources, sink.make());
        std::uint64_t frame = 1;
        input.frame = frame++;
        input.stage_ready = false;
        scene.update(input);
        check(scene.has_stage() && !scene.ready(), stage + ": the BDT queues the build");
        input.stage_ready = true;
        input.frame = frame++;
        scene.update(input);
        check(scene.ready(), stage + ": complete at the stage-ready latch");
        check(scene.collision() != nullptr, stage + ": collision published");
        const far_world::Telemetry& t = scene.telemetry();
        check(t.blocks_resident == t.blocks_with_archive, stage + ": every block with an archive is built (" +
                                                              std::to_string(t.blocks_resident) + " of " +
                                                              std::to_string(t.blocks_with_archive) + ")");
        check(t.load_failures == 0u, stage + ": no job failed");
        check(t.jobs_in_flight == 0u, stage + ": no job left");
        // No eviction: 600 more frames of the stage keep every block built and every handle.
        const auto handles = handle_map(scene);
        for (int i = 0; i < 600; ++i) {
            input.frame = frame++;
            scene.update(input);
        }
        check(handle_map(scene) == handles && scene.telemetry().blocks_resident == t.blocks_with_archive,
              stage + ": nothing evicted within the stage");
        // A restart: no TBlockManage for 30 frames, then the same BDT: the scene is kept (no rebuild).
        far_world::FrameInput none;
        for (int i = 0; i < 30; ++i) {
            none.frame = frame++;
            scene.update(none);
        }
        input.frame = frame++;
        scene.update(input);
        check(scene.ready() && handle_map(scene) == handles && scene.records().size() == 1u &&
                  scene.records().back().reuses == 1u,
              stage + ": a restart of the same stage keeps the scene");

        if (build == 0) {
            first_meshes = sink.meshes;
            first_handles = handles;
            const far_world::SceneRecord& r = scene.records().back();
            std::printf("%s\t%u\t%llu\t%llu\t%.3f\t%.3f\t%.3f\t%.3f\t%.1f\t%.1f\n", stage.c_str(), r.blocks_built,
                        static_cast<unsigned long long>(r.layers), static_cast<unsigned long long>(r.triangles),
                        static_cast<double>(r.geometry_bytes) / 1048576.0, static_cast<double>(r.texture_bytes) / 1048576.0,
                        static_cast<double>(r.collision_bytes) / 1048576.0, static_cast<double>(r.total_bytes) / 1048576.0,
                        r.build_ms, r.worker_ms);

            // The region query.
            far_world::VisibilityService vis;
            far_world::EyeInput eye;  // empty: no block in the current mask
            vis.begin_pass(eye, &scene, scene.spaces(stage));
            for (const far_world::BlockInfo& b : scene.blocks())
                for (int l = 0; l < far_world::kLayerCount; ++l) {
                    if (b.layers[static_cast<std::size_t>(l)].mesh == 0u)
                        continue;
                    const far_world::RegionRule rule = vis.land_layer(b, l);
                    const bool backdrop = b.layer_class[static_cast<std::size_t>(l)] == far_world::LayerClass::Backdrop;
                    // (A V8c passage block is shown only from its own boxes: withheld from an empty eye too.)
                    check(backdrop ? rule == far_world::RegionRule::Backdrop
                                   : (rule == far_world::RegionRule::Shown || rule == far_world::RegionRule::Passage),
                          stage + ": empty eye: block " + std::to_string(b.id) + " layer " + std::to_string(l) +
                              " is withheld as a region backdrop exactly when it is one (" +
                              far_world::region_rule_name(rule) + ")");
                }
            // The eye inside one block's own box: that block is shown whole, and so is the land at that point.
            for (const far_world::BlockInfo& b : scene.blocks()) {
                if (b.boxes.empty() || b.stage_wide || b.backdrop_only)
                    continue;
                const far_world::Box& box = b.boxes.front();
                float p[3];
                for (int k = 0; k < 3; ++k)
                    p[k] = 0.5f * (box.lo[k] + box.hi[k]);
                far_world::EyeInput e;
                for (const far_world::BlockInfo& o : scene.blocks())
                    for (const far_world::Box& ob : o.boxes)
                        if (far_world::point_in_box(ob, p))
                            e.current_mask.set(static_cast<std::size_t>(o.id));
                e.has_point = true;
                std::copy(p, p + 3, e.point);
                vis.begin_pass(e, &scene, scene.spaces(stage));
                for (int l = 0; l < far_world::kLayerCount; ++l)
                    if (b.layers[static_cast<std::size_t>(l)].mesh != 0u)
                        check(vis.land_layer(b, l) == far_world::RegionRule::Shown && !vis.submesh_rules(b),
                              stage + ": the eye's own block " + std::to_string(b.id) + " is shown whole");
                check(vis.point(p) == far_world::RegionRule::Shown,
                      stage + ": the land at the eye of block " + std::to_string(b.id) + " is shown");
                break;
            }
        } else {
            check(sink.meshes == first_meshes && handles == first_handles,
                  stage + ": two builds give the renderer the same meshes in the same order");
        }
        // Leaving the stage: the grace frames without a TBlockManage, then everything back.
        for (int i = 0; i < 130; ++i) {
            none.frame = frame++;
            scene.update(none);
        }
        check(!scene.has_stage() && scene.blocks().empty(), stage + ": released when the stage is left");
        check(sink.meshes_live == 0u && sink.textures_live == 0u, stage + ": every renderer handle given back");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: far_world_scene_tests <main.dol>\n");
        return 2;
    }
    const fs::path files = fs::path(argv[1]).parent_path().parent_path() / "files";
    if (!fs::is_directory(files)) {
        std::printf("FAIL: no game files at %s\n", files.string().c_str());
        return 1;
    }
    std::vector<std::string> stages;
    const std::regex stage_name(R"(stg\d{4})", std::regex::icase);
    for (const auto& e : fs::directory_iterator(files))
        if (e.is_directory() && std::regex_match(e.path().filename().string(), stage_name))
            stages.push_back(e.path().filename().string());
    std::sort(stages.begin(), stages.end());
    std::printf("stage\tbuilt\tlayers\ttriangles\tgeo_mib\ttex_mib\tcoll_mib\ttotal_mib\tbuild_ms\tworker_ms\n");
    unsigned tested = 0;
    for (const std::string& stage : stages) {
        far_world::ArchiveBytes dat;
        std::vector<std::pair<int, far_world::Box>> bdt;
        if (!read_archive(files, far_world::dat_archive_path(stage), &dat) || !far_world::parse_stage_bdt(dat, &bdt))
            continue;
        test_stage(files, stage, bdt);
        ++tested;
    }
    check(tested >= 30u, "at least 30 stages with a BDT (found " + std::to_string(tested) + ")");
    std::printf("far_world_scene_tests: %u stages, %d failures\n", tested, g_failures);
    return g_failures == 0 ? 0 : 1;
}
