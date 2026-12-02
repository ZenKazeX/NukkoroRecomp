// liveness-roots: reference-interpreter-only
// Plain-format land sectors (assets/independent_land.h, distance-streaming-re r4-04 T1) against the ORIGINAL builder.
//
// Mode 1 (default): stg0403 block 68 - the only land on the disc stored as plain RenderWare worlds (STG0403_G_68,
// _OS_68, _O_68 .RP2; r4-04 noprep census). For each world, the sector is laid out in the reference interpreter's
// memory as the game's world reader leaves it (RpWorld flags +0x08 / UV sets +0x20, RpWorldSector arrays +0x08 / +0x0C
// / +0x10 / +0x30, repEntry +0x34 = 0, mesh header +0x78 with big-endian u16 index lists, vertex count +0x82; the
// world's vertex-format plugin slot empty, so the default format 0x805E2748 applies, which the ORIGINAL 0x80463FFC
// fills first). Then the ORIGINAL instancer 0x8046E518 runs (pinned DOL words, reference interpreter) with the
// sector as owner, exactly as its instance callback 0x80464F60 calls it. Host doubles stand in for what is not data:
// RwResourcesAllocateResEntry 0x804818C8 (allocates from a test arena and fills the entry exactly as the instancer's
// own 0x2000000 branch does: {0, 0, size, owner, ownerRef, notify}, *ownerRef = entry), DCFlushRange 0x80372534 and
// GXInvalidateVtxCache 0x80395D38 (no cache here). The entry it writes is decoded and compared with the native mesh
// build_independent_sector makes from the same memory (read_independent_sector):
//   (A) display lists: one per mesh in mesh-header order, GX_TRIANGLESTRIP (0x98) when the world's tristrip flag is set,
//       one vertex per mesh index, every attribute index equal to the mesh index, every attribute byte equal to the
//       sector array's (positions, prelit RGBA, UV sets);
//   (B) triangles: the instancer's strips through the renderer's one strip convention vs the native mesh - every
//       triangle in order, every corner's position / colour / UV bits;
//   (C) when the output is one the prepared-data importer reads (no normals): import_prepared_mesh of the instancer's
//       entry (what the lifted renderer draws for a disc-prepared sector) equals the native mesh field by field;
//   (D) the Far World cache's reading of the same member (assets::import_world, the disc bytes) gives the same
//       triangles per mesh.
// Variants: the world flags as on the disc and with the light / normal flags cleared; garbage in the sector's tight
// bounding box (+0x60..+0x78, which the instancer hands its vertex writers) must not change the instancer's output.
// Negative controls: a flipped mesh index, a flipped colour byte and a reversed strip in the native input are detected.
//
// Mode 2 ("census"): every ONE archive under files/ - each world member's atomic sectors with vertices, by format:
// prepared (world flag 0x01000000: drawn by the prepared path, which must import) or plain (drawn by
// build_independent_sector, which must build and equal the disc reader's triangles). Lists every plain world by member
// name, every world with the instancer-variant flag 0x02000000 or a world-level vertex-format plugin (0x511), and every
// sector neither path can draw; fails on any of the last two kinds for a drawable (non-.BSP) member.
//
// usage: plain_land_reference_tests <sys/main.dol> [census]
#include "assets/archive.h"
#include "assets/chunk_stream.h"
#include "assets/geometry_import.h"
#include "assets/independent_land.h"
#include "gekko/cpu.h"
#include "gekko/gc_addr.h"
#include "gekko/guest_memory.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace gekko;
namespace assets = shadow::assets;
namespace fs = std::filesystem;

constexpr u32 kSda = 0x805EC500u, kSda2 = 0x805FA780u;
constexpr u32 kStack = 0x817E0000u, kFinish = 0x817FF000u;
constexpr u32 kInstancer = 0x8046E518u;        // generic world-sector instancer (r4-04 functions.tsv)
constexpr u32 kDefaultFormatFill = 0x80463FFCu;  // fills the default vertex format (called by 0x80463EC0)
constexpr u32 kDefaultFormat = 0x805E2748u;
constexpr u32 kFormatPluginOffset = 0x805F25CCu;  // the world plugin 0x511's offset word
constexpr u32 kAllocResEntry = 0x804818C8u;
constexpr u32 kDcFlushRange = 0x80372534u;
constexpr u32 kInvalidateVtxCache = 0x80395D38u;
constexpr u32 kResEntryNotify = 0x804638DCu;
constexpr u32 kObjects = 0x81000000u, kArena = 0x81400000u;

int g_cases = 0, g_failures = 0;

void check(bool ok, const std::string& what) {
    ++g_cases;
    if (ok)
        return;
    ++g_failures;
    if (g_failures <= 60)
        std::fprintf(stderr, "MISMATCH %s\n", what.c_str());
}

void require(bool ok, const std::string& what) {
    if (!ok)
        throw std::runtime_error(what);
}

std::string hex(u32 v) {
    char t[16];
    std::snprintf(t, sizeof(t), "%08X", v);
    return t;
}

std::vector<u8> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<u8>{std::istreambuf_iterator<char>(in), {}};
}

u32 f32_bits(float f) {
    u32 b;
    std::memcpy(&b, &f, 4);
    return b;
}

// ---- the disc's plain world (little-endian chunk payloads) -------------------------------------------------------

