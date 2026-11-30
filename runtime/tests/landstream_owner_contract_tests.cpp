// Original-DOL contract for the landstream owners (gekko/native_landstream.h): the whole group-10 pass.
//
// Two machines load PAL main.dol. Machine O runs the ORIGINAL instructions; machine N has the owners installed (they
// serve TBlockManage::Exec, LandALoadMananger::Exec, its dtor and the three loader callbacks). Both run the same
// scenarios through the reference interpreter: a stage's TBlockManage over a random BDT, its point moving through the
// boxes (and falling back to player 0), overrides, force flips, freezes and grace values; the loaders the pass creates
// run in creation order and are deleted by the walker's rule; member-job callbacks arrive in random batches with
// random worlds (0 now and then). The subsystems the pass calls are host stubs installed identically on both machines
// (ONE layer, member jobs, RenderWare destroys, material animation, busy registry, task ctor / dtor, operator new /
// delete with failures, player 0's position); each logs its calls. Compared after every call: both logs, the
// TBlockManage object, the land manager, the `_TEX` table and the heap the scenario allocates; after every scenario:
// all of guest memory 0x80000000..0x81800000 except the stack below the callers' r1 (the owners' callees run at the
// original's depths, but their saved registers differ).
//
// Input domain: shipped-data shapes (BDT ids < 168, `_TEX` members only for sets whose table count is nonzero - a zero
// count takes the original's sprintf argument bug, a crash; README "Contracts").
// Negative control: an owner machine with one deliberately wrong owner (UnloadSlot skipping the COLI destroy is not
// reachable from outside, so: TBlockManage::Exec without the grace decrement) must be told apart.
// liveness-roots: reference-interpreter-only
//
// Usage: landstream_owner_contract_tests <main.dol>
#include "gekko/cpu.h"
#include "gekko/guest_memory.h"
#include "gekko/native_landstream.h"
#include "landstream/bdt.h"
#include "landstream/layout.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace gekko;
namespace ls = landstream;
namespace lg = landstream::guest;

constexpr u32 kStack = 0x817E0000u, kReturn = 0x817FF000u, kR2 = 0x805FA780u, kR13 = 0x805EC500u;
constexpr u32 kStackLow = 0x817C0000u;
constexpr u32 kTbm = 0x81200000u, kBdt = 0x81210000u, kPoint = 0x81211000u, kPlayerList = 0x81212000u,
              kPlayer0 = 0x81212010u, kGroup = 0x81213000u, kRoot = 0x81213100u, kAnimMgr = 0x81213200u,
              kBusy = 0x81213300u;
constexpr u32 kHeap = 0x81300000u, kHeapEnd = 0x81700000u;
constexpr u32 kLand = lg::kLandManager;

void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

struct Rng {
    u64 s;
    u32 next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return static_cast<u32>(s >> 16);
    }
};

// The scenario's script, shared by both machines (each consumes its own copy).
struct ArcScript {
    std::vector<std::string> members;
    bool open_ok = true;
    int ready_after = 0;
};
struct Script {
    std::vector<ArcScript> arcs;      // by ONE creation order
    std::deque<bool> one_alloc;       // ONE (0x58) allocation results
    std::deque<bool> task_alloc;      // loader task (0xD8) allocation results
};

std::string gstr(GuestMemory& m, u32 a) {
    std::string s;
    for (;; ++a) {
        const char ch = static_cast<char>(m.peek8(a));
        if (!ch) break;
        s.push_back(ch);
    }
    return s;
}

struct Machine {
    GuestMemory memory;
    Cpu cpu{memory};
    std::vector<std::string> log;
    Script script;
    u32 heap = kHeap;
    std::map<u32, int> arcs;        // ONE object -> creation index
    std::map<u32, int> polls;
    std::vector<u32> loaders;       // loader tasks in creation order (the group-10 list after TBlockManage)
    struct Pending {
        std::string what;
        u32 cb, ctx;
    };
    std::deque<Pending> pending;

