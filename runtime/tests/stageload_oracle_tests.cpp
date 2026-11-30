// liveness-roots: reference-interpreter-only
// Oracle for the native stage-load owners (runtime/src/stageload/guest_owners.h, docs/distance-streaming/stageload):
// the ORIGINAL words of every owned function run in the reference interpreter on machine O; machine N has the native
// owners installed as HLE handlers. Both machines start byte-identical and get the same calls.
//
// Every guest function the owners call that is outside this piece is a recording stand-in on BOTH machines: it logs
// its target, its link (LR), r1, its argument registers (per callee, the registers its code reads; varargs by the
// format string) and a hash of the stack bytes behind any argument that points into the stack (a holder's / record's
// 0x10 bytes, a report's string), then answers from a
// generator seeded identically on both machines (objects in a scratch area, NULL now and then, bools, the 1 MiB heap
// size untouched). Now and then a stand-in also writes one of the globals the owners read (stage id / index, mode
// bytes, TBlockManage readiness, the current StageManager, the dat.one slot ...), so an owner that reads a value at
// another point than the original does is caught. The MSL map insert / erase and the leaf helpers the originals call
// by address (vector copy, map iterators, the singletons, the stage-table lookup) run as the DOL's words on O and as
// the owners' native code on N where the owners rewrite them.
//
// Compared after every call: r1, r2, r13, r14..r31, LR, r3 (for the functions with a result), the stand-in logs, the
// caller's link word, and every byte of the DOL's data / bss (0x80003100..0x80620000) and the scratch area
// (0x81000000..0x81500000). The stack below the caller's r1 (the frames' saved registers) is not compared; what a callee
// receives from the stack is (the hashed pointer arguments).
//
// Domains (input space): every stage id of the table plus unknown ids (-1, 0x7FFFFFFF, random); stage index -1..60;
// mode / flag bytes 0..2; game mode 0..6; TBlockManage absent / present with every readiness byte combination;
// countdown -2..40, flags 0..3 with random high bits, settle 0..4; resource maps of up to 48 keys built by the
// functions under test (fixed keys 0..0x30, dynamic keys from 0x17, removals, loads that succeed or fail and are
// retried); setid.bin from the disc with random descriptor lists and indices -70..100; action states -1..3 with
// countdowns -2..3.
//
// Negative controls (the run must FAIL), each one word of the original changed on O:
//   --control-countdown   0x801776B8 li r0,30 -> 29 (the read pause would lift one pass early)
//   --control-key-order   0x80012A7C cmpwi r3,3 -> 4 (loaded resources would load again)
//   --control-alloc-size  0x80178428 li r3,0x48 -> 0x4C (TStageInitalizeTask's allocation size)
//   --control-record      0x80203C48 event-stage flag (record +0xC) from bit 4 instead of bit 5
//   --control-restart-group 0x80206478 li r4,3 -> 6 (the restart init task in group 6, not Scene)
// usage: stageload_oracle_tests <sys/main.dol> [--control-...] [--rounds N]
#include "gekko/cpu.h"
#include "gekko/guest_memory.h"
#include "stageload/guest_owners.h"
#include "stageload/stage_table.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace gekko;
namespace sg = stageload::guest;
using s32 = std::int32_t;

constexpr u32 kR2 = 0x805FA780u, kR13 = 0x805EC500u;
constexpr u32 kStack = 0x817F0000u, kStackLow = 0x817E0000u, kReturn = 0x81700000u;
constexpr u32 kScratch = 0x81000000u, kScratchEnd = 0x81500000u;
constexpr u32 kObjects = 0x81100000u, kObjectStride = 0x2000u, kObjectCount = 32u;
constexpr u32 kBM = 0x81150000u;          // a TBlockManage stand-in
constexpr u32 kResVt = 0x81160000u;       // the fake resources' vtable
constexpr u32 kResDtor = 0x81161000u, kResLoad = 0x81161010u, kResUnload = 0x81161020u, kResState = 0x81161030u;
constexpr u32 kResObjects = 0x81170000u;  // 64 resources x 0x20
constexpr u32 kRM = 0x81180000u;          // the resource manager under test
constexpr u32 kManager = 0x81190000u;     // StageManager (0x2C)
constexpr u32 kTask = 0x811A0000u;        // TStageInitalizeTask / actions
constexpr u32 kSetHolder = 0x811B0000u, kSetRecords = 0x811B1000u, kSetList = 0x811C0000u, kSetDesc = 0x811C1000u;
constexpr u32 kHeap = 0x81200000u, kHeapEnd = 0x81400000u;
constexpr u32 kGame = 0x8057E760u;
constexpr u32 kDataBegin = 0x80003100u, kDataEnd = 0x80620000u;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
std::string hex(u32 v) {
    char b[16];
    std::snprintf(b, sizeof(b), "%08X", v);
    return b;
}

struct Rng {
    u32 s;
    explicit Rng(u32 seed = 1u) : s(seed * 2654435761u + 0x9E3779B9u) {}
    u32 next() {
        s = s * 1664525u + 1013904223u;
        return (s >> 8) ^ (s << 21);
    }
    u32 below(u32 n) { return n == 0u ? 0u : next() % n; }
};

struct Call {
    u32 target = 0, lr = 0, sp = 0, n = 0;
    u32 args[6] = {};
    u64 stack_hash = 0;
    u64 f1 = 0;
    u64 regs = 0;  // r14..r31 and f31 as the callee finds them (callees save them into their frames)
    bool operator==(const Call&) const = default;
};

enum class Ret { Manager, Ptr, PtrOrNull, Bool, Tri, New, Delete, Record16, ResState, ResLoad, ResUnload, ResDtor, Printf, Report };

struct Stand {
    Rng rng{1};
    u32 heap_top = kHeap;
    std::vector<Call> log;
    bool chaos = true;
    bool new_fails = true;  // operator new returns NULL now and then (off where the caller would throw: MSL map nodes)
};

