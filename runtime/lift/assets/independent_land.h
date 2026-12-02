#pragma once

// Platform-independent land sectors drawn natively (distance-streaming-re r4-04 target T1).
//
// The disc stores almost every land world with GameCube prepared vertex data (sector extension chunk 0x510): the
// reader 0x804662B0 turns it into the sector's resource entry and the lifted renderer imports that entry
// (import_prepared_mesh). A world stored as plain RenderWare (the .RP2 members; on this disc stg0403 block 68 only,
// r4-04 noprep census) carries no prepared data: the original GC driver builds the drawable data when the sector is
// first drawn - node 0x80464FF4 finds repEntry (sector +0x34) empty, its instance callback 0x80464F60 calls the
// instancer 0x8046E518, which allocates a resource entry (0x804818C8, evictable, rebuilt on eviction or a mesh serial
// change) and writes GX vertex arrays (the sector's arrays one to one, in the default vertex format 0x805E2748 set by
// 0x80463FFC: F32 positions / normals / UVs, RGBA8 colours) and one indexed display list per mesh of the mesh header
// (GX_TRIANGLESTRIP 0x98 when the world flag 0x1 is set, else GX_TRIANGLES 0x90; each vertex names the mesh's index
// into every array).
//
// Here the same sector becomes a native mesh from the arrays the game's world reader left in guest memory, read once
// per sector lifetime, without the GC resource arena, its LRU eviction or the big-endian display-list encoding. The
// mesh is the one the prepared-data importer would make of the instancer's output: one vertex per distinct index in
// first-reference order (meshes in mesh-header order, strip vertices in list order), triangles from strips with the
// one strip convention (append_strip_triangles), submesh j = mesh j with material j. Normals are not imported: the
// land is drawn unlit and prelit (RwDriver::pipeline_sector), as the prepared sectors, whose data carry none.
// runtime/tests/plain_land_reference_tests.cpp runs the original instancer on the same memory and compares.

#include <cstdint>
#include <string>
#include <vector>

#include "assets/bytes.h"
#include "assets/geometry_import.h"

