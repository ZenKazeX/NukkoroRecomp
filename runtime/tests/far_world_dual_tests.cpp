// Far World FW-T2: MatFX DUAL second pass on the cached land (runtime/src/far_world/stage_scene.h SubmeshMaterial,
// docs/far-world/REGION_VIS.md section 4d; record distance-streaming-re\r4-02-stage-specific-visibility README E4 / 3.4).
//
//   far_world_dual_tests <main.dol>
//
// Every block archive of every stage next to the DOL is parsed by the world cache's own parser. The guest draws a
// sector's meshes with their MatFX layers only when the sector runs the MatFX sector pipeline (its MatFX extension,
// 0x120, enabled: pipelines.cpp pipeline_sector), and a DUAL / DUALUVTRANSFORM material then gets the second pass
// (matfx_layers). Checks: every cached submesh carries the dual pass exactly when its triangles come from such a sector
// and material (recounted here from the parsed worlds); the land DUAL materials per stage are the asset census's (r4-02
// E4: Sky Troops 51, Prison Island 38, Glyphic Canyon 20, ...); the blend pairs and the dual textures missing from
// their stage's texCM are listed (a dual texture of a layer's own _TEX set is not in texCM).

#include <algorithm>
#include <cstdio>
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
#include "assets/chunk_stream.h"
#include "assets/geometry_import.h"
#include "far_world/stage_scene.h"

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

std::string upper(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: far_world_dual_tests <main.dol>\n");
        return 2;
    }
    const fs::path files = fs::path(argv[1]).parent_path().parent_path() / "files";
    if (!fs::is_directory(files)) {
        std::printf("FAIL: no game files at %s\n", files.string().c_str());
        return 1;
    }
    // r4-02 E4 / asset census: landscape materials with MatFX DUAL per stage (DUALUVTRANSFORM counted apart).
    const std::map<std::string, unsigned> census = {{"stg0402", 51}, {"stg0301", 38}, {"stg0201", 20}, {"stg0503", 17},
                                                    {"stg0404", 16}, {"stg0501", 15}, {"stg0600", 15}, {"stg0603", 10},
                                                    {"stg0302", 9},  {"stg0602", 3},  {"stg0300", 2}};
    const std::regex archive_name(R"((stg\d{4})_(\d+)\.one)", std::regex::icase);
    std::vector<fs::path> stage_dirs;
    for (const auto& e : fs::directory_iterator(files))
        if (e.is_directory())
            stage_dirs.push_back(e.path());
    std::sort(stage_dirs.begin(), stage_dirs.end());
    unsigned mismatches = 0, blend_other = 0, textures_missing = 0;
    std::map<std::pair<std::uint32_t, std::uint32_t>, unsigned> blends;
    std::set<std::string> missing_names;
    std::uint64_t dual_submeshes = 0, sectors_fx = 0;
    std::map<std::string, unsigned> dual_materials;
    for (const fs::path& dir : stage_dirs) {
        const std::string stage = dir.filename().string();
        std::set<std::string> dictionary;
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
                    dictionary.insert(upper(r.name));
        }
        unsigned stage_submeshes = 0;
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
                dual_materials[stage] += lg->dual_materials;
                sectors_fx += lg->matfx_sectors;
                for (std::size_t j = 0; j < lg->materials.size(); ++j) {
                    const far_world::SubmeshMaterial& sm = lg->materials[j];
                    if (!sm.dual)
                        continue;
                    ++dual_submeshes;
                    ++stage_submeshes;
                    blend_other += sm.dual_src == 5u && sm.dual_dst == 6u ? 0u : 1u;
                    ++blends[{sm.dual_src, sm.dual_dst}];
                    if (!sm.dual_texture.empty() && dictionary.count(upper(sm.dual_texture)) == 0u) {
                        ++textures_missing;
                        missing_names.insert(stage + ":" + sm.dual_texture);
                    }
                }
                // The recount: the layer's world imported again; its triangles in MatFX sectors with a DUAL /
                // DUALUVTRANSFORM material against the triangles of the plain submeshes that carry the pass.
                std::uint64_t want = 0, got = 0;
                const assets::ByteView view{bytes->data(), bytes->size()};
                assets::OneArchive one;
                std::string error;
                const assets::OneMember* member = nullptr;
                if (assets::parse_one_archive(view, &one, &error))
                    for (const assets::OneMember& om : one.members)
                        if (upper(om.name).find(far_world::kLayerTags[layer]) != std::string::npos) {
                            member = &om;
                            break;
                        }
                std::vector<std::uint8_t> world_bytes;
                if (member != nullptr && assets::read_one_member(view, one, *member, &world_bytes, &error)) {
                    const assets::ByteView wv{world_bytes.data(), world_bytes.size()};
                    std::vector<assets::Chunk> top;
                    if (assets::read_stream(wv, &top))
                        for (const assets::Chunk& c : top) {
                            assets::World w;
                            if (c.type != assets::chunk::kWorld || !assets::import_world(wv, c, &w, &error))
                                continue;
                            for (const assets::WorldSector& sec : w.sectors) {
                                if (!sec.matfx)
                                    continue;
                                for (const assets::MeshData::Submesh& sb : sec.mesh.submeshes)
                                    if (sb.material < w.materials.size() &&
                                        (w.materials[sb.material].effect == assets::EffectKind::Dual ||
                                         w.materials[sb.material].effect == assets::EffectKind::DualUvTransform))
                                        want += sb.index_count / 3u;
                            }
                            break;
                        }
                }
                for (std::size_t j = 0; j < lg->split_first && j < lg->materials.size(); ++j)
                    if (lg->materials[j].dual)
                        got += lg->mesh.submeshes[j].index_count / 3u;
                mismatches += want != got ? 1u : 0u;
            }
        }
        if (dual_materials[stage] != 0u || stage_submeshes != 0u)
            std::printf("  %s: %u land DUAL materials, %u cached submeshes with the dual pass\n", stage.c_str(),
                        dual_materials[stage], stage_submeshes);
    }
    std::printf("%llu cached submeshes with the dual pass; %llu sectors with MatFX on; %u blend pairs other than 5 / 6; "
                "%u dual textures not in texCM; %u layers whose dual triangles differ from the recount\n",
                static_cast<unsigned long long>(dual_submeshes), static_cast<unsigned long long>(sectors_fx), blend_other,
                textures_missing, mismatches);
    for (const auto& [stage, n] : census)
        check(dual_materials[stage] == n, stage + ": " + std::to_string(dual_materials[stage]) +
                                              " land DUAL materials, the census has " + std::to_string(n));
    check(mismatches == 0u, "every submesh has the dual pass exactly when its sector and material call for it");
    check(dual_submeshes > 0u && sectors_fx == 205u, "dual submeshes exist; the census's 205 MatFX sectors");
    std::printf("blend pairs (src / dst, RW enumeration):");
    for (const auto& [pair, n] : blends)
        std::printf(" %u/%u x%u", pair.first, pair.second, n);
    std::printf("\ndual textures not in texCM:");
    for (const std::string& n : missing_names)
        std::printf(" %s", n.c_str());
    std::printf("\n");
    for (const auto& [pair, n] : blends)
        check(pair.first >= 1u && pair.first <= 10u && pair.second >= 1u && pair.second <= 10u,
              "a dual blend factor outside the RW enumeration 1..10");
    std::printf("%s (%d failure(s))\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
