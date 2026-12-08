#include "far_world/stage_scene.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

#include "assets/archive.h"
#include "assets/bytes.h"
#include "assets/chunk_stream.h"
#include "assets/light_slots.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace far_world {

// The layer table's tags, in its order (0x8051E328 +0; 03 4.2).
const char* const kLayerTags[kLayerCount] = {"_N_",  "_D_", "_OS_", "_OSL_", "_O_", "_OW_", "_OL_", "_P_",
                                             "_AF_", "_A_", "_AL_", "_K_",   "_M_", "_G_",  "_GL_"};

namespace {

constexpr const char* kColiTag = "_COLI";   // 0x805F2CB4
constexpr const char* kTxdTag = ".TXD";     // 0x805F2CC4
constexpr std::uint32_t kWorldNative = 0x01000000u;
constexpr std::uint32_t kWorldPrelit = 0x08u;
constexpr std::uint32_t kWorldNormals = 0x10u;
constexpr std::uint32_t kWorldTextured = 0x04u;
constexpr std::uint32_t kWorldTextured2 = 0x80u;
// Frames without a TBlockManage before the scene lets its stage go (menus, a stage's teardown). A restart or a
// checkpoint continue destroys and rebuilds TBlockManage with the same BDT inside this window: the scene is kept.
constexpr std::uint64_t kStageGraceFrames = 120;
// (A region spanning at least kStageWideShare of the stage's BDT extent on both ground axes is stage-wide:
// far_world/region_vis.h.)

bool contains(const std::string& name, const char* tag) { return name.find(tag) != std::string::npos; }

std::string upper(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

const assets::OneMember* first_member(const assets::OneArchive& archive, const char* tag) {
    // The guest's FindSubstr (0x8004C878) from the first member: the first whose name contains the tag.
    for (const assets::OneMember& m : archive.members)
        if (contains(m.name, tag))
            return &m;
    return nullptr;
}

bool read_world(const assets::ByteView& archive_view, const assets::OneArchive& archive, const assets::OneMember& member,
                std::vector<std::uint8_t>* bytes, assets::Chunk* world, std::string* error) {
    if (!assets::read_one_member(archive_view, archive, member, bytes, error))
        return false;
    std::vector<assets::Chunk> top;
    const assets::ByteView view{bytes->data(), bytes->size()};
    if (!assets::read_stream(view, &top)) {
        *error = member.name + ": not a chunk stream";
        return false;
    }
    for (const assets::Chunk& c : top)
        if (c.type == assets::chunk::kWorld) {
            *world = c;
            return true;
        }
    *error = member.name + ": no world chunk";
    return false;
}

void grow(float lo[3], float hi[3], const std::vector<float>& positions) {
    for (std::size_t i = 0; i + 2 < positions.size(); i += 3)
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], positions[i + k]);
            hi[k] = std::max(hi[k], positions[i + k]);
        }
}