// The globals a stand-in may change behind an owner's back (identical draws on both machines).
void chaos_write(Cpu& c, Rng& r) {
    const auto rows = stageload::stage_rows();
    switch (r.below(12)) {
    case 0: c.mem_write32(kGame + 0xA8u, r.below(5) == 0u ? r.below(10000u) : static_cast<u32>(rows[r.below(59)].id)); break;
    case 1: c.mem_write32(kGame + 0xACu, r.below(62) - 1u); break;
    case 2: c.mem_write8(kGame + 0x124u, static_cast<u8>(r.below(3))); break;
    case 3: c.mem_write8(kGame + 0x126u, static_cast<u8>(r.below(2))); break;
    case 4: c.mem_write32(kGame + 0x38u, r.below(7)); break;
    case 5: c.mem_write32(kGame + 0x13Cu + 4u * r.below(2), r.below(0x22)); break;
    case 6: c.mem_write32(sg::kBlockManage, r.below(3) == 0u ? 0u : kBM); break;
    case 7: c.mem_write8(kBM + 0x978u + r.below(2), static_cast<u8>(r.below(2))); break;
    case 8: c.mem_write32(kBM + 0x40u, r.below(3) == 0u ? 1u : 0u); break;
    case 9: c.mem_write32(kR13 + 0x3EC8u, r.below(3) == 0u ? 0u : kObjects + kObjectStride * r.below(kObjectCount)); break;
    case 10: c.mem_write8(kManager + 0x29u, static_cast<u8>(r.below(2))); break;
    default: c.mem_write32(kR13 + 0x3EC0u, r.below(2) == 0u ? 0u : kObjects + kObjectStride * r.below(kObjectCount)); break;
    }
}

u64 hash_bytes(Cpu& c, u32 a, u32 n) {
    u64 h = 0xCBF29CE484222325ull;
    for (u32 i = 0; i < n; ++i) h = (h ^ c.mem_read8(a + i)) * 0x100000001B3ull;
    return h;
}

struct Machine {
    GuestMemory memory;
    Cpu cpu{memory};
    Stand stand;
    bool native;

    Machine(const std::vector<u8>& dol, bool native_owners) : native(native_owners) {
        const auto word = [&](std::size_t o) {
            return u32{dol[o]} << 24 | u32{dol[o + 1]} << 16 | u32{dol[o + 2]} << 8 | u32{dol[o + 3]};
        };
        for (u32 i = 0; i < 18u; ++i) {
            const u32 offset = word(i * 4u), address = word(0x48u + i * 4u), size = word(0x90u + i * 4u);
            if (size == 0u) continue;
            require(std::uint64_t(offset) + size <= dol.size(), "invalid DOL extent");
            memory.write_block(address, dol.data() + offset, size);
        }
        cpu.reset();
        cpu.set_msr(cpu.msr() | kMsrDR | kMsrIR | kMsrFP);
        if (native) sg::install(cpu, true);
    }

    void stub(u32 address, u32 arity, Ret kind) {
        cpu.install_hle(address, [this, address, arity, kind](Cpu& c) {
            Call call;
            call.target = address;
            call.lr = c.lr;
            call.sp = c.gpr[1];
            u32 n = arity;
            if (kind == Ret::Printf || kind == Ret::Report) {
                // varargs: the format's conversions after the fixed arguments (sprintf: buffer, format; OSReport: format)
                const u32 fmt = kind == Ret::Printf ? c.gpr[4] : c.gpr[3];
                u32 conversions = 0;
                for (u32 i = 0; i < 256u; ++i) {
                    const u8 ch = c.mem_read8(fmt + i);
                    if (ch == 0u) break;
                    if (ch == '%') ++conversions;
                }
                n = (kind == Ret::Printf ? 2u : 1u) + conversions;
            }
            call.n = n;
            for (u32 k = 0; k < n && k < 6u; ++k) {
                call.args[k] = c.gpr[3 + k];
                // what the callee can read behind a stack pointer: the 0x10 bytes of a holder / record argument (not the
                // caller's register save area further up, whose contents come from the original's register allocation),
                // the string of a report, nothing behind sprintf's output buffer
                if (call.args[k] >= kStackLow && call.args[k] < kStack + 0x100u && !(kind == Ret::Printf && k == 0u)) {
                    u32 bytes = 0x10u;
                    if (kind == Ret::Report || kind == Ret::Printf) {
                        bytes = 0;
                        while (bytes < 0x100u && c.mem_read8(call.args[k] + bytes) != 0u) ++bytes;
                    }
                    call.stack_hash ^= hash_bytes(c, call.args[k], bytes) + k;
                }
            }
            if (address == 0x801771ECu || address == 0x80044670u) call.f1 = c.fpr[1].bits[0];
            call.regs = 0xCBF29CE484222325ull;
            for (u32 k = 14; k < 32u; ++k) call.regs = (call.regs ^ c.gpr[k]) * 0x100000001B3ull;
            call.regs = (call.regs ^ c.fpr[31].bits[0]) * 0x100000001B3ull;
            stand.log.push_back(call);
            Rng& r = stand.rng;
            u32 result = 0;
            switch (kind) {
            case Ret::Manager: result = kRM; break;
            case Ret::Ptr: result = kObjects + kObjectStride * r.below(kObjectCount); break;
            case Ret::PtrOrNull: result = r.below(6) == 0u ? 0u : kObjects + kObjectStride * r.below(kObjectCount); break;
            case Ret::Bool: result = r.below(2); break;
            case Ret::Tri: result = r.below(3); break;
            case Ret::New: {
                const u32 size = (c.gpr[3] + 31u) & ~31u;
                if ((r.below(16) != 0u || !stand.new_fails) && stand.heap_top + size < kHeapEnd) {
                    result = stand.heap_top;
                    stand.heap_top += size + 0x20u;
                    for (u32 i = 0; i < size; i += 4u) c.mem_write32(result + i, 0u);
                }
                break;
            }
            case Ret::Delete: result = 0; break;
            case Ret::Record16:
                for (u32 i = 0; i < 16u; i += 4u) c.mem_write32(c.gpr[3] + i, r.next());
                result = c.gpr[3];
                break;
            case Ret::ResState: result = c.mem_read32(c.gpr[3] + 4u); break;
            case Ret::ResLoad: c.mem_write32(c.gpr[3] + 4u, r.below(4) == 0u ? 4u : 3u); result = r.next(); break;
            case Ret::ResUnload: c.mem_write32(c.gpr[3] + 4u, 0u); result = r.next(); break;
            case Ret::ResDtor: c.mem_write32(c.gpr[3] + 8u, 0xDEADu); result = r.next(); break;
            case Ret::Printf: {
                // "stg%04d" style: write the formatted text (only %04d / %d / %s-free formats occur here)
                const u32 out = c.gpr[3], fmt = c.gpr[4];
                u32 o = 0, arg = 5;
                for (u32 i = 0; i < 128u; ++i) {
                    const u8 ch = c.mem_read8(fmt + i);
                    if (ch == 0u) break;
                    if (ch == '%') {
                        while (c.mem_read8(fmt + i) != 'd' && c.mem_read8(fmt + i) != 0u) ++i;
                        char num[16];
                        std::snprintf(num, sizeof(num), "%04d", static_cast<int>(c.gpr[arg++]));
                        for (const char* p = num; *p; ++p) c.mem_write8(out + o++, static_cast<u8>(*p));
                        continue;
                    }
                    c.mem_write8(out + o++, ch);
                }
                c.mem_write8(out + o, 0u);
                result = o;
                break;
            }
            case Ret::Report: result = 0; break;
            }
            if (stand.chaos && kind != Ret::New && kind != Ret::Delete && kind != Ret::Printf && kind != Ret::Report &&
                r.below(10) == 0u)
                chaos_write(c, r);
            c.gpr[3] = result;
            return true;
        }, "stageload stand-in");
    }