struct PlainSector {
    u32 vertices = 0, triangles = 0;
    float bbox[6] = {};
    std::vector<u8> positions, normals, prelit, uv[2];  // disc bytes (little-endian)
    bool strips = false;
    std::vector<std::vector<u32>> meshes;  // indices per mesh, plugin order
    std::vector<u32> mesh_materials;
};

struct PlainWorld {
    std::string name;
    u32 format = 0;
    std::vector<u8> bytes;  // the member
    assets::Chunk chunk;
    std::vector<PlainSector> sectors;
    bool format_plugin = false;  // a world-level 0x511 extension
};

u32 uv_set_count(u32 format) {
    const u32 n = (format >> 16) & 0xFFu;
    if (n != 0u)
        return n;
    return (format & 0x80u) != 0u ? 2u : (format & 0x04u) != 0u ? 1u : 0u;
}

bool parse_sector(const assets::ByteView& b, const assets::Chunk& node, u32 format, PlainSector* out) {
    std::vector<assets::Chunk> parts;
    if (!assets::children(b, node, &parts))
        return false;
    const assets::Chunk* body = assets::find(parts, assets::chunk::kStruct);
    if (body == nullptr || body->size < 44u)
        return false;
    std::size_t p = body->body();
    out->triangles = assets::load_le32(b.data + p + 4);
    out->vertices = assets::load_le32(b.data + p + 8);
    for (int k = 0; k < 6; ++k)
        out->bbox[k] = assets::load_le_float(b.data + p + 12 + 4 * k);
    p += 44u;
    const std::size_t nv = out->vertices;
    const auto take = [&](std::vector<u8>& v, std::size_t n) {
        v.assign(b.data + p, b.data + p + n);
        p += n;
    };
    take(out->positions, nv * 12u);
    if ((format & 0x10u) != 0u)
        take(out->normals, nv * 4u);
    if ((format & 0x08u) != 0u)
        take(out->prelit, nv * 4u);
    for (u32 s = 0; s < uv_set_count(format); ++s) {
        std::vector<u8> scratch;
        take(s < 2u ? out->uv[s] : scratch, nv * 8u);
    }
    const assets::Chunk* ext = assets::find(parts, assets::chunk::kExtension);
    std::vector<assets::Chunk> plugins;
    if (ext == nullptr || !assets::children(b, *ext, &plugins))
        return false;
    const assets::Chunk* mesh = assets::find(plugins, 0x50Eu);
    if (mesh == nullptr)
        return false;
    std::size_t q = mesh->body();
    out->strips = (assets::load_le32(b.data + q) & 1u) != 0u;
    const u32 count = assets::load_le32(b.data + q + 4);
    q += 12u;
    for (u32 k = 0; k < count; ++k) {
        const u32 n = assets::load_le32(b.data + q);
        out->mesh_materials.push_back(assets::load_le32(b.data + q + 4));
        q += 8u;
        std::vector<u32> idx(n);
        for (u32 i = 0; i < n; ++i)
            idx[i] = assets::load_le32(b.data + q + 4u * i);
        q += 4u * std::size_t{n};
        out->meshes.push_back(std::move(idx));
    }
    return true;
}

void walk(const assets::ByteView& b, const assets::Chunk& node, PlainWorld* w, int depth) {
    if (depth > 64)
        return;
    if (node.type == assets::chunk::kAtomicSector) {
        PlainSector s;
        require(parse_sector(b, node, w->format, &s), w->name + ": sector does not parse");
        w->sectors.push_back(std::move(s));
        return;
    }
    if (node.type == assets::chunk::kPlaneSector) {
        std::vector<assets::Chunk> kids;
        require(assets::children(b, node, &kids), w->name + ": plane sector");
        for (const assets::Chunk& k : kids)
            if (k.type == assets::chunk::kAtomicSector || k.type == assets::chunk::kPlaneSector)
                walk(b, k, w, depth + 1);
    }
}

// The member's world chunk; false for a member that is not a world.
bool member_world(const std::vector<u8>& bytes, assets::Chunk* world) {
    std::vector<assets::Chunk> top;
    if (!assets::read_stream(assets::ByteView{bytes.data(), bytes.size()}, &top))
        return false;
    for (const assets::Chunk& c : top)
        if (c.type == assets::chunk::kWorld) {
            *world = c;
            return true;
        }
    return false;
}

void parse_world(PlainWorld* w) {
    const assets::ByteView b{w->bytes.data(), w->bytes.size()};
    std::vector<assets::Chunk> parts;
    require(assets::children(b, w->chunk, &parts), w->name + ": world children");
    w->format = assets::load_le32(b.data + parts[0].body() + 36);
    for (const assets::Chunk& part : parts) {
        if (part.type == assets::chunk::kExtension) {
            std::vector<assets::Chunk> plugins;
            if (assets::children(b, part, &plugins) && assets::find(plugins, 0x511u) != nullptr)
                w->format_plugin = true;
        }
        if (part.type == assets::chunk::kAtomicSector || part.type == assets::chunk::kPlaneSector)
            walk(b, part, w, 0);
    }
}

// ---- triangles as corners ------------------------------------------------------------------------------------------

struct Corner {
    u32 pos[3] = {};
    u32 rgba = 0;
    u32 uv[4] = {};
    bool operator==(const Corner&) const = default;
};
using Triangles = std::vector<std::vector<Corner>>;  // per mesh: 3 corners per triangle