// Every atomic sector of a world in one mesh: vertex streams appended (a stream a sector lacks is filled with the
// value a missing stream draws as), indices grouped by foreign set and material so each pair is one submesh (with no
// region map, or no foreign triangle, one submesh per material in material order, as before the region rule).
std::unique_ptr<LayerGeometry> merge_world(assets::World& world, int block, const RegionMap* regions, bool glare) {
    auto out = std::make_unique<LayerGeometry>();
    out->world_format = world.format;
    bool colours = false, uv0 = false, uv1 = false, normals = false;
    for (const assets::WorldSector& s : world.sectors) {
        if (s.mesh.vertex_count == 0u || s.mesh.indices.empty())
            continue;
        colours = colours || !s.mesh.colours.empty();
        uv0 = uv0 || !s.mesh.uv0.empty();
        uv1 = uv1 || !s.mesh.uv1.empty();
        normals = normals || !s.mesh.normals.empty();
    }
    assets::MeshData& m = out->mesh;
    RegionGroups groups;
    // {foreign set, placeless, material}: placeless sorts after the placed triangles of the same set.
    std::map<std::tuple<std::uint16_t, bool, std::uint32_t>, std::vector<std::uint32_t>> by_group_material;
    // V7 (region_vis.h): the same triangles by {foreign set, placeless, material, near cluster}: the pieces of each
    // plain submesh, contiguous and in the plain set's order.
    std::map<std::tuple<std::uint16_t, bool, std::uint32_t, std::uint16_t>, std::vector<std::uint32_t>> by_near;
    std::map<std::tuple<std::uint32_t, std::int32_t, std::int32_t, std::int32_t>, std::uint16_t> near_index;
    const std::vector<Box>* own =
        regions != nullptr && block >= 0 && block < kRegionBlocks ? &regions->own[static_cast<std::size_t>(block)] : nullptr;
    // FW-T2: which materials draw a DUAL second pass. The game adds it per sector (the MatFX sector pipeline); a material
    // whose triangles lie in MatFX and in plain sectors is split by that (its MatFX part keyed with kDualKey), every
    // other material keeps its one key (so the submesh order of a layer without such a mix is unchanged).
    constexpr std::uint32_t kDualKey = 0x80000000u;
    std::vector<std::uint8_t> dual_effect(world.materials.size(), 0u), in_fx(world.materials.size(), 0u),
        in_plain(world.materials.size(), 0u);
    for (std::size_t i = 0; i < world.materials.size(); ++i) {
        const assets::EffectKind k = world.materials[i].effect;
        dual_effect[i] = k == assets::EffectKind::Dual || k == assets::EffectKind::DualUvTransform ? 1u : 0u;
        out->dual_materials += k == assets::EffectKind::Dual ? 1u : 0u;
    }
    for (const assets::WorldSector& s : world.sectors) {
        out->matfx_sectors += s.matfx ? 1u : 0u;
        if (s.mesh.vertex_count == 0u || s.mesh.indices.empty())
            continue;
        for (const assets::MeshData::Submesh& sub : s.mesh.submeshes)
            if (sub.material < world.materials.size())
                (s.matfx ? in_fx : in_plain)[sub.material] = 1u;
    }
    for (assets::WorldSector& s : world.sectors) {
        assets::MeshData& sm = s.mesh;
        if (sm.vertex_count == 0u || sm.indices.empty())
            continue;
        // The corridor lights onto their painted slots (assets/light_slots.h), as RwDriver::sector_mesh applies it
        // to the guest's own sectors: the submeshes whose texture is a frame of the blinking-light pattern.
        std::vector<bool> glow(sm.submeshes.size(), false);
        bool any_glow = false;
        for (std::size_t k = 0; k < sm.submeshes.size(); ++k) {
            const std::uint32_t mi = sm.submeshes[k].material;
            if (mi < world.materials.size() && world.materials[mi].texture.present &&
                world.materials[mi].texture.name.find("_zn055.") != std::string::npos) {
                glow[k] = true;
                any_glow = true;
            }
        }
        if (any_glow)
            out->light_slot_vertices += static_cast<std::uint32_t>(assets::fix_light_slots(sm, glow).moved_vertices);
        const std::uint32_t base = m.vertex_count;
        const std::size_t nv = sm.vertex_count;
        m.positions.insert(m.positions.end(), sm.positions.begin(), sm.positions.end());
        if (colours) {
            if (sm.colours.size() == nv * 4u)
                m.colours.insert(m.colours.end(), sm.colours.begin(), sm.colours.end());
            else
                m.colours.insert(m.colours.end(), nv * 4u, std::uint8_t{255});
        }
        if (uv0) {
            if (sm.uv0.size() == nv * 2u)
                m.uv0.insert(m.uv0.end(), sm.uv0.begin(), sm.uv0.end());
            else
                m.uv0.insert(m.uv0.end(), nv * 2u, 0.0f);
        }
        if (uv1) {
            if (sm.uv1.size() == nv * 2u)
                m.uv1.insert(m.uv1.end(), sm.uv1.begin(), sm.uv1.end());
            else
                m.uv1.insert(m.uv1.end(), nv * 2u, 0.0f);
        }
        if (normals) {
            if (sm.normals.size() == nv * 3u) {
                m.normals.insert(m.normals.end(), sm.normals.begin(), sm.normals.end());
            } else {
                for (std::size_t v = 0; v < nv; ++v) {
                    m.normals.push_back(0.0f);
                    m.normals.push_back(1.0f);
                    m.normals.push_back(0.0f);
                }
            }
        }
        m.vertex_count += sm.vertex_count;
        for (const assets::MeshData::Submesh& sub : sm.submeshes) {
            // FW-T2: a mixed dual material's MatFX part takes its own key (see kDualKey).
            const std::uint32_t key_material =
                s.matfx && sub.material < world.materials.size() && dual_effect[sub.material] != 0u &&
                        in_plain[sub.material] != 0u
                    ? sub.material | kDualKey
                    : sub.material;
            for (std::uint32_t i = 0; i + 2u < sub.index_count; i += 3u) {
                const std::uint32_t t[3] = {sm.indices[sub.first_index + i], sm.indices[sub.first_index + i + 1u],
                                            sm.indices[sub.first_index + i + 2u]};
                std::uint16_t group = 0;
                bool placeless = false;
                std::uint16_t cluster = 0;
                if (regions != nullptr && t[0] < nv && t[1] < nv && t[2] < nv) {
                    float centroid[3];
                    for (int k = 0; k < 3; ++k)
                        centroid[k] = (sm.positions[std::size_t{t[0]} * 3u + static_cast<std::size_t>(k)] +
                                       sm.positions[std::size_t{t[1]} * 3u + static_cast<std::size_t>(k)] +
                                       sm.positions[std::size_t{t[2]} * 3u + static_cast<std::size_t>(k)]) /
                                      3.0f;
                    group = groups.intern(foreign_regions(*regions, block, centroid));
                    if (group != 0)
                        ++out->foreign_triangles;
                    if (glare && far_world::placeless(*regions, centroid)) {
                        placeless = true;
                        ++out->placeless_triangles;
                    }
                    // V8b (spaces.h): the own boxes the triangle lies nearest to.
                    if (own != nullptr)
                        out->own_used |= nearest_own_boxes(*own, centroid);
                    // V7: d_own, its bucket and the bucket's spatial cell name the triangle's near cluster.
                    const float d_own = own != nullptr ? own_distance(*own, centroid) : 0.0f;
                    const std::uint32_t bucket = near_bucket(d_own);
                    if (bucket != 0u) {
                        const float cell = near_cell(bucket);
                        const auto key = std::make_tuple(bucket, static_cast<std::int32_t>(std::floor(centroid[0] / cell)),
                                                         static_cast<std::int32_t>(std::floor(centroid[1] / cell)),
                                                         static_cast<std::int32_t>(std::floor(centroid[2] / cell)));
                        const auto found = near_index.find(key);
                        if (found != near_index.end()) {
                            cluster = found->second;
                        } else if (out->clusters.size() < 0xFFFFu) {
                            cluster = static_cast<std::uint16_t>(out->clusters.size());
                            near_index.emplace(key, cluster);
                            NearLimit n;
                            for (int k = 0; k < 3; ++k)
                                n.lo[k] = n.hi[k] = centroid[k];
                            n.d_own = d_own;
                            out->clusters.push_back(n);
                        } else {
                            // Never reached by the shipped data: the last cluster takes the union (withholds more,
                            // never draws a triangle the rule withholds).
                            cluster = static_cast<std::uint16_t>(out->clusters.size() - 1u);
                        }
                        NearLimit& n = out->clusters[cluster];
                        for (int k = 0; k < 3; ++k) {
                            n.lo[k] = std::min(n.lo[k], centroid[k]);
                            n.hi[k] = std::max(n.hi[k], centroid[k]);
                        }
                        n.d_own = std::max(n.d_own, d_own);
                        ++out->near_triangles;
                    }
                }
                std::vector<std::uint32_t>& list = by_group_material[{group, placeless, key_material}];
                for (const std::uint32_t v : t)
                    list.push_back(base + v);
                std::vector<std::uint32_t>& split = by_near[{group, placeless, key_material, cluster}];
                for (const std::uint32_t v : t)
                    split.push_back(base + v);
            }
        }
        ++out->sectors;
    }
    out->region_groups = groups.sets();
    // FW-T1 (patterns.h): the world's materials' texture names in material order, as 0x8004FC8C walks them.
    out->world_textures.reserve(world.materials.size());
    for (const assets::MaterialRecord& r : world.materials)
        out->world_textures.push_back(r.texture.present ? r.texture.name : std::string{});
    const auto add_submesh = [&](const std::vector<std::uint32_t>& list, std::uint32_t key_material, std::uint16_t group,
                                 bool placeless, std::uint16_t cluster) {
        const std::uint32_t material = key_material & ~kDualKey;
        // FW-T2: the pass the game draws: a dual material in MatFX sectors only, or the MatFX part of a mixed one.
        const bool dual = material < world.materials.size() && dual_effect[material] != 0u &&
                          ((key_material & kDualKey) != 0u || (in_fx[material] != 0u && in_plain[material] == 0u));
        assets::MeshData::Submesh sub;
        sub.first_index = static_cast<std::uint32_t>(m.indices.size());
        sub.index_count = static_cast<std::uint32_t>(list.size());
        sub.material = static_cast<std::uint32_t>(out->materials.size());
        m.indices.insert(m.indices.end(), list.begin(), list.end());
        m.submeshes.push_back(sub);
        SubmeshMaterial sm;
        if (material < world.materials.size()) {
            const assets::MaterialRecord& r = world.materials[material];
            std::copy(r.colour, r.colour + 4, sm.colour);
            sm.textured = r.texture.present && (world.format & (kWorldTextured | kWorldTextured2)) != 0u;
            sm.texture = r.texture.name;
            sm.filter_address = r.texture.filter_address;
            sm.ka = r.ambient;
            if (dual) {
                // matfx_layers: DUAL's slot, or DUALUVTRANSFORM's second (the UV transform is in the other slot).
                for (std::uint32_t k = 0; k < r.slot_count && k < 2u; ++k) {
                    const assets::EffectSlot& slot = r.slots[k];
                    if (slot.type != 4u)
                        continue;
                    sm.dual = true;
                    sm.dual_texture = slot.texture.present ? slot.texture.name : std::string{};
                    sm.dual_filter = slot.texture.filter_address;
                    sm.dual_src = slot.src_blend;
                    sm.dual_dst = slot.dst_blend;
                    break;
                }
            }
        }
        sm.region_group = group;
        sm.placeless = placeless;
        sm.cluster = cluster;
        sm.world_material = material;
        out->materials.push_back(std::move(sm));
    };
    std::map<std::tuple<std::uint16_t, bool, std::uint32_t>, std::uint32_t> plain_index;
    for (auto& [key, list] : by_group_material) {
        if (list.empty())
            continue;
        plain_index[key] = static_cast<std::uint32_t>(out->materials.size());
        add_submesh(list, std::get<2>(key), std::get<0>(key), std::get<1>(key), 0);
    }
    out->split_first = static_cast<std::uint32_t>(out->materials.size());
    out->base_index_count = m.indices.size();
    // V7: the pieces, only for a plain submesh that holds a near cluster (every other submesh, and every layer
    // without clusters, is exactly as before). A plain submesh's pieces are contiguous; its own record names them.
    if (out->clusters.size() > 1u) {
        for (std::size_t i = 1; i < out->clusters.size(); ++i)
            near_merge(out->near_all, out->clusters[i]);
        build_near_groups(out->clusters, &out->near_groups, &out->near_order);
        for (auto it = by_near.begin(); it != by_near.end();) {
            const auto prefix = std::make_tuple(std::get<0>(it->first), std::get<1>(it->first), std::get<2>(it->first));
            auto end = it;
            bool any_cluster = false;
            while (end != by_near.end() && std::get<0>(end->first) == std::get<0>(prefix) &&
                   std::get<1>(end->first) == std::get<1>(prefix) && std::get<2>(end->first) == std::get<2>(prefix)) {
                any_cluster = any_cluster || std::get<3>(end->first) != 0u;
                ++end;
            }
            const auto plain = plain_index.find(prefix);
            if (any_cluster && plain != plain_index.end()) {
                const auto first = static_cast<std::uint32_t>(out->materials.size());
                for (auto k = it; k != end; ++k)
                    if (!k->second.empty())
                        add_submesh(k->second, std::get<2>(k->first), std::get<0>(k->first), std::get<1>(k->first),
                                    std::get<3>(k->first));
                out->materials[plain->second].piece_first = first;
                out->materials[plain->second].pieces = static_cast<std::uint32_t>(out->materials.size()) - first;
            }
            it = end;
        }
    }
    if (m.vertex_count == 0u || m.indices.empty())
        return nullptr;
    const float inf = std::numeric_limits<float>::infinity();
    float lo[3] = {inf, inf, inf}, hi[3] = {-inf, -inf, -inf};
    grow(lo, hi, m.positions);
    for (int k = 0; k < 3; ++k) {
        out->lo[k] = lo[k];
        out->hi[k] = hi[k];
    }
    m.bounds.x = 0.5f * (lo[0] + hi[0]);
    m.bounds.y = 0.5f * (lo[1] + hi[1]);
    m.bounds.z = 0.5f * (lo[2] + hi[2]);
    m.bounds.radius = 0.5f * std::sqrt((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) +
                                       (hi[2] - lo[2]) * (hi[2] - lo[2]));
    return out;
}