    u32 call(u32 entry, std::initializer_list<u32> args, const u32* nonvolatile, u32 sp = kStack) {
        cpu.gpr[1] = sp;
        cpu.gpr[2] = kR2;
        cpu.gpr[13] = kR13;
        for (u32 k = 14; k < 32u; ++k) cpu.gpr[k] = nonvolatile[k - 14u];
        u32 r = 3;
        for (const u32 a : args) cpu.gpr[r++] = a;
        cpu.lr = kReturn;
        cpu.pc = entry;
        cpu.npc = entry + 4u;
        for (unsigned long long steps = 0; cpu.pc != kReturn && !cpu.stopped(); ++steps) {
            require(steps < 20'000'000ull, std::string(native ? "N" : "O") + ": a call to " + hex(entry) + " did not return");
            cpu.run_steps(1u);
        }
        require(!cpu.stopped(), "the machine stopped in " + hex(entry) + ": " + cpu.stop().detail);
        return cpu.gpr[3];
    }
};

struct Pair {
    Machine& o;
    Machine& n;
    u64 compared_calls = 0, compared_log_entries = 0;
    u32 control_word = 0;  // the original word a negative control changed on O (its bytes differ by construction)

    void both(const std::function<void(Machine&)>& f) {
        f(o);
        f(n);
    }
    void write32(u32 a, u32 v) { both([&](Machine& m) { m.memory.write32(a, v); }); }
    void write8(u32 a, u8 v) { both([&](Machine& m) { m.memory.write8(a, v); }); }

    void compare_memory(u32 begin, u32 end, const std::string& what) {
        std::vector<u8> a(0x10000), b(0x10000);
        for (u32 at = begin; at < end; at += 0x10000u) {
            const u32 n_bytes = std::min<u32>(0x10000u, end - at);
            o.memory.peek_block(at, a.data(), n_bytes);
            n.memory.peek_block(at, b.data(), n_bytes);
            if (std::memcmp(a.data(), b.data(), n_bytes) != 0) {
                for (u32 i = 0; i < n_bytes; ++i) {
                    if (a[i] == b[i] || (control_word != 0u && at + i - control_word < 4u)) continue;
                    require(false, what + ": memory differs at " + hex(at + i) + " (O " + hex(a[i]) + ", N " + hex(b[i]) + ")");
                }
            }
        }
    }

    // One call on both machines and the full comparison.
    void run(const std::string& what, u32 entry, std::initializer_list<u32> args, bool has_result, u32 seed) {
        u32 nonvolatile[18];
        Rng g(seed ^ 0xA5A5u);
        for (u32& v : nonvolatile) v = g.next();
        o.stand.log.clear();
        n.stand.log.clear();
        o.stand.rng = Rng(seed);
        n.stand.rng = Rng(seed);
        for (u32 a = kStackLow; a < kStack + 0x100u; a += 4u) {
            o.memory.write32(a, 0x5A5A0000u | (a & 0xFFFFu));
            n.memory.write32(a, 0x5A5A0000u | (a & 0xFFFFu));
        }
        // the game's stacks are 8-byte aligned: every other call starts 8 bytes off a 16-byte boundary
        const u32 sp = kStack - ((seed & 1u) != 0u ? 8u : 0u);
        const u32 ro = o.call(entry, args, nonvolatile, sp);
        const u32 rn = n.call(entry, args, nonvolatile, sp);
        const std::string at = what + " (" + hex(entry) + ", seed " + std::to_string(seed) + ")";
        require(o.stand.log.size() == n.stand.log.size(),
                at + ": call count differs (O " + std::to_string(o.stand.log.size()) + ", N " +
                    std::to_string(n.stand.log.size()) + ")");
        for (std::size_t i = 0; i < o.stand.log.size(); ++i) {
            const Call& x = o.stand.log[i];
            const Call& y = n.stand.log[i];
            if (!(x == y)) {
                std::string d = at + ": call " + std::to_string(i) + " differs: O " + hex(x.target) + " lr " + hex(x.lr) +
                                " sp " + hex(x.sp) + " args";
                for (u32 k = 0; k < x.n && k < 6u; ++k) d += " " + hex(x.args[k]);
                d += " | N " + hex(y.target) + " lr " + hex(y.lr) + " sp " + hex(y.sp) + " args";
                for (u32 k = 0; k < y.n && k < 6u; ++k) d += " " + hex(y.args[k]);
                if (x.stack_hash != y.stack_hash) d += " (stack bytes differ)";
                if (x.f1 != y.f1) d += " (f1 differs)";
                if (x.regs != y.regs) d += " (r14..r31 / f31 differ)";
                require(false, d);
            }
        }
        if (has_result) require(ro == rn, at + ": r3 differs (O " + hex(ro) + ", N " + hex(rn) + ")");
        require(o.cpu.gpr[1] == sp && n.cpu.gpr[1] == sp, at + ": r1 not restored");
        require(o.cpu.gpr[2] == n.cpu.gpr[2] && o.cpu.gpr[13] == n.cpu.gpr[13], at + ": r2 / r13 differ");
        for (u32 k = 14; k < 32u; ++k)
            require(o.cpu.gpr[k] == n.cpu.gpr[k], at + ": r" + std::to_string(k) + " differs");
        require(o.memory.read32(sp + 4u) == n.memory.read32(sp + 4u), at + ": the caller's link word differs");
        compare_memory(kDataBegin, kDataEnd, at);
        compare_memory(kScratch, kScratchEnd, at);
        ++compared_calls;
        compared_log_entries += o.stand.log.size();
    }
};

