// liveness-roots: reference-interpreter-only
// Original-DOL contract for the native layout-object manager (gekko/native_set_manager.h): every owner against the
// ORIGINAL instructions of main.dol in the reference interpreter, on the same random world and register file.
//
// Two machines load the same DOL. The original machine runs the game's words; the native machine has the owners of
// NativeSetManager and NativeObjectRange installed (as the game would). Both get identical stubs (HLE) for the
// functions outside the area - heap alloc / free, file reads, weak_ptr reset, task tree, aux destructors, factory
// preload / release / create, ForEachSaved callbacks, Gadget virtuals - which log every call with its arguments. A
// factory create also binds its slot and, for some slots, holds the next entry, so a create's side effect reaches
// the slots after it in the same pass.
//
// Compared after every call: the 1 MiB world arena (manager, slots, entries, misc pool, factories, aux objects,
// camera list, stage / resource objects, setid records, the stub heap), the small-data area r13 +- 0x8000, the stage
// struct 0x8057E760 (+0x200) and the factory table 0x8052C1A0, the stub call logs (order and arguments), r1, r2, r13,
// r14..r31, LR, and r3 where the function returns a value. Not compared (the owner contract): the stack below r1,
// r0, r4..r12, CTR, XER, CR, volatile FPRs, FPSCR.
//
// Input domain (stated per case below): entries bound to their slots, link lists consistent with the entries (the
// state SetManager_Ctor / LinkList_Rebuild produce), finite positions / rotations (no NaN, no denormal), misc blocks
// and caller buffers not overlapping, factory structs disjoint, layout files whose entries fit the 0x800 slots and the
// 0x10000-byte pool (the native bounds check stops otherwise; retail data fits). Far-away, boundary-exact and
// always-in-range entries, every flag bit the code tests, two viewports, the restricted (event) mode, held / armed /
// resurrect restores, missing and bad-magic files, odd misc sizes, unknown class ids and duplicate ids are covered.
//
// Negative controls: one ORIGINAL instruction patched per control (as sound_ampdb_contract_tests does); each run of
// the same comparison must report a mismatch.
//
// usage: setobj_contract_tests <sys/main.dol> [<game files folder for the 130 retail set files>]

#include "gekko/cpu.h"
#include "gekko/guest_memory.h"
#include "gekko/native_object_range.h"
#include "gekko/native_set_manager.h"
#include "setobj/set_objects.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace gekko;

namespace {

// ---- fixed addresses ---------------------------------------------------------------------------------------------
constexpr u32 kReturn = 0x817FF000u, kStack = 0x817E0000u, kR2 = 0x805FA780u, kR13 = 0x805EC500u;
constexpr u32 kArena = 0x81400000u, kArenaSize = 0x00100000u;
constexpr u32 kMgr = 0x81400000u;
constexpr u32 kSlots = 0x81410000u, kEntries = 0x81420000u, kPool = 0x81440000u;
constexpr u32 kFactories = 0x81450100u, kFactoryCount = 10u;
constexpr u32 kStubs = 0x81460000u;              // factory k: preload +0, release +0x10, create +0x20 (stride 0x40)
constexpr u32 kAux = 0x81470000u, kAuxCount = 32u, kAuxVtable = 0x81471000u, kAuxDtor = 0x81472000u;
constexpr u32 kCallback = 0x81473000u;
constexpr u32 kObjects = 0x81474000u, kObjectCount = 16u, kObjectVtable = 0x81475000u;
constexpr u32 kGate = 0x81476000u, kUpdate = 0x81476100u;
constexpr u32 kCameraList = 0x81477000u, kCameraData = 0x81477100u, kEye0Obj = 0x81477200u, kEye1Obj = 0x81477300u;
constexpr u32 kStage = 0x81477400u, kResources = 0x81477500u;
constexpr u32 kSetIdRecords = 0x81478000u;
constexpr u32 kContext = 0x81479000u;
constexpr u32 kBuffers = 0x8147A000u;
constexpr u32 kFileSystem = 0x8147B000u;
constexpr u32 kNames = 0x8147C000u;
constexpr u32 kTaskRoot = 0x8147D000u;
constexpr u32 kHeap = 0x81480000u, kHeapEnd = 0x81500000u;
constexpr u32 kTable = 0x8052C1A0u, kStageStruct = 0x8057E760u;
constexpr u32 kHolder = kR13 + 0x327Cu;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
std::string hex(u32 v) {
    char b[16];
    std::snprintf(b, sizeof b, "%08X", v);
    return b;
}
std::vector<u8> read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<u8>{std::istreambuf_iterator<char>(input), {}};
}
u32 f2w(float f) {
    u32 w;
    std::memcpy(&w, &f, 4);
    return w;
}
u64 d2w(double d) {
    u64 w;
    std::memcpy(&w, &d, 8);
    return w;
}

using Disc = std::map<std::string, std::vector<u8>>;

// ---- a machine ------------------------------------------------------------------------------------------------------
struct Machine {
    GuestMemory memory;
    Cpu cpu{memory};
    NativeObjectRange range{cpu};
    NativeSetManager set{cpu};
    std::vector<std::string> log;
    std::vector<std::string> sites;  // per stub call: r1, LR (the return site) and r26..r31 at the call
    u32 heap_next = kHeap;
    const Disc* disc = nullptr;

    void note(const char* what, std::initializer_list<u32> values) {
        std::string line = what;
        for (u32 v : values) line += " " + hex(v);
        log.push_back(std::move(line));
        std::string regs = std::string(what) + " sp " + hex(cpu.gpr[1]) + " lr " + hex(cpu.lr) + " nv";
        for (u32 r = 26; r < 32u; ++r) regs += " " + hex(cpu.gpr[r]);
        sites.push_back(std::move(regs));
    }
    u32 alloc(u32 size) {
        const u32 at = heap_next;
        heap_next += (size + 0x1Fu) & ~0x1Fu;
        require(heap_next <= kHeapEnd, "stub heap exhausted");
        return at;
    }
    template <class F>
    void stub(u32 address, F&& body) {
        cpu.install_hle(address, [this, body](Cpu& c) {
            body(*this, c);
            return true;
        }, "test stub");
    }