std::uint32_t uv_sets(std::uint32_t format) {
    const std::uint32_t n = (format >> 16) & 0xFFu;
    if (n != 0u)
        return n;
    return (format & kWorldTextured2) != 0u ? 2u : (format & kWorldTextured) != 0u ? 1u : 0u;
}

// A platform-independent atomic sector's triangle list (RpWorldSector: 44-byte header, positions, normals, prelit
// colours, UV sets, then RpTriangle {u16 vertIndex[3], u16 matIndex} per triangle; rpworld.h 3.7).
bool raw_sector_triangles(assets::ByteView bytes, const assets::Chunk& sector, std::uint32_t format,
                          BlockCollision* out, std::string* error) {
    std::vector<assets::Chunk> parts;
    if (!assets::children(bytes, sector, &parts)) {
        *error = "collision sector with a broken child run";
        return false;
    }
    const assets::Chunk* body = assets::find(parts, assets::chunk::kStruct);
    if (body == nullptr || body->size < 44u) {
        *error = "collision sector without its header";
        return false;
    }
    std::size_t p = body->body();
    const std::size_t end = body->end();
    const std::uint32_t nt = assets::load_le32(bytes.data + p + 4);
    const std::uint32_t nv = assets::load_le32(bytes.data + p + 8);
    p += 44u;
    const std::size_t need = std::size_t{nv} * 12u + ((format & kWorldNormals) != 0u ? std::size_t{nv} * 4u : 0u) +
                             ((format & kWorldPrelit) != 0u ? std::size_t{nv} * 4u : 0u) +
                             std::size_t{uv_sets(format)} * nv * 8u + std::size_t{nt} * 8u;
    if (end - p < need) {
        *error = "collision sector arrays run past its header";
        return false;
    }
    const std::uint32_t base = static_cast<std::uint32_t>(out->positions.size() / 3u);
    for (std::size_t i = 0; i < std::size_t{nv} * 3u; ++i)
        out->positions.push_back(assets::load_le_float(bytes.data + p + i * 4u));
    p += need - std::size_t{nt} * 8u;
    for (std::uint32_t t = 0; t < nt; ++t) {
        const std::uint8_t* tri = bytes.data + p + std::size_t{t} * 8u;
        const std::uint32_t a = assets::load_le16(tri), b = assets::load_le16(tri + 2), c = assets::load_le16(tri + 4);
        if (a >= nv || b >= nv || c >= nv) {
            *error = "collision triangle names a vertex beyond the sector's";
            return false;
        }
        out->indices.push_back(base + a);
        out->indices.push_back(base + b);
        out->indices.push_back(base + c);
    }
    return true;
}

bool walk_collision(assets::ByteView bytes, const assets::Chunk& node, std::uint32_t format, BlockCollision* out,
                    std::string* error, int depth) {
    if (depth > 64) {
        *error = "collision sector tree too deep";
        return false;
    }
    if (node.type == assets::chunk::kAtomicSector)
        return raw_sector_triangles(bytes, node, format, out, error);
    if (node.type == assets::chunk::kPlaneSector) {
        std::vector<assets::Chunk> kids;
        if (!assets::children(bytes, node, &kids)) {
            *error = "collision plane sector with a broken child run";
            return false;
        }
        for (const assets::Chunk& kid : kids)
            if ((kid.type == assets::chunk::kAtomicSector || kid.type == assets::chunk::kPlaneSector) &&
                !walk_collision(bytes, kid, format, out, error, depth + 1))
                return false;
    }
    return true;
}

}  // namespace

std::string block_archive_path(const std::string& stage, int block) {
    char buffer[160];
    // The guest's "%s/%s_%02d.one" (0x804ACAD0) with the BDT name twice.
    std::snprintf(buffer, sizeof(buffer), "%s/%s_%02d.one", stage.c_str(), stage.c_str(), block);
    return buffer;
}

std::string texcm_archive_path(const std::string& stage) {
    // "%s/%s_texCM.one" (0x804AC2CC).
    return stage + "/" + stage + "_texCM.one";
}

std::string dat_archive_path(const std::string& stage) { return stage + "/" + stage + "_dat.one"; }

unsigned default_workers() noexcept {
    const unsigned hw = std::thread::hardware_concurrency();
    return std::clamp(hw / 2u, 2u, 4u);
}

