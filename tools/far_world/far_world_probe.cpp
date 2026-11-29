// Far World W-A probe: the world cache on one stage straight from the disc files, without the game
// (docs/far-world/WA_NOTES.md "Probe"). It reads the stage's BDT from stgNNNN_dat.one (little-endian on the disc,
// 03 section 10.1), runs the cache's inventory, every block's texture / collision / geometry parse on the cache's own
// workers, publishes the collision, queries it, and replays a camera path over the BDT regions with a budget to show
// priorities, admission and eviction. Renderer handles are stand-in counters (no GPU here); everything else is the
// production code path.
//
//   far_world_probe <files folder> <stage> [geometry budget MiB]

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "assets/archive.h"
#include "assets/bytes.h"
#include "far_world/world_cache.h"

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
                std::transform(a.begin(), a.end(), a.begin(), ::tolower);
                std::transform(b.begin(), b.end(), b.begin(), ::tolower);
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

bool read_bdt(const fs::path& files, const std::string& stage, std::vector<std::pair<int, far_world::Box>>* records) {
    const fs::path dat = find_case_insensitive(files, stage + "/" + stage + "_dat.one");
    if (dat.empty())
        return false;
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

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: far_world_probe <files folder> <stage> [geometry budget MiB]\n");
        return 2;
    }
    const fs::path files = argv[1];
    const std::string stage = argv[2];
    const std::size_t budget_mb = argc > 3 ? static_cast<std::size_t>(std::strtoul(argv[3], nullptr, 10)) : 512u;

    far_world::FrameInput input;
    input.has_stage = true;
    input.stage = stage;
    if (!read_bdt(files, stage, &input.records)) {
        std::fprintf(stderr, "no BDT for %s under %s\n", stage.c_str(), files.string().c_str());
        return 2;
    }
    std::printf("stage %s: %zu BDT records\n", stage.c_str(), input.records.size());

    far_world::Sources sources;
    sources.exists = [&files](const std::string& path) { return !find_case_insensitive(files, path).empty(); };
    sources.read = [&files](const std::string& path, far_world::ArchiveBytes* out) {
        const fs::path p = find_case_insensitive(files, path);
        if (p.empty())
            return false;
        auto bytes = std::make_shared<std::vector<std::uint8_t>>(read_file(p));
        out->data = bytes->data();
        out->size = bytes->size();
        out->owner = bytes;
        return true;
    };
    std::uint32_t next_handle = 1u;
    std::size_t meshes_live = 0, textures_live = 0, mesh_vertices = 0, mesh_triangles = 0;
    far_world::GpuSink sink;
    sink.mesh = [&](assets::MeshData&& mesh) {
        ++meshes_live;
        mesh_vertices += mesh.vertex_count;
        mesh_triangles += mesh.indices.size() / 3u;
        return next_handle++;
    };
    sink.texture = [&](const assets::TextureRecord&) {
        ++textures_live;
        return next_handle++;
    };
    sink.release_mesh = [&](std::uint32_t) { --meshes_live; };
    sink.release_texture = [&](std::uint32_t) { --textures_live; };

    far_world::Options options;
    options.enabled = true;
    options.geometry_budget = budget_mb << 20;
    options.workers = 2;
    auto cache = std::make_unique<far_world::WorldCache>(options, sources, sink);

    // Frame 1: inventory. Then frames until the guest would report its first area ready (stage_ready), which publishes
    // the collision; then a camera over each BDT region in turn, as a player travelling the stage.
    const auto t0 = std::chrono::steady_clock::now();
    std::uint64_t frame = 1;
    input.frame = frame;
    cache->update(input);
    input.stage_ready = true;
    input.frame = ++frame;
    cache->update(input);
    const double publish_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("inventory + collision publication: %.1f ms (game-thread wait %.1f ms)\n", publish_ms,
                static_cast<double>(cache->telemetry().collision_wait_us) / 1000.0);

    // The camera path: the region centres in BDT order (duplicates skipped), 60 frames each, looking along the path.
    std::vector<std::array<float, 3>> path;
    for (const auto& [id, box] : input.records) {
        std::array<float, 3> c = {0.5f * (box.lo[0] + box.hi[0]), 0.5f * (box.lo[1] + box.hi[1]),
                                  0.5f * (box.lo[2] + box.hi[2])};
        if (path.empty() || std::fabs(path.back()[0] - c[0]) + std::fabs(path.back()[2] - c[2]) > 1.0f)
            path.push_back(c);
    }
    std::uint64_t peak = 0;
    for (std::size_t i = 0; i < path.size(); ++i) {
        const std::array<float, 3>& from = path[i];
        const std::array<float, 3>& to = path[std::min(i + 1, path.size() - 1)];
        float fwd[3] = {to[0] - from[0], 0.0f, to[2] - from[2]};
        float len = std::sqrt(fwd[0] * fwd[0] + fwd[2] * fwd[2]);
        if (len < 1e-3f) {
            fwd[0] = 0.0f;
            fwd[2] = 1.0f;
            len = 1.0f;
        }
        for (float& f : fwd)
            f /= len;
        for (int step = 0; step < 60; ++step) {
            const float s = static_cast<float>(step) / 60.0f;
            far_world::Camera cam;
            for (int k = 0; k < 3; ++k)
                cam.position[k] = from[static_cast<std::size_t>(k)] + s * (to[static_cast<std::size_t>(k)] - from[static_cast<std::size_t>(k)]);
            std::copy(fwd, fwd + 3, cam.forward);
            cam.right[0] = fwd[2];
            cam.right[1] = 0.0f;
            cam.right[2] = -fwd[0];
            input.cameras.assign(1, cam);
            input.either_mask.reset();
            input.current_mask.reset();
            for (const auto& [id, box] : input.records) {
                bool inside = true;
                for (int k = 0; k < 3; ++k)
                    inside = inside && cam.position[k] >= box.lo[k] && cam.position[k] < box.hi[k];
                if (inside && id >= 0 && id < far_world::kMaxBlocks) {
                    input.current_mask.set(static_cast<std::size_t>(id));
                    input.either_mask.set(static_cast<std::size_t>(id));
                }
            }
            // The draw path's view test over the resident blocks (counts only).
            std::uint64_t in_view = 0, misses = 0;
            for (const far_world::BlockInfo& b : cache->blocks()) {
                const far_world::Box& box = b.has_bounds ? b.bounds : b.region;
                const float c[3] = {0.5f * (box.lo[0] + box.hi[0]), 0.5f * (box.lo[1] + box.hi[1]),
                                    0.5f * (box.lo[2] + box.hi[2])};
                const float r = 0.5f * std::sqrt((box.hi[0] - box.lo[0]) * (box.hi[0] - box.lo[0]) +
                                                 (box.hi[1] - box.lo[1]) * (box.hi[1] - box.lo[1]) +
                                                 (box.hi[2] - box.lo[2]) * (box.hi[2] - box.lo[2]));
                float px = 0.0f;
                if (far_world::sphere_in_view(cam, c, r, 1.1f, &px)) {
                    ++in_view;
                    misses += b.state != far_world::BlockState::Resident ? 1u : 0u;
                }
            }
            cache->note_frame_draws(in_view, 0u, misses);
            input.frame = ++frame;
            cache->update(input);
            peak = std::max<std::uint64_t>(peak, cache->telemetry().resident_bytes);
        }
        std::printf("  region %2zu: %s\n", i, cache->summary().c_str());
    }
    // Let every load finish (frames with the last camera).
    for (int i = 0; i < 600 && cache->telemetry().loads_in_flight != 0u; ++i) {
        input.frame = ++frame;
        cache->update(input);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const far_world::Telemetry& t = cache->telemetry();
    std::printf("end: %s\n", cache->summary().c_str());
    std::printf("loads %llu, failures %llu, evictions %llu, worker time %.1f ms, textures %llu (missing %llu), peak "
                "resident %.2f MiB, meshes live %zu (%zu vertices, %zu triangles made in all), textures live %zu\n",
                static_cast<unsigned long long>(t.loads_done), static_cast<unsigned long long>(t.load_failures),
                static_cast<unsigned long long>(t.evictions), t.load_ms_total,
                static_cast<unsigned long long>(t.textures), static_cast<unsigned long long>(t.textures_missing),
                static_cast<double>(peak) / 1048576.0, meshes_live, mesh_vertices, mesh_triangles, textures_live);
    for (const far_world::BlockInfo& b : cache->blocks()) {
        std::string layers;
        for (int l = 0; l < far_world::kLayerCount; ++l)
            if (b.layers[static_cast<std::size_t>(l)].mesh != 0u)
                layers += std::string(far_world::kLayerTags[l]) + " ";
        std::printf("  block %3d %-9s loads %u evictions %u bytes %8zu prio %.3g backdrop %d wide %d bounds (%.0f %.0f %.0f)-(%.0f %.0f %.0f) %s\n",
                    b.id,
                    b.state == far_world::BlockState::Resident ? "resident"
                    : b.state == far_world::BlockState::NoArchive ? "none"
                    : b.state == far_world::BlockState::Failed ? "FAILED"
                    : b.state == far_world::BlockState::Queued ? "queued" : "absent",
                    b.loads, b.evictions, b.measured_bytes, b.priority, b.backdrop_only ? 1 : 0, b.stage_wide ? 1 : 0,
                    b.bounds.lo[0], b.bounds.lo[1], b.bounds.lo[2], b.bounds.hi[0], b.bounds.hi[1], b.bounds.hi[2],
                    layers.c_str());
    }
    // Collision: what far entities would get.
    const far_world::WorldCollision* coll = cache->collision();
    if (coll == nullptr || far_world::active_collision() != coll) {
        std::printf("collision: NOT published\n");
        return 1;
    }
    float lo[3], hi[3];
    coll->bounds(lo, hi);
    std::printf("collision: %zu blocks, %zu triangles, %.2f MiB, bounds (%.0f %.0f %.0f)-(%.0f %.0f %.0f)\n",
                coll->block_count(), coll->triangle_count(), static_cast<double>(coll->bytes()) / 1048576.0, lo[0],
                lo[1], lo[2], hi[0], hi[1], hi[2]);
    unsigned grounds = 0, hits = 0;
    for (const auto& [id, box] : input.records) {
        const float top[3] = {0.5f * (box.lo[0] + box.hi[0]), box.hi[1] + 100.0f, 0.5f * (box.lo[2] + box.hi[2])};
        far_world::RayHit hit;
        ++grounds;
        if (coll->ground_below(top, 20000.0f, &hit)) {
            ++hits;
            if (hits <= 8)
                std::printf("  ground under region of block %d at (%.0f, %.0f): y %.1f (block %d, normal %.2f %.2f %.2f)\n",
                            id, top[0], top[2], hit.point[1], hit.block, hit.normal[0], hit.normal[1], hit.normal[2]);
        }
    }
    std::vector<far_world::WorldCollision::TriangleRef> near;
    const float centre[3] = {0.5f * (lo[0] + hi[0]), 0.5f * (lo[1] + hi[1]), 0.5f * (lo[2] + hi[2])};
    coll->triangles_near(centre, 500.0f, &near);
    std::printf("collision queries: ground under %u region centres, %u hit; %zu triangles within 500 of the centre; "
                "%llu triangle tests\n",
                grounds, hits, near.size(), static_cast<unsigned long long>(coll->stats().triangle_tests));
    cache.reset();
    std::printf("after release: meshes live %zu, textures live %zu\n", meshes_live, textures_live);
    return t.load_failures == 0u && meshes_live == 0u && textures_live == 0u ? 0 : 1;
}