    Machine(const std::vector<u8>& dol, bool native) {
        const auto word = [&](unsigned offset) { return load_be32(dol.data() + offset); };
        for (unsigned i = 0; i < 18; ++i) {
            const u32 offset = word(i * 4), address = word(0x48 + i * 4), size = word(0x90 + i * 4);
            require(u64(offset) + size <= dol.size(), "invalid DOL section");
            if (size) memory.write_block(address, dol.data() + offset, size);
        }
        cpu.reset();
        // Functions outside the area: identical logging stubs on both machines.
        stub(0x80049B5Cu, [](Machine& m, Cpu& c) { m.note("free", {c.gpr[3]}); });
        stub(0x80049BB8u, [](Machine& m, Cpu& c) {
            m.note("alloc", {c.gpr[3], c.gpr[4]});
            c.gpr[3] = m.alloc(c.gpr[3]);
        });
        stub(0x80037200u, [](Machine& m, Cpu& c) {
            m.note("fs", {c.gpr[3], c.gpr[4]});
            c.gpr[3] = kFileSystem;
        });
        stub(0x800450C4u, [](Machine& m, Cpu& c) {
            std::string name;
            for (u32 a = c.gpr[4]; name.size() < 64; ++a) {
                const u8 ch = c.mem_read8(a);
                if (ch == 0) break;
                name.push_back(static_cast<char>(ch));
            }
            m.note(("read " + name).c_str(), {c.gpr[3]});
            const auto it = m.disc != nullptr ? m.disc->find(name) : Disc::const_iterator{};
            if (m.disc == nullptr || it == m.disc->end() || it->second.empty()) {
                c.gpr[3] = 0u;
                return;
            }
            const u32 at = m.alloc(static_cast<u32>(it->second.size()));
            m.memory.write_block(at, it->second.data(), it->second.size());
            if (c.gpr[5] != 0u) c.mem_write32(c.gpr[5], static_cast<u32>(it->second.size()));
            c.gpr[3] = at;
        });
        stub(0x8008D78Cu, [](Machine& m, Cpu& c) {
            m.note("weak reset", {c.gpr[3]});
            c.mem_write32(c.gpr[3], 0u);
            c.mem_write32(c.gpr[3] + 4u, 0u);
        });
        stub(0x8001C4F8u, [](Machine& m, Cpu& c) {
            m.note("task root", {});
            c.gpr[3] = kTaskRoot;
        });
        stub(0x801EB5D4u, [](Machine& m, Cpu& c) { m.note("mark groups done", {c.gpr[3]}); });
        stub(0x803A1210u, [](Machine& m, Cpu& c) { m.note("register global", {c.gpr[3], c.gpr[4], c.gpr[5]}); });
        stub(0x800CBDF0u, [](Machine& m, Cpu& c) {
            m.note("holder ctor", {c.gpr[3]});
            c.mem_write32(c.gpr[3], kMgr);
            c.mem_write8(c.gpr[3] + 4u, 1u);
        });
        stub(0x8004F014u, [](Machine& m, Cpu& c) { m.note("task ctor", {c.gpr[3], c.gpr[4]}); });
        stub(0x8004EF18u, [](Machine& m, Cpu& c) { m.note("task dtor", {c.gpr[3], c.gpr[4]}); });
        stub(0x803A1334u, [](Machine& m, Cpu& c) { m.note("delete", {c.gpr[3]}); });
        stub(0x80169558u, [](Machine& m, Cpu& c) { m.note("switch reset uncommitted", {c.gpr[3]}); });
        stub(0x801695D8u, [](Machine& m, Cpu& c) { m.note("switch reset all", {c.gpr[3]}); });
        stub(kAuxDtor, [](Machine& m, Cpu& c) { m.note("aux dtor", {c.gpr[3], c.gpr[4]}); });
        stub(kCallback, [](Machine& m, Cpu& c) {
            m.note("callback", {c.gpr[3], c.gpr[4]});
            c.gpr[3] = ((c.gpr[3] >> 5) % 11u) == 10u ? 0u : 1u;  // stops the walk now and then
        });
        stub(kGate, [](Machine& m, Cpu& c) {
            m.note("gate", {c.gpr[3], static_cast<u32>(c.fpr[1].bits[0] >> 32), static_cast<u32>(c.fpr[1].bits[0])});
            c.gpr[3] = c.mem_read32(c.gpr[3] + 0x30u) & 0x101u;  // a byte test of the result: 0x100 is "false"
            c.fpr[1].bits[0] = d2w(-7.25);  // clobbers f1 (the original keeps dt in f31)
        });
        stub(kUpdate, [](Machine& m, Cpu& c) {
            m.note("update", {c.gpr[3], static_cast<u32>(c.fpr[1].bits[0] >> 32), static_cast<u32>(c.fpr[1].bits[0])});
        });
        for (u32 k = 0; k < kFactoryCount; ++k) {
            const u32 base = kStubs + k * 0x40u;
            stub(base, [k](Machine& m, Cpu& c) { m.note("preload", {k, c.gpr[3], c.gpr[4]}); });
            stub(base + 0x10u, [k](Machine& m, Cpu& c) { m.note("release", {k, c.gpr[3], c.gpr[4]}); });
            stub(base + 0x20u, [k](Machine& m, Cpu& c) {
                const u32 slot = c.gpr[3];
                m.note("create", {k, slot, c.gpr[4], c.gpr[5]});
                // Bind as a class constructor does (Slot_Bind's effect), and hold the next entry for some slots.
                const u32 e = c.mem_read32(slot);
                c.mem_write32(e + 0x18u, (c.mem_read32(e + 0x18u) | 2u) & ~4u);
                c.mem_write32(slot + 0xCu, kObjects + ((slot >> 5) & 0xFu) * 0x40u);
                if (((slot >> 5) % 3u) == 0u && slot + 0x20u < kSlots + 0x800u * 0x20u) {
                    const u32 next = c.mem_read32(slot + 0x20u);
                    c.mem_write32(next + 0x18u, c.mem_read32(next + 0x18u) | 0x20000u);
                }
                c.gpr[3] = 0x1234u;
            });
        }
        range.install();  // both machines: the game's range owner (the base image has it)
        if (native) {
            set.set_object_range(&range);  // as System does
            set.install(true);
        }  // every owner, the ones the game keeps as game code included
    }

    void prepare(u32 entry, const u32 args[4], double f1, const u32 saved[18]) {
        cpu.reset();
        cpu.set_msr(cpu.msr() | kMsrDR | kMsrIR | kMsrFP);
        for (u32 r = 0; r < 32u; ++r) cpu.gpr[r] = 0x5A5A0000u + r;
        for (u32 k = 0; k < 18u; ++k) cpu.gpr[14 + k] = saved[k];
        cpu.gpr[1] = kStack;
        cpu.gpr[2] = kR2;
        cpu.gpr[13] = kR13;
        for (u32 k = 0; k < 4u; ++k) cpu.gpr[3 + k] = args[k];
        cpu.fpr[1].bits[0] = cpu.fpr[1].bits[1] = d2w(f1);
        cpu.lr = kReturn;
        cpu.pc = entry;
        cpu.npc = entry + 4u;
        log.clear();
        sites.clear();
        heap_next = kHeap;
    }
    bool run() {
        u64 steps = 0;
        while (cpu.pc != kReturn && !cpu.stopped() && steps++ < 60'000'000ull) cpu.run_steps(1u);
        return cpu.pc == kReturn && !cpu.stopped() && cpu.gpr[1] == kStack;
    }
};

// ---- the random world ------------------------------------------------------------------------------------------------
struct Rng {
    std::mt19937_64 g;
    explicit Rng(u64 seed) : g(seed) {}
    u32 u() { return static_cast<u32>(g()); }
    u32 below(u32 n) { return n == 0 ? 0 : u() % n; }
    bool chance(u32 percent) { return below(100) < percent; }
    float uniform(float lo, float hi) { return lo + (hi - lo) * static_cast<float>(below(1u << 20)) / float(1u << 20); }
};

constexpr u16 kIds[kFactoryCount] = {0x0001, 0x0002, 0x0010, 0x0101, 0x00BC, 0x258E, 0x258E, 0x1234, 0x0050, 0x0007};

struct World {
    std::vector<u8> arena = std::vector<u8>(kArenaSize, 0);
    std::vector<std::pair<u32, u32>> words;   // (address, value) outside the arena
    std::vector<std::pair<u32, u8>> bytes;
    setobj::Vec3 eye0, eye1;
    u32 count = 0;
    void put32(u32 at, u32 v) {
        if (at >= kArena && at + 4u <= kArena + kArenaSize) {
            u8* p = arena.data() + (at - kArena);
            p[0] = u8(v >> 24); p[1] = u8(v >> 16); p[2] = u8(v >> 8); p[3] = u8(v);
        } else {
            words.emplace_back(at, v);
        }
    }
    void put8(u32 at, u8 v) {
        if (at >= kArena && at < kArena + kArenaSize) arena[at - kArena] = v;
        else bytes.emplace_back(at, v);
    }
    void put16(u32 at, u16 v) { put8(at, u8(v >> 8)); put8(at + 1u, u8(v)); }
    u32 get32(u32 at) const {
        const u8* p = arena.data() + (at - kArena);
        return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | p[3];
    }
    void putf(u32 at, float f) { put32(at, f2w(f)); }
    void apply(Machine& m) const {
        m.memory.write_block(kArena, arena.data(), arena.size());
        for (const auto& [a, v] : words) m.memory.write32(a, v);
        for (const auto& [a, v] : bytes) m.memory.write8(a, v);
    }
};

u32 random_flags(Rng& r) {
    static const u32 bits[] = {0x1, 0x2, 0x4, 0x8, 0x40, 0x100, 0x200, 0x400, 0x800, 0x1000, 0x2000, 0x4000, 0x8000,
                               0x10000, 0x20000, 0x40000, 0x80000, 0x200000, 0x400000, 0x800000, 0x2000000,
                               0x20000000, 0x40000000};
    u32 f = 0;
    for (u32 b : bits)
        if (r.chance(b == 0x1 ? 55 : b == 0x2 ? 30 : b == 0x80000 || b == 0x40000000 ? 6 : 18)) f |= b;
    if (r.chance(5)) f |= r.u() & 0x9C0000F0u;
    return f;
}