Triangles corners_of(const assets::MeshData& m) {
    Triangles out(m.submeshes.size());
    for (std::size_t s = 0; s < m.submeshes.size(); ++s) {
        const auto& sub = m.submeshes[s];
        for (u32 k = sub.first_index; k < sub.first_index + sub.index_count; ++k) {
            const u32 v = m.indices[k];
            Corner c;
            for (int a = 0; a < 3; ++a)
                c.pos[a] = f32_bits(m.positions[std::size_t{v} * 3 + a]);
            if (!m.colours.empty())
                c.rgba = (u32{m.colours[v * 4u]} << 24) | (u32{m.colours[v * 4u + 1]} << 16) |
                         (u32{m.colours[v * 4u + 2]} << 8) | m.colours[v * 4u + 3];
            if (!m.uv0.empty()) {
                c.uv[0] = f32_bits(m.uv0[v * 2u]);
                c.uv[1] = f32_bits(m.uv0[v * 2u + 1]);
            }
            if (!m.uv1.empty()) {
                c.uv[2] = f32_bits(m.uv1[v * 2u]);
                c.uv[3] = f32_bits(m.uv1[v * 2u + 1]);
            }
            out[s].push_back(c);
        }
    }
    return out;
}

std::size_t compare_triangles(const Triangles& a, const Triangles& b, const std::string& label) {
    std::size_t bad = 0;
    if (a.size() != b.size()) {
        check(false, label + ": " + std::to_string(a.size()) + " vs " + std::to_string(b.size()) + " meshes");
        return 1;
    }
    for (std::size_t j = 0; j < a.size(); ++j) {
        if (a[j].size() != b[j].size()) {
            ++bad;
            check(false, label + ": mesh " + std::to_string(j) + " " + std::to_string(a[j].size() / 3) + " vs " +
                             std::to_string(b[j].size() / 3) + " triangles");
            continue;
        }
        for (std::size_t k = 0; k < a[j].size(); ++k)
            if (!(a[j][k] == b[j][k])) {
                if (bad++ < 4)
                    check(false, label + ": mesh " + std::to_string(j) + " triangle " + std::to_string(k / 3) +
                                     " corner " + std::to_string(k % 3) + " differs");
            }
    }
    if (bad == 0)
        check(true, label);
    return bad;
}

// ---- the reference machine -----------------------------------------------------------------------------------------

struct Machine {
    GuestMemory memory;
    Cpu cpu{memory};
    u32 arena = kArena;

    explicit Machine(const std::vector<u8>& dol) {
        const auto word = [&](unsigned offset) { return load_be32(dol.data() + offset); };
        for (unsigned i = 0; i < 18; ++i) {
            const u32 offset = word(i * 4), address = word(0x48 + i * 4), size = word(0x90 + i * 4);
            if (size)
                memory.write_block(address, dol.data() + offset, size);
        }
        memory.write32(kFinish, 0x48000000u);
        // RwResourcesAllocateResEntry(owner, ownerRef, size, destroyNotify): the entry as the instancer's own
        // 0x2000000 branch builds it, from a bump arena (no LRU here: nothing else competes for it).
        cpu.install_hle(kAllocResEntry, [this](Cpu& c) {
            const u32 size = c.gpr[5];
            const u32 entry = arena;
            arena = (arena + 0x18u + size + 63u) & ~31u;
            for (u32 off = 0; off < 0x18u + size; off += 4u)
                c.mem_write32(entry + off, 0xA5A5A5A5u);  // the instancer must write all it uses
            c.mem_write32(entry + 0x00u, 0u);
            c.mem_write32(entry + 0x04u, 0u);
            c.mem_write32(entry + 0x08u, size);
            c.mem_write32(entry + 0x0Cu, c.gpr[3]);
            c.mem_write32(entry + 0x10u, c.gpr[4]);
            c.mem_write32(entry + 0x14u, c.gpr[6]);
            c.mem_write32(c.gpr[4], entry);
            c.gpr[3] = entry;
            return true;
        }, "RwResourcesAllocateResEntry double");
        cpu.install_hle(kDcFlushRange, [](Cpu&) { return true; }, "DCFlushRange double");
        cpu.install_hle(kInvalidateVtxCache, [](Cpu&) { return true; }, "GXInvalidateVtxCache double");
    }

    void call(u32 entry, std::initializer_list<u32> args) {
        cpu.clear_stop();
        cpu.reset();
        cpu.pc = entry;
        cpu.npc = entry + 4;
        cpu.lr = kFinish;
        cpu.gpr[1] = kStack;
        cpu.gpr[2] = kSda2;
        cpu.gpr[13] = kSda;
        u32 r = 3;
        for (u32 a : args)
            cpu.gpr[r++] = a;
        unsigned steps = 0;
        while (cpu.pc != kFinish && !cpu.stopped() && steps++ < 20000000u)
            cpu.run_steps(1);
        require(cpu.pc == kFinish && !cpu.stopped(),
                "call " + hex(entry) + " did not return: stop at " + hex(cpu.stop().address) + " " + cpu.stop().detail);
    }

    // Guest memory as read_independent_sector reads it.
    u32 r16(u32 a) { return cpu.mem_read16(a); }
    u32 r32(u32 a) { return cpu.mem_read32(a); }
    assets::ByteView view(u32 address, std::size_t bytes) {
        if (bytes == 0u)
            return {};
        const u8* p = memory.peek(GcAddr(address), bytes);
        return p != nullptr ? assets::ByteView{p, bytes} : assets::ByteView{};
    }
};