// ---- the stand-ins: every callee outside the piece, with the argument registers its code reads ----------------------
struct StubSpec {
    u32 address, arity;
    Ret kind;
};
constexpr StubSpec kStubs[] = {
    {0x80013BC4u, 0, Ret::Ptr}, {0x8001C4F8u, 0, Ret::Ptr}, {0x80021B08u, 0, Ret::Ptr}, {0x800289B0u, 0, Ret::Ptr},
    {0x8003A554u, 1, Ret::Ptr}, {0x8003A868u, 0, Ret::Ptr}, {0x8003ACD0u, 2, Ret::Ptr}, {0x80044E38u, 0, Ret::Tri},
    {0x80045320u, 1, Ret::Ptr}, {0x8004604Cu, 0, Ret::Ptr}, {0x800460C0u, 0, Ret::Ptr}, {0x800461A0u, 0, Ret::Ptr},
    {0x80048544u, 1, Ret::Ptr}, {0x8004ABF8u, 3, Ret::PtrOrNull}, {0x8004CC94u, 6, Ret::Bool},
    {0x8004CE1Cu, 2, Ret::Bool}, {0x8004CF90u, 2, Ret::Ptr}, {0x8004CFD8u, 3, Ret::PtrOrNull}, {0x8004F014u, 2, Ret::Ptr},
    {0x8004FFDCu, 1, Ret::Ptr}, {0x80051CFCu, 2, Ret::Ptr}, {0x800520B0u, 2, Ret::Ptr}, {0x800521ACu, 2, Ret::Ptr},
    {0x800521ECu, 2, Ret::Ptr}, {0x8005223Cu, 2, Ret::Ptr}, {0x8005328Cu, 0, Ret::Ptr}, {0x80058B2Cu, 1, Ret::Ptr},
    {0x8006D7D0u, 0, Ret::Ptr}, {0x8006F87Cu, 0, Ret::Ptr}, {0x800742BCu, 0, Ret::Ptr}, {0x80074598u, 0, Ret::Ptr},
    {0x80074C8Cu, 1, Ret::Ptr}, {0x80074D44u, 1, Ret::Ptr}, {0x80074DDCu, 1, Ret::Ptr}, {0x8007993Cu, 0, Ret::Ptr},
    {0x80099B58u, 0, Ret::Ptr}, {0x80099D20u, 0, Ret::Ptr}, {0x800A35D8u, 0, Ret::Ptr}, {0x800A8F5Cu, 3, Ret::Ptr},
    {0x800A9184u, 1, Ret::Ptr}, {0x800A91E4u, 1, Ret::Ptr}, {0x800AD680u, 3, Ret::Ptr}, {0x800B822Cu, 1, Ret::Ptr},
    {0x800B82E0u, 1, Ret::Ptr}, {0x800BA09Cu, 2, Ret::Ptr}, {0x800BB1D0u, 0, Ret::Ptr}, {0x800C0770u, 0, Ret::Ptr},
    {0x800C0794u, 0, Ret::Ptr}, {0x800C8F68u, 1, Ret::Ptr}, {0x800C9518u, 2, Ret::Ptr}, {0x800C9F6Cu, 0, Ret::Ptr},
    {0x800CB820u, 2, Ret::Ptr}, {0x800CBA3Cu, 1, Ret::Ptr}, {0x800CBB40u, 1, Ret::Ptr}, {0x800CBB80u, 1, Ret::Ptr},
    {0x800CBBC8u, 1, Ret::Ptr}, {0x800CBC08u, 1, Ret::Ptr}, {0x800CBC54u, 3, Ret::Ptr}, {0x800CBE8Cu, 0, Ret::Ptr},
    {0x800D55D4u, 0, Ret::Ptr}, {0x800DE308u, 0, Ret::Ptr}, {0x8010A14Cu, 0, Ret::Ptr}, {0x8010A264u, 2, Ret::Ptr},
    {0x801178FCu, 0, Ret::Ptr}, {0x80117960u, 0, Ret::Ptr}, {0x80119560u, 0, Ret::Ptr}, {0x8012D448u, 0, Ret::Ptr},
    {0x80166130u, 1, Ret::Ptr}, {0x8016AD3Cu, 3, Ret::PtrOrNull}, {0x8016E2D8u, 1, Ret::Ptr}, {0x8016E360u, 1, Ret::Ptr},
    {0x8016E4ECu, 3, Ret::Ptr}, {0x8016F764u, 2, Ret::Ptr}, {0x801727C4u, 0, Ret::Ptr}, {0x8017479Cu, 0, Ret::Ptr},
    {0x801747A0u, 1, Ret::Ptr}, {0x801748E8u, 1, Ret::Ptr}, {0x801762D0u, 3, Ret::Ptr}, {0x801771ECu, 2, Ret::Ptr},
    {0x80177268u, 1, Ret::Ptr}, {0x80177760u, 1, Ret::Ptr}, {0x80177798u, 1, Ret::Ptr}, {0x80177848u, 1, Ret::Ptr},
    {0x80177964u, 1, Ret::Ptr}, {0x80177E60u, 2, Ret::Ptr}, {0x80177EA0u, 2, Ret::Ptr}, {0x80177EE0u, 2, Ret::Ptr},
    {0x8017813Cu, 1, Ret::Ptr}, {0x801782ECu, 0, Ret::Ptr}, {0x80178358u, 1, Ret::Ptr}, {0x80178834u, 2, Ret::Ptr},
    {0x80178874u, 2, Ret::Ptr}, {0x801788C4u, 2, Ret::Ptr}, {0x80178F10u, 2, Ret::Ptr}, {0x80178F34u, 1, Ret::Ptr},
    {0x80179008u, 2, Ret::Ptr}, {0x801A28A8u, 1, Ret::Ptr}, {0x801A28DCu, 1, Ret::Ptr}, {0x801A28FCu, 1, Ret::Ptr},
    {0x801A2CFCu, 1, Ret::Ptr}, {0x801CEC6Cu, 2, Ret::Ptr}, {0x801D0CE0u, 1, Ret::Ptr}, {0x801D2204u, 1, Ret::Ptr},
    {0x801D2498u, 3, Ret::Ptr}, {0x801D30B4u, 1, Ret::Ptr}, {0x801D3188u, 1, Ret::Ptr}, {0x801D3D20u, 2, Ret::Ptr},
    {0x801D5218u, 1, Ret::Ptr}, {0x801D64FCu, 2, Ret::Ptr}, {0x801D66E0u, 4, Ret::Ptr}, {0x801DA140u, 2, Ret::Ptr},
    {0x801DA1A0u, 1, Ret::Ptr}, {0x801DA1ECu, 1, Ret::Ptr}, {0x801DD048u, 1, Ret::Ptr}, {0x801E79ACu, 1, Ret::Ptr},
    {0x801EB614u, 2, Ret::Ptr}, {0x801EB624u, 1, Ret::Ptr}, {0x801FAEF4u, 1, Ret::Ptr}, {0x801FB30Cu, 1, Ret::Ptr},
    {0x801FB3CCu, 2, Ret::Ptr}, {0x80204968u, 2, Ret::Ptr}, {0x80206534u, 2, Ret::Ptr}, {0x80206818u, 0, Ret::Ptr},
    {0x80206868u, 0, Ret::Ptr}, {0x8025E114u, 0, Ret::Bool}, {0x80297B30u, 1, Ret::Ptr}, {0x802BF03Cu, 0, Ret::Ptr},
    {0x802E5ED0u, 1, Ret::Ptr}, {0x802E5EF4u, 2, Ret::Ptr}, {0x80337DC0u, 1, Ret::Ptr}, {0x803451D4u, 0, Ret::Ptr},
    {0x80345228u, 0, Ret::Ptr}, {0x8034C1ECu, 1, Ret::Ptr}, {0x8034C25Cu, 1, Ret::Ptr}, {0x803A1380u, 1, Ret::New},
    {0x803A1334u, 1, Ret::Delete}, {0x803AA248u, 0, Ret::Printf}, {0x803AA58Cu, 0, Ret::Report},
    {0x80412764u, 0, Ret::Ptr}, {0x8042659Cu, 1, Ret::Ptr}, {0x8042F084u, 2, Ret::Record16}, {0x8042F0E8u, 2, Ret::Ptr},
    {0x800122D4u, 0, Ret::Manager},
    {0x802D2AB8u, 2, Ret::Ptr}, {0x80177CD0u, 1, Ret::Ptr}, {0x802BF08Cu, 1, Ret::Ptr}, {0x801762FCu, 1, Ret::Ptr},
    {0x8003AEB8u, 0, Ret::Ptr}, {0x8004427Cu, 0, Ret::Ptr}, {0x80044670u, 1, Ret::Ptr}, {0x801E3238u, 1, Ret::Ptr},
    {0x801E31ECu, 1, Ret::Ptr},
    {kResDtor, 2, Ret::ResDtor}, {kResLoad, 1, Ret::ResLoad}, {kResUnload, 1, Ret::ResUnload}, {kResState, 1, Ret::ResState},
};