// A world in the state the game keeps: every slot bound to its entry, link lists rebuilt from the entries.
World make_world(Rng& r) {
    World w;
    const bool two = r.chance(30);
    w.eye0 = {r.uniform(-3000, 3000), r.uniform(-300, 300), r.uniform(-3000, 3000)};
    w.eye1 = {w.eye0.x + r.uniform(-2500, 2500), w.eye0.y, w.eye0.z + r.uniform(-2500, 2500)};
    w.count = r.chance(10) ? 0x800u : r.below(0x800u);
    // manager
    w.put32(kMgr + 0x000u, w.count);
    w.put32(kMgr + 0x004u, r.u());
    w.put32(kMgr + 0x008u, r.u());
    const u32 setid_count = r.chance(10) ? 0u : r.below(24);
    w.put32(kMgr + 0x00Cu, setid_count);
    w.put32(kMgr + 0x010u, r.chance(8) ? 0u : kSetIdRecords);
    w.put32(kMgr + 0x014u, r.chance(4) ? 0u : kTable);
    w.put32(kMgr + 0x018u, kSlots);
    w.put32(kMgr + 0x41Cu, kEntries);
    w.put32(kMgr + 0x420u, kPool);
    w.put32(kMgr + 0x424u, r.below(0x400u) & ~3u);
    w.put32(kMgr + 0x428u, (r.u() & ~1u) | (r.chance(25) ? 1u : 0u));
    // factories and the game's table (overwritten in both machines)
    for (u32 k = 0; k < kFactoryCount; ++k) {
        const u32 f = kFactories + k * 0x28u;
        w.put32(f + 0x00u, r.u());
        w.put32(f + 0x04u, r.chance(85) ? kStubs + k * 0x40u : 0u);
        w.put32(f + 0x08u, r.chance(85) ? kStubs + k * 0x40u + 0x10u : 0u);
        w.put32(f + 0x0Cu, kStubs + k * 0x40u + 0x20u);
        w.put32(f + 0x14u, r.u());
        w.put16(f + 0x18u, kIds[k]);
        w.put8(f + 0x1Au, u8(r.u()));
        w.put8(f + 0x1Bu, u8(r.u()));
        w.put32(f + 0x20u, r.chance(50) ? r.u() | 1u : 0u);
        w.put32(kTable + 4u * k, f);
    }
    w.put32(kTable + 4u * kFactoryCount, 0u);
    // setid records
    for (u32 n = 0; n < 24u; ++n) {
        const u32 at = kSetIdRecords + n * 0xCu;
        w.put32(at, r.chance(80) ? kIds[r.below(kFactoryCount)] : (r.chance(50) ? r.below(0x300u) : r.u()));
        w.put32(at + 4u, r.u());
        w.put32(at + 8u, r.u());
    }
    // entries and slots
    for (u32 i = 0; i < 0x800u; ++i) {
        const u32 e = kEntries + i * 0x2Cu, slot = kSlots + i * 0x20u;
        const u8 range = static_cast<u8>(r.chance(5) ? r.below(256) : r.chance(5) ? 0 : 1 + r.below(30));
        const setobj::Vec3& eye = (two && r.chance(50)) ? w.eye1 : w.eye0;
        const float reach = 100.0f * float(range);
        float d;
        const u32 kind = r.below(10);
        if (kind < 4) d = reach * r.uniform(0.0f, 0.98f);
        else if (kind < 8) d = reach + 50.0f + r.uniform(1.0f, 3000.0f);
        else d = kind == 8 ? reach : reach + 50.0f;  // the boundaries (exact on an axis)
        const float a = r.uniform(0.0f, 6.2831f);
        const bool axis = kind >= 8;
        w.putf(e + 0x00u, axis ? eye.x + d : eye.x + d * std::cos(a));
        w.putf(e + 0x04u, eye.y);
        w.putf(e + 0x08u, axis ? eye.z : eye.z + d * std::sin(a));
        for (u32 k = 0; k < 3; ++k) w.putf(e + 0x0Cu + 4u * k, r.uniform(-360.0f, 360.0f));
        w.put32(e + 0x18u, random_flags(r));
        w.put32(e + 0x1Cu, random_flags(r));
        w.put16(e + 0x20u, r.chance(85) ? kIds[r.below(kFactoryCount)] : static_cast<u16>(r.u()));
        w.put8(e + 0x22u, static_cast<u8>(r.chance(85) ? r.below(8) : r.below(256)));
        w.put8(e + 0x23u, range);
        const u32 misc_size = r.chance(80) ? 4u * r.below(9) : r.below(40);
        w.put32(e + 0x24u, misc_size);
        w.put32(e + 0x28u, r.chance(10) ? 0u : kPool + 0x40u * (i & 0x3FFu));
        w.put32(slot + 0x00u, e);
        w.put32(slot + 0x0Cu, r.chance(50) ? kObjects + 0x40u * r.below(kObjectCount) : 0u);
        w.put32(slot + 0x10u, r.chance(20) ? 0xFFFFFFFFu : r.below(kFactoryCount));
        w.put32(slot + 0x14u, r.chance(40) ? kAux + 0x10u * r.below(kAuxCount) : 0u);
        w.put32(slot + 0x18u, r.u());
        w.put32(slot + 0x1Cu, r.u());
    }
    // link lists: LinkList_Rebuild of every group
    for (u32 g = 0; g < 0x100u; ++g) {
        u32 head = 0;
        for (u32 i = 0; i < 0x800u; ++i) {
            const u32 e = kEntries + i * 0x2Cu, slot = kSlots + i * 0x20u;
            if ((w.get32(e + 0x18u) & 1u) == 0u || w.arena[e + 0x22u - kArena] != g) continue;
            if (head == 0) {
                head = slot;
                w.put32(slot + 4u, slot);
                w.put32(slot + 8u, 0u);
            } else {
                const u32 tail = w.get32(head + 4u);
                w.put32(tail + 8u, slot);
                w.put32(slot + 4u, tail);
                w.put32(slot + 8u, 0u);
                w.put32(head + 4u, slot);
            }
        }
        w.put32(kMgr + 0x1Cu + 4u * g, head);
    }
    // misc pool, aux objects, gadget objects
    for (u32 at = kPool; at < kPool + 0x10000u; at += 4u) w.put32(at, r.u());
    for (u32 j = 0; j < kAuxCount; ++j) w.put32(kAux + 0x10u * j, kAuxVtable);
    w.put32(kAuxVtable + 8u, kAuxDtor);
    for (u32 g = 0; g < kObjectCount; ++g) {
        const u32 o = kObjects + 0x40u * g;
        w.put32(o + 0x00u, r.u());
        w.put16(o + 0x04u, static_cast<u16>(r.u()));
        w.put32(o + 0x18u, kObjectVtable);
        w.put32(o + 0x28u, r.chance(85) ? kSlots + 0x20u * r.below(0x800u) : 0u);
        w.put32(o + 0x30u, r.chance(30) ? 1u : (r.chance(20) ? 0x100u : 0u));
    }
    w.put32(kObjectVtable + 0x1Cu, kGate);
    w.put32(kObjectVtable + 0x10u, kUpdate);
    // camera list (vector at +4: count +8, data +0xC; elements {object, counter 0}); eye = object + 8
    w.put32(kCameraList + 8u, 2u);
    w.put32(kCameraList + 0xCu, kCameraData);
    w.put32(kCameraData + 0u, kEye0Obj);
    w.put32(kCameraData + 4u, 0u);
    w.put32(kCameraData + 8u, kEye1Obj);
    w.put32(kCameraData + 12u, 0u);
    w.putf(kEye0Obj + 8u, w.eye0.x); w.putf(kEye0Obj + 12u, w.eye0.y); w.putf(kEye0Obj + 16u, w.eye0.z);
    w.putf(kEye1Obj + 8u, w.eye1.x); w.putf(kEye1Obj + 12u, w.eye1.y); w.putf(kEye1Obj + 16u, w.eye1.z);
    w.put8(kStage + 0x14u, r.chance(85) ? 1u : 0u);
    w.put32(kResources + 0x10u, r.chance(75) ? 0u : r.below(3) + 1u);
    // small data
    w.put32(kR13 + 0x3270u, f2w(50.0f));
    w.put32(kR13 + 0x3274u, r.chance(25) ? (r.u() | 1u) : (r.u() & ~1u));
    w.put32(kHolder, r.chance(5) ? 0u : kMgr);
    w.put8(kHolder + 4u, r.chance(85) ? 1u : 0u);
    const bool lazy = r.chance(10);
    w.put8(kR13 + 0x3278u, lazy && r.chance(50) ? 0u : 1u);
    w.put32(kR13 + 0x3284u, lazy ? 0u : kHolder);
    w.put32(kR13 + 0x2B34u, kCameraList);
    w.put8(kR13 + 0x2B38u, 1u);
    w.put32(kR13 + 0x2B7Cu, kResources);
    w.put32(kR13 + 0x3EC8u, r.chance(5) ? 0u : kStage);
    w.put8(kR13 + 0x3298u, r.chance(50) ? 1u : 0u);
    w.put32(kR13 + 0x32A0u, r.chance(50) ? kR13 + 0x329Cu : 0u);
    w.put8(kR13 + 0x328Cu, r.chance(50) ? 1u : 0u);
    w.put32(kR13 + 0x3288u, 0x804B7768u);  // the swap-format statics hold the only values ever stored there
    w.put8(kR13 + 0x3294u, r.chance(50) ? 1u : 0u);
    w.put32(kR13 + 0x3290u, kR2 - 0x65FCu);
    w.put32(kR13 + 0xFFFFB158u, r.u());  // r13 - 0x4EA8 (Gadget ctor)
    w.put8(kStageStruct + 0xB2u, two ? 1u : 0u);
    w.put8(kStageStruct + 0x125u, r.chance(30) ? 1u : 0u);
    // buffers (random contents: outputs must be written identically)
    for (u32 at = kBuffers; at < kBuffers + 0x400u; at += 4u) w.put32(at, r.u());
    return w;
}