bool parse_stage_bdt(const ArchiveBytes& dat_one, std::vector<std::pair<int, Box>>* records) {
    const assets::ByteView view{dat_one.data, dat_one.size};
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
        // SetBDT 0x8003AB90 swaps the count and every record {+0, +4 x3, +0x10 x3, +0x1C}, then clamps the count to 168.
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

std::size_t mesh_bytes(const assets::MeshData& mesh) noexcept {
    return mesh.positions.size() * sizeof(float) + mesh.normals.size() * sizeof(float) + mesh.colours.size() +
           mesh.uv0.size() * sizeof(float) + mesh.uv1.size() * sizeof(float) +
           mesh.indices.size() * sizeof(std::uint32_t);
}

bool parse_block_geometry(const ArchiveBytes& archive, int block, BlockGeometry* out, const RegionMap* regions) {
    out->block = block;
    const assets::ByteView view{archive.data, archive.size};
    assets::OneArchive one;
    std::string error;
    if (!assets::parse_one_archive(view, &one, &error)) {
        out->error = "archive: " + error;
        return false;
    }
    out->coli_member = first_member(one, kColiTag) != nullptr;
    for (int layer = 0; layer < kLayerCount; ++layer) {
        const assets::OneMember* member = first_member(one, kLayerTags[layer]);
        if (member == nullptr)
            continue;
        std::vector<std::uint8_t> bytes;
        assets::Chunk chunk;
        if (!read_world(view, one, *member, &bytes, &chunk, &error)) {
            out->error += (out->error.empty() ? "" : "; ") + error;
            continue;  // the guest's loader keeps going too: that layer stays empty (03 5.6, world 0)
        }
        out->member_bytes += bytes.size();
        assets::World world;
        if (!assets::import_world(assets::ByteView{bytes.data(), bytes.size()}, chunk, &world, &error)) {
            out->error += (out->error.empty() ? "" : "; ") + member->name + ": " + error;
            continue;
        }
        out->layers[static_cast<std::size_t>(layer)] =
            merge_world(world, block, regions, layer == kLayerG || layer == kLayerG + 1);
    }
    return true;
}

bool parse_block_collision(const ArchiveBytes& archive, int block, BlockCollision* out, std::string* error) {
    out->block = block;
    const assets::ByteView view{archive.data, archive.size};
    assets::OneArchive one;
    if (!assets::parse_one_archive(view, &one, error))
        return false;
    const assets::OneMember* member = first_member(one, kColiTag);
    if (member == nullptr)
        return true;  // no collision in this block (backdrops; 03 5.8)
    std::vector<std::uint8_t> bytes;
    assets::Chunk chunk;
    if (!read_world(view, one, *member, &bytes, &chunk, error))
        return false;
    const assets::ByteView bv{bytes.data(), bytes.size()};
    std::vector<assets::Chunk> parts;
    if (!assets::children(bv, chunk, &parts)) {
        *error = "collision world with a broken child run";
        return false;
    }
    const assets::Chunk* body = assets::find(parts, assets::chunk::kStruct);
    if (body == nullptr || body->size < 40u) {
        *error = "collision world without its struct";
        return false;
    }
    const std::uint32_t format = assets::load_le32(bytes.data() + body->body() + 36);
    if ((format & kWorldNative) != 0u) {
        // Prepared (console) sectors: the importer's meshes carry the triangles.
        assets::World world;
        if (!assets::import_world(bv, chunk, &world, error))
            return false;
        for (const assets::WorldSector& s : world.sectors) {
            const auto base = static_cast<std::uint32_t>(out->positions.size() / 3u);
            out->positions.insert(out->positions.end(), s.mesh.positions.begin(), s.mesh.positions.end());
            for (const std::uint32_t i : s.mesh.indices)
                out->indices.push_back(base + i);
        }
        return true;
    }
    for (const assets::Chunk& part : parts)
        if ((part.type == assets::chunk::kAtomicSector || part.type == assets::chunk::kPlaneSector) &&
            !walk_collision(bv, part, format, out, error, 0))
            return false;
    return true;
}

bool parse_texture_set(const ArchiveBytes& archive, TextureSet* out) {
    const assets::ByteView view{archive.data, archive.size};
    assets::OneArchive one;
    std::string error;
    if (!assets::parse_one_archive(view, &one, &error)) {
        out->error = "archive: " + error;
        return false;
    }
    // LoadTexCM 0x80046BB4: the first member (index 2..14 in the guest's count) whose name contains ".TXD".
    const assets::OneMember* member = nullptr;
    for (std::size_t i = 0; i < one.members.size() && i < 13u; ++i)
        if (contains(one.members[i].name, kTxdTag)) {
            member = &one.members[i];
            break;
        }
    if (member == nullptr) {
        out->error = "no .TXD member";
        return false;
    }
    if (!assets::read_one_member(view, one, *member, &out->member, &error)) {
        out->error = member->name + ": " + error;
        return false;
    }
    const assets::ByteView bytes{out->member.data(), out->member.size()};
    std::vector<assets::Chunk> top;
    if (!assets::read_stream(bytes, &top)) {
        out->error = member->name + ": not a chunk stream";
        return false;
    }
    for (const assets::Chunk& c : top) {
        if (c.type != assets::chunk::kTextureDictionary)
            continue;
        assets::TextureDictionary dictionary;
        if (!assets::parse_texture_dictionary(bytes, c, &dictionary, &error)) {
            out->error = member->name + ": " + error;
            return false;
        }
        out->records = std::move(dictionary.textures);
        return true;
    }
    out->error = member->name + ": no texture dictionary";
    return false;
}

std::array<LayerClass, kLayerCount> classify_block(const BlockGeometry& geometry, const std::vector<Box>& region_boxes) {
    std::array<bool, kLayerCount> present{};
    for (int layer = 0; layer < kLayerCount; ++layer)
        present[static_cast<std::size_t>(layer)] = geometry.layers[static_cast<std::size_t>(layer)] != nullptr;
    return classify_block_layers(present, geometry.coli_member, [&](int layer) {
        const LayerGeometry& lg = *geometry.layers[static_cast<std::size_t>(layer)];
        // The plain set only: the V7 split set repeats the same triangles (LayerGeometry).
        const LayerTriangles triangles{lg.mesh.positions.data(), lg.mesh.positions.size() / 3u, lg.mesh.indices.data(),
                                       lg.base_index_count};
        return region_median_distance(triangles, region_boxes.data(), region_boxes.size());
    });
}

bool sphere_in_view(const Camera& camera, const float centre[3], float radius, float margin, float* pixels) noexcept {
    const float d[3] = {centre[0] - camera.position[0], centre[1] - camera.position[1], centre[2] - camera.position[2]};
    const float x = d[0] * camera.right[0] + d[1] * camera.right[1] + d[2] * camera.right[2];
    const float y = d[0] * camera.up[0] + d[1] * camera.up[1] + d[2] * camera.up[2];
    const float z = d[0] * camera.forward[0] + d[1] * camera.forward[1] + d[2] * camera.forward[2];
    if (z < camera.near_plane - radius)
        return false;
    const float wx = camera.window_x * margin, wy = camera.window_y * margin;
    // A plane through the eye with inward normal (-1, 0, wx) / |.| (and its mirror): the sphere is outside when its
    // centre lies farther than `radius` on the outer side.
    if (std::fabs(x) - wx * z > radius * std::sqrt(1.0f + wx * wx))
        return false;
    if (std::fabs(y) - wy * z > radius * std::sqrt(1.0f + wy * wy))
        return false;
    if (pixels != nullptr) {
        const float depth = std::max(z, radius);
        *pixels = depth > 0.0f ? radius * camera.pixel_focal / depth : std::numeric_limits<float>::infinity();
    }
    return true;
}

// ---- the scene --------------------------------------------------------------------------------------------------------

StageScene::StageScene(Options options, Sources sources, GpuSink sink)
    : options_(options), sources_(std::move(sources)), sink_(std::move(sink)) {
    const unsigned n = options_.workers != 0u ? std::min(options_.workers, 16u) : default_workers();
    for (unsigned i = 0; i < n; ++i)
        workers_.emplace_back([this] { worker_main(); });
}

StageScene::~StageScene() {
    stop(false);
    release_all();
}

void StageScene::stop(bool keep_gpu_handles) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        jobs_.clear();
    }
    work_cv_.notify_all();
    for (std::thread& t : workers_)
        if (t.joinable())
            t.join();
    workers_.clear();
    {
        // Nothing runs any more: every job of the build is either integrated, dropped from the queue or in results_.
        std::lock_guard<std::mutex> lock(mutex_);
        results_.clear();
        running_ = 0;
    }
    jobs_left_ = 0;
    if (keep_gpu_handles)
        sink_ = GpuSink{};  // the renderer is going away with every handle: nothing is given back one by one
}