namespace shadow::assets {

// RpWorld / RpWorldSector / RpMeshHeader words the instancer 0x8046E518 reads (VERIFIED: ghidra decomp 8046E518.c,
// 8046E308.c, 80464FF4.c; offsets from the start of each object).
namespace independent_layout {
constexpr std::uint32_t kWorldFlags = 0x08;       // RpWorld flags: 0x1 tristrip, 0x4 / 0x80 textured, 0x8 prelit
constexpr std::uint32_t kWorldUvSets = 0x20;      // s32 number of UV sets (read when flags & 0x84)
constexpr std::uint32_t kSectorPositions = 0x08;  // RwV3d*
constexpr std::uint32_t kSectorUvSets = 0x10;     // RwTexCoords*[8]
constexpr std::uint32_t kSectorPrelit = 0x30;     // RwRGBA*
constexpr std::uint32_t kSectorRepEntry = 0x34;   // RwResEntry*: 0 for a plain-format sector not yet instanced
constexpr std::uint32_t kSectorMesh = 0x78;       // RpMeshHeader*
constexpr std::uint32_t kSectorVertexCount = 0x82;  // u16
constexpr std::uint32_t kMeshHeaderCount = 0x04;  // u16
constexpr std::uint32_t kMeshHeaderSerial = 0x06;  // u16: a change makes the original rebuild (0x80464FF4)
constexpr std::uint32_t kMeshFirst = 0x10;        // RpMesh[count]: {RxVertexIndex* indices, u32 count, material*}
constexpr std::uint32_t kMeshStride = 12;
constexpr std::uint32_t kMeshIndices = 0x00;
constexpr std::uint32_t kMeshIndexCount = 0x04;
constexpr std::uint32_t kIndexBytes = 2;          // RxVertexIndex: big-endian u16 (VERIFIED by the reference test)
constexpr std::uint32_t kFlagTristrip = 0x01;
constexpr std::uint32_t kFlagTextured = 0x04;
constexpr std::uint32_t kFlagPrelit = 0x08;
constexpr std::uint32_t kFlagTextured2 = 0x80;
constexpr std::uint32_t kMaxMeshes = 4096;        // sanity bounds of a guest object (the disc's largest is far below)
constexpr std::uint32_t kMaxIndices = 1u << 20;
}  // namespace independent_layout

// One plain-format sector as the game holds it: big-endian arrays in guest memory, viewed through host pointers.
struct IndependentSector {
    std::uint32_t world_flags = 0;
    std::uint32_t uv_sets = 0;        // as the instancer counts them: world +0x20 when flags & 0x84, else 0
    std::uint32_t vertex_count = 0;
    ByteView positions;               // vertex_count x {f32 x, y, z}
    ByteView prelit;                  // vertex_count x RGBA8, or empty (flags & 0x8 clear)
    ByteView uv[2];                   // vertex_count x {f32 u, v}, or empty
    struct Mesh {
        ByteView indices;             // count x big-endian u16
        std::uint32_t count = 0;
    };
    std::vector<Mesh> meshes;         // mesh-header order
};

// The native mesh of a plain-format sector (see the file comment). False with `error` on inconsistent input (an index
// beyond the vertices, a missing array the flags announce, no triangles).
bool build_independent_sector(const IndependentSector& sector, WorldSector* out, std::string* error);

// A stable digest of everything build_independent_sector reads (64-bit FNV-1a over the flags, counts and bytes): the
// driver keeps it to notice a sector whose memory now holds another sector.
std::uint64_t independent_sector_digest(const IndependentSector& sector);

// Reads the sector's views from guest memory. `R` provides u16 r16(u32), u32 r32(u32) and ByteView view(u32 address,
// std::size_t bytes) (empty when the range is not guest memory). False with `error` when the objects are not readable.
template <class R>
bool read_independent_sector(R& r, std::uint32_t world, std::uint32_t sector, IndependentSector* out,
                             std::string* error) {
    namespace L = independent_layout;
    *out = IndependentSector{};
    const auto fail = [error](const char* what) {
        if (error != nullptr)
            *error = what;
        return false;
    };
    if (world == 0u || sector == 0u)
        return fail("no world or sector");
    out->world_flags = r.r32(world + L::kWorldFlags);
    out->vertex_count = r.r16(sector + L::kSectorVertexCount);
    const std::size_t nv = out->vertex_count;
    out->positions = r.view(r.r32(sector + L::kSectorPositions), nv * 12u);
    if (out->positions.data == nullptr)
        return fail("sector positions are not guest memory");
    if ((out->world_flags & L::kFlagPrelit) != 0u) {
        out->prelit = r.view(r.r32(sector + L::kSectorPrelit), nv * 4u);
        if (out->prelit.data == nullptr)
            return fail("sector prelit colours are not guest memory");
    }
    if ((out->world_flags & (L::kFlagTextured | L::kFlagTextured2)) != 0u) {
        out->uv_sets = r.r32(world + L::kWorldUvSets);
        for (std::uint32_t s = 0; s < out->uv_sets && s < 2u; ++s) {
            out->uv[s] = r.view(r.r32(sector + L::kSectorUvSets + 4u * s), nv * 8u);
            if (out->uv[s].data == nullptr)
                return fail("sector UV set is not guest memory");
        }
    }
    const std::uint32_t header = r.r32(sector + L::kSectorMesh);
    if (header == 0u)
        return fail("sector without a mesh header");
    const std::uint32_t count = r.r16(header + L::kMeshHeaderCount);
    if (count > L::kMaxMeshes)
        return fail("mesh header count out of range");
    out->meshes.resize(count);
    for (std::uint32_t j = 0; j < count; ++j) {
        const std::uint32_t mesh = header + L::kMeshFirst + j * L::kMeshStride;
        IndependentSector::Mesh& m = out->meshes[j];
        m.count = r.r32(mesh + L::kMeshIndexCount);
        if (m.count > L::kMaxIndices)
            return fail("mesh index count out of range");
        m.indices = r.view(r.r32(mesh + L::kMeshIndices), std::size_t{m.count} * L::kIndexBytes);
        if (m.count != 0u && m.indices.data == nullptr)
            return fail("mesh indices are not guest memory");
    }
    return true;
}

}  // namespace shadow::assets