// ---- comparison ------------------------------------------------------------------------------------------------------
int g_failures = 0;
long g_compared = 0;

constexpr u32 kStackWindow = 0x3000u;  // compared below r1 (the frames the calls leave), plus the caller's LR slot

bool same(Machine& o, Machine& n, bool ret, bool ret_f1, bool frames, std::string& detail) {
    const auto block = [&](u32 base, u32 size, const char* what) {
        const u8* a = o.memory.peek_pointer(base, size);
        const u8* b = n.memory.peek_pointer(base, size);
        if (a == nullptr || b == nullptr) {
            detail = std::string("unmapped ") + what;
            return false;
        }
        if (std::memcmp(a, b, size) == 0) return true;
        for (u32 i = 0; i < size; i += 4u) {
            if (std::memcmp(a + i, b + i, 4) != 0) {
                detail = std::string(what) + " at " + hex(base + i) + ": original " + hex(load_be32(a + i)) +
                         " native " + hex(load_be32(b + i));
                return false;
            }
        }
        return false;
    };
    if (!block(kArena, kArenaSize, "arena") || !block(kR13 - 0x8000u, 0x10000u, "small data") ||
        !block(kStageStruct, 0x200u, "stage struct") || !block(kTable, 0x200u, "factory table"))
        return false;
    if (frames && !block(kStack - kStackWindow, kStackWindow + 8u, "stack"))
        return false;
    if (o.log != n.log) {
        std::size_t i = 0;
        while (i < o.log.size() && i < n.log.size() && o.log[i] == n.log[i]) ++i;
        detail = "call log differs at call " + std::to_string(i) + ": original '" +
                 (i < o.log.size() ? o.log[i] : std::string("<end>")) + "' native '" +
                 (i < n.log.size() ? n.log[i] : std::string("<end>")) + "'";
        return false;
    }
    if (frames && o.sites != n.sites) {
        std::size_t i = 0;
        while (i < o.sites.size() && o.sites[i] == n.sites[i]) ++i;
        detail = "call-site registers differ at call " + std::to_string(i) + ": original '" + o.sites[i] + "' native '" +
                 n.sites[i] + "'";
        return false;
    }
    for (u32 r : {1u, 2u, 13u}) {
        if (o.cpu.gpr[r] != n.cpu.gpr[r]) {
            detail = "r" + std::to_string(r) + " differs";
            return false;
        }
    }
    for (u32 r = 14; r < 32u; ++r) {
        if (o.cpu.gpr[r] != n.cpu.gpr[r]) {
            detail = "r" + std::to_string(r) + ": original " + hex(o.cpu.gpr[r]) + " native " + hex(n.cpu.gpr[r]);
            return false;
        }
    }
    if (o.cpu.lr != n.cpu.lr) {
        detail = "LR differs";
        return false;
    }
    if (ret_f1 && (o.cpu.fpr[1].bits[0] != n.cpu.fpr[1].bits[0] || o.cpu.fpr[1].bits[1] != n.cpu.fpr[1].bits[1])) {
        detail = "f1 differs";
        return false;
    }
    if (ret && o.cpu.gpr[3] != n.cpu.gpr[3]) {
        detail = "r3: original " + hex(o.cpu.gpr[3]) + " native " + hex(n.cpu.gpr[3]);
        return false;
    }
    return true;
}

// ---- cases -----------------------------------------------------------------------------------------------------------
struct Call {
    u32 args[4] = {0, 0, 0, 0};
    double f1 = 1.0;
};
struct Case {
    const char* name;
    u32 entry;
    unsigned iterations;
    bool ret;
    std::function<void(World&, Rng&, Call&, Disc&)> setup;
    bool ret_f1 = false;  // the function returns a single in f1 (both halves compared)
};

u32 any_slot(Rng& r) { return kSlots + 0x20u * r.below(0x800u); }
u32 any_object(Rng& r) { return kObjects + 0x40u * r.below(kObjectCount); }
u32 write_name(World& w, const std::string& name, u32 at = kNames) {
    for (std::size_t i = 0; i < name.size(); ++i) w.put8(at + u32(i), u8(name[i]));
    w.put8(at + u32(name.size()), 0u);
    return at;
}
// A ForEachSaved context at kContext: link (or -1), vtable, point, r2.
void write_context(World& w, Rng& r) {
    w.put32(kContext, r.chance(25) ? 0xFFFFFFFFu - r.below(4) : (r.chance(80) ? r.below(8) : r.u()));
    w.put32(kContext + 4u, 0x8053EF04u);
    const setobj::Vec3 p{w.eye0.x + r.uniform(-1500, 1500), r.uniform(-500, 500), w.eye0.z + r.uniform(-1500, 1500)};
    w.putf(kContext + 8u, p.x); w.putf(kContext + 12u, p.y); w.putf(kContext + 16u, p.z);
    const float radius = r.uniform(0.0f, 3000.0f);
    w.putf(kContext + 0x14u, radius * radius);
}

// A synthetic layout file: n entries, misc words, odd sizes now and then; sometimes a bad magic.
std::vector<u8> layout_file(Rng& r, u32 n, bool bad_magic) {
    std::vector<u32> sizes(n);
    u32 misc = 0;
    for (auto& s : sizes) {
        s = r.chance(90) ? 4u * r.below(8) : r.below(30);
        misc += s;
    }
    std::vector<u8> f(0xC + 0x2C * n + misc);
    std::memcpy(f.data(), bad_magic ? "sky3" : "sky2", 4);
    const auto le = [&](std::size_t at, u32 v) { for (int b = 0; b < 4; ++b) f[at + b] = u8(v >> (8 * b)); };
    le(4, n);
    le(8, misc);
    for (u32 i = 0; i < n; ++i) {
        const std::size_t e = 0xC + 0x2C * i;
        for (int k = 0; k < 6; ++k) le(e + 4 * k, f2w(r.uniform(-5000, 5000)));
        le(e + 0x18, r.u());
        le(e + 0x1C, random_flags(r));
        f[e + 0x20] = u8(kIds[r.below(kFactoryCount)]);
        f[e + 0x21] = u8(kIds[r.below(kFactoryCount)] >> 8);
        f[e + 0x22] = u8(r.below(8));
        f[e + 0x23] = u8(1 + r.below(30));
        le(e + 0x24, sizes[i]);
        le(e + 0x28, r.chance(90) ? 0u : r.u());
    }
    for (std::size_t i = 0xC + 0x2C * n; i < f.size(); ++i) f[i] = u8(r.u());
    return f;
}