void StageScene::worker_main() {
#if defined(_WIN32)
    // The build must not take time from the game thread while it runs ahead of the barrier: the workers run below it.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            work_cv_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (stopping_)
                return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
            ++running_;
        }
        const auto start = std::chrono::steady_clock::now();
        auto result = std::make_unique<Result>();
        result->job = job;
        ArchiveBytes bytes;
        if (job.kind == JobKind::Void) {
            // V10a (void_zones.h): the stage's .fog; only when an entry can be void, every block's land.
            result->verdicts = std::make_unique<std::array<VoidVerdict, kVoidFogEntries>>();
            std::array<VoidFogEntry, kVoidFogEntries> entries{};
            ArchiveBytes fog;
            const bool has_fog = sources_.read && sources_.read(job.path, &fog) &&
                                 parse_fog_file(fog.data, fog.size, &entries);
            fog = ArchiveBytes{};
            VoidStage stage;
            stage.records = job.records;
            if (has_fog && stage_void_census_needed(entries)) {
                const RegionMap map = build_region_map(job.records);
                for (const auto& [id, path] : job.archives) {
                    ArchiveBytes block;
                    if (!sources_.read || !sources_.read(path, &block))
                        continue;
                    BlockGeometry geometry;
                    if (!parse_block_geometry(block, id, &geometry, nullptr))
                        continue;
                    const std::vector<Box> none;
                    const std::vector<Box>& own =
                        id >= 0 && id < kRegionBlocks ? map.own[static_cast<std::size_t>(id)] : none;
                    add_void_census(geometry, id, classify_block(geometry, own), &stage);
                }
            }
            if (has_fog)
                *result->verdicts = classify_void_zones(entries, stage);
            result->ok = true;
        } else if (job.kind == JobKind::Spaces) {
            // V8b (spaces.h): the warp holes of the stage's four layout files; only when a link has two holes, every
            // block's _COLI (the walkable boxes) - the same members the collision jobs parse.
            std::vector<WarpHole> holes;
            for (const char* kind : kLayoutKinds) {
                ArchiveBytes layout;
                if (sources_.read && sources_.read(layout_file_path(job.path, kind), &layout))
                    read_warp_holes(layout.data, layout.size, kind, &holes);
            }
            // Every block's _COLI: the walkable boxes (V8b's spaces and V8c's passage blocks need them on every stage).
            std::vector<std::uint8_t> walkable;
            {
                std::vector<float> triangles;
                std::vector<int> triangle_blocks;
                for (const auto& [id, path] : job.archives) {
                    ArchiveBytes block;
                    if (!sources_.read || !sources_.read(path, &block))
                        continue;
                    BlockCollision coli;
                    std::string error;
                    if (!parse_block_collision(block, id, &coli, &error))
                        continue;
                    for (std::size_t t = 0; t + 2u < coli.indices.size(); t += 3u) {
                        triangle_blocks.push_back(id);
                        for (int v = 0; v < 3; ++v) {
                            const std::size_t at = std::size_t{coli.indices[t + static_cast<std::size_t>(v)]} * 3u;
                            if (at + 2u < coli.positions.size())
                                triangles.insert(triangles.end(), coli.positions.begin() + static_cast<std::ptrdiff_t>(at),
                                                 coli.positions.begin() + static_cast<std::ptrdiff_t>(at + 3u));
                            else
                                triangles.insert(triangles.end(), 3u, 0.0f);
                        }
                    }
                }
                walkable = box_walkable(job.records, triangles, triangle_blocks);
            }
            result->spaces = std::make_unique<SpaceMap>(build_space_map(job.records, walkable, holes));
            result->ok = true;
        } else if (!sources_.read || !sources_.read(job.path, &bytes)) {
            result->error = "cannot read " + job.path;
        } else {
            switch (job.kind) {
            case JobKind::Textures: {
                result->textures = std::make_unique<TextureSet>();
                result->ok = parse_texture_set(bytes, result->textures.get());
                result->error = result->textures->error;
                result->staging_bytes = result->textures->member.size();
                break;
            }
            case JobKind::Collision: {
                result->collision = std::make_unique<BlockCollision>();
                result->ok = parse_block_collision(bytes, job.block, result->collision.get(), &result->error);
                result->staging_bytes = result->collision->bytes();
                break;
            }
            case JobKind::Void:
            case JobKind::Spaces:
                break;  // handled above
            case JobKind::Geometry: {
                result->geometry = std::make_unique<BlockGeometry>();
                result->ok = parse_block_geometry(bytes, job.block, result->geometry.get(), job.regions.get());
                result->error = result->geometry->error;
                if (result->ok)
                    result->geometry->classes = classify_block(*result->geometry, job.boxes);
                for (const auto& layer : result->geometry->layers)
                    if (layer)
                        result->staging_bytes += mesh_bytes(layer->mesh);
                break;
            }
            }
        }
        bytes = ArchiveBytes{};  // the archive's bytes go back before the result is queued
        result->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            results_.push_back(std::move(result));
            --running_;
        }
        done_cv_.notify_all();
    }
}

void StageScene::submit(Job job) {
    ++jobs_left_;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    work_cv_.notify_one();
}

BlockInfo* StageScene::block_by_id(int id) noexcept {
    for (BlockInfo& b : blocks_)
        if (b.id == id)
            return &b;
    return nullptr;
}

void StageScene::release_all() {
    set_active_collision(nullptr);
    for (BlockInfo& b : blocks_)
        if (b.state == BlockState::Resident)
            release_block(b);
    for (auto& [name, t] : textures_) {
        if (t.handle != 0u && sink_.release_texture)
            sink_.release_texture(t.handle);
        memory_.release(Pool::Textures, t.bytes);
    }
    textures_.clear();
    if (collision_charged_ != 0u)
        memory_.release(Pool::Collision, collision_charged_);
    collision_charged_ = 0u;
    for (const BlockCollision& part : collision_parts_)
        memory_.release(Pool::Staging, part.bytes());
    collision_parts_.clear();
    collision_.reset();
    blocks_.clear();
    records_.clear();
    regions_.reset();
    spaces_.reset();
    spaces_ready_ = false;
    void_ready_ = false;
    void_flags_.fill(0u);
    stage_.clear();
    {
        // Results of the old stage that are still queued or arrive later are dropped by their epoch.
        std::lock_guard<std::mutex> lock(mutex_);
        jobs_.clear();
        results_.clear();
    }
    ++epoch_;
    jobs_left_ = 0;
    ready_ = false;
    refresh_telemetry();
}

void StageScene::release_block(BlockInfo& block) {
    for (ResidentLayer& layer : block.layers) {
        if (layer.mesh != 0u && sink_.release_mesh)
            sink_.release_mesh(layer.mesh);
        layer = ResidentLayer{};
    }
    memory_.release(Pool::Geometry, block.bytes);
    block.bytes = 0;
    block.state = BlockState::Absent;
}

void StageScene::inventory(const FrameInput& input) {
    stage_ = input.stage;
    records_ = input.records;
    regions_ = std::make_shared<const RegionMap>(build_region_map(records_));
    ++telemetry_.stages;
    build_start_ = std::chrono::steady_clock::now();
    build_worker_ms_ = 0.0;
    ready_ = false;
    const float inf = std::numeric_limits<float>::infinity();
    Box extent{{inf, inf, inf}, {-inf, -inf, -inf}};
    std::map<int, std::vector<Box>> by_block;
    for (const auto& [id, box] : records_) {
        if (id < 0 || id >= kMaxBlocks)
            continue;
        by_block[id].push_back(box);
        for (int k = 0; k < 3; ++k) {
            extent.lo[k] = std::min(extent.lo[k], box.lo[k]);
            extent.hi[k] = std::max(extent.hi[k], box.hi[k]);
        }
    }
    for (auto& [id, boxes] : by_block) {
        BlockInfo b;
        b.id = id;
        b.archive = block_archive_path(stage_, id);
        b.boxes = boxes;
        b.region = Box{{inf, inf, inf}, {-inf, -inf, -inf}};
        for (const Box& box : boxes)
            for (int k = 0; k < 3; ++k) {
                b.region.lo[k] = std::min(b.region.lo[k], box.lo[k]);
                b.region.hi[k] = std::max(b.region.hi[k], box.hi[k]);
            }
        const float sx = extent.hi[0] - extent.lo[0], sz = extent.hi[2] - extent.lo[2];
        b.stage_wide = sx > 0.0f && sz > 0.0f && (b.region.hi[0] - b.region.lo[0]) >= kStageWideShare * sx &&
                       (b.region.hi[2] - b.region.lo[2]) >= kStageWideShare * sz;
        // The guest's exists gate (0x801E2A28, the baked name list that equals the disc): a block whose archive is
        // not there is an empty resident slot for the guest (03 5.5) - nothing to build.
        b.state = sources_.exists && sources_.exists(b.archive) ? BlockState::Queued : BlockState::NoArchive;
        blocks_.push_back(std::move(b));
    }
    // The whole stage's build, queued at once. The long single jobs first (the V10a classifier parses every block's
    // land, the V8 space map every block's collision), so they run beside the per-block jobs; then the stage's texture
    // dictionary, every block's layer worlds, every block's collision.
    {
        Job job{JobKind::Void, -1, fog_file_path(stage_), epoch_};
        job.records = records_;
        for (const BlockInfo& b : blocks_)
            if (b.state != BlockState::NoArchive)
                job.archives.push_back({b.id, b.archive});
        submit(std::move(job));
    }
    if (options_.spaces) {
        Job job{JobKind::Spaces, -1, stage_, epoch_};  // `path` carries the stage name
        job.records = records_;
        for (const BlockInfo& b : blocks_)
            if (b.state != BlockState::NoArchive)
                job.archives.push_back({b.id, b.archive});
        submit(std::move(job));
    }
    const std::string texcm = texcm_archive_path(stage_);
    if (sources_.exists && sources_.exists(texcm))
        submit(Job{JobKind::Textures, -1, texcm, epoch_});
    for (const BlockInfo& b : blocks_)
        if (b.state != BlockState::NoArchive)
            submit(Job{JobKind::Geometry, b.id, b.archive, epoch_, b.boxes, regions_});
    for (const BlockInfo& b : blocks_)
        if (b.state != BlockState::NoArchive)
            submit(Job{JobKind::Collision, b.id, b.archive, epoch_});
}