void install_stubs(Machine& m) {
    for (const StubSpec& s : kStubs) m.stub(s.address, s.arity, s.kind);
    std::set<u32> hooks;
    for (const stageload::StageRow& row : stageload::stage_rows())
        for (const u32 h : {row.hooks.build, row.hooks.on_continue, row.hooks.on_restart, row.hooks.teardown})
            if (h != 0u) hooks.insert(h);
    for (const u32 h : hooks) m.stub(h, 1, Ret::Ptr);
}

// ---- scenario set-up ---------------------------------------------------------------------------------------------
u32 random_id(Rng& g) {
    const auto rows = stageload::stage_rows();
    switch (g.below(8)) {
    case 0: return 0xFFFFFFFFu;
    case 1: return g.next();
    case 2: return 0x7FFFFFFFu;
    default: return static_cast<u32>(rows[g.below(59)].id);
    }
}

// The current stage id (G+0xA8) as the game can hold it: a table id, or an unknown one of at most four decimal
// characters. Longer ids overflow the dat.one request's 0x1C-byte name buffer (sp+8) into its register save area
// (sp+0x24); unreachable (the ctor takes the id from the stage table) and not reproduced through nested owners, whose
// non-volatile registers guest_call restores.
u32 current_id(Rng& g) {
    const u32 id = random_id(g);
    return (id == 0xFFFFFFFFu || id < 10000u) ? id : g.below(10000u);
}