std::vector<Case> make_cases(const std::vector<std::vector<u8>>& retail_layouts, const std::vector<u8>& retail_setid) {
    std::vector<Case> c;
    const auto slot_case = [&](const char* name, u32 entry, bool ret, unsigned iterations = 300) {
        c.push_back({name, entry, iterations, ret, [](World&, Rng& r, Call& k, Disc&) { k.args[0] = any_slot(r); }});
    };
    slot_case("Slot_SetDataError", 0x800C9A78u, false);
    slot_case("Slot_MarkKilled", 0x800C9C44u, false);
    slot_case("Slot_IsGoneForGood", 0x800C9C58u, true);
    slot_case("Slot_DeleteAux", 0x800C9C7Cu, false);
    slot_case("Slot_Reset", 0x800C9DD4u, false);
    slot_case("Slot_LeaveRequested", 0x800C9E4Cu, true);
    slot_case("Slot_RemoveRespawnable", 0x800C9EBCu, false);
    slot_case("Slot_RemoveKilled", 0x800C9EECu, false);
    slot_case("Slot_Remove", 0x800C9F1Cu, false);
    slot_case("Slot_Release", 0x800C9FD0u, false);
    slot_case("Slot_ClearEdited", 0x800CA0E0u, false);
    slot_case("Slot_IsEdited", 0x800CA0FCu, true);
    slot_case("Slot_ClassId", 0x800CA10Cu, true);
    c.push_back({"Slot_MiscPtr", 0x800CA118u, 300, true, [](World& w, Rng& r, Call& k, Disc&) {
                     const u32 slot = any_slot(r);
                     w.put32(slot + 0x10u, r.below(kFactoryCount));  // indexes the game's table (callers: a class)
                     k.args[0] = slot;
                 }});
    const auto slot_out = [&](const char* name, u32 entry) {
        c.push_back({name, entry, 300, false, [](World&, Rng& r, Call& k, Disc&) {
                         k.args[0] = any_slot(r);
                         k.args[1] = kBuffers + 4u * r.below(32);
                     }});
    };
    slot_out("Slot_LinkU32", 0x800CA238u);
    slot_out("Slot_LinkU8", 0x800CA248u);
    slot_out("Slot_SavedFlags", 0x800CA258u);
    slot_out("Slot_Flags", 0x800CA2ACu);
    slot_out("Slot_RotationRad", 0x800CA2BCu);
    slot_out("Slot_Position", 0x800CA2FCu);
    const auto slot_mask = [&](const char* name, u32 entry, bool ret) {
        c.push_back({name, entry, 300, ret, [](World&, Rng& r, Call& k, Disc&) {
                         k.args[0] = any_slot(r);
                         k.args[1] = r.chance(50) ? random_flags(r) : (1u << r.below(32));
                     }});
    };
    slot_mask("Slot_FlagsAll", 0x800CA268u, true);
    slot_mask("Slot_FlagsClear", 0x800CA284u, false);
    slot_mask("Slot_FlagsSet", 0x800CA298u, false);
    c.push_back({"Slot_SetAux", 0x800C9D18u, 200, false, [](World&, Rng& r, Call& k, Disc&) {
                     k.args[0] = any_slot(r);
                     k.args[1] = r.u();
                 }});
    c.push_back({"Slot_Bind", 0x800CA0B8u, 300, false, [](World&, Rng& r, Call& k, Disc&) {
                     k.args[0] = any_slot(r);
                     k.args[1] = any_object(r);
                 }});
    const auto misc_case = [&](const char* name, u32 entry) {
        c.push_back({name, entry, 400, false, [](World& w, Rng& r, Call& k, Disc&) {
                         const u32 slot = any_slot(r);
                         const u32 e = w.get32(slot);
                         k.args[0] = slot;
                         k.args[1] = kBuffers + 0x100u;
                         k.args[2] = r.chance(70) ? w.get32(e + 0x24u) : r.below(40);
                         if (w.get32(e + 0x28u) == 0u) w.put32(e + 0x28u, kPool);  // a size match copies through it
                     }});
    };
    misc_case("Slot_WriteMisc", 0x800CA150u);
    misc_case("Slot_ReadMisc", 0x800CA1A4u);
    const auto plain = [&](const char* name, u32 entry, bool ret, unsigned iterations = 100) {
        c.push_back({name, entry, iterations, ret, [](World&, Rng&, Call&, Disc&) {}});
    };
    plain("GlobalLeave_Clear", 0x800C9A8Cu, false);
    plain("GlobalLeave_Set", 0x800C9AB4u, false);
    plain("GlobalLeave_ClearAll", 0x800C9ADCu, false);
    plain("GlobalLeave_ClearAll2", 0x800C9B00u, false);
    plain("Editor_IsActive", 0x800CA0F4u, true);
    plain("SetManagerHolder_Get", 0x800C9F6Cu, true, 200);
    plain("LinkSwitchTable_Get", 0x800CBA84u, true, 200);
    plain("LinkSwitchTable_Instance", 0x800CBAB8u, true, 200);
    const auto mgr_case = [&](const char* name, u32 entry, bool ret, unsigned iterations) {
        c.push_back({name, entry, iterations, ret, [](World&, Rng&, Call& k, Disc&) { k.args[0] = kMgr; }});
    };
    mgr_case("Restrict_Clear", 0x800CA430u, false, 100);
    mgr_case("Restrict_Set", 0x800CA458u, false, 100);
    mgr_case("CommitKills", 0x800CA480u, false, 60);
    mgr_case("RestartFromCheckpoint", 0x800CA4B4u, false, 12);
    mgr_case("AllLeave_A", 0x800CA57Cu, false, 40);
    mgr_case("FullReset", 0x800CA5C8u, false, 12);
    mgr_case("AllLeave_B", 0x800CA640u, false, 40);
    c.push_back({"AssignFactoryIndices", 0x800CA6B4u, 30, false, [](World& w, Rng&, Call& k, Disc&) {
                     k.args[0] = kMgr;
                     w.put32(kMgr + 0x14u, kTable);  // its only caller sets the table first (0x800CBD60)
                 }});
    mgr_case("SetId_Free", 0x800CAEF0u, false, 100);
    mgr_case("SetManager_Clear", 0x800CAF38u, false, 8);
    c.push_back({"SetManager_ForEachSaved", 0x800CA350u, 120, false, [](World& w, Rng& r, Call& k, Disc&) {
                     write_context(w, r);
                     static const u32 callbacks[] = {kCallback, 0x801ED910u, 0x801ED970u, 0x801EDA30u};
                     k.args[0] = kMgr;
                     k.args[1] = callbacks[r.below(4)];
                     k.args[2] = kContext;
                 }});
    c.push_back({"LinkHead", 0x800CA68Cu, 300, true, [](World&, Rng& r, Call& k, Disc&) {
                     k.args[0] = kMgr;
                     k.args[1] = r.chance(80) ? r.below(0x100u) : (r.chance(50) ? 0xFFFFFFFFu - r.below(3) : 0x100u + r.below(3));
                 }});
    const auto table_case = [&](const char* name, u32 entry) {
        c.push_back({name, entry, 200, false, [](World&, Rng&, Call& k, Disc&) {
                         k.args[0] = kMgr;
                         k.args[1] = kTable;
                     }});
    };
    table_case("Factories_Release", 0x800CA720u);
    table_case("Factories_Preload", 0x800CA780u);
    c.push_back({"Factories_MarkUsed", 0x800CA7F0u, 300, true, [](World&, Rng& r, Call& k, Disc&) {
                     k.args[0] = kMgr;
                     k.args[1] = kTable;
                     k.args[2] = r.chance(80) ? r.below(64) : static_cast<u32>(static_cast<s32>(r.below(40)) - 20);
                 }});
    c.push_back({"TrySpawn", 0x800CA8D8u, 400, true, [](World& w, Rng& r, Call& k, Disc&) {
                     k.args[0] = kMgr;
                     const u32 slot = any_slot(r);
                     k.args[1] = slot;
                     k.args[2] = r.chance(50) ? kEye0Obj + 8u : kEye1Obj + 8u;
                     w.put32(slot + 0x10u, r.below(kFactoryCount));  // TrySpawn's callers guarantee a class
                     w.put32(kMgr + 0x14u, kTable);                   // ... and a table
                 }});
    c.push_back({"SpawnPass", 0x800CAC08u, 120, false, [](World&, Rng&, Call& k, Disc&) {
                     k.args[0] = kMgr;
                     k.args[1] = kEye0Obj + 8u;
                 }});
    c.push_back({"SpawnPass2P", 0x800CAA2Cu, 100, false, [](World&, Rng&, Call& k, Disc&) {
                     k.args[0] = kMgr;
                     k.args[1] = kEye0Obj + 8u;
                     k.args[2] = kEye1Obj + 8u;
                 }});
    c.push_back({"LinkList_Unlink", 0x800CADB0u, 300, false, [](World& w, Rng& r, Call& k, Disc&) {
                     const u32 slot = r.chance(5) ? 0u : any_slot(r);
                     k.args[0] = kMgr;
                     k.args[1] = slot != 0u ? w.arena[w.get32(slot) + 0x22u - kArena] : 0u;
                     k.args[2] = slot;
                 }});
    c.push_back({"LinkList_Rebuild", 0x800CAE24u, 200, false, [](World&, Rng& r, Call& k, Disc&) {
                     k.args[0] = kMgr;
                     k.args[1] = r.chance(80) ? r.below(8) : r.below(0x100u);
                 }});
    c.push_back({"SetId_Load", 0x800CB044u, 40, true, [&retail_setid](World& w, Rng& r, Call& k, Disc& disc) {
                     std::vector<u8> f;
                     if (!retail_setid.empty() && r.chance(50)) {
                         f = retail_setid;
                     } else {
                         const u32 n = r.below(40);
                         f.resize(8 + 12 * n);
                         for (auto& b : f) b = u8(r.u());
                         f[4] = u8(n); f[5] = f[6] = f[7] = 0;
                     }
                     disc["setid.bin"] = f;
                     k.args[0] = kMgr;
                     k.args[1] = write_name(w, "setid.bin");
                 }});
    const auto load_case = [&](const char* name, u32 entry, bool layer) {
        c.push_back({name, entry, 24, true, [&retail_layouts, layer](World& w, Rng& r, Call& k, Disc& disc) {
                         std::vector<u8> f;
                         const u32 kind = r.below(10);
                         if (kind == 0) {
                             f.clear();  // missing file
                         } else if (kind == 1) {
                             f = layout_file(r, r.below(20), true);
                         } else if (kind < 5 && !retail_layouts.empty()) {
                             f = retail_layouts[r.below(u32(retail_layouts.size()))];
                         } else {
                             f = layout_file(r, r.below(60), false);
                         }
                         // The entries must fit: start the count where they do (retail data always fits).
                         const u32 n = f.size() >= 8 ? (u32(f[4]) | (u32(f[5]) << 8)) : 0u;
                         w.put32(kMgr, r.below(0x800u - std::min<u32>(n, 0x7FFu)));
                         u32 misc = f.size() >= 12 ? (u32(f[8]) | (u32(f[9]) << 8)) : 0u;
                         w.put32(kMgr + 0x424u, r.below(0x10000u - std::min<u32>(misc, 0xF000u) - 0x100u) & ~(r.chance(80) ? 3u : 0u));
                         disc["stg0123/stg0123_xyz.dat"] = f;
                         k.args[0] = kMgr;
                         k.args[1] = write_name(w, "stg0123/stg0123_xyz.dat");
                         if (layer) {
                             static const u32 sets[][2] = {{0x2000, 0xD000}, {0x4000, 0xB000}, {0x8000, 0x7000}};
                             const u32 s = r.below(3);
                             k.args[2] = r.chance(80) ? sets[s][0] : r.u();
                             k.args[3] = r.chance(80) ? sets[s][1] : r.u();
                         }
                     }});
    };
    load_case("Layout_LoadFile", 0x800CB1A4u, false);
    load_case("Layout_LoadLayer", 0x800CB0ECu, true);
    const auto path_case = [&](const char* name, u32 entry) {
        c.push_back({name, entry, 60, true, [](World&, Rng& r, Call& k, Disc&) {
                         k.args[0] = kBuffers + 0x200u;
                         k.args[1] = 0x20u;
                         k.args[2] = r.chance(90) ? r.below(10000) : r.u() % 100000u;
                     }});
    };
    path_case("Path_ds1", 0x800CB62Cu);
    path_case("Path_hrd", 0x800CB65Cu);
    path_case("Path_nrm", 0x800CB68Cu);
    path_case("Path_cmn", 0x800CB6BCu);
    c.push_back({"SetIdRecord_Swap", 0x800CB6ECu, 100, false, [](World&, Rng& r, Call& k, Disc&) { k.args[0] = kBuffers + 4u * r.below(64); }});
    c.push_back({"SetIdHeader_Swap", 0x800CB728u, 100, false, [](World&, Rng& r, Call& k, Disc&) { k.args[0] = kBuffers + 4u * r.below(64); }});
    c.push_back({"LayoutHeader_Swap", 0x800CB750u, 100, false, [](World&, Rng& r, Call& k, Disc&) { k.args[0] = kBuffers + 4u * r.below(64); }});
    c.push_back({"SetManagerTask::Exec", 0x800CB794u, 120, false, [](World&, Rng& r, Call& k, Disc&) {
                     k.args[0] = kBuffers;
                     k.f1 = r.uniform(0.0f, 0.1f);
                 }});
    c.push_back({"SpawnGate", 0x800CB97Cu, 150, false, [](World&, Rng&, Call& k, Disc&) { k.args[0] = kHolder; }});
    c.push_back({"Holder_ForEachSaved", 0x800CB864u, 100, false, [](World& w, Rng& r, Call& k, Disc&) {
                     write_context(w, r);
                     k.args[0] = kHolder;
                     k.args[1] = r.chance(50) ? kCallback : 0x801EDA30u;
                     k.args[2] = kContext;
                 }});
    const auto holder_case = [&](const char* name, u32 entry, bool ret, unsigned iterations) {
        c.push_back({name, entry, iterations, ret, [](World&, Rng&, Call& k, Disc&) { k.args[0] = kHolder; }});
    };
    holder_case("Holder_EndEvent", 0x800CB890u, false, 100);
    holder_case("Holder_BeginEvent", 0x800CB8C0u, false, 100);
    holder_case("Holder_CommitKills", 0x800CB8F0u, false, 40);
    holder_case("Holder_RestartFromCheckpoint", 0x800CBA3Cu, false, 10);
    holder_case("Holder_AllLeave_A", 0x800CBB40u, false, 30);
    holder_case("Holder_FullReset", 0x800CBB80u, false, 10);
    holder_case("Holder_AllLeave_B", 0x800CBBC8u, false, 30);
    c.push_back({"Holder_Unload", 0x800CBC08u, 6, false, [](World& w, Rng&, Call& k, Disc&) {
                     w.put32(kHolder, kMgr);  // called only with a manager (stage teardown 0x80178280)
                     k.args[0] = kHolder;
                 }});
    c.push_back({"Holder_Unlink", 0x800CB91Cu, 200, false, [](World& w, Rng& r, Call& k, Disc&) {
                     const u32 slot = any_slot(r);
                     k.args[0] = kHolder;
                     k.args[1] = w.arena[w.get32(slot) + 0x22u - kArena];
                     k.args[2] = slot;
                 }});
    c.push_back({"Holder_LinkHead", 0x800CB948u, 200, true, [](World&, Rng& r, Call& k, Disc&) {
                     k.args[0] = kHolder;
                     k.args[1] = r.chance(90) ? r.below(0x100u) : 0x100u + r.below(5);
                 }});
    c.push_back({"Holder_LoadLayout", 0x800CBC54u, 10, false,
                 [&retail_layouts, &retail_setid](World& w, Rng& r, Call& k, Disc& disc) {
                     const int stage = 100 + int(r.below(800));
                     const auto pick = [&](u32 n) {
                         if (!retail_layouts.empty() && r.chance(40)) {
                             const auto& f = retail_layouts[r.below(u32(retail_layouts.size()))];
                             if (f.size() >= 12 && (u32(f[4]) | (u32(f[5]) << 8)) <= 0x200u &&
                                 (u32(f[8]) | (u32(f[9]) << 8) | (u32(f[10]) << 16)) <= 0x4000u)
                                 return f;
                         }
                         return layout_file(r, n, false);
                     };
                     disc.clear();
                     disc[setobj::layout_path(setobj::LayerKind::Cmn, stage)] = pick(r.below(200));
                     if (r.chance(80)) disc[setobj::layout_path(setobj::LayerKind::Nrm, stage)] = pick(r.below(200));
                     if (r.chance(80)) disc[setobj::layout_path(setobj::LayerKind::Hrd, stage)] = pick(r.below(200));
                     if (r.chance(80)) disc[setobj::layout_path(setobj::LayerKind::Ds1, stage)] = pick(r.below(200));
                     if (!retail_setid.empty()) {
                         disc["setid.bin"] = retail_setid;
                     } else {
                         std::vector<u8> f(8 + 12 * 20);
                         for (auto& b : f) b = u8(r.u());
                         f[4] = 20; f[5] = f[6] = f[7] = 0;
                         disc["setid.bin"] = f;
                     }
                     w.put32(kMgr, 0u);
                     w.put32(kMgr + 0x424u, 0u);
                     w.put32(kHolder, kMgr);  // the stage build calls it after the holder made its manager
                     k.args[0] = kHolder;
                     k.args[1] = static_cast<u32>(stage);
                     k.args[2] = r.below(64);
                 }});
    const auto gadget_case = [&](const char* name, u32 entry, bool ret, unsigned iterations = 300) {
        c.push_back({name, entry, iterations, ret, [](World&, Rng& r, Call& k, Disc&) {
                         k.args[0] = any_object(r);
                         k.args[1] = static_cast<u32>(static_cast<s32>(r.below(5)) - 2);
                         k.f1 = r.uniform(0.0f, 0.05f);
                     }});
    };
    gadget_case("Gadget::Kill", 0x8015AB4Cu, false);
    gadget_case("Gadget::Remove", 0x8015AB78u, false);
    gadget_case("Gadget::RemoveRespawnable", 0x8015ABA4u, false);
    gadget_case("Gadget::SetDataError", 0x8015ABD0u, false);
    gadget_case("Gadget::IsOutOfRange", 0x8015ABFCu, true);
    gadget_case("Gadget::LeaveRequested", 0x8015AC3Cu, true);
    gadget_case("Gadget::IsFinished", 0x8015AC7Cu, true);
    gadget_case("Gadget::Update", 0x8015AD28u, false);
    gadget_case("Gadget::~Gadget", 0x8015AD8Cu, true);
    c.push_back({"Gadget::Gadget", 0x8015AE00u, 300, true, [](World&, Rng& r, Call& k, Disc&) {
                     k.args[0] = any_object(r);
                     k.args[1] = r.u();
                     k.args[2] = r.chance(80) ? any_slot(r) : 0u;
                 }});
    c.push_back({"OutsideAllCameras", 0x80169FC8u, 400, true, [](World& w, Rng& r, Call& k, Disc&) {
                     const u32 slot = any_slot(r);
                     k.args[0] = w.get32(slot);
                     const float radius = r.uniform(0.0f, 4000.0f);
                     k.f1 = r.chance(80) ? double(radius * radius) : double(radius) * double(radius);
                 }});
    c.push_back({"SetAdapterState::~SetAdapterState", 0x800C9CD0u, 200, true, [](World&, Rng& r, Call& k, Disc&) {
                     k.args[0] = r.chance(10) ? 0u : kAux + 0x10u * r.below(kAuxCount);
                     k.args[1] = static_cast<u32>(static_cast<s32>(r.below(5)) - 2) | (r.chance(20) ? 0x10000u : 0u);
                 }});
    const auto link_case = [&](const char* name, u32 entry) {
        c.push_back({name, entry, 60, false, [](World&, Rng& r, Call& k, Disc&) {
                         k.args[0] = r.chance(80) ? r.below(8) : r.u();
                     }});
    };
    link_case("LinkGroup_Hold", 0x801ED720u);
    link_case("LinkGroup_Release", 0x801ED8B8u);
    c.push_back({"LinkGroup_ReleaseNear", 0x801ED7C0u, 60, false, [](World& w, Rng& r, Call& k, Disc&) {
                     k.args[0] = r.chance(80) ? r.below(8) : r.u();
                     k.args[1] = kBuffers + 0x300u;
                     w.putf(kBuffers + 0x300u, w.eye0.x + r.uniform(-1500, 1500));
                     w.putf(kBuffers + 0x304u, r.uniform(-500, 500));
                     w.putf(kBuffers + 0x308u, w.eye0.z + r.uniform(-1500, 1500));
                     const float radius = r.uniform(0.0f, 3000.0f);
                     k.f1 = r.chance(70) ? double(radius * radius) : double(radius) * double(radius);
                 }});
    const auto ctx_dtor = [&](const char* name, u32 entry) {
        c.push_back({name, entry, 100, true, [](World&, Rng& r, Call& k, Disc&) {
                         k.args[0] = r.chance(10) ? 0u : kContext;
                         k.args[1] = static_cast<u32>(static_cast<s32>(r.below(5)) - 2);
                     }});
    };
    ctx_dtor("LinkCtx::~LinkCtx", 0x801ED778u);
    ctx_dtor("LinkCtxNear::~LinkCtxNear", 0x801ED838u);
    c.push_back({"LinkCtxNear::LinkCtxNear", 0x801ED894u, 60, true, [](World&, Rng&, Call& k, Disc&) { k.args[0] = kContext; }});
    const auto cb_case = [&](const char* name, u32 entry) {
        c.push_back({name, entry, 300, true, [](World& w, Rng& r, Call& k, Disc&) {
                         write_context(w, r);
                         k.args[0] = any_slot(r);
                         k.args[1] = kContext;
                     }});
    };
    cb_case("LinkCb_Hold", 0x801ED910u);
    cb_case("LinkCb_ReleaseNear", 0x801ED970u);
    cb_case("LinkCb_Release", 0x801EDA30u);
    return c;
}