struct Placed {
    u32 world = 0, sector = 0, mesh_header = 0;
    std::vector<u32> mesh_indices;  // guest address of each mesh's index list
    u32 prelit = 0;
};

// Lays the sector out as the world reader leaves it. Returns the guest addresses.
Placed place(Machine& m, const PlainSector& s, u32 world_flags, u32 uv_sets, u32 base) {
    Placed p;
    u32 at = base;
    const auto alloc = [&](u32 bytes) {
        const u32 a = at;
        at = (at + bytes + 31u) & ~31u;
        for (u32 o = 0; o < bytes; o += 4u)
            m.cpu.mem_write32(a + o, 0u);
        return a;
    };
    p.world = alloc(0x100u);
    p.sector = alloc(0x100u);
    p.mesh_header = alloc(0x10u + 12u * static_cast<u32>(s.meshes.size()));
    m.cpu.mem_write32(p.world + 0x08u, world_flags);
    m.cpu.mem_write32(p.world + 0x20u, uv_sets);
    m.cpu.mem_write32(p.world + 0x80u, 0u);  // the vertex-format plugin slot: empty (constructor 0x80463E78)
    const auto copy_le_words = [&](const std::vector<u8>& src) {  // 32-bit little-endian words -> guest words
        const u32 a = alloc(static_cast<u32>(src.size()));
        for (std::size_t i = 0; i + 3 < src.size(); i += 4)
            m.cpu.mem_write32(a + static_cast<u32>(i), assets::load_le32(src.data() + i));
        return a;
    };
    const auto copy_bytes = [&](const std::vector<u8>& src) {  // byte arrays (RGBA, packed normals) as they are
        const u32 a = alloc(static_cast<u32>(src.size()));
        for (std::size_t i = 0; i < src.size(); ++i)
            m.cpu.mem_write8(a + static_cast<u32>(i), src[i]);
        return a;
    };
    m.cpu.mem_write32(p.sector + 0x08u, copy_le_words(s.positions));
    if (!s.normals.empty())
        m.cpu.mem_write32(p.sector + 0x0Cu, copy_bytes(s.normals));
    for (u32 k = 0; k < 2u; ++k)
        if (!s.uv[k].empty())
            m.cpu.mem_write32(p.sector + 0x10u + 4u * k, copy_le_words(s.uv[k]));
    if (!s.prelit.empty()) {
        p.prelit = copy_bytes(s.prelit);
        m.cpu.mem_write32(p.sector + 0x30u, p.prelit);
    }
    m.cpu.mem_write32(p.sector + 0x34u, 0u);
    // bounding boxes (+0x48 and the tight one +0x60): the disc header's box, {sup, inf}
    for (u32 box : {0x48u, 0x60u})
        for (u32 k = 0; k < 6u; ++k)
            m.cpu.mem_write32(p.sector + box + 4u * k, f32_bits(s.bbox[k]));
    m.cpu.mem_write32(p.sector + 0x78u, p.mesh_header);
    m.cpu.mem_write16(p.sector + 0x80u, 0u);
    m.cpu.mem_write16(p.sector + 0x82u, static_cast<u16>(s.vertices));
    m.cpu.mem_write16(p.sector + 0x84u, static_cast<u16>(s.triangles));
    u32 total = 0;
    for (const auto& idx : s.meshes)
        total += static_cast<u32>(idx.size());
    m.cpu.mem_write32(p.mesh_header + 0x00u, s.strips ? 1u : 0u);
    m.cpu.mem_write16(p.mesh_header + 0x04u, static_cast<u16>(s.meshes.size()));
    m.cpu.mem_write16(p.mesh_header + 0x06u, 0x1234u);
    m.cpu.mem_write32(p.mesh_header + 0x08u, total);
    m.cpu.mem_write32(p.mesh_header + 0x0Cu, 0x10u);
    for (std::size_t j = 0; j < s.meshes.size(); ++j) {
        const u32 n = static_cast<u32>(s.meshes[j].size());
        const u32 list = alloc(2u * n + 4u);
        for (u32 i = 0; i < n; ++i)
            m.cpu.mem_write16(list + 2u * i, static_cast<u16>(s.meshes[j][i]));
        const u32 material = alloc(0x40u);
        const u32 mesh = p.mesh_header + 0x10u + 12u * static_cast<u32>(j);
        m.cpu.mem_write32(mesh + 0x00u, list);
        m.cpu.mem_write32(mesh + 0x04u, n);
        m.cpu.mem_write32(mesh + 0x08u, material);
        p.mesh_indices.push_back(list);
    }
    return p;
}

// The instancer's entry, decoded: attributes and per-mesh display lists.
struct Decoded {
    struct Attribute {
        u32 address = 0;
        u8 kind = 0, stride = 0, index_type = 0;
    };
    std::vector<Attribute> attributes;
    struct List {
        u32 address = 0, size = 0;
    };
    std::vector<List> lists;
    u32 serial = 0;
    u32 entry = 0, entry_size = 0;
};