bool StageScene::find_texture(const std::string& name, std::uint32_t* handle, bool* has_alpha) const {
    const auto found = textures_.find(upper(name));
    if (found == textures_.end() || found->second.handle == 0u)
        return false;
    *handle = found->second.handle;
    *has_alpha = found->second.has_alpha;
    return true;
}

const std::string& StageScene::dictionary_name(const std::string& name) const {
    const auto found = textures_.find(upper(name));
    return found != textures_.end() ? found->second.name : name;
}

void StageScene::integrate_textures(Result& result) {
    TextureSet& set = *result.textures;
    for (const assets::TextureRecord& record : set.records) {
        const std::string key = upper(record.name);
        if (textures_.count(key) != 0u)
            continue;  // the first of a name wins, as a dictionary lookup finds it
        StageTexture t;
        t.handle = sink_.texture ? sink_.texture(record) : 0u;
        t.has_alpha = record.has_alpha != 0u;
        t.name = record.name;
        // The decoded RGBA8 image with its generated mip chain (4/3 of level 0).
        t.bytes = std::size_t{record.width} * record.height * 4u * 4u / 3u;
        memory_.charge(Pool::Textures, t.bytes);
        textures_[key] = t;
        ++telemetry_.textures;
    }
}

void StageScene::integrate_geometry(Result& result) {
    BlockGeometry& g = *result.geometry;
    BlockInfo* block = block_by_id(g.block);
    if (block == nullptr || block->state != BlockState::Queued)
        return;
    const float inf = std::numeric_limits<float>::infinity();
    Box bounds{{inf, inf, inf}, {-inf, -inf, -inf}};
    bool any = false;
    std::size_t bytes = 0;
    block->triangles = 0;
    block->foreign_triangles = 0;
    block->near_triangles = 0;
    block->scene_foreign.reset();
    block->has_scene_bounds = false;
    block->light_only = false;
    block->own_used = 0u;
    block->space_code = 0u;
    block->space_coded = false;
    {
        bool any_layer = false, other = false;
        for (int layer = 0; layer < kLayerCount; ++layer) {
            if (!g.layers[static_cast<std::size_t>(layer)])
                continue;
            any_layer = true;
            other = other || (layer != kLayerG && layer != kLayerG + 1);
        }
        block->light_only = any_layer && !other;
    }
    // The layer classes, decided when the scene is built (the worker classified the geometry against the block's BDT
    // boxes).
    block->layer_class = g.classes;
    block->backdrop_only = true;
    {
        bool any_layer = false;
        for (const LayerClass c : g.classes) {
            any_layer = any_layer || c != LayerClass::Absent;
            block->backdrop_only = block->backdrop_only && (c == LayerClass::Absent || c == LayerClass::Backdrop);
        }
        block->backdrop_only = block->backdrop_only && any_layer;
    }
    block->classified = true;
    for (int layer = 0; layer < kLayerCount; ++layer) {
        std::unique_ptr<LayerGeometry>& lg = g.layers[static_cast<std::size_t>(layer)];
        if (!lg)
            continue;
        ResidentLayer& rl = block->layers[static_cast<std::size_t>(layer)];
        rl.world_format = lg->world_format;
        for (int k = 0; k < 3; ++k) {
            bounds.lo[k] = std::min(bounds.lo[k], lg->lo[k]);
            bounds.hi[k] = std::max(bounds.hi[k], lg->hi[k]);
        }
        any = true;
        rl.centre[0] = lg->mesh.bounds.x;
        rl.centre[1] = lg->mesh.bounds.y;
        rl.centre[2] = lg->mesh.bounds.z;
        rl.radius = lg->mesh.bounds.radius;
        rl.triangles = static_cast<std::uint32_t>(std::min(lg->base_index_count, lg->mesh.indices.size()) / 3u);
        for (const SubmeshMaterial& sm : lg->materials) {
            DrawMaterial dm;
            for (int k = 0; k < 4; ++k)
                dm.colour[k] = static_cast<float>(sm.colour[k]) / 255.0f;
            dm.filter_address = sm.filter_address;
            dm.ka = sm.ka;
            if (sm.dual) {
                // FW-T2: the dual pass (shared by the submeshes that draw the same one, at most 255 per layer).
                DualPass dp;
                if (!sm.dual_texture.empty()) {
                    const auto found = textures_.find(upper(sm.dual_texture));
                    if (found != textures_.end()) {
                        dp.texture = found->second.handle;
                        dp.has_alpha = found->second.has_alpha;
                    } else {
                        ++telemetry_.textures_missing;
                    }
                }
                dp.filter_address = sm.dual_filter;
                dp.src = sm.dual_src;
                dp.dst = sm.dual_dst;
                std::size_t k = 0;
                while (k < rl.duals.size() &&
                       !(rl.duals[k].texture == dp.texture && rl.duals[k].has_alpha == dp.has_alpha &&
                         rl.duals[k].filter_address == dp.filter_address && rl.duals[k].src == dp.src &&
                         rl.duals[k].dst == dp.dst))
                    ++k;
                if (k == rl.duals.size() && k < 255u)
                    rl.duals.push_back(dp);
                if (k < rl.duals.size())
                    dm.dual = static_cast<std::uint8_t>(k + 1u);
            }
            if (sm.textured) {
                const auto found = textures_.find(upper(sm.texture));
                if (found != textures_.end()) {
                    dm.texture = found->second.handle;
                    dm.has_alpha = found->second.has_alpha;
                } else {
                    ++telemetry_.textures_missing;
                }
            }
            rl.materials.push_back(dm);
        }
        rl.region_groups = std::move(lg->region_groups);
        for (std::size_t j = 0; j < lg->materials.size() && j < rl.materials.size(); ++j) {
            rl.materials[j].region_group = lg->materials[j].region_group;
            rl.materials[j].placeless = lg->materials[j].placeless;
            rl.materials[j].world_material = lg->materials[j].world_material;
        }
        rl.world_textures = std::move(lg->world_textures);
        rl.patterns.clear();
        rl.patterns_epoch = 0;
        // V7: the plain / split submesh sets and the near clusters, only for a layer with a split set.
        rl.near_layer.reset();
        if (lg->split_first < lg->materials.size()) {
            auto nl = std::make_unique<NearLayer>();
            nl->split_first = lg->split_first;
            nl->clusters = std::move(lg->clusters);
            nl->near_all = lg->near_all;
            nl->near_groups = std::move(lg->near_groups);
            nl->near_order = std::move(lg->near_order);
            nl->piece_first.resize(lg->split_first);
            nl->pieces.resize(lg->split_first);
            for (std::size_t j = 0; j < lg->split_first; ++j) {
                nl->piece_first[j] = lg->materials[j].piece_first;
                nl->pieces[j] = lg->materials[j].pieces;
            }
            for (std::size_t j = lg->split_first; j < lg->materials.size(); ++j)
                nl->piece_cluster.push_back(lg->materials[j].cluster);
            rl.near_layer = std::move(nl);
        }
        block->near_triangles += lg->near_triangles;
        block->triangles += rl.triangles;
        // V5: the block's scene geometry (not its region backdrops) - its foreign sets, and its bounds without glare.
        const LayerClass lc = block->layer_class[static_cast<std::size_t>(layer)];
        // V8b: where the geometry the region rules govern lies (a region backdrop is drawn only with its block current).
        if (lc != LayerClass::Backdrop)
            block->own_used |= lg->own_used;
        if (lc == LayerClass::Scene || lc == LayerClass::LocalDetail) {
            for (std::size_t gi = 1; gi < rl.region_groups.size(); ++gi)
                block->scene_foreign |= rl.region_groups[gi];
            if (layer != kLayerG && layer != kLayerG + 1) {
                if (!block->has_scene_bounds) {
                    block->scene_bounds = Box{{lg->lo[0], lg->lo[1], lg->lo[2]}, {lg->hi[0], lg->hi[1], lg->hi[2]}};
                    block->has_scene_bounds = true;
                } else {
                    for (int k = 0; k < 3; ++k) {
                        block->scene_bounds.lo[k] = std::min(block->scene_bounds.lo[k], lg->lo[k]);
                        block->scene_bounds.hi[k] = std::max(block->scene_bounds.hi[k], lg->hi[k]);
                    }
                }
            }
        }
        block->foreign_triangles += lg->foreign_triangles;
        rl.bytes = mesh_bytes(lg->mesh);
        rl.mesh = sink_.mesh ? sink_.mesh(std::move(lg->mesh)) : 0u;
        if (rl.mesh == 0u)
            rl.materials.clear();
        bytes += rl.bytes;
        lg.reset();
    }
    if (any) {
        block->bounds = bounds;
        block->has_bounds = true;
    }
    block->bytes = bytes;
    block->state = BlockState::Resident;
    memory_.charge(Pool::Geometry, bytes);
    ++telemetry_.loads_done;
}