// Runs `iterations` worlds of a case; returns the number of mismatches. With quiet, mismatches are only counted.
unsigned run_case(Machine& o, Machine& n, const Case& c, unsigned iterations, u64 seed, bool quiet) {
    unsigned mismatches = 0;
    for (unsigned it = 0; it < iterations; ++it) {
        Rng r(seed * 1000003ull + it);
        World w = make_world(r);
        Call call;
        Disc disc;
        c.setup(w, r, call, disc);
        w.apply(o);
        w.apply(n);
        o.disc = n.disc = &disc;
        {  // the same dead stack on both machines
            std::vector<u8> junk(kStackWindow + 0x10u);
            for (auto& b : junk) b = static_cast<u8>(r.u());
            o.memory.write_block(kStack - kStackWindow, junk.data(), junk.size());
            n.memory.write_block(kStack - kStackWindow, junk.data(), junk.size());
        }
        u32 saved[18];
        for (u32 k = 0; k < 18u; ++k) saved[k] = r.u();
        o.prepare(c.entry, call.args, call.f1, saved);
        n.prepare(c.entry, call.args, call.f1, saved);
        const bool ran_o = o.run();
        const bool ran_n = n.run();
        ++g_compared;
        std::string detail;
        bool ok = ran_o && ran_n;
        if (!ok) detail = std::string("run failed: original ") + (ran_o ? "ok" : "stopped") + ", native " + (ran_n ? "ok" : "stopped");
        else ok = same(o, n, c.ret, c.ret_f1, NativeSetManager::installed_in_game(c.entry), detail);
        if (!ok) {
            ++mismatches;
            if (!quiet) {
                ++g_failures;
                if (g_failures <= 40) std::printf("FAIL %s (world %u): %s\n", c.name, it, detail.c_str());
            }
        }
    }
    return mismatches;
}