Decoded decode_entry(Machine& m, u32 sector, u32 meshes) {
    Decoded d;
    d.entry = m.cpu.mem_read32(sector + 0x34u);
    require(d.entry != 0u, "the instancer left repEntry empty");
    d.entry_size = m.cpu.mem_read32(d.entry + 0x08u);
    const u32 header = d.entry + 0x18u;
    d.serial = m.cpu.mem_read16(header + 0x02u);
    const u32 n = m.cpu.mem_read32(header + 0x08u);
    require(n >= 1u && n <= 8u, "attribute count " + std::to_string(n));
    for (u32 i = 0; i < n; ++i) {
        const u32 a = header + 0x0Cu + 8u * i;
        d.attributes.push_back({m.cpu.mem_read32(a), m.cpu.mem_read8(a + 4u), m.cpu.mem_read8(a + 5u),
                                m.cpu.mem_read8(a + 6u)});
    }
    for (u32 j = 0; j < meshes; ++j) {
        const u32 l = header + 0x0Cu + 8u * n + 8u * j;
        d.lists.push_back({m.cpu.mem_read32(l), m.cpu.mem_read32(l + 4u)});
    }
    return d;
}

std::string world_short(const std::string& name) {
    return name.substr(0, name.find('.'));
}

// One world, one flag variant: the instancer vs the native mesh. Returns the instancer's triangles.
Triangles run_world(const std::vector<u8>& dol, const PlainWorld& w, u32 world_flags, bool garbage_box,
                    const std::string& label, std::string* normal_note) {
    const PlainSector& s = w.sectors.at(0);
    Machine m(dol);
    m.call(kDefaultFormatFill, {kDefaultFormat});  // the original fills the default vertex format
    m.cpu.mem_write32(kFormatPluginOffset, 0x80u);
    const u32 uv_sets = uv_set_count(w.format);
    Placed p = place(m, s, world_flags, uv_sets, kObjects);
    if (garbage_box)
        for (u32 off = 0x60u; off < 0x78u; off += 4u)
            m.cpu.mem_write32(p.sector + off, 0x7F7FFFFFu - off);
    // 0x80464F60: 0x8046E518(world, sector, sector, &sector->repEntry)
    m.call(kInstancer, {p.world, p.sector, p.sector, p.sector + 0x34u});
    const u32 meshes = static_cast<u32>(s.meshes.size());
    const Decoded d = decode_entry(m, p.sector, meshes);
    check(d.serial == 0x1234u, label + ": entry carries the mesh serial");
    check(m.cpu.mem_read32(d.entry + 0x0Cu) == p.sector && m.cpu.mem_read32(d.entry + 0x10u) == p.sector + 0x34u &&
              m.cpu.mem_read32(d.entry + 0x14u) == kResEntryNotify,
          label + ": entry owner / ownerRef / notify");

    // (A) the display lists against the sector's arrays
    const bool strips = (world_flags & 1u) != 0u;
    std::map<u8, const Decoded::Attribute*> by_kind;
    for (const auto& a : d.attributes)
        by_kind[a.kind] = &a;
    check(by_kind.count(9) == 1 && by_kind[9]->stride == 12u, label + ": F32 positions attribute");
    if ((world_flags & 8u) != 0u)
        check(by_kind.count(11) == 1 && by_kind[11]->stride == 4u, label + ": RGBA8 colour attribute");
    if (uv_sets >= 1u)
        check(by_kind.count(13) == 1 && by_kind[13]->stride == 8u, label + ": F32 UV0 attribute");
    if (by_kind.count(10) == 1 && normal_note != nullptr) {
        // record how the original writes the packed normals (not drawn by the lifted renderer: unlit land)
        const u32 a = by_kind[10]->address;
        const int nx = static_cast<signed char>(s.normals[0]);
        char t[160];
        std::snprintf(t, sizeof(t), "normal attribute stride %u: first x %08X for packed %d (x/128 %08X, x/127 %08X)",
                      by_kind[10]->stride, m.cpu.mem_read32(a), nx, f32_bits(nx / 128.0f), f32_bits(nx / 127.0f));
        *normal_note = t;
    }
    Triangles original(meshes);
    std::vector<u32> strip;
    for (u32 j = 0; j < meshes; ++j) {
        const auto& idx = s.meshes[j];
        u32 at = d.lists[j].address;
        const u32 end = at + d.lists[j].size;
        u8 op = m.cpu.mem_read8(at);
        while (op == 0u && at < end)
            op = m.cpu.mem_read8(++at);
        check(op == (strips ? 0x98u : 0x90u), label + ": mesh " + std::to_string(j) + " primitive " + hex(op));
        const u32 count = m.cpu.mem_read16(at + 1u);
        check(count == idx.size(), label + ": mesh " + std::to_string(j) + " vertex count");
        at += 3u;
        strip.clear();
        u32 bad = 0;
        for (u32 v = 0; v < count && v < idx.size(); ++v) {
            for (const auto& a : d.attributes) {
                const u32 index = a.index_type == 2u ? m.cpu.mem_read8(at) : m.cpu.mem_read16(at);
                at += a.index_type == 2u ? 1u : 2u;
                if (index != idx[v])
                    ++bad;
                if (a.kind == 9)
                    for (u32 k = 0; k < 3u; ++k)
                        bad += m.cpu.mem_read32(a.address + 12u * index + 4u * k) !=
                               assets::load_le32(s.positions.data() + 12u * idx[v] + 4u * k);
                if (a.kind == 11)
                    for (u32 k = 0; k < 4u; ++k)
                        bad += m.cpu.mem_read8(a.address + 4u * index + k) != s.prelit[4u * idx[v] + k];
                if (a.kind == 13 || a.kind == 14) {
                    const std::vector<u8>& uv = s.uv[a.kind - 13];
                    for (u32 k = 0; k < 2u; ++k)
                        bad += m.cpu.mem_read32(a.address + 8u * index + 4u * k) !=
                               assets::load_le32(uv.data() + 8u * idx[v] + 4u * k);
                }
            }
            strip.push_back(idx[v]);
        }
        check(bad == 0u, label + ": mesh " + std::to_string(j) + " list indices and attribute bytes (" +
                             std::to_string(bad) + " differ)");
        // the original's triangles: its strip through the renderer's one strip convention
        std::vector<u32> tri;
        if (strips)
            assets::append_strip_triangles(strip.data(), strip.size(), tri);
        else
            tri.assign(strip.begin(), strip.end() - strip.size() % 3u);
        for (u32 v : tri) {
            Corner c;
            for (u32 k = 0; k < 3u; ++k)
                c.pos[k] = m.cpu.mem_read32(by_kind[9]->address + 12u * v + 4u * k);
            if (by_kind.count(11))
                c.rgba = m.cpu.mem_read32(by_kind[11]->address + 4u * v);
            if (by_kind.count(13))
                for (u32 k = 0; k < 2u; ++k)
                    c.uv[k] = m.cpu.mem_read32(by_kind[13]->address + 8u * v + 4u * k);
            if (by_kind.count(14))
                for (u32 k = 0; k < 2u; ++k)
                    c.uv[2 + k] = m.cpu.mem_read32(by_kind[14]->address + 8u * v + 4u * k);
            original[j].push_back(c);
        }
    }

    // (B) the native mesh from the same memory
    assets::IndependentSector view;
    std::string error;
    require(assets::read_independent_sector(m, p.world, p.sector, &view, &error), label + ": read: " + error);
    assets::WorldSector native;
    require(assets::build_independent_sector(view, &native, &error), label + ": build: " + error);
    compare_triangles(original, corners_of(native.mesh), label + ": (B) original instancer vs native triangles");
    check(native.mesh.normals.empty(), label + ": native mesh carries no normals (unlit land)");

    // (C) the prepared-data importer on the original's entry (the lifted renderer's prepared path)
    if (by_kind.count(10) == 0 && d.attributes.size() <= 4u) {
        const u32 header = d.entry + 0x18u;
        const u32 header_size = 12u + 8u * static_cast<u32>(d.attributes.size()) + 8u * meshes;
        const u32 data_base = (header + header_size + 31u) & ~31u;
        const u32 data_size = d.entry + 0x18u + d.entry_size - data_base;
        assets::PreparedArrays arrays;
        for (const auto& a : d.attributes)
            arrays.attributes.push_back({a.address - data_base, a.kind, a.stride,
                                         static_cast<std::uint8_t>(a.index_type == 2u ? 1u : 2u)});
        for (const auto& l : d.lists)
            arrays.lists.push_back({l.address - data_base, l.size});
        arrays.data = m.view(data_base, data_size);
        std::vector<std::uint32_t> materials(meshes);
        for (u32 j = 0; j < meshes; ++j)
            materials[j] = j;
        assets::WorldSector prepared;
        const bool ok = assets::import_prepared_mesh(arrays, materials, &prepared, &error);
        check(ok, label + ": (C) import_prepared_mesh of the original's entry: " + error);
        if (ok) {
            const auto& a = prepared.mesh;
            const auto& b = native.mesh;
            const auto bits = [](const std::vector<float>& v) {
                std::vector<u32> o;
                for (float f : v)
                    o.push_back(f32_bits(f));
                return o;
            };
            bool same = a.vertex_count == b.vertex_count && bits(a.positions) == bits(b.positions) &&
                        a.colours == b.colours && bits(a.uv0) == bits(b.uv0) && bits(a.uv1) == bits(b.uv1) &&
                        a.indices == b.indices && a.submeshes.size() == b.submeshes.size() &&
                        f32_bits(a.bounds.x) == f32_bits(b.bounds.x) && f32_bits(a.bounds.y) == f32_bits(b.bounds.y) &&
                        f32_bits(a.bounds.z) == f32_bits(b.bounds.z) &&
                        f32_bits(a.bounds.radius) == f32_bits(b.bounds.radius) && prepared.attributes == native.attributes;
            for (std::size_t k = 0; same && k < a.submeshes.size(); ++k)
                same = a.submeshes[k].first_index == b.submeshes[k].first_index &&
                       a.submeshes[k].index_count == b.submeshes[k].index_count &&
                       a.submeshes[k].material == b.submeshes[k].material;
            check(same, label + ": (C) prepared import of the original's entry == native mesh, field by field");
        }
    }

    // negative controls on the native input: each must be seen
    if (!garbage_box) {
        const u32 list = p.mesh_indices[0];
        const u16 i0 = static_cast<u16>(m.cpu.mem_read16(list)), i1 = static_cast<u16>(m.cpu.mem_read16(list + 2u));
        const auto mismatch = [&](const char* what) {
            assets::IndependentSector v2;
            assets::WorldSector n2;
            std::string e2;
            const bool built = assets::read_independent_sector(m, p.world, p.sector, &v2, &e2) &&
                               assets::build_independent_sector(v2, &n2, &e2);
            const Triangles t = built ? corners_of(n2.mesh) : Triangles{};
            check(!built || t != original, label + ": negative control seen: " + what);
        };
        m.cpu.mem_write16(list, i1);
        m.cpu.mem_write16(list + 2u, i0);
        mismatch("swapped first two strip indices (winding)");
        m.cpu.mem_write16(list, i0);
        m.cpu.mem_write16(list + 2u, i1);
        if (p.prelit != 0u) {
            const u32 at = p.prelit + 4u * s.meshes[0][0];
            const u8 b = m.cpu.mem_read8(at);
            m.cpu.mem_write8(at, static_cast<u8>(b ^ 0x01u));
            mismatch("one colour bit");
            m.cpu.mem_write8(at, b);
        }
        m.cpu.mem_write16(list + 4u, static_cast<u16>((m.cpu.mem_read16(list + 4u) + 1u) % s.vertices));
        mismatch("one mesh index");
    }
    return original;
}