    explicit Machine(const std::vector<u8>& dol) {
        const auto word = [&](unsigned offset) { return load_be32(dol.data() + offset); };
        for (unsigned i = 0; i < 18; ++i) {
            const u32 offset = word(i * 4), address = word(0x48 + i * 4), size = word(0x90 + i * 4);
            if (size) memory.write_block(address, dol.data() + offset, size);
        }
        install_stubs();
    }
    u32 alloc(u32 size) {
        const u32 at = heap;
        heap += (size + 31u) & ~31u;
        require(heap <= kHeapEnd, "test heap exhausted");
        return at;
    }
    void stub(u32 address, std::function<void(Cpu&)> f, const char* name) {
        cpu.install_hle(address, [f](Cpu& c) {
            f(c);
            return true;
        }, name);
    }
    void install_stubs() {
        GuestMemory& m = memory;
        stub(0x803A1380u, [this](Cpu& c) {  // operator new
            const u32 size = c.gpr[3];
            bool ok = true;
            std::deque<bool>* q = size == 0x58u ? &script.one_alloc : (size == 0xD8u ? &script.task_alloc : nullptr);
            if (q && !q->empty()) {
                ok = q->front();
                q->pop_front();
            }
            c.gpr[3] = ok ? alloc(size) : 0u;
            log.push_back("new " + std::to_string(size) + " -> " + std::to_string(c.gpr[3]));
        }, "new");
        stub(0x803A1334u, [this](Cpu& c) { log.push_back("delete " + std::to_string(c.gpr[3])); }, "delete");
        stub(0x8004F014u, [this, &m](Cpu& c) {
            for (u32 k = 0; k < 0x28u; k += 4) m.write32(c.gpr[3] + k, 0);
            log.push_back("task " + std::to_string(c.gpr[3]) + " parent " + std::to_string(c.gpr[4]));
            if (c.gpr[4] == kGroup) loaders.push_back(c.gpr[3]);
        }, "task ctor");
        stub(0x8004EF18u, [this](Cpu& c) { log.push_back("taskdtor " + std::to_string(c.gpr[3]) + " " + std::to_string(c.gpr[4])); }, "task dtor");
        stub(0x8001C4F8u, [](Cpu& c) { c.gpr[3] = kRoot; }, "root");
        stub(0x801EB614u, [this](Cpu& c) {
            log.push_back("group " + std::to_string(c.gpr[4]));
            c.gpr[3] = c.gpr[3] == kRoot && c.gpr[4] == 10 ? kGroup : 0u;
        }, "group");
        stub(0x8003A868u, [](Cpu& c) { c.gpr[3] = kLand; }, "land getter");  // the original's; not logged
        stub(0x80009548u, [](Cpu& c) { c.gpr[3] = kPlayerList; }, "player list");
        stub(0x80010244u, [this](Cpu& c) {
            log.push_back("player0");
            c.gpr[3] = c.gpr[3] == kPlayerList && c.gpr[4] == 0 ? kPlayer0 : 0u;
        }, "player position");
        stub(0x80014B90u, [](Cpu& c) { c.gpr[3] = kBusy; }, "busy registry");
        stub(0x8025D580u, [this, &m](Cpu& c) {
            log.push_back("busy+ " + std::to_string(c.gpr[3]) + " " + std::to_string(c.gpr[4]) + " " +
                          std::to_string(c.gpr[5]) + " " + gstr(m, c.gpr[6]));
        }, "busy add");
        stub(0x8025D4C8u, [this](Cpu& c) { log.push_back("busy- " + std::to_string(c.gpr[3]) + " " + std::to_string(c.gpr[4])); }, "busy remove");
        stub(0x8004CFD8u, [this, &m](Cpu& c) {
            const int k = static_cast<int>(arcs.size());
            arcs[c.gpr[3]] = k;
            log.push_back("one#" + std::to_string(k) + " " + std::to_string(c.gpr[4]) + " " + std::to_string(c.gpr[5]));
            const u32 header = alloc(0x20);
            m.write32(c.gpr[3] + 0x34u, header);
            m.write32(header + 0x10u, k < static_cast<int>(script.arcs.size())
                                          ? static_cast<u32>(script.arcs[static_cast<std::size_t>(k)].members.size()) : 0u);
        }, "ONE ctor");
        stub(0x8004CC94u, [this, &m](Cpu& c) {
            const int k = arcs.at(c.gpr[3]);
            log.push_back("open#" + std::to_string(k) + " " + gstr(m, c.gpr[4]) + " " + std::to_string(c.gpr[5] | c.gpr[6] | c.gpr[7] | c.gpr[8]));
            c.gpr[3] = script.arcs[static_cast<std::size_t>(k)].open_ok ? 1u : 0u;
        }, "ONE open");
        stub(0x8004CB20u, [this](Cpu& c) {
            const int k = arcs.at(c.gpr[3]);
            log.push_back("ready#" + std::to_string(k));
            c.gpr[3] = polls[c.gpr[3]]++ >= script.arcs[static_cast<std::size_t>(k)].ready_after ? 1u : 0u;
        }, "ONE ready");
        stub(0x8004CA50u, [this, &m](Cpu& c) {
            const int k = arcs.at(c.gpr[3]);
            const s32 index = static_cast<s32>(c.gpr[4]);
            log.push_back("name#" + std::to_string(k) + " " + std::to_string(index));
            const auto& mem = script.arcs[static_cast<std::size_t>(k)].members;
            if (index < 2 || index >= static_cast<s32>(mem.size()) + 2) {
                c.gpr[3] = 0;
                return;
            }
            const u32 at = alloc(0x40);
            for (u32 i = 0; i < 0x40u; ++i) m.write8(at + i, 0);
            const std::string& n = mem[static_cast<std::size_t>(index - 2)];
            m.write_block(at, n.c_str(), n.size() + 1);
            c.gpr[3] = at;
        }, "ONE member name");
        stub(0x8004C878u, [this, &m](Cpu& c) {
            const int k = arcs.at(c.gpr[3]);
            const std::string tag = gstr(m, c.gpr[4]);
            const s32 from = static_cast<s32>(c.gpr[5]);
            log.push_back("find#" + std::to_string(k) + " " + tag + " " + std::to_string(from));
            const auto& mem = script.arcs[static_cast<std::size_t>(k)].members;
            s32 found = -1;
            for (s32 i = from; i < static_cast<s32>(mem.size()) + 2; ++i)
                if (i >= 2 && mem[static_cast<std::size_t>(i - 2)].find(tag) != std::string::npos) {
                    found = i;
                    break;
                }
            c.gpr[3] = static_cast<u32>(found);
        }, "ONE find");
        stub(0x8004B318u, [this](Cpu& c) {
            const std::string w = "loadw#" + std::to_string(arcs.at(c.gpr[3])) + " " + std::to_string(c.gpr[4]) + " " +
                                  std::to_string(c.gpr[5]);
            log.push_back(w + " ctx " + std::to_string(c.gpr[6]));
            pending.push_back({w, c.gpr[5], c.gpr[6]});
        }, "member world");
        stub(0x8004BF68u, [this](Cpu& c) {
            const std::string w = "loadd#" + std::to_string(arcs.at(c.gpr[3])) + " " + std::to_string(c.gpr[4]) + " " +
                                  std::to_string(c.gpr[5]);
            log.push_back(w + " ctx " + std::to_string(c.gpr[6]));
            if (c.gpr[5] != 0) pending.push_back({w, c.gpr[5], c.gpr[6]});
            c.gpr[3] = 0;
        }, "member dict");
        stub(0x8004CF90u, [this](Cpu& c) { log.push_back("destroy#" + std::to_string(arcs.at(c.gpr[3])) + " " + std::to_string(c.gpr[4])); }, "ONE destroy");
        stub(0x8048E114u, [this](Cpu& c) { log.push_back("setdict " + std::to_string(c.gpr[3])); }, "set dict");
        stub(0x80043A8Cu, [this, &m](Cpu& c) {
            log.push_back("dworld " + std::to_string(c.gpr[3]) + " " + gstr(m, c.gpr[4]) + " " + std::to_string(c.gpr[5]));
        }, "destroy world");
        stub(0x80043A68u, [this, &m](Cpu& c) {
            log.push_back("ddict " + std::to_string(c.gpr[3]) + " " + gstr(m, c.gpr[4]) + " " + std::to_string(c.gpr[5]));
        }, "destroy dict");
        stub(0x80013BC4u, [](Cpu& c) { c.gpr[3] = kAnimMgr; }, "anim manager");
        stub(0x8004FBD0u, [this, &m](Cpu& c) {
            log.push_back("anim " + std::to_string(c.gpr[4]) + " " + std::to_string(c.gpr[5]) + " " + gstr(m, c.gpr[7]) +
                          " " + std::to_string(c.gpr[6] | c.gpr[8] | c.gpr[9]));
            m.write16(c.gpr[3], static_cast<u16>(c.gpr[5] >> 2));
            m.write16(c.gpr[3] + 2, static_cast<u16>(c.gpr[5] >> 18));
        }, "anim register");
        stub(0x80045AC0u, [this, &m](Cpu& c) {
            const u32 h = (u32{m.peek16(c.gpr[3])} << 16) | m.peek16(c.gpr[3] + 2);
            log.push_back("live " + std::to_string(h));
            c.gpr[3] = (h & 1u) ? 0x81213400u : 0u;
        }, "handle resolve");
        stub(0x8004F9F4u, [this, &m](Cpu& c) {
            log.push_back("unanim " + std::to_string(c.gpr[3]) + " " + std::to_string(m.peek16(c.gpr[4])) + " " +
                          std::to_string(m.peek16(c.gpr[4] + 2)));
        }, "anim unregister");
        stub(0x80038148u, [this](Cpu& c) { log.push_back("envmap " + std::to_string(c.gpr[3])); }, "env map");
    }
    // A call from the task walker (or a member job): r1 at the test stack, LR at the return stub.
    void call(u32 entry, std::initializer_list<u32> args) {
        cpu.reset();
        cpu.set_msr(cpu.msr() | kMsrFP);
        cpu.pc = entry;
        cpu.npc = entry + 4;
        cpu.lr = kReturn;
        cpu.gpr[1] = kStack;
        cpu.gpr[2] = kR2;
        cpu.gpr[13] = kR13;
        unsigned r = 3;
        for (u32 v : args) cpu.gpr[r++] = v;
        u64 steps = 0;
        while (cpu.pc != kReturn && !cpu.stopped() && steps++ < 20'000'000ull) cpu.run_steps(1);
        require(cpu.pc == kReturn && !cpu.stopped() && cpu.gpr[1] == kStack,
                "call to " + std::to_string(entry) + " did not return cleanly" +
                    (cpu.stopped() ? ": " + cpu.stop().detail : std::string()));
    }
    std::vector<u8> region(u32 a, u32 n) {
        std::vector<u8> v(n);
        memory.peek_block(a, v.data(), n);
        return v;
    }
};