void setup_world(Pair& p, Rng& g) {
    const u32 id = current_id(g);
    p.write32(kGame + 0xA8u, id);
    p.write32(kGame + 0xACu, g.below(4) == 0u ? g.below(62) - 1u : static_cast<u32>(stageload::index_of(static_cast<int>(id))));
    p.write8(kGame + 0x124u, static_cast<u8>(g.below(3)));
    p.write8(kGame + 0x126u, static_cast<u8>(g.below(4) == 0u ? 1u : 0u));
    p.write32(kGame + 0x38u, g.below(7));
    p.write32(kGame + 0x13Cu, g.below(0x22));
    p.write32(kGame + 0x140u, g.below(0x22));
    p.write8(kGame + 0xC0u, static_cast<u8>(g.below(2)));
    p.write8(kGame + 0xC8u, static_cast<u8>(g.below(2)));
    p.write32(sg::kBlockManage, g.below(3) == 0u ? 0u : kBM);
    p.write8(kBM + 0x978u, static_cast<u8>(g.below(3) == 0u ? 1u : 0u));
    p.write8(kBM + 0x979u, static_cast<u8>(g.below(3) == 0u ? 0u : 1u));
    p.write32(kBM + 0x40u, g.below(4) == 0u ? 1u : 0u);
    p.write32(kR13 + 0x3EC8u, g.below(4) == 0u ? 0u : kManager);
    p.write32(kR13 + 0x3EC0u, g.below(2) == 0u ? 0u : kObjects + kObjectStride * g.below(kObjectCount));
    p.write32(kR13 + 0x2BBCu, g.below(2) == 0u ? 0u : kR13 + 0x31A0u);  // the lazy singletons, set or not yet
    p.write32(kR13 + 0x3EB8u, g.below(2) == 0u ? 0u : kR13 + 0x3ED0u);
    for (u32 i = 0; i < 0x2Cu; i += 4u) p.write32(kManager + i, g.next());
    p.write32(kManager + 8u, g.below(6) - 1u);
    p.write8(kManager + 0x29u, static_cast<u8>(g.below(2)));
    // the start point the stand-ins hand out lives in the objects: normal floats, now and then a denormal or zero
    for (u32 k = 0; k < kObjectCount; ++k) {
        for (u32 i = 0; i < 0x40u; i += 4u) {
            u32 v = g.next();
            if (g.below(8) == 0u) v &= 0x807FFFFFu;
            p.write32(kObjects + kObjectStride * k + i, v);
        }
        p.write32(kObjects + kObjectStride * k + 0x20u, g.below(3) == 0u ? 0u : 1u);  // continue's point +0x20
    }
}

void fill_objects(Pair& p, Rng& g) {
    for (u32 a = kObjects; a < kObjects + kObjectStride * kObjectCount; a += 4u) p.write32(a, g.next());
}

// ---- families ------------------------------------------------------------------------------------------------------
void table_family(Pair& p, Rng& g, unsigned rounds) {
    const auto rows = stageload::stage_rows();
    std::vector<u32> ids;
    for (const auto& r : rows) ids.push_back(static_cast<u32>(r.id));
    for (u32 v : {0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 4u, 99u, 101u, 9999u}) ids.push_back(v);
    for (unsigned i = 0; i < rounds; ++i) ids.push_back(g.next());
    u32 seed = 1;
    for (const u32 id : ids) {
        setup_world(p, g);
        p.run("indexOf", sg::kIndexOf, {g.next(), id}, true, seed++);
        p.run("find", sg::kFindRow, {g.next(), id}, true, seed++);
        p.run("record set", sg::kRecordSet, {sg::kStageRecord, id}, true, seed++);
        p.run("record flag20", sg::kRecordFlag20, {kObjects + 0x100u * g.below(16), g.next()}, true, seed++);
        p.run("record singleton", sg::kRecordSingleton, {}, true, seed++);
        p.run("mode singleton", sg::kModeSingleton, {}, true, seed++);
        p.run("current manager", sg::kCurrentStageManager, {}, true, seed++);
    }
    for (int index = -40; index < 100; ++index)
        for (u32 path = 0; path < 5u; ++path)
            p.run("mission", sg::kMission, {g.next(), static_cast<u32>(index), path}, true, seed++);
}

void setid_family(Pair& p, Rng& g, const std::vector<u8>& setid, unsigned rounds) {
    const u32 count = u32{setid[4]} | u32{setid[5]} << 8 | u32{setid[6]} << 16 | u32{setid[7]} << 24;
    std::vector<u32> types;
    // the records as the guest holds them after the swap (big-endian words)
    for (u32 k = 0; k < count; ++k) {
        for (u32 w = 0; w < 3u; ++w) {
            const u8* q = setid.data() + 8 + 12 * k + 4 * w;
            const u32 v = u32{q[0]} | u32{q[1]} << 8 | u32{q[2]} << 16 | u32{q[3]} << 24;
            p.write32(kSetRecords + 12u * k + 4u * w, v);
            if (w == 0) types.push_back(v);
        }
    }
    for (u32 a = kSetRecords - 0x40u; a < kSetRecords; a += 4u) p.write32(a, 0xA5A5A5A5u);
    for (u32 a = kSetRecords + 12u * count; a < kSetRecords + 12u * count + 0x40u; a += 4u) p.write32(a, 0x5A5A5A5Au);
    u32 seed = 50000;
    for (unsigned i = 0; i < rounds; ++i) {
        const u32 n = g.below(60);
        for (u32 d = 0; d < n; ++d) {
            const u32 desc = kSetDesc + 0x40u * d;
            for (u32 b = 0; b < 0x20u; b += 4u) p.write32(desc + b, g.next());
            const u32 type = g.below(4) == 0u ? g.next() & 0xFFFFu : types[g.below(static_cast<u32>(types.size()))];
            p.both([&](Machine& m) { m.memory.write8(desc + 0x18u, static_cast<u8>(type >> 8)); });
            p.both([&](Machine& m) { m.memory.write8(desc + 0x19u, static_cast<u8>(type)); });
            p.write32(kSetList + 4u * d, desc);
        }
        p.write32(kSetList + 4u * n, 0u);
        p.write32(kSetHolder + 0xCu, g.below(10) == 0u ? g.below(count) : count);
        p.write32(kSetHolder + 0x10u, g.below(12) == 0u ? 0u : kSetRecords);
        const s32 index = static_cast<s32>(g.below(170)) - 70;
        p.run("setid marks", sg::kMarkUsedTypes, {kSetHolder, kSetList, static_cast<u32>(index)}, true, seed++);
    }
}