// ---- the pure native model -------------------------------------------------------------------------------------------
// parse_layout of every retail file against the original loader's result in guest memory (Layout_LoadFile run on the
// ORIGINAL machine with the file read stubbed), plus the arithmetic helpers against the owners' tested behaviour.
void check_native_model(Machine& o, const std::vector<std::pair<std::string, std::vector<u8>>>& files) {
    unsigned checked = 0;
    for (const auto& [name, bytes] : files) {
        setobj::LayoutFile parsed;
        std::string error;
        const bool ok = setobj::parse_layout(bytes, parsed, error);
        require(ok, name + ": native parse failed: " + error);
        // Original: an empty manager, then Layout_LoadFile of this file.
        Rng r(7);
        World w = make_world(r);
        w.put32(kMgr, 0u);
        w.put32(kMgr + 0x424u, 0u);
        w.put32(kMgr + 0x14u, kTable);
        Disc disc{{name, bytes}};
        const u32 at = write_name(w, name);
        w.apply(o);
        o.disc = &disc;
        u32 args[4] = {kMgr, at, 0, 0};
        u32 saved[18] = {};
        o.prepare(0x800CB1A4u, args, 0.0, saved);
        require(o.run() && o.cpu.gpr[3] == 1u, name + ": the original loader failed");
        require(o.memory.read32(kMgr) == parsed.entries.size(), name + ": entry count differs");
        for (std::size_t i = 0; i < parsed.entries.size(); ++i) {
            const auto& e = parsed.entries[i];
            const u32 g = kEntries + u32(i) * 0x2Cu;
            const auto fw = [&](float f) { return f2w(f); };
            const bool same_entry =
                o.memory.read32(g + 0x00u) == fw(e.position.x) && o.memory.read32(g + 0x04u) == fw(e.position.y) &&
                o.memory.read32(g + 0x08u) == fw(e.position.z) && o.memory.read32(g + 0x0Cu) == fw(e.rotation_degrees.x) &&
                o.memory.read32(g + 0x10u) == fw(e.rotation_degrees.y) && o.memory.read32(g + 0x14u) == fw(e.rotation_degrees.z) &&
                o.memory.read32(g + 0x18u) == e.saved && o.memory.read32(g + 0x1Cu) == e.saved &&
                o.memory.read16(g + 0x20u) == e.class_id && o.memory.read8(g + 0x22u) == e.link &&
                o.memory.read8(g + 0x23u) == e.range && o.memory.read32(g + 0x24u) == e.misc_size &&
                (parsed.misc_bytes == 0 || o.memory.read32(g + 0x28u) == kPool + u32(e.misc_offset));
            require(same_entry, name + ": entry " + std::to_string(i) + " differs from the original loader");
            for (u32 k = 0; k < e.misc_size / 4u && parsed.misc_bytes != 0; ++k)
                require(o.memory.read32(kPool + u32(e.misc_offset) + 4u * k) == parsed.misc[e.misc_offset / 4u + k],
                        name + ": misc word differs");
        }
        ++checked;
    }
    // Arithmetic: spawn limit == (100 r)^2 rounded once; leave radius exact; rotation factor's bits.
    for (u32 r = 0; r < 256u; ++r) {
        const float d = 100.0f * float(r);
        require(f2w(setobj::spawn_limit(u8(r))) == f2w(d * d), "spawn limit");
        require(f2w(setobj::leave_radius(u8(r), 50.0f)) == f2w(float(100.0 * r + 50.0)), "leave radius");
    }
    require(f2w(setobj::degrees_to_radians_factor()) == 0x3C8EFA35u, "degrees-to-radians factor bits");
    // stage_bit against the plain MSB-first rule for 0..63.
    for (s32 b = 0; b < 64; ++b) {
        const setobj::StageBit bit = setobj::stage_bit(b);
        require(bit.word_offset == (b / 32) * 4 && bit.mask == (1u << (31 - b % 32)), "stage bit");
    }
    std::printf("native model: %u retail layout files parsed equal to the original loader; arithmetic and stage bits PASS\n",
                checked);
}

