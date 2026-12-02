#include "assets/independent_land.h"

#include <unordered_map>

namespace shadow::assets {

namespace {

bool fail(std::string* error, const std::string& what) {
    if (error != nullptr)
        *error = what;
    return false;
}

}  // namespace

bool build_independent_sector(const IndependentSector& sector, WorldSector* out, std::string* error) {
    namespace L = independent_layout;
    *out = WorldSector{};
    const std::size_t nv = sector.vertex_count;
    if (sector.positions.size < nv * 12u)
        return fail(error, "sector positions shorter than its vertex count");
    const bool prelit = (sector.world_flags & L::kFlagPrelit) != 0u;
    if (prelit && sector.prelit.size < nv * 4u)
        return fail(error, "sector prelit colours shorter than its vertex count");
    const std::uint32_t uv_sets = sector.uv_sets < 2u ? sector.uv_sets : 2u;
    for (std::uint32_t s = 0; s < uv_sets; ++s)
        if (sector.uv[s].size < nv * 8u)
            return fail(error, "sector UV set shorter than its vertex count");
    const bool strips = (sector.world_flags & L::kFlagTristrip) != 0u;

    MeshData& mesh = out->mesh;
    out->attributes = 1u | (prelit ? 2u : 0u) | (uv_sets >= 1u ? 4u : 0u) | (uv_sets >= 2u ? 8u : 0u);
    // One native vertex per distinct sector vertex, numbered at its first reference (the order in which the
    // prepared-data importer meets the instancer's display-list vertices).
    std::vector<std::uint32_t> native_of(nv, 0xFFFFFFFFu);
    const auto vertex = [&](std::uint32_t index) -> std::uint32_t {
        if (native_of[index] != 0xFFFFFFFFu)
            return native_of[index];
        const std::uint8_t* p = sector.positions.data + std::size_t{index} * 12u;
        for (int k = 0; k < 3; ++k)
            mesh.positions.push_back(load_be_float(p + 4 * k));
        if (prelit) {
            const std::uint8_t* c = sector.prelit.data + std::size_t{index} * 4u;
            mesh.colours.insert(mesh.colours.end(), c, c + 4);
        }
        for (std::uint32_t s = 0; s < uv_sets; ++s) {
            const std::uint8_t* t = sector.uv[s].data + std::size_t{index} * 8u;
            std::vector<float>& uv = s == 0u ? mesh.uv0 : mesh.uv1;
            uv.push_back(load_be_float(t));
            uv.push_back(load_be_float(t + 4));
        }
        native_of[index] = mesh.vertex_count;
        return mesh.vertex_count++;
    };
    std::vector<std::uint32_t> run;
    for (std::size_t j = 0; j < sector.meshes.size(); ++j) {
        const IndependentSector::Mesh& m = sector.meshes[j];
        if (m.indices.size < std::size_t{m.count} * L::kIndexBytes)
            return fail(error, "mesh indices shorter than their count");
        run.resize(m.count);
        for (std::uint32_t i = 0; i < m.count; ++i) {
            const std::uint32_t index = load_be16(m.indices.data + std::size_t{i} * L::kIndexBytes);
            if (index >= nv)
                return fail(error, "mesh index beyond the sector's vertices");
            run[i] = vertex(index);
        }
        MeshData::Submesh sub;
        sub.first_index = static_cast<std::uint32_t>(mesh.indices.size());
        sub.material = static_cast<std::uint32_t>(j);
        if (strips) {
            append_strip_triangles(run.data(), run.size(), mesh.indices);
            ++out->strips;
            out->strip_vertices += m.count;
        } else {
            mesh.indices.insert(mesh.indices.end(), run.begin(), run.end() - run.size() % 3u);
        }
        sub.index_count = static_cast<std::uint32_t>(mesh.indices.size()) - sub.first_index;
        mesh.submeshes.push_back(sub);
    }
    if (mesh.vertex_count == 0u || mesh.indices.empty())
        return fail(error, "sector without triangles");
    mesh.bounds = bounding_sphere(mesh.positions);
    return true;
}

std::uint64_t independent_sector_digest(const IndependentSector& sector) {
    std::uint64_t h = 0xCBF29CE484222325ull;
    const auto word = [&h](std::uint32_t w) {
        for (int k = 0; k < 4; ++k)
            h = (h ^ ((w >> (8 * k)) & 0xFFu)) * 0x100000001B3ull;
    };
    const auto bytes = [&h, &word](const ByteView& v) {
        word(static_cast<std::uint32_t>(v.size));
        for (std::size_t i = 0; i < v.size; ++i)
            h = (h ^ v.data[i]) * 0x100000001B3ull;
    };
    word(sector.world_flags);
    word(sector.uv_sets);
    word(sector.vertex_count);
    bytes(sector.positions);
    bytes(sector.prelit);
    bytes(sector.uv[0]);
    bytes(sector.uv[1]);
    word(static_cast<std::uint32_t>(sector.meshes.size()));
    for (const IndependentSector::Mesh& m : sector.meshes) {
        word(m.count);
        bytes(m.indices);
    }
    return h;
}

}  // namespace shadow::assets