void StageScene::integrate(Result& result) {
    memory_.release(Pool::Staging, result.staging_bytes);
    telemetry_.load_ms_total += result.ms;
    build_worker_ms_ += result.ms;
    if (!result.ok) {
        ++telemetry_.load_failures;
        std::fprintf(stderr, "[far-world] stage scene %s: %s\n", result.job.path.c_str(),
                     result.error.empty() ? "failed" : result.error.c_str());
        if (result.job.kind == JobKind::Geometry) {
            if (BlockInfo* b = block_by_id(result.job.block))
                b->state = BlockState::Failed;
        } else if (result.job.kind == JobKind::Void) {
            void_ready_ = true;  // no flags: every zone a limit zone
        } else if (result.job.kind == JobKind::Spaces) {
            spaces_ready_ = true;  // no map: no V8 rule
        }
        return;  // a failed texture dictionary: materials draw untextured; a failed collision block: no part
    }
    switch (result.job.kind) {
    case JobKind::Textures:
        integrate_textures(result);
        break;
    case JobKind::Collision:
        if (!result.collision->indices.empty()) {
            memory_.charge(Pool::Staging, result.collision->bytes());
            collision_parts_.push_back(std::move(*result.collision));
        }
        break;
    case JobKind::Geometry:
        integrate_geometry(result);
        break;
    case JobKind::Spaces:
        spaces_ready_ = true;
        spaces_ = std::move(result.spaces);
        if (spaces_ && (spaces_in_use(*spaces_) || !spaces_->notes.empty()))
            std::fprintf(stderr, "[far-world] V8 %s: %s (%.1f ms)\n", stage_.c_str(), describe_spaces(*spaces_).c_str(),
                         result.ms);
        break;
    case JobKind::Void:
        void_ready_ = true;
        for (unsigned i = 0; i < kVoidFogEntries; ++i) {
            const VoidVerdict& v = (*result.verdicts)[i];
            void_flags_[i] = v.is_void ? 1u : 0u;
            if (v.used && v.fog_on)
                std::fprintf(stderr,
                             "[far-world] V10a %s e%u: %s (black %d, horizon %d, beyond far %.3f median / %.3f max over %u "
                             "eye blocks): %s\n",
                             stage_.c_str(), i, v.is_void ? "void" : "limit", v.black ? 1 : 0, v.horizon ? 1 : 0,
                             static_cast<double>(v.hidden_median), static_cast<double>(v.hidden_max), v.eye_blocks,
                             v.reason.c_str());
        }
        break;
    }
}

void StageScene::complete() {
    if (ready_ || !has_stage())
        return;
    // The barrier: every job of this stage's build (the game thread waits; the workers run on).
    const auto wait_start = std::chrono::steady_clock::now();
    std::vector<std::unique_ptr<Result>> done;
    done.reserve(jobs_left_);
    {
        std::unique_lock<std::mutex> lock(mutex_);
        while (jobs_left_ != 0u) {
            done_cv_.wait(lock, [this] { return !results_.empty() || stopping_; });
            if (stopping_ && results_.empty())
                break;
            while (!results_.empty()) {
                std::unique_ptr<Result> r = std::move(results_.front());
                results_.pop_front();
                if (r->job.epoch != epoch_)
                    continue;  // a job of a stage the scene has left
                done.push_back(std::move(r));
                if (jobs_left_ != 0u)
                    --jobs_left_;
            }
        }
    }
    const double wait_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wait_start).count();
    // Integration in a fixed order, whatever order the workers finished in: the classifier and the space map, the
    // texture dictionary (materials resolve against it), the blocks' layer worlds in ascending id (the renderer's
    // handles are then the same in every run), their collision parts in ascending id.
    const auto rank = [](JobKind k) {
        switch (k) {
        case JobKind::Void: return 0;
        case JobKind::Spaces: return 1;
        case JobKind::Textures: return 2;
        case JobKind::Geometry: return 3;
        case JobKind::Collision: return 4;
        }
        return 5;
    };
    std::stable_sort(done.begin(), done.end(), [&](const std::unique_ptr<Result>& a, const std::unique_ptr<Result>& b) {
        const int ra = rank(a->job.kind), rb = rank(b->job.kind);
        return ra != rb ? ra < rb : a->job.block < b->job.block;
    });
    for (std::unique_ptr<Result>& r : done) {
        memory_.charge(Pool::Staging, r->staging_bytes);  // released by integrate()
        integrate(*r);
    }
    ready_ = true;
    if (!void_ready_)
        void_ready_ = true;  // (no classifier result: every zone a limit zone)
    if (!spaces_ready_ && options_.spaces)
        spaces_ready_ = true;
    telemetry_.wait_ms_total += wait_ms;
    refresh_telemetry();

    SceneRecord rec;
    rec.stage = stage_;
    rec.workers = static_cast<unsigned>(workers_.size());
    rec.build_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - build_start_).count();
    rec.wait_ms = wait_ms;
    rec.worker_ms = build_worker_ms_;
    for (const BlockInfo& b : blocks_) {
        ++rec.blocks;
        rec.blocks_with_archive += b.state != BlockState::NoArchive ? 1u : 0u;
        rec.blocks_built += b.state == BlockState::Resident ? 1u : 0u;
        rec.blocks_failed += b.state == BlockState::Failed ? 1u : 0u;
        rec.triangles += b.triangles;
        for (const ResidentLayer& l : b.layers)
            if (l.mesh != 0u) {
                ++rec.layers;
                rec.submeshes += l.materials.size();
            }
    }
    rec.textures = textures_.size();
    rec.textures_missing = telemetry_.textures_missing;
    rec.geometry_bytes = memory_.stats(Pool::Geometry).bytes;
    rec.texture_bytes = memory_.stats(Pool::Textures).bytes;
    std::size_t staged = 0;
    for (const BlockCollision& part : collision_parts_)
        staged += part.bytes();
    rec.collision_bytes = collision_ ? collision_->bytes() : staged;
    rec.total_bytes = rec.geometry_bytes + rec.texture_bytes + rec.collision_bytes;
    std::fprintf(stderr,
                 "[far-world] stage scene %s: %u/%u blocks built (%u failed, %u without archive), %llu layer worlds, "
                 "%llu triangles, %llu textures (%llu names not found); memory %.2f MiB (geometry %.2f, textures %.2f, "
                 "collision %.2f); build %.1f ms wall, game-thread wait %.1f ms, worker time %.1f ms on %u workers\n",
                 rec.stage.c_str(), rec.blocks_built, rec.blocks_with_archive, rec.blocks_failed,
                 rec.blocks - rec.blocks_with_archive, static_cast<unsigned long long>(rec.layers),
                 static_cast<unsigned long long>(rec.triangles), static_cast<unsigned long long>(rec.textures),
                 static_cast<unsigned long long>(rec.textures_missing), static_cast<double>(rec.total_bytes) / 1048576.0,
                 static_cast<double>(rec.geometry_bytes) / 1048576.0, static_cast<double>(rec.texture_bytes) / 1048576.0,
                 static_cast<double>(rec.collision_bytes) / 1048576.0, rec.build_ms, rec.wait_ms, rec.worker_ms,
                 rec.workers);
    scene_records_.push_back(std::move(rec));
}