void resource_family(Pair& p, Rng& g, unsigned rounds) {
    for (u32 k = 0; k < 64u; ++k) {
        p.write32(kResObjects + 0x20u * k, kResVt);
        p.write32(kResObjects + 0x20u * k + 4u, 0u);
    }
    p.write32(kResVt + 0x8u, kResDtor);
    p.write32(kResVt + 0xCu, kResLoad);
    p.write32(kResVt + 0x10u, kResUnload);
    p.write32(kResVt + 0x14u, kResState);
    u32 seed = 90000;
    for (unsigned round = 0; round < rounds; ++round) {
        // a fresh manager: the map's own constructor (game code, both machines)
        u32 nv[18] = {};
        p.both([&](Machine& m) {
            m.stand.chaos = false;
            m.stand.new_fails = false;
            for (u32 i = 0; i < 0x20u; i += 4u) m.memory.write32(kRM + i, 0u);  // fresh storage, as the BSS singleton is
            // the map ctor copies its (empty) comparator / allocator objects from its own stack frame: same bytes on both
            for (u32 a = kStackLow; a < kStack + 0x100u; a += 4u) m.memory.write32(a, 0x5A5A0000u | (a & 0xFFFFu));
            m.call(0x80012C90u, {kRM}, nv);
            m.memory.write32(kRM + 0x10u, 0u);
            m.memory.write32(kRM + 0x14u, 0x17u);
        });
        for (u32 k = 0; k < 64u; ++k) p.write32(kResObjects + 0x20u * k + 4u, g.below(5) == 0u ? 3u : 0u);
        const unsigned ops = 4u + g.below(60);
        for (unsigned op = 0; op < ops; ++op) {
            const u32 res = kResObjects + 0x20u * g.below(64);
            switch (g.below(7)) {
            case 0:
            case 1: p.run("resource add", sg::kResourceKeyAdd, {kRM, g.below(0x30), res}, true, seed++); break;
            case 2: p.run("resource add dynamic", sg::kResourceKeyDynamic, {kRM, res}, true, seed++); break;
            case 3: p.run("resource remove", sg::kResourceKeyRemove, {kRM, g.below(4) == 0u ? g.below(0x90) : g.below(0x30)},
                          false, seed++);
                break;
            case 4: p.run("resource task exec", sg::kResourceTaskExec, {kObjects}, false, seed++); break;
            default: p.run("resource update", sg::kResourceUpdate, {kRM}, false, seed++); break;
            }
        }
        // the dynamic range filled up: 100 keys from 0x17, then -1
        if (round % 25u == 0u)
            for (u32 k = 0; k < 102u; ++k)
                p.run("resource add dynamic (fill)", sg::kResourceKeyDynamic, {kRM, kResObjects + 0x20u * (k % 64u)}, true,
                      seed++);
        p.both([](Machine& m) { m.stand.chaos = true; });
    }
    p.both([](Machine& m) { m.stand.new_fails = true; });
}

void init_family(Pair& p, Rng& g, unsigned rounds) {
    u32 seed = 200000;
    for (unsigned round = 0; round < rounds; ++round) {
        setup_world(p, g);
        for (u32 i = 0; i < 0x48u; i += 4u) p.write32(kTask + i, g.next());
        if (g.below(3) == 0u) {
            p.run("init ctor", sg::kInitCtor, {kTask, kObjects + kObjectStride * g.below(4), g.below(4) | (g.next() & ~3u)},
                  true, seed++);
        } else {
            p.write32(kTask + 0x28u, g.below(5) == 0u ? g.next() : g.below(4));
            p.write32(kTask + 0x2Cu, g.below(5));
            p.write32(kTask + 0x30u, g.below(43) - 2u);
            p.write8(kTask + 0x40u, static_cast<u8>(g.below(2)));
        }
        const unsigned passes = 1u + g.below(40);
        for (unsigned k = 0; k < passes; ++k) {
            p.run("init exec", sg::kInitUpdate, {kTask}, false, seed++);
            if (g.below(8) == 0u) p.run("init blocks ready", sg::kInitBlocksReady, {kTask, g.below(3) | (g.next() & ~0xFFu)},
                                        true, seed++);
        }
    }
}

void stage_family(Pair& p, Rng& g, unsigned rounds) {
    u32 seed = 400000;
    for (unsigned round = 0; round < rounds; ++round) {
        setup_world(p, g);
        fill_objects(p, g);
        switch (g.below(9)) {
        case 6: p.run("manager ctor", sg::kManagerCtor, {kManager, current_id(g), g.below(3) | (g.next() & ~0xFFu)}, true, seed++);
            break;
        case 7: p.run("request end", sg::kRequestEnd, {kManager}, false, seed++); break;
        case 8: p.run("set teardown", sg::kSetTeardown, {kManager}, false, seed++); break;
        case 0:
        case 1: p.run("build", sg::kBuild, {kManager}, true, seed++); break;
        case 2: p.run("teardown", sg::kTeardown, {kManager}, true, seed++); break;
        case 3: p.run("dat request", sg::kDatRequest, {kManager, g.below(4) == 0u ? 0u : 1u | (g.next() & ~0xFFu)}, true,
                      seed++);
            break;
        case 4: p.run("retry dat", sg::kRetryDat, {kManager}, true, seed++); break;
        default: p.run("stage update", sg::kStageUpdate, {kManager}, true, seed++); break;
        }
    }
}