int block68(const std::vector<u8>& dol, const fs::path& files) {
    const fs::path path = files / "stg0403" / "stg0403_68.one";
    const std::vector<u8> one = read_file(path);
    require(!one.empty(), "missing " + path.string());
    const assets::ByteView view{one.data(), one.size()};
    assets::OneArchive archive;
    std::string error;
    require(assets::parse_one_archive(view, &archive, &error), "archive: " + error);
    int worlds = 0;
    for (const assets::OneMember& member : archive.members) {
        if (member.name.size() < 4 || member.name.substr(member.name.size() - 4) != ".RP2")
            continue;
        PlainWorld w;
        w.name = member.name;
        require(assets::read_one_member(view, archive, member, &w.bytes, &error), member.name + ": " + error);
        require(member_world(w.bytes, &w.chunk), member.name + ": no world");
        parse_world(&w);
        require(w.sectors.size() == 1u, member.name + ": one sector expected");
        ++worlds;
        const u32 flags = w.format & 0xFFu;
        std::string note;
        std::printf("%s: format %08X, %u vertices, %u triangles, %zu meshes, %s\n", w.name.c_str(), w.format,
                    w.sectors[0].vertices, w.sectors[0].triangles, w.sectors[0].meshes.size(),
                    w.sectors[0].strips ? "strips" : "lists");
        const Triangles a = run_world(dol, w, flags, false, world_short(w.name) + " disc flags", &note);
        if (!note.empty())
            std::printf("  %s\n", note.c_str());
        run_world(dol, w, flags & ~0x30u, false, world_short(w.name) + " light/normal flags clear", nullptr);
        const Triangles g = run_world(dol, w, flags, true, world_short(w.name) + " garbage tight box", nullptr);
        compare_triangles(a, g, world_short(w.name) + ": the tight box does not change the original's output");
        // (D) the Far World cache's disc reading of the same member
        assets::World cache;
        require(assets::import_world(assets::ByteView{w.bytes.data(), w.bytes.size()}, w.chunk, &cache, &error),
                w.name + ": import_world: " + error);
        require(cache.sectors.size() == 1u, w.name + ": import_world sector count");
        compare_triangles(a, corners_of(cache.sectors[0].mesh),
                          world_short(w.name) + ": (D) original instancer vs the world cache's disc import");
        u32 tris = 0;
        for (const auto& mesh : a)
            tris += static_cast<u32>(mesh.size() / 3u);
        std::printf("  original instancer triangles %u (degenerate strip triangles dropped)\n", tris);
    }
    check(worlds == 3, "block 68 holds three plain worlds (" + std::to_string(worlds) + ")");
    return 0;
}