bool StageScene::void_zones(const std::string& stage, std::array<std::uint8_t, kVoidFogEntries>* flags) {
    if (stage_.empty() || upper(stage) != upper(stage_))
        return false;
    complete();
    if (!void_ready_)
        return false;
    *flags = void_flags_;
    return true;
}

const SpaceMap* StageScene::spaces(const std::string& stage) {
    if (stage_.empty() || (stage != stage_ && upper(stage) != upper(stage_)))
        return nullptr;
    complete();
    return spaces_ready_ ? spaces_.get() : nullptr;
}

void StageScene::publish_collision() {
    // The publication point (world_collision.h "Determinism"): the scene is complete (every collision part parsed),
    // the parts in ascending block order.
    complete();
    std::size_t staged = 0;
    for (const BlockCollision& part : collision_parts_)
        staged += part.bytes();
    memory_.release(Pool::Staging, staged);
    std::stable_sort(collision_parts_.begin(), collision_parts_.end(),
                     [](const BlockCollision& a, const BlockCollision& b) { return a.block < b.block; });
    collision_ = std::make_unique<WorldCollision>(std::move(collision_parts_));
    collision_parts_.clear();
    collision_charged_ = collision_->bytes();
    memory_.charge(Pool::Collision, collision_charged_);
    set_active_collision(collision_.get());
}

void StageScene::update(const FrameInput& input) {
    frame_ = input.frame;
    if (!input.has_stage) {
        if (has_stage() && ++frames_without_stage_ > kStageGraceFrames)
            release_all();  // the stage was left
    } else {
        if (has_stage() && frames_without_stage_ != 0u && input.stage == stage_ &&
            input.records.size() == records_.size() && !scene_records_.empty() && scene_records_.back().stage == stage_)
            ++scene_records_.back().reuses;  // the same stage's BDT again (restart / continue): the scene is kept
        frames_without_stage_ = 0;
        if (input.stage != stage_ || input.records.size() != records_.size()) {
            release_all();
            inventory(input);
        }
    }
    if (!has_stage()) {
        refresh_telemetry();
        return;
    }
    // The guest's first area is resident: the stage starts at the latest now (0x801773CC waits for +0x979). The scene
    // is complete before it (normally already, at the first land layer drawn), and the collision is published.
    if (input.stage_ready) {
        complete();
        if (!collision_)
            publish_collision();
    }
    refresh_telemetry();
}

void StageScene::note_frame_draws(std::uint64_t blocks, std::uint64_t draws, std::uint64_t misses) noexcept {
    telemetry_.drawn_blocks_frame = blocks;
    telemetry_.draws_frame = draws;
    telemetry_.draws_total += draws;
    telemetry_.misses_frame = misses;
    telemetry_.misses_total += misses;
}

void StageScene::note_region_frame(std::uint64_t hidden, std::uint64_t forced_out, std::uint64_t colocated,
                                   std::uint64_t placeless, std::uint64_t near_split, std::uint64_t near_hidden,
                                   std::uint64_t space_hidden) noexcept {
    telemetry_.space_hidden_total += space_hidden;
    telemetry_.near_split_layers_total += near_split;
    telemetry_.near_hidden_total += near_hidden;
    telemetry_.colocated_hidden_total += colocated;
    telemetry_.placeless_hidden_total += placeless;
    telemetry_.region_hidden_frame = hidden;
    telemetry_.region_hidden_total += hidden;
    telemetry_.forced_out_frame = forced_out;
    telemetry_.forced_out_total += forced_out;
}

void StageScene::refresh_telemetry() {
    Telemetry& t = telemetry_;
    t.stage = stage_;
    t.scene_ready = ready_;
    t.geometry_bytes = memory_.stats(Pool::Geometry).bytes;
    t.texture_bytes = memory_.stats(Pool::Textures).bytes;
    t.collision_bytes = memory_.stats(Pool::Collision).bytes;
    t.staging_bytes = memory_.stats(Pool::Staging).bytes;
    t.resident_bytes = memory_.total_bytes();
    t.peak_bytes = memory_.total_peak();
    t.blocks = static_cast<unsigned>(blocks_.size());
    t.blocks_with_archive = 0;
    t.blocks_resident = 0;
    t.foreign_triangles = 0;
    t.near_triangles = 0;
    for (const BlockInfo& b : blocks_) {
        t.blocks_with_archive += b.state != BlockState::NoArchive ? 1u : 0u;
        t.blocks_resident += b.state == BlockState::Resident ? 1u : 0u;
        if (b.state == BlockState::Resident) {
            t.foreign_triangles += b.foreign_triangles;
            t.near_triangles += b.near_triangles;
        }
    }
    t.jobs_in_flight = jobs_left_;
    t.collision_ready = collision_ != nullptr;
    t.collision_triangles = collision_ ? collision_->triangle_count() : 0u;
}

std::string StageScene::summary() const {
    const Telemetry& t = telemetry_;
    char line[256];
    std::snprintf(line, sizeof(line),
                  "Stage Scene %s %s %.1f MiB (geo %.1f tex %.1f coll %.1f) blocks %u/%u drawn %llu jobs %u miss %llu",
                  t.stage.empty() ? "-" : t.stage.c_str(), t.scene_ready ? "ready" : "building",
                  static_cast<double>(t.resident_bytes) / 1048576.0, static_cast<double>(t.geometry_bytes) / 1048576.0,
                  static_cast<double>(t.texture_bytes) / 1048576.0, static_cast<double>(t.collision_bytes) / 1048576.0,
                  t.blocks_resident, t.blocks_with_archive, static_cast<unsigned long long>(t.drawn_blocks_frame),
                  t.jobs_in_flight, static_cast<unsigned long long>(t.misses_frame));
    return line;
}

void add_void_census(const BlockGeometry& geometry, int block, const std::array<LayerClass, kLayerCount>& classes,
                     VoidStage* out) {
    bool horizon = false;
    for (int layer = 0; layer < kLayerCount; ++layer) {
        const auto l = static_cast<std::size_t>(layer);
        const std::unique_ptr<LayerGeometry>& lg = geometry.layers[l];
        if (!lg)
            continue;
        if (layer == kLayerN || layer == kLayerD) {
            horizon = horizon || classes[l] == LayerClass::Backdrop;
            continue;  // unfogged: the backdrop / local detail layers (flags 0x28)
        }
        if (layer == kLayerG || layer == kLayerG + 1)
            continue;  // glare: unfogged (flags 0x98)
        const std::vector<float>& p = lg->mesh.positions;
        const std::size_t indices = std::min(lg->base_index_count, lg->mesh.indices.size());
        for (std::size_t i = 0; i + 2u < indices + 0u && i + 2u < lg->mesh.indices.size(); i += 3u) {
            const std::uint32_t t[3] = {lg->mesh.indices[i], lg->mesh.indices[i + 1u], lg->mesh.indices[i + 2u]};
            if (std::size_t{t[0]} * 3u + 2u >= p.size() || std::size_t{t[1]} * 3u + 2u >= p.size() ||
                std::size_t{t[2]} * 3u + 2u >= p.size())
                continue;
            const float* a = p.data() + std::size_t{t[0]} * 3u;
            const float* b = p.data() + std::size_t{t[1]} * 3u;
            const float* c = p.data() + std::size_t{t[2]} * 3u;
            const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            const float v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
            const float x = u[1] * v[2] - u[2] * v[1], y = u[2] * v[0] - u[0] * v[2], z = u[0] * v[1] - u[1] * v[0];
            out->areas.push_back(0.5f * std::sqrt(x * x + y * y + z * z));
            for (int k = 0; k < 3; ++k)
                out->centroids.push_back((a[k] + b[k] + c[k]) / 3.0f);
        }
    }
    if (horizon)
        out->horizon_blocks.push_back(block);
}

std::string fog_file_path(const std::string& stage) { return stage + "/" + stage + ".fog"; }

}  // namespace far_world