// Writes the same bytes on both machines.
template <class F>
void both(Machine& o, Machine& n, F&& f) {
    f(o);
    f(n);
}

std::string member(int block, const char* tag, const char* suffix) {
    char b[96];
    std::snprintf(b, sizeof b, "STG0100_%02d%s%s", block, tag, suffix);
    return b;
}
const char* const kTags[15] = {"_N_", "_D_", "_OS_", "_OSL_", "_O_", "_OW_", "_OL_", "_P_",
                               "_AF_", "_A_", "_AL_", "_K_", "_M_", "_G_", "_GL_"};

// One stage: returns the first difference (empty = equal).
std::string scenario(Machine& o, Machine& n, Rng& rng, unsigned passes, unsigned& calls) {
    Script script;
    // The block archives the stage will request (in request order the loaders create ONE objects; scripts are
    // consumed by creation index, so the k-th archive gets the k-th script whatever block it is).
    for (int k = 0; k < 64; ++k) {
        ArcScript a;
        a.open_ok = rng.next() % 9u != 0;
        a.ready_after = static_cast<int>(rng.next() % 3u);
        const int block = static_cast<int>(rng.next() % 40u);
        for (int l = 0; l < 15; ++l)
            if (rng.next() % 3u == 0) {
                const u32 set = 1u + rng.next() % 3u;  // sets 1..3 have nonzero counts below
                char t[16];
                std::snprintf(t, sizeof t, "_TEX%02u.RG1", set);
                a.members.push_back(member(block, kTags[l], rng.next() % 5u == 0 ? t : ".RG1"));
            }
        if (rng.next() % 3u) a.members.push_back(member(block, "_COLI", ".BSP"));
        if (rng.next() % 4u == 0) a.members.push_back(member(block, "_ON_", ".RG1"));
        for (std::size_t i = a.members.size(); i > 1; --i) std::swap(a.members[i - 1], a.members[rng.next() % i]);
        script.arcs.push_back(a);
    }
    for (int k = 0; k < 64; ++k) script.one_alloc.push_back(rng.next() % 25u != 0);
    for (int k = 0; k < 64; ++k) script.task_alloc.push_back(rng.next() % 40u != 0);
    // The BDT: up to 24 records over ids 0..39 on a 10-unit grid.
    ls::Bdt bdt;
    std::snprintf(bdt.name.data(), bdt.name.size(), "stg0100");
    bdt.count = static_cast<s32>(4 + rng.next() % 21u);
    for (s32 r = 0; r < bdt.count; ++r) {
        ls::BdtRecord rec;
        rec.block = static_cast<s32>(rng.next() % 40u);
        for (int k = 0; k < 3; ++k) {
            rec.min[k] = static_cast<float>(static_cast<int>(rng.next() % 11u) - 5) * 10.0f;
            rec.max[k] = rec.min[k] + static_cast<float>(1 + rng.next() % 5u) * 10.0f;
        }
        rec.word1c = 80;
        bdt.records.push_back(rec);
    }
    std::vector<u32> tex(20);
    for (u32 k = 1; k < 10; ++k) {
        tex[2 * k] = k <= 3 ? 1u + rng.next() % 3u : (rng.next() & 1u);
        tex[2 * k + 1] = rng.next() & 1u ? 0x60000000u + k * 16u : 0u;
    }
    both(o, n, [&](Machine& m) {
        GuestMemory& g = m.memory;
        m.script = script;
        m.heap = kHeap;
        m.arcs.clear();
        m.polls.clear();
        m.loaders.clear();
        m.pending.clear();
        m.log.clear();
        for (u32 k = 0; k < 0x1814u; ++k) g.write8(kLand + k, 0);
        g.write32(kLand + lg::kLandTexCM, 0x6F000000u);
        for (u32 k = 0; k < 20; ++k) g.write32(lg::kTexSetTable + 4 * k, tex[k]);
        for (u32 k = 0; k < lg::kTbmSize; ++k) g.write8(kTbm + k, 0);
        g.write_block(kBdt, bdt.name.data(), 0x40);
        g.write32(kBdt + 0x40, static_cast<u32>(bdt.count));
        for (s32 r = 0; r < bdt.count; ++r) {
            const u32 at = kBdt + 0x44 + 0x20 * static_cast<u32>(r);
            g.write32(at, static_cast<u32>(bdt.records[static_cast<std::size_t>(r)].block));
            for (int k = 0; k < 3; ++k) {
                g.write32(at + 4 + 4 * k, std::bit_cast<u32>(bdt.records[static_cast<std::size_t>(r)].min[k]));
                g.write32(at + 0x10 + 4 * k, std::bit_cast<u32>(bdt.records[static_cast<std::size_t>(r)].max[k]));
            }
            g.write32(at + 0x1C, 80);
        }
        g.write32(kTbm + lg::kTbmBdt, kBdt);
        g.write32(lg::kRegistry, kTbm);
    });
    for (unsigned pass = 0; pass < passes; ++pass) {
        // The world between passes.
        const float px = static_cast<float>(static_cast<int>(rng.next() % 13u) - 6) * 10.0f;
        const float py = static_cast<float>(static_cast<int>(rng.next() % 13u) - 6) * 10.0f;
        const float pz = static_cast<float>(static_cast<int>(rng.next() % 13u) - 6) * 10.0f;
        const bool use_point = rng.next() % 4u != 0;
        const u32 r_override = rng.next(), r_flip = rng.next() % 9u, r_grace = rng.next() % 11u, r_frozen = rng.next() % 13u;
        both(o, n, [&](Machine& m) {
            GuestMemory& g = m.memory;
            const u32 tgt = use_point ? kPoint : kPlayer0;
            g.write32(tgt, std::bit_cast<u32>(px));
            g.write32(tgt + 4, std::bit_cast<u32>(py));
            g.write32(tgt + 8, std::bit_cast<u32>(pz));
            g.write32(kTbm + lg::kTbmPoint, use_point ? kPoint : 0u);
            if ((r_override & 7u) == 0) g.write32(kTbm + lg::kTbmOverride + 4 * ((r_override >> 3) % 40u), 1u + ((r_override >> 9) & 1u));
            if (r_flip == 0) {
                g.write8(kTbm + lg::kTbmForceFlip, 1);
                g.write8(kTbm + lg::kTbmReadyLatch, 0);
            }
            if (r_grace == 0) g.write32(kTbm + lg::kTbmGrace, 2);
            if (r_frozen == 0) g.write8(kLand + lg::kLandFrozen, g.peek8(kLand + lg::kLandFrozen) ^ 1u);
        });
        // Group 10: TBlockManage, then the loaders in creation order (a killed one is deleted at its visit).
        both(o, n, [&](Machine& m) {
            m.call(lg::kExec, {kTbm});
            for (std::size_t i = 0; i < m.loaders.size();) {
                const u32 l = m.loaders[i];
                if (m.memory.peek16(l + 4) & 1u) {
                    m.call(0x80046A60u, {l, 1u});
                    m.loaders.erase(m.loaders.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;
                }
                m.call(0x800466B4u, {l});
                ++i;
            }
        });
        calls += 1 + static_cast<unsigned>(o.loaders.size());
        if (o.log != n.log) return "group-10 calls differ in pass " + std::to_string(pass);
        // Group 0 of the next pass: some member jobs finish (FIFO).
        if (o.pending.size() != n.pending.size()) return "pending jobs differ";
        const std::size_t deliver = o.pending.empty() ? 0 : rng.next() % (o.pending.size() + 1);
        for (std::size_t k = 0; k < deliver; ++k) {
            const u32 value = rng.next() % 6u == 0 ? 0u : 0x52000000u + (rng.next() & 0xFFFFu) * 4u;
            both(o, n, [&](Machine& m) {
                const auto p = m.pending.front();
                m.pending.pop_front();
                m.call(p.cb, {value, p.ctx});
            });
            ++calls;
        }
        if (o.log != n.log) {
            for (std::size_t i = 0; i < std::max(o.log.size(), n.log.size()); ++i)
                if (i >= o.log.size() || i >= n.log.size() || o.log[i] != n.log[i]) {
                    std::fprintf(stderr, "  first differing call %zu: original '%s' owner '%s'\n", i,
                                 i < o.log.size() ? o.log[i].c_str() : "-", i < n.log.size() ? n.log[i].c_str() : "-");
                    break;
                }
            return "callback calls differ in pass " + std::to_string(pass);
        }
        if (o.region(kTbm, lg::kTbmSize) != n.region(kTbm, lg::kTbmSize)) return "TBlockManage differs in pass " + std::to_string(pass);
        if (o.region(kLand, 0x1814) != n.region(kLand, 0x1814)) return "land manager differs in pass " + std::to_string(pass);
        if (o.region(lg::kTexSetTable, 0x50) != n.region(lg::kTexSetTable, 0x50)) return "TEX table differs";
        if (o.heap != n.heap || o.region(kHeap, o.heap - kHeap) != n.region(kHeap, n.heap - kHeap))
            return "heap differs in pass " + std::to_string(pass);
    }
    // All of guest memory except the stack below the callers' r1.
    const auto all_o = o.region(0x80000000u, kStackLow - 0x80000000u);
    const auto all_n = n.region(0x80000000u, kStackLow - 0x80000000u);
    if (all_o != all_n) {
        for (std::size_t i = 0; i < all_o.size(); ++i)
            if (all_o[i] != all_n[i]) return "guest memory differs at " + std::to_string(0x80000000u + i);
    }
    return {};
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: landstream_owner_contract_tests <main.dol>\n");
        return 2;
    }
    try {
        std::ifstream input(argv[1], std::ios::binary);
        const std::vector<u8> dol{std::istreambuf_iterator<char>(input), {}};
        require(dol.size() >= 256, "missing DOL");
        Machine original(dol), owner(dol);
        landstream_owner::install(owner.cpu);
        for (const u32 entry : {0x8003AAE8u, 0x800466B4u, 0x80046438u, 0x80046418u, 0x800463A8u, 0x80046A60u})
            require(owner.cpu.has_hle(entry) && !original.cpu.has_hle(entry), "owner installation");
        Rng rng{0x2026112919301234ull};
        unsigned calls = 0, scenarios = 0;
        for (; scenarios < 200; ++scenarios) {
            const std::string diff = scenario(original, owner, rng, 80, calls);
            require(diff.empty(), "scenario " + std::to_string(scenarios) + ": " + diff);
        }
        // Negative control: a wrong owner (Exec without the grace decrement) is told apart.
        Machine wrong(dol);  // the original everywhere except a wrong Exec
        wrong.cpu.install_hle(0x8003AAE8u, [](Cpu& c) {
            const u32 t = c.gpr[3];
            const u32 grace = c.mem_read32(t + lg::kTbmGrace);
            c.mem_write32(t + lg::kTbmGrace, grace ? grace : 0u);  // no decrement, nothing else
            return true;
        }, "wrong exec");
        Rng crng{0x2026112919301234ull};
        unsigned ccalls = 0;
        const std::string control = scenario(original, wrong, crng, 80, ccalls);
        require(!control.empty(), "negative control: a wrong TBlockManage::Exec owner was not detected");
        std::printf("PASS landstream owners: %u scenarios x 80 passes, %u owned calls (TBlockManage::Exec, loader exec / "
                    "dtor, layer / COLI / TEX-dictionary callbacks; requests, refusals, failed allocations, unloads, empty "
                    "blocks, COLI-less blocks, `_TEX` set references, worlds 0): every subsystem call, TBlockManage, the "
                    "land manager, the `_TEX` table, the heap after every pass and all guest memory outside the stack "
                    "after every stage equal the original; negative control differs (%s)\n",
                    scenarios, calls, control.c_str());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
    return 0;
}