// ---- census ---------------------------------------------------------------------------------------------------------

int census(const fs::path& files) {
    u64 archives = 0, worlds = 0, prepared_sectors = 0, plain_sectors = 0, plain_triangles = 0, failures = 0;
    std::vector<std::string> paths;
    for (const auto& e : fs::recursive_directory_iterator(files))
        if (e.is_regular_file() && e.path().extension() == ".one")
            paths.push_back(e.path().string());
    std::sort(paths.begin(), paths.end());
    std::printf("census\tmember\tformat\tsectors with vertices\tclass\tnote\n");
    for (const std::string& path : paths) {
        const std::vector<u8> one = read_file(path);
        const assets::ByteView view{one.data(), one.size()};
        assets::OneArchive archive;
        std::string error;
        if (!assets::is_one_archive(view) || !assets::parse_one_archive(view, &archive, &error))
            continue;
        ++archives;
        for (const assets::OneMember& member : archive.members) {
            PlainWorld w;
            w.name = fs::path(path).filename().string() + ":" + member.name;
            if (!assets::read_one_member(view, archive, member, &w.bytes, &error) || !member_world(w.bytes, &w.chunk))
                continue;
            ++worlds;
            const bool drawable = member.name.size() < 4 || member.name.substr(member.name.size() - 4) != ".BSP";
            assets::World imported;
            const bool ok =
                assets::import_world(assets::ByteView{w.bytes.data(), w.bytes.size()}, w.chunk, &imported, &error);
            const bool prepared = (imported.format & 0x01000000u) != 0u;
            u32 with_vertices = 0;
            for (const auto& s : imported.sectors)
                with_vertices += s.mesh.vertex_count != 0u;
            if (!ok) {
                std::printf("census\t%s\t%08X\t-\tIMPORT FAILURE\t%s\n", w.name.c_str(), imported.format, error.c_str());
                failures += drawable;
                continue;
            }
            if (prepared) {
                prepared_sectors += with_vertices;
                if ((imported.format & 0x02000000u) != 0u) {
                    std::printf("census\t%s\t%08X\t%u\tprepared\tinstancer-variant flag 0x02000000\n", w.name.c_str(),
                                imported.format, with_vertices);
                }
                continue;
            }
            parse_world(&w);
            std::string note;
            if ((w.format & 0x02000000u) != 0u)
                note += "instancer-variant flag 0x02000000; ";
            if (w.format_plugin)
                note += "world vertex-format plugin 0x511; ";
            u32 built = 0;
            for (std::size_t k = 0; k < w.sectors.size(); ++k) {
                const PlainSector& s = w.sectors[k];
                if (s.vertices == 0u)
                    continue;
                // the sector as the game holds it: big-endian words in guest order
                std::vector<u8> pos(s.positions.size()), uv0(s.uv[0].size()), uv1(s.uv[1].size());
                const auto swap_words = [](const std::vector<u8>& src, std::vector<u8>& dst) {
                    for (std::size_t i = 0; i + 3 < src.size(); i += 4)
                        for (int b = 0; b < 4; ++b)
                            dst[i + b] = src[i + 3 - b];
                };
                swap_words(s.positions, pos);
                swap_words(s.uv[0], uv0);
                swap_words(s.uv[1], uv1);
                std::vector<std::vector<u8>> lists;
                assets::IndependentSector v;
                v.world_flags = w.format & 0xFFu;
                v.uv_sets = (v.world_flags & 0x84u) != 0u ? uv_set_count(w.format) : 0u;
                v.vertex_count = s.vertices;
                v.positions = {pos.data(), pos.size()};
                if ((v.world_flags & 8u) != 0u)
                    v.prelit = {s.prelit.data(), s.prelit.size()};
                if (v.uv_sets >= 1u)
                    v.uv[0] = {uv0.data(), uv0.size()};
                if (v.uv_sets >= 2u)
                    v.uv[1] = {uv1.data(), uv1.size()};
                for (const auto& idx : s.meshes) {
                    std::vector<u8> be;
                    for (u32 i : idx) {
                        be.push_back(static_cast<u8>(i >> 8));
                        be.push_back(static_cast<u8>(i));
                    }
                    lists.push_back(std::move(be));
                }
                for (std::size_t j = 0; j < s.meshes.size(); ++j)
                    v.meshes.push_back({{lists[j].data(), lists[j].size()}, static_cast<u32>(s.meshes[j].size())});
                if ((s.strips ? 1u : 0u) != (v.world_flags & 1u))
                    note += "mesh-plugin strip flag differs from the world's; ";
                assets::WorldSector native;
                if (!assets::build_independent_sector(v, &native, &error)) {
                    note += "sector " + std::to_string(k) + " NOT BUILT: " + error + "; ";
                    failures += drawable;
                    continue;
                }
                ++built;
                plain_sectors += drawable;
                for (const auto& sub : native.mesh.submeshes)
                    plain_triangles += drawable ? sub.index_count / 3u : 0u;
                if (k < imported.sectors.size() && compare_triangles(corners_of(native.mesh),
                                                                     corners_of(imported.sectors[k].mesh),
                                                                     w.name + " sector " + std::to_string(k) +
                                                                         ": native vs the world cache's import") != 0u)
                    note += "differs from the cache's import; ";
            }
            if (drawable && (w.format_plugin || (w.format & 0x02000000u) != 0u))
                ++failures;
            std::printf("census\t%s\t%08X\t%u\t%s\t%s\n", w.name.c_str(), w.format, with_vertices,
                        drawable ? "PLAIN (drawn natively)" : "plain collision (not drawn)", note.c_str());
            (void)built;
        }
    }
    std::printf("census: %llu archives, %llu worlds; drawable sectors: prepared %llu, plain %llu (%llu triangles); "
                "drawable members neither path draws: %llu\n",
                static_cast<unsigned long long>(archives), static_cast<unsigned long long>(worlds),
                static_cast<unsigned long long>(prepared_sectors), static_cast<unsigned long long>(plain_sectors),
                static_cast<unsigned long long>(plain_triangles), static_cast<unsigned long long>(failures));
    check(failures == 0u, "census: every drawable sector has a drawing path");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc >= 2, "usage: plain_land_reference_tests <sys/main.dol> [census]");
        const std::vector<u8> dol = read_file(fs::u8path(argv[1]));
        require(dol.size() >= 256, "missing DOL");
        unsigned long long hash = 0xCBF29CE484222325ull;
        for (u8 byte : dol)
            hash = (hash ^ byte) * 0x100000001B3ull;
        require(hash == 0xD2CFB4A1CA897F9Bull, "unexpected original DOL identity");
        const fs::path files = fs::u8path(argv[1]).parent_path().parent_path() / "files";
        if (argc >= 3 && std::string(argv[2]) == "census")
            census(files);
        else
            block68(dol, files);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
    std::printf("%d checks, %d failures\n", g_cases, g_failures);
    return g_failures == 0 ? 0 : 1;
}