// The class registry against the guest's first-match lookup.
void check_registry(Rng& r) {
    for (int round = 0; round < 200; ++round) {
        setobj::ClassRegistry reg;
        std::vector<u16> ids;
        for (int k = 0; k < 40; ++k) {
            const u16 id = static_cast<u16>(r.below(30));
            ids.push_back(id);
            setobj::ClassInfo info;
            info.id = id;
            info.factory = 0x80000000u + u32(k);
            reg.add(info);
        }
        for (u16 id = 0; id < 32; ++id) {
            std::optional<std::size_t> expect;
            for (std::size_t k = 0; k < ids.size(); ++k)
                if (ids[k] == id) { expect = k; break; }
            require(reg.index_of(id) == expect, "registry first match");
        }
        std::vector<setobj::SetIdRecord> records;
        for (int n = 0; n < 20; ++n) records.push_back({r.chance(10) ? 0x10000u + r.below(30) : r.below(32), r.u(), r.u()});
        const s32 stage = s32(r.below(64));
        require(reg.mark_used(records, stage), "mark_used");
        for (std::size_t k = 0; k < reg.size(); ++k) {
            bool expect = false;
            for (const auto& rec : records) {
                if (rec.class_id > 0xFFFFu || !setobj::record_has_stage(rec, stage)) continue;
                if (reg.index_of(u16(rec.class_id)) == k) expect = true;
            }
            require(reg.at(k).used == expect, "registry used bits");
        }
    }
    std::printf("class registry: first match and used bits PASS\n");
}

struct Control {
    const char* name;
    const char* case_name;
    u32 address;
    u32 word;
};

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc >= 2, "usage: setobj_contract_tests main.dol [game files folder]");
        const std::vector<u8> dol = read_file(argv[1]);
        require(dol.size() >= 256, "missing DOL");
        u64 hash = 0xCBF29CE484222325ull;
        for (u8 byte : dol) hash = (hash ^ byte) * 0x100000001B3ull;
        require(hash == 0xD2CFB4A1CA897F9Bull, "unexpected original DOL identity");

        std::vector<std::pair<std::string, std::vector<u8>>> retail;
        std::vector<std::vector<u8>> retail_bytes;
        std::vector<u8> retail_setid;
        if (argc >= 3) {
            const std::filesystem::path root(argv[2]);
            for (const auto& dir : std::filesystem::directory_iterator(root)) {
                if (!dir.is_directory()) continue;
                for (const auto& file : std::filesystem::directory_iterator(dir.path())) {
                    const std::string fname = file.path().filename().string();
                    if (fname.size() < 12 || fname.rfind("stg", 0) != 0) continue;
                    const std::string tail = fname.substr(fname.size() - 8);
                    if (tail != "_cmn.dat" && tail != "_nrm.dat" && tail != "_hrd.dat" && tail != "_ds1.dat") continue;
                    retail.emplace_back(dir.path().filename().string() + "/" + fname, read_file(file.path().string()));
                    retail_bytes.push_back(retail.back().second);
                }
            }
            retail_setid = read_file((root / "setid.bin").string());
            std::printf("retail set files: %zu (setid.bin %zu bytes)\n", retail.size(), retail_setid.size());
        }

        Machine original(dol, false), native(dol, true);
        const std::vector<Case> cases = make_cases(retail_bytes, retail_setid);
        std::size_t owners_count = 0;
        NativeSetManager::addresses(owners_count);
        std::printf("owners: %zu, cases: %zu\n", owners_count, cases.size());
        // Every owner has a case.
        {
            std::size_t count = 0;
            const NativeSetManager::Address* list = NativeSetManager::addresses(count);
            for (std::size_t i = 0; i < count; ++i) {
                bool covered = false;
                for (const Case& c : cases) covered = covered || c.entry == list[i].address;
                require(covered, std::string("no case for owner ") + list[i].name);
            }
        }
        u64 seed = 1;
        for (const Case& c : cases) {
            const int before = g_failures;
            run_case(original, native, c, c.iterations, seed++, false);
            std::printf("%-36s %4u worlds %s\n", c.name, c.iterations, g_failures == before ? "equal" : "MISMATCH");
        }
        const NativeSetManager::Stats& stats = native.set.stats();
        std::printf("native stats: passes %llu, creates %llu, restores %llu, arms %llu, gates closed %llu\n",
                    (unsigned long long)stats.passes, (unsigned long long)stats.creates, (unsigned long long)stats.restores,
                    (unsigned long long)stats.arms, (unsigned long long)stats.gate_closed);

        if (!retail.empty()) check_native_model(original, retail);
        Rng rr(99);
        check_registry(rr);

        // Negative controls: one original instruction changed; the same comparison must see it.
        const Control controls[] = {
            {"TrySpawn keeps 0x40 (mask -0x41 -> -1)", "TrySpawn", 0x800CA924u, 0x3803FFFFu},
            {"pass restore without relink (bl 0x800CAE24 -> nop)", "SpawnPass", 0x800CACFCu, 0x60000000u},
            {"rebuild without the head's tail update", "LinkList_Rebuild", 0x800CAE9Cu, 0x60000000u},
            {"release-near in 3D (y kept)", "LinkCb_ReleaseNear", 0x801ED9ACu, 0x60000000u},
            {"leave core bge -> blt", "OutsideAllCameras", 0x8016A024u, 0x41800008u},
            {"stage bit off by one", "Factories_MarkUsed", 0x800CA848u, 0x20E0001Eu},
            {"loader keeps the disc flags word", "Layout_LoadFile", 0x800CB29Cu, 0x60000000u},
            {"IsFinished without the done bit", "Gadget::IsFinished", 0x8015ACC8u, 0x60000000u},
            {"gate passes with one resource pending", "SpawnGate", 0x800CB9BCu, 0x2C000001u},
            {"ForEachSaved ignores the link (cmplw -> cmplw r0,r0)", "SetManager_ForEachSaved", 0x800CA3A0u, 0x7C000040u},
            {"release-near frame word not written (stack only)", "LinkCb_ReleaseNear", 0x801ED990u, 0x60000000u},
        };
        unsigned caught_all = 0;
        for (const Control& ctl : controls) {
            const Case* target = nullptr;
            for (const Case& c : cases)
                if (std::string(c.name) == ctl.case_name) target = &c;
            require(target != nullptr, std::string("control case missing: ") + ctl.case_name);
            Machine o(dol, false), n(dol, true);
            o.memory.write32(ctl.address, ctl.word);
            const unsigned caught = run_case(o, n, *target, target->iterations, 777, true);
            std::printf("control %-52s caught %u\n", ctl.name, caught);
            if (caught == 0) {
                ++g_failures;
                std::printf("FAIL negative control not caught: %s\n", ctl.name);
            } else {
                ++caught_all;
            }
        }

        if (g_failures != 0) {
            std::printf("FAIL setobj contract: %d failures (%ld calls compared)\n", g_failures, g_compared);
            return 1;
        }
        std::printf("PASS setobj contract: %zu owners, %ld calls compared, %u of %zu negative controls caught\n", owners_count,
                    g_compared, caught_all, sizeof(controls) / sizeof(controls[0]));
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL setobj contract: %s\n", error.what());
        return 1;
    }
}