void action_family(Pair& p, Rng& g, unsigned rounds) {
    u32 seed = 700000;
    for (unsigned round = 0; round < rounds; ++round) {
        setup_world(p, g);
        fill_objects(p, g);
        for (u32 i = 0; i < 0x30u; i += 4u) p.write32(kTask + i, g.next());
        // ContinueAction state 1 reads the continue point's +0x20 (0: no continue point - reset and TryAgain)
        for (u32 k = 0; k < kObjectCount; ++k) p.write32(kObjects + kObjectStride * k + 0x20u, g.below(3) == 0u ? 0u : 1u);
        p.write32(kTask + 4u, g.below(5) - 1u);
        p.write32(kTask + 8u, g.below(6) - 2u);
        const bool restart = g.below(2) == 0u;
        const unsigned passes = 1u + g.below(10);
        for (unsigned k = 0; k < passes; ++k)
            p.run(restart ? "restart" : "continue", restart ? sg::kRestartUpdate : sg::kContinueUpdate, {kTask}, false, seed++);
    }
}

struct Control {
    const char* flag;
    u32 address, original, patched;
};
constexpr Control kControls[] = {
    {"--control-countdown", 0x801776B8u, 0x3800001Eu, 0x3800001Du},
    {"--control-key-order", 0x80012A7Cu, 0x2C030003u, 0x2C030004u},
    {"--control-alloc-size", 0x80178428u, 0x38600048u, 0x3860004Cu},
    {"--control-record", 0x80203C48u, 0x5484DFFEu, 0x5484E7FEu},
    {"--control-restart-group", 0x80206478u, 0x38800003u, 0x38800006u},
};

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc >= 2, "usage: stageload_oracle_tests main.dol [--control-...] [--rounds N]");
        std::string control;
        unsigned rounds = 400;
        for (int i = 2; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--rounds" && i + 1 < argc) rounds = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 10));
            else control = a;
        }
        std::ifstream input(argv[1], std::ios::binary);
        const std::vector<u8> dol{std::istreambuf_iterator<char>(input), {}};
        require(dol.size() >= 256, "missing DOL");
        // setid.bin next to the DOL (game/sys/main.dol -> game/files/setid.bin)
        std::string setid_path = argv[1];
        const auto slash = setid_path.find_last_of("/\\");
        setid_path = (slash == std::string::npos ? std::string(".") : setid_path.substr(0, slash)) + "/../files/setid.bin";
        std::ifstream setid_in(setid_path, std::ios::binary);
        const std::vector<u8> setid{std::istreambuf_iterator<char>(setid_in), {}};
        require(setid.size() >= 8u, "missing setid.bin at " + setid_path);

        auto o = std::make_unique<Machine>(dol, false);
        auto n = std::make_unique<Machine>(dol, true);
        install_stubs(*o);
        install_stubs(*n);
        // pin the originals this proof is about (first word = the stwu / first instruction)
        for (const auto& f : sg::owned_functions())
            require(o->memory.read32(f.address) == n->memory.read32(f.address), "DOL load differs");
        require(o->memory.read32(sg::kBuild) == 0x9421FF90u && o->memory.read32(sg::kInitUpdate) == 0x9421FFF0u &&
                    o->memory.read32(sg::kResourceUpdate) == 0x9421FFE0u && o->memory.read32(sg::kRestartUpdate) == 0x9421FFA0u,
                "unexpected original words");
        if (!control.empty()) {
            bool known = false;
            for (const Control& c : kControls) {
                if (control != c.flag) continue;
                require(o->memory.read32(c.address) == c.original, std::string("control word ") + c.flag);
                o->memory.write32(c.address, c.patched);
                known = true;
            }
            require(known, "unknown control " + control);
        }
        Pair p{*o, *n};
        for (const Control& c : kControls)
            if (control == c.flag) p.control_word = c.address;
        Rng g(20261129u);
        setup_world(p, g);
        fill_objects(p, g);
        table_family(p, g, rounds / 4u);
        std::printf("stage table / record: %llu calls\n", static_cast<unsigned long long>(p.compared_calls));
        setid_family(p, g, setid, rounds * 2u);
        std::printf("+ setid marks: %llu calls\n", static_cast<unsigned long long>(p.compared_calls));
        resource_family(p, g, rounds / 2u);
        std::printf("+ resource manager: %llu calls\n", static_cast<unsigned long long>(p.compared_calls));
        init_family(p, g, rounds);
        std::printf("+ TStageInitalizeTask: %llu calls\n", static_cast<unsigned long long>(p.compared_calls));
        stage_family(p, g, rounds * 2u);
        std::printf("+ build / teardown / update / dat.one: %llu calls\n", static_cast<unsigned long long>(p.compared_calls));
        action_family(p, g, rounds);
        std::printf("+ restart / continue: %llu calls, %llu stand-in calls compared\n",
                    static_cast<unsigned long long>(p.compared_calls), static_cast<unsigned long long>(p.compared_log_entries));
        // Every call of a resumable owner leaves to the dispatcher in the reference interpreter (there is no
        // translated code to call): the owner returns at the call and the interpreter enters the return site's owner
        // entry after the callee - the path a yield, the task walker of a Scene reset or a kill takes in the game. Every
        // site must have been resumed (teardown's included: the Scene reset 0x801EB624 at 0x8017825C left the
        // integrated build's nested guest_call stopped on a stage exit).
        std::size_t sites = 0, resumed = 0;
        for (const sg::SiteCoverage& s : sg::site_coverage()) {
            ++sites;
            if (s.resumes != 0u) {
                ++resumed;
                continue;
            }
            std::printf("  never resumed: owner %s site %s\n", hex(s.owner).c_str(), hex(s.site).c_str());
        }
        std::printf("resumable owners: %zu of %zu return sites resumed\n", resumed, sites);
        require(resumed == sites, "a return site of a resumable owner was never resumed");
        std::printf("stageload_oracle_tests: PASS (%zu owned functions)\n", sg::owned_functions().size());
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "stageload_oracle_tests: FAIL: %s\n", e.what());
        return 1;
    }
}
