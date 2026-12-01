// liveness-roots: reference-interpreter-only
// The stage fog's native owners and rules (gekko/native_fog.h) against the ORIGINAL instructions of the PAL main.dol,
// in the reference interpreter. Two machines load the same DOL; the native one has the fog owners installed. Every
// case writes the same scenario into both, runs the function from its entry, and compares:
//   - guest memory: the game's statics [0x80500000, 0x80600000), the test objects [0x81700000, 0x81710000) and the
//     whole stack, the dead frames below r1 included (the owners reproduce every frame word the original leaves);
//     all of MEM1 for the first cases of each kind;
//   - r3 for the functions with a result, the non-volatile FPRs (both halves);
//   - the calls made to the stand-ins (RenderStateSet / Get, the TBGRead request and the file system getter, RwFree,
//     Task::Task / ~Task, operator delete) with their arguments, in order.
// The real game code runs for everything else the functions reach: RwCameraSetNearClipPlane / SetFarClipPlane,
// the TBlockManage area test, the camera / land manager getters (their caches set, as after boot), memset, MSL
// sprintf, the word swap.
//
// Input domains (each stated per test): exec - 24 random entries per case (masks over areas 0..167, near / far /
// start / end from plausible, extreme and negative values, `on` in {0, 1, 2, -1}, random lanes), random area
// visibility in both TBlockManage buffers, random camera planes (near below 1 included), random FOGCOLOR word, the
// first-ready flag, the gates (state 0 / 1 / 2, event freeze), a NULL TBlockManage, a FOGCOLOR Get that writes
// nothing, FPSCR[NI] on and off; plus 40 sequences of 300 frames (the stall and the convergence) and the 2P double
// run. The others: random managers, buffers and flags (below).
// Negative controls: each gekko::fog::testing::Fault must make its test fail (the test runs it and requires a
// mismatch).
//
// Also: the GX fog device model (GxFogDevice) against the original RenderStateSet / Get fog cases and the internal
// enable with GXSetFog a recording stand-in; EventScr_Tick's far rule (event_far_of) against the original tick; the
// run observer (the E5 input) gets the flags the original computed; far_world::FogErratum (E5) converges on the
// authored colour in the authored channel order with no stall and never touches guest memory.
//
// usage: fog_contract_tests <sys/main.dol>

#include "gekko/cpu.h"
#include "gekko/guest_memory.h"
#include "gekko/native_fog.h"
#include "gekko/native_guest_call.h"
#include "far_world/haze.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace gekko;
namespace fog = gekko::fog;

constexpr u32 kR13 = 0x805EC500u, kR2 = 0x805FA780u;
constexpr u32 kTask = 0x81700000u, kFogData = 0x81701000u, kBlockManage = 0x81702000u, kCameraManager = 0x81703000u,
              kCamera = 0x81703100u, kGlobals = 0x81703400u, kEvent = 0x81704000u, kScript = 0x81705000u,
              kRequest = 0x81706000u, kFileSystem = 0x81707000u, kParent = 0x81708000u, kObjectsEnd = 0x81710000u;
constexpr u32 kStack = 0x817E0000u, kStackLow = 0x817C0000u, kFinish = 0x817FF000u;
constexpr u32 kLandManager = 0x80572560u;
constexpr u32 kStaticsBegin = 0x80500000u, kStaticsEnd = 0x80600000u;

int g_failures = 0;
bool g_quiet = false;  // negative controls: their mismatches are expected
void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
bool check(bool ok, const std::string& what) {
    if (!ok) {
        ++g_failures;
        if (!g_quiet && g_failures < 400) std::printf("FAIL: %s\n", what.c_str());
    }
    return ok;
}
u32 fbits(float v) {
    u32 b;
    std::memcpy(&b, &v, 4);
    return b;
}
float fval(u32 b) {
    float v;
    std::memcpy(&v, &b, 4);
    return v;
}
float reg_single(const Cpu& c, int r) {  // a single held in a register's ps0 (double)
    double v;
    std::memcpy(&v, &c.fpr[r].bits[0], 8);
    return static_cast<float>(v);
}

std::vector<u8> read_file(const char* path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<u8>{std::istreambuf_iterator<char>(input), {}};
}

// One machine: the DOL, the stand-ins, a call log.
struct Machine {
    GuestMemory bus;
    Cpu cpu{bus};
    std::vector<std::string> log;
    u32 colour = 0;             // the RenderStateSet / Get stand-in's FOGCOLOR
    bool get_writes = true;     // the Get stand-in writes *out
    u32 read_ok = 1;            // the TBGRead request stand-in's result
    std::vector<fog::GxFogCall> gx_calls;
    std::function<void(Cpu&)> prepare;  // FPR arguments, set after the volatile registers

    Machine(const std::vector<u8>& dol, bool native, bool driver_stand_ins = true) {
        const auto word = [&](std::size_t offset) { return load_be32(dol.data() + offset); };
        for (u32 i = 0; i < 18u; ++i) {
            const u32 offset = word(i * 4u), address = word(0x48u + i * 4u), size = word(0x90u + i * 4u);
            if (!size) continue;
            require(std::uint64_t(offset) + size <= dol.size(), "invalid DOL extent");
            bus.write_block(address, dol.data() + offset, size);
        }
        require(bus.read32(fog::kExec) == 0x9421FF00u, "unexpected TFogSet exec words (not the PAL main.dol?)");
        cpu.reset();
        cpu.gpr[2] = kR2;
        cpu.gpr[13] = kR13;
        cpu.set_msr(cpu.msr() | kMsrDR | kMsrIR | kMsrFP);
        const auto line = [this](const char* what, std::initializer_list<u32> words) {
            std::string s = what;
            char b[16];
            for (u32 w : words) {
                std::snprintf(b, sizeof(b), " %08X", w);
                s += b;
            }
            log.push_back(s);
        };
        if (driver_stand_ins) cpu.install_hle(fog::kRenderStateSet, [this, line](Cpu& c) {
            line("RenderStateSet", {c.gpr[3], c.gpr[4]});
            if (c.gpr[3] == fog::kFogColourState) colour = c.gpr[4];
            c.gpr[3] = 1u;
            return true;
        }, "test: RenderStateSet");
        if (driver_stand_ins) cpu.install_hle(fog::kRenderStateGet, [this, line](Cpu& c) {
            line("RenderStateGet", {c.gpr[3], c.gpr[4]});
            if (c.gpr[3] == fog::kFogColourState && get_writes) c.mem_write32(c.gpr[4], colour);
            c.gpr[3] = get_writes ? 1u : 0u;
            return true;
        }, "test: RenderStateGet");
        cpu.install_hle(fog::kFileSystemGet, [line](Cpu& c) {
            line("FileSystemGet", {});
            c.gpr[3] = kFileSystem;
            return true;
        }, "test: file system");
        cpu.install_hle(fog::kBackgroundRead, [this, line](Cpu& c) {
            const u32 r = c.gpr[4];
            std::string path;
            for (u32 a = c.mem_read32(r); a != 0u && path.size() < 64u; ++a) {
                const u8 ch = c.mem_read8(a);
                if (ch == 0u) break;
                path += static_cast<char>(ch);
            }
            line(("TBGRead " + path).c_str(), {c.gpr[3], c.gpr[5], c.mem_read32(r), c.mem_read32(r + 4u),
                                               c.mem_read32(r + 8u), c.mem_read32(r + 12u), c.mem_read32(r + 16u)});
            c.gpr[3] = 0x12345600u | read_ok;  // the callers test the low byte only
            return true;
        }, "test: TBGRead request");
        cpu.install_hle(fog::kRwFree, [line](Cpu& c) {
            line("RwFree", {c.gpr[3]});
            c.gpr[3] = 0x5EEDu;
            return true;
        }, "test: RwFree");
        cpu.install_hle(fog::kTaskConstruct, [line](Cpu& c) {
            line("Task::Task", {c.gpr[3], c.gpr[4], c.gpr[5]});
            c.mem_write32(c.gpr[3] + 0x18u, 0x8051FFFCu);
            return true;
        }, "test: Task::Task");
        cpu.install_hle(fog::kTaskDestruct, [line](Cpu& c) {
            line("Task::~Task", {c.gpr[3], c.gpr[4]});
            return true;
        }, "test: Task::~Task");
        cpu.install_hle(fog::kOperatorDelete, [line](Cpu& c) {
            line("delete", {c.gpr[3]});
            return true;
        }, "test: operator delete");
        cpu.install_hle(fog::kGxSetFog, [this](Cpu& c) {
            fog::GxFogCall g;
            g.type = c.gpr[3];
            g.startz = reg_single(c, 1);
            g.endz = reg_single(c, 2);
            g.nearz = reg_single(c, 3);
            g.farz = reg_single(c, 4);
            for (u32 i = 0; i < 4u; ++i) g.colour[i] = c.mem_read8(c.gpr[4] + i);
            gx_calls.push_back(g);
            return true;
        }, "test: GXSetFog");
        if (native) fog::install(cpu, fog::Options{});
    }

    void w32(u32 a, u32 v) { bus.write32(a, v); }
    void wf(u32 a, float v) { bus.write32(a, fbits(v)); }

    // Runs `entry` from a fresh caller frame at kStack; false when it did not return.
    bool run(u32 entry, std::initializer_list<u32> args, u32 r31, u32& r3) {
        log.clear();
        // The volatile registers as the caller leaves them: the same in both machines (MSL sprintf's varargs
        // prologue spills r3..r10 into its frame, so they reach the stack).
        for (u32 r = 0; r < 13u; ++r)
            if (r != 1u && r != 2u) cpu.gpr[r] = 0x5A000000u + r * 0x111u;
        for (u32 r = 0; r < 14u; ++r) cpu.fpr[r].bits[0] = cpu.fpr[r].bits[1] = 0x4024000000000000ull + (u64{r} << 32);
        cpu.cr = 0x24000000u;
        cpu.ctr = 0x5A00C7C7u;
        if (prepare) prepare(cpu);
        cpu.gpr[1] = kStack;
        cpu.gpr[31] = r31;
        cpu.lr = kFinish;
        return guest_call(cpu, entry, kFinish, args, r3, 20'000'000ull) && !cpu.stopped();
    }
};

// ---- comparisons -------------------------------------------------------------------------------------------------

bool same_window(Machine& a, Machine& b, u32 begin, u32 end, const std::string& what) {
    const std::vector<u8> x = a.bus.window_bytes(begin, end), y = b.bus.window_bytes(begin, end);
    if (x == y) return true;
    std::size_t i = 0;
    while (i < x.size() && x[i] == y[i]) ++i;
    char b2[600];
    int at = std::snprintf(b2, sizeof(b2), "%s: memory differs first at 0x%08X (original %02X, native %02X)", what.c_str(),
                  begin + static_cast<u32>(i), x[i], y[i]);
    if (std::getenv("FOG_TEST_DUMP") != nullptr) {
        const std::size_t from = i & ~std::size_t{15};
        for (int which = 0; which < 2; ++which) {
            at += std::snprintf(b2 + at, sizeof(b2) - at, "\n    %s %08X:", which ? "nat" : "org", begin + static_cast<u32>(from));
            for (std::size_t k = from; k < from + 32 && k < x.size(); ++k)
                at += std::snprintf(b2 + at, sizeof(b2) - at, " %02X", which ? y[k] : x[k]);
        }
    }
    return check(false, b2);
}

bool same_outcome(Machine& o, Machine& n, bool whole, const std::string& what) {
    bool ok = same_window(o, n, kStaticsBegin, kStaticsEnd, what + " statics");
    ok = same_window(o, n, kTask, kObjectsEnd, what + " objects") && ok;
    // The whole stack: the dead frames below r1 included (the owners reproduce them word for word).
    ok = same_window(o, n, kStackLow, kStack + 0x400u, what + " stack") && ok;
    if (whole) ok = same_window(o, n, 0x80000000u, 0x81800000u, what + " MEM1") && ok;
    for (int r = 14; r < 32; ++r)
        ok = check(std::memcmp(&o.cpu.fpr[r], &n.cpu.fpr[r], sizeof(o.cpu.fpr[r])) == 0,
                   what + ": f" + std::to_string(r) + " not preserved alike") && ok;
    if (o.log != n.log) {
        std::string detail = what + ": calls differ:\n  original:";
        for (auto& s : o.log) detail += "\n    " + s;
        detail += "\n  native:";
        for (auto& s : n.log) detail += "\n    " + s;
        ok = check(false, detail) && ok;
    }
    return ok;
}

// ---- scenarios ---------------------------------------------------------------------------------------------------

using Rng = std::mt19937;
u32 rnd(Rng& g, u32 n) { return n == 0u ? 0u : static_cast<u32>(g() % n); }

float plane_value(Rng& g) {
    static const float kSpecial[] = {1.0f, 0.5f, 2000.0f, 3000.0f, 25000.0f, 30000.0f, 600000.0f, 1.5e6f,
                                     0.0f, -5.0f, 1.0e-40f, 8000.0f, 100.0f, 50.0f, 1.0e9f, 0.99f};
    switch (rnd(g, 3)) {
    case 0: return kSpecial[rnd(g, 16)];
    case 1: return static_cast<float>(rnd(g, 40000)) + static_cast<float>(rnd(g, 1000)) / 1000.0f;
    default: return std::ldexp(static_cast<float>(rnd(g, 1u << 23) | (1u << 23)), static_cast<int>(rnd(g, 40)) - 30);
    }
}

struct Scenario {
    fog::Entry entries[24];
    s16 visible[2][168];
    u32 buffer = 0;
    bool null_block_manage = false;
    float near_plane = 1, far_plane = 30000, fog_start = 0;
    u32 colour = 0;
    bool get_writes = true, first = false;
    u32 state = 2;
    u8 pause = 0;
    u32 r31 = 0, fpscr_ni = 1;
    u8 stack_fill = 0xA5;
};

Scenario make(Rng& g) {
    Scenario s;
    const u32 used = 1u + rnd(g, 24);
    for (u32 i = 0; i < 24u; ++i) {
        fog::Entry& e = s.entries[i];
        if (i >= used) continue;
        const u32 kind = rnd(g, 6);
        for (u32 w = 0; w < 4u; ++w) {
            e.mask[w] = kind == 0 ? 0u : kind == 1 ? 0xFFFFFFFFu : (g() & g() & g());
            if (w == 3 && kind == 1) e.mask[w] = 7u;  // the designers' "all areas"
        }
        e.near_plane = rnd(g, 4) == 0 ? plane_value(g) : 1.0f;
        e.far_plane = plane_value(g);
        static const u32 kOn[] = {0u, 1u, 1u, 1u, 2u, 0xFFFFFFFFu};
        e.on = kOn[rnd(g, 6)];
        e.start = rnd(g, 3) == 0 ? 0.0f : plane_value(g);
        e.end = plane_value(g);
        for (int k = 0; k < 3; ++k) e.lane[k] = static_cast<u8>(rnd(g, 4) == 0 ? 0u : g());
    }
    for (int b = 0; b < 2; ++b)
        for (int a = 0; a < 168; ++a) s.visible[b][a] = rnd(g, 3) == 0 ? static_cast<s16>(g()) : 0;
    s.buffer = rnd(g, 2);
    s.null_block_manage = rnd(g, 25) == 0;
    s.near_plane = rnd(g, 3) == 0 ? plane_value(g) : 1.0f;
    s.far_plane = plane_value(g);
    s.fog_start = plane_value(g);
    s.colour = g() & (rnd(g, 2) ? 0xFFFFFF00u : 0xFFFFFFFFu);
    s.get_writes = rnd(g, 20) != 0;
    s.first = rnd(g, 4) == 0;
    static const u32 kState[] = {2u, 2u, 2u, 2u, 2u, 2u, 0u, 1u};
    s.state = kState[rnd(g, 8)];
    s.pause = rnd(g, 10) == 0 ? static_cast<u8>(1u + rnd(g, 255)) : 0u;
    s.r31 = g();
    s.fpscr_ni = rnd(g, 8) != 0;
    s.stack_fill = static_cast<u8>(g());
    return s;
}

// The scene every fog function reads: fog manager, TFogSet, TBlockManage, camera, RwGlobals, the getters' caches.
void apply(Machine& m, const Scenario& s) {
    m.colour = s.colour;
    m.get_writes = s.get_writes;
    m.read_ok = 1u;
    m.cpu.fpscr = s.fpscr_ni ? kFpscrNI : 0u;
    for (u32 a = kStackLow; a < kStack + 0x400u; a += 4u) m.w32(a, 0x01010101u * s.stack_fill);
    for (u32 a = kTask; a < kObjectsEnd; a += 4u) m.w32(a, 0u);
    // fog manager + its getter (cache set; the guard byte too)
    m.w32(fog::kManager + 0u, s.state);
    m.w32(fog::kManager + 4u, kFogData);
    m.bus.write8(fog::kManager + 8u, s.pause);
    m.w32(kR13 + fog::kManagerCache, fog::kManager);
    m.bus.write8(kR13 + fog::kManagerGuard, 1u);
    for (u32 i = 0; i < 24u; ++i) {
        const fog::Entry& e = s.entries[i];
        const u32 a = kFogData + i * 0x28u;
        for (u32 w = 0; w < 4u; ++w) m.w32(a + 4u * w, e.mask[w]);
        m.wf(a + 0x10u, e.near_plane);
        m.wf(a + 0x14u, e.far_plane);
        m.w32(a + 0x18u, e.on);
        m.wf(a + 0x1Cu, e.start);
        m.wf(a + 0x20u, e.end);
        m.w32(a + 0x24u, (u32{e.lane[0]} << 24) | (u32{e.lane[1]} << 16) | (u32{e.lane[2]} << 8));
    }
    // TFogSet
    m.w32(kTask + 0x18u, fog::kTFogSetVtable);
    m.w32(kTask + 0x28u, 0u);
    m.bus.write8(kTask + 0x2Cu, s.first ? 1u : 0u);
    // TBlockManage[0]
    m.w32(fog::kBlockManageTable, s.null_block_manage ? 0u : kBlockManage);
    m.w32(kBlockManage + 0x44u, s.buffer);
    for (u32 b = 0; b < 2u; ++b)
        for (u32 a = 0; a < 168u; ++a)
            m.bus.write16(kBlockManage + 0x48u + b * 0x150u + a * 2u, static_cast<u16>(s.visible[b][a]));
    // camera manager / camera / RwGlobals / land
    m.w32(kR13 + fog::kCameraManagerCache, kCameraManager);
    m.w32(kCameraManager, kCamera);
    m.w32(kCamera + 0x04u, 0u);   // no frame: SetNear / SetFar do not update one
    m.w32(kCamera + 0x14u, 1u);   // perspective
    m.wf(kCamera + 0x80u, s.near_plane);
    m.wf(kCamera + 0x84u, s.far_plane);
    m.wf(kCamera + 0x88u, s.fog_start);
    m.w32(kR13 + fog::kRwGlobalsPointer, kGlobals);
    m.w32(kGlobals + 0x00u, kCamera);
    m.wf(kGlobals + 0x18u, 0.0f);
    m.wf(kGlobals + 0x1Cu, 1.0f);
    m.w32(kGlobals + 0x20u, fog::kRenderStateSet);
    m.w32(kGlobals + 0x24u, fog::kRenderStateGet);
    m.w32(kR13 + fog::kLandManagerCache, kLandManager);
    m.bus.write8(kLandManager + fog::kLandFogEnable, 0x55u);
    m.w32(fog::kGameState, 0xDEADBEEFu);
    m.w32(fog::kGameState + fog::kStageIdOffset, 100u);
    // Non-volatile FPRs hold singles (both halves), as every value the game keeps there does: the original saves and
    // restores ps1 with psq_st / psq_l (GQR0, single), which would round a non-single ps1.
    for (int r = 14; r < 32; ++r) {
        const double v = static_cast<double>(static_cast<float>(r) * 1.5f + 0.25f);
        std::memcpy(&m.cpu.fpr[r].bits[0], &v, 8);
        std::memcpy(&m.cpu.fpr[r].bits[1], &v, 8);
    }
}

// ---- exec --------------------------------------------------------------------------------------------------------

struct Observed {
    int calls = 0;
    u8 active[24] = {};
    bool first = false;
    u32 task = 0, data = 0;
};
void observe(void* context, Cpu&, const fog::Run& run) {
    auto* o = static_cast<Observed*>(context);
    ++o->calls;
    std::memcpy(o->active, run.active, 24);
    o->first = run.first_ready;
    o->task = run.task;
    o->data = run.data;
}

// One case: `frames` consecutive runs of the exec (the scene keeps evolving), `split` = two runs per frame (2P).
// Returns whether every compare matched.
bool exec_case(Machine& o, Machine& n, const Scenario& s, int frames, bool whole, const std::string& name) {
    apply(o, s);
    apply(n, s);
    bool ok = true;
    Observed seen;
    fog::set_run_observer(&observe, &seen);
    for (int f = 0; f < frames && ok; ++f) {
        u32 r3o = 0, r3n = 0;
        const int before = seen.calls;
        require(o.run(fog::kExec, {kTask}, s.r31, r3o), name + ": the original exec did not return");
        require(n.run(fog::kExec, {kTask}, s.r31, r3n), name + ": the native exec did not return");
        ok = same_outcome(o, n, whole && f == 0, name + " frame " + std::to_string(f)) && ok;
        // The observer ran exactly when the gates passed, with the flags the original left at its sp + 0x10.
        const bool gated = s.state == 2u && s.pause == 0u;
        ok = check(seen.calls == before + (gated ? 1 : 0), name + ": observer calls") && ok;
        if (gated && !s.null_block_manage) {
            const u32 flags = kStack - 0x10u - 0x100u + 0x10u;  // guest_call's frame, then the exec's
            for (u32 i = 0; i < 24u; ++i)
                ok = check(seen.active[i] == o.bus.read8(flags + i), name + ": observer flag " + std::to_string(i)) && ok;
        }
    }
    fog::set_run_observer(nullptr, nullptr);
    return ok;
}

int exec_tests(Machine& o, Machine& n, u32 seed, int cases, bool expect_pass) {
    Rng g(seed);
    int bad = 0;
    for (int i = 0; i < cases; ++i) {
        const Scenario s = make(g);
        if (!exec_case(o, n, s, 1, i < 4, "exec case " + std::to_string(i))) ++bad;
    }
    // Sequences: one stage's frames (the ease, the stall, convergence), single and 2P double run.
    for (int i = 0; i < cases / 25; ++i) {
        Scenario s = make(g);
        s.state = 2u;
        s.pause = 0u;
        s.null_block_manage = false;
        s.get_writes = true;
        s.first = true;
        if (!exec_case(o, n, s, 300, false, "exec sequence " + std::to_string(i))) ++bad;
    }
    if (expect_pass) std::printf("exec: %d cases + %d sequences of 300 frames, %d mismatching\n", cases, cases / 25, bad);
    return bad;
}

// ---- small owners ------------------------------------------------------------------------------------------------

int small_tests(Machine& o, Machine& n, u32 seed, int cases, bool report) {
    Rng g(seed);
    int bad = 0;
    for (int i = 0; i < cases; ++i) {
        const Scenario s = make(g);
        const bool whole = i < 2;
        const std::string tag = " case " + std::to_string(i);
        const auto both = [&](const std::function<void(Machine&)>& setup, u32 entry, std::initializer_list<u32> args,
                              bool result, const std::string& name) {
            apply(o, s);
            apply(n, s);
            setup(o);
            setup(n);
            u32 r3o = 0, r3n = 0;
            require(o.run(entry, args, s.r31, r3o), name + ": the original did not return");
            require(n.run(entry, args, s.r31, r3n), name + ": the native did not return");
            bool ok = same_outcome(o, n, whole, name + tag);
            if (result) ok = check(r3o == r3n, name + tag + ": r3 " + std::to_string(r3o) + " / " + std::to_string(r3n)) && ok;
            if (!ok) ++bad;
        };
        // Every random value is drawn here, once, so both machines get the same scene.
        const u32 data = rnd(g, 4) == 0 ? 0u : kFogData;
        const u32 state = rnd(g, 3);
        const u32 ok_bit = rnd(g, 2);
        const s32 stage = rnd(g, 8) == 0 ? -static_cast<s32>(rnd(g, 50)) : static_cast<s32>(rnd(g, 12000));
        const u32 cache = rnd(g, 2);
        const u8 guard = static_cast<u8>(rnd(g, 2) ? 0x80u | rnd(g, 2) : 0u);
        std::vector<u32> file(0x3C0u / 4u);
        for (u32& w : file) w = g() & (rnd(g, 3) ? 0x3FFFFFFFu : 0xFFFFFFFFu);
        const u32 player = rnd(g, 3);
        const u32 flag = rnd(g, 3) == 0 ? (0xFFFF0000u | g()) : rnd(g, 3);
        const u32 self = rnd(g, 10) == 0 ? 0u : kTask;
        const u32 commands = rnd(g, 14);
        std::vector<u32> script((0x188u + commands * 0x80u) / 4u);
        for (u32& w : script) w = g();
        script[1] = bswap32(commands);
        const u32 script_at = rnd(g, 8) == 0 ? 0u : kScript;
        const u32 event_id = rnd(g, 10000);
        const u32 saved_far = rnd(g, 8) == 0 ? 0x7F800001u : fbits(plane_value(g));
        const u32 end_buffer = rnd(g, 3) == 0 ? 0u : kScript;
        const auto manager = [&](Machine& m) {
            m.w32(fog::kManager, state);
            m.w32(fog::kManager + 4u, data);
            m.w32(fog::kGameState + fog::kStageIdOffset, static_cast<u32>(stage));
            m.read_ok = ok_bit;
            m.w32(kR13 + fog::kManagerCache, cache ? fog::kManager : 0u);
            m.bus.write8(kR13 + fog::kManagerGuard, guard);
        };
        both(manager, fog::kManagerGet, {}, true, "manager get");
        both(manager, fog::kManagerInit, {fog::kManager}, false, "manager init");
        both(manager, fog::kRelease, {fog::kManager}, true, "release");
        both(manager, fog::kRequestLoad, {fog::kManager}, true, "request load");
        both(manager, fog::kBuildPath, {fog::kManager}, true, "build path");
        both([](Machine&) {}, fog::kClearOutputs, {kTask}, true, "clear outputs");  // r31: the alpha byte
        both([](Machine& m) { for (u32 a = 0; a < 24u; ++a) m.bus.write8(kParent + a, 0xEEu); }, fog::kSelect,
             {kTask, kParent}, false, "select");
        both([&](Machine& m) {  // the .fog completion on a little-endian file image
            for (u32 a = 0; a < 0x3C0u; a += 4u) m.w32(kFogData + a, file[a / 4u]);
            m.w32(kRequest + 4u, kFogData);
            m.w32(kRequest + 0xCu, fog::kManager);
        }, fog::kOnLoaded, {kRequest}, true, "fog loaded");
        both(manager, fog::kConstructor, {kTask, kParent, player}, true, "ctor");
        both(manager, fog::kDestructor, {self, flag}, true, "dtor");
        both([&](Machine& m) {
            for (u32 a = 0; a < script.size(); ++a) m.w32(kScript + 4u * a, script[a]);
            m.w32(kRequest + 4u, script_at);
            m.w32(kRequest + 0xCu, kEvent);
        }, fog::kEventScriptLoaded, {kRequest}, true, "event script loaded");
        both([&](Machine& m) {
            manager(m);
            m.w32(kR13 + fog::kEventIdWord, event_id);
        }, fog::kEventStart, {kEvent}, true, "event start");
        both([&](Machine& m) {
            manager(m);
            m.w32(kEvent + fog::kEventSavedFar, saved_far);
            m.w32(kEvent + fog::kEventScriptBuffer, end_buffer);
        }, fog::kEventEnd, {kEvent}, true, "event end");
    }
    if (report) std::printf("small owners: %d cases x 14 functions (Init: the original on both), %d mismatching\n", cases, bad);
    return bad;
}

// ---- GX fog device ------------------------------------------------------------------------------------------------

void store_device(Machine& m, const fog::GxFogDevice& d) {
    const u32 b = fog::kGxFogDeviceBlock;
    m.w32(b + 0x10u, static_cast<u32>(d.enabled));
    m.w32(b + 0x14u, static_cast<u32>(d.type));
    m.w32(b + 0x18u, d.rw_colour);
    for (u32 i = 0; i < 4u; ++i) m.bus.write8(b + 0x1Cu + i, d.gx_colour[i]);
    m.w32(b + 0x20u, static_cast<u32>(d.custom_end));
    m.wf(b + 0x24u, d.startz);
    m.wf(b + 0x28u, d.endz);
    m.wf(b + 0x2Cu, d.nearz);
    m.wf(b + 0x30u, d.farz);
}
bool same_device(Machine& m, const fog::GxFogDevice& d) {
    const u32 b = fog::kGxFogDeviceBlock;
    bool ok = m.bus.read32(b + 0x10u) == static_cast<u32>(d.enabled) && m.bus.read32(b + 0x14u) == static_cast<u32>(d.type) &&
              m.bus.read32(b + 0x18u) == d.rw_colour && m.bus.read32(b + 0x20u) == static_cast<u32>(d.custom_end) &&
              m.bus.read32(b + 0x24u) == fbits(d.startz) && m.bus.read32(b + 0x28u) == fbits(d.endz) &&
              m.bus.read32(b + 0x2Cu) == fbits(d.nearz) && m.bus.read32(b + 0x30u) == fbits(d.farz);
    for (u32 i = 0; i < 4u; ++i) ok = ok && m.bus.read8(b + 0x1Cu + i) == d.gx_colour[i];
    return ok;
}
bool same_call(const fog::GxFogCall& a, const fog::GxFogCall& b) {
    return a.type == b.type && fbits(a.startz) == fbits(b.startz) && fbits(a.endz) == fbits(b.endz) &&
           fbits(a.nearz) == fbits(b.nearz) && fbits(a.farz) == fbits(b.farz) && std::memcmp(a.colour, b.colour, 4) == 0;
}

int device_tests(Machine& o, u32 seed, int sequences, bool report) {
    Rng g(seed);
    int bad = 0;
    for (int q = 0; q < sequences; ++q) {
        Scenario s = make(g);
        apply(o, s);
        fog::GxFogDevice d;
        d.enabled = static_cast<s32>(rnd(g, 2));
        d.type = rnd(g, 6) == 0 ? 0 : 1;
        d.rw_colour = g();
        for (auto& c : d.gx_colour) c = static_cast<u8>(g());
        d.custom_end = rnd(g, 5) == 0 ? 1 : 0;
        d.startz = plane_value(g);
        d.endz = plane_value(g);
        d.nearz = plane_value(g);
        d.farz = plane_value(g);
        store_device(o, d);
        bool ok = true;
        for (int step = 0; step < 40 && ok; ++step) {
            const bool no_camera = rnd(g, 6) == 0;
            fog::FogCamera cam{plane_value(g), plane_value(g), plane_value(g)};
            o.wf(kCamera + 0x80u, cam.near_plane);
            o.wf(kCamera + 0x84u, cam.far_plane);
            o.wf(kCamera + 0x88u, cam.fog_start);
            static const u32 kStates[] = {0xEu, 0xEu, 0xFu, 0xFu, 0x10u, 0x11u};
            u32 state = kStates[rnd(g, 6)];
            if (no_camera) state = 0xEu;  // FOGCOLOR / FOGTYPE dereference the camera without a test
            o.w32(kGlobals, no_camera ? 0u : kCamera);
            static const u32 kTypes[] = {0u, 1u, 1u, 2u, 3u, 0xFFFFFFFFu};
            const u32 value = state == 0xEu ? (rnd(g, 2) ? 0u : rnd(g, 4) ? 1u : g())
                            : state == 0x10u ? kTypes[rnd(g, 6)]
                            : (rnd(g, 4) == 0 ? d.rw_colour : g());
            const bool internal = state == 0xEu && rnd(g, 3) == 0;
            o.gx_calls.clear();
            u32 r3 = 0;
            const bool returned = internal ? o.run(fog::kDriverFogEnable, {value}, 0u, r3)
                                           : o.run(fog::kRenderStateSet, {state, value}, 0u, r3);
            require(returned, "device: the original did not return");
            std::optional<fog::GxFogCall> issued;
            u32 expect = 1u;
            if (internal) d.enable(value, no_camera ? nullptr : &cam, &issued);
            else expect = d.set(state, value, no_camera ? nullptr : &cam, &issued);
            ok = check(r3 == expect, "device: result of state " + std::to_string(state)) && ok;
            ok = check(o.gx_calls.size() == (issued ? 1u : 0u) && (!issued || same_call(o.gx_calls[0], *issued)),
                       "device: GXSetFog of state " + std::to_string(state) + " value " + std::to_string(value)) && ok;
            ok = check(same_device(o, d), "device: state block after state " + std::to_string(state)) && ok;
            // Get: the same values, nothing written for FOGDENSITY
            const u32 get_state = 0xEu + rnd(g, 4);
            o.w32(kParent, 0xA5A5A5A5u);
            require(o.run(fog::kRenderStateGet, {get_state, kParent}, 0u, r3), "device: Get did not return");
            u32 out = 0xA5A5A5A5u;
            const bool wrote = d.get(get_state, &out);
            ok = check(r3 == (wrote ? 1u : 0u) && o.bus.read32(kParent) == out, "device: Get " + std::to_string(get_state)) && ok;
        }
        if (!ok) ++bad;
    }
    if (report) std::printf("GX fog device: %d sequences of 40 states, %d mismatching\n", sequences, bad);
    return bad;
}

// ---- EventScr_Tick's far rule -------------------------------------------------------------------------------------

int tick_tests(Machine& o, u32 seed, int cases) {
    Rng g(seed);
    int bad = 0;
    for (int i = 0; i < cases; ++i) {
        Scenario s = make(g);
        apply(o, s);
        static const u32 kSpecial[] = {0u, 1u, 2u, 0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0x50C30000u, 0x983A0000u,
                                       0x01000000u, 0x30000000u, 0x04020000u, 50000u, 15000u, 0xCCDBDB00u};
        const u32 word = rnd(g, 2) ? kSpecial[rnd(g, 14)] : g();
        // One command, start frame 1 (big-endian after the loader), every other action off.
        o.w32(kEvent + 4u, 2u);
        o.w32(kEvent + 8u, kScript);
        o.w32(kScript + 4u, 1u);
        const u32 c = kScript + 0x188u;
        for (u32 a = 0; a < 0x80u; a += 4u) o.w32(c + a, 0u);
        o.w32(c + 0x04u, 1u);
        o.w32(c + 0x08u, 0xFFFFFFFFu);
        o.w32(c + 0x0Cu, 0xFFFFFFFFu);
        o.w32(c + 0x10u, 0xFFFFFFFFu);
        o.w32(c + 0x44u, word);
        const float before = s.far_plane;
        o.prepare = [](Cpu& c) {
            c.fpr[1].bits[0] = 0x3FF0000000000000ull;  // cur = 1.0
            c.fpr[2].bits[0] = 0;                      // prev = 0.0
        };
        u32 r3 = 0;
        require(o.run(fog::kEventTick, {kEvent}, 0u, r3), "tick: the original did not return");
        o.prepare = nullptr;
        const std::optional<float> far = fog::event_far_of(word);
        const u32 got = o.bus.read32(kCamera + 0x84u);
        if (!check(got == fbits(far ? *far : before), "tick: far of word " + std::to_string(word))) ++bad;
    }
    std::printf("event tick far rule: %d words, %d mismatching\n", cases, bad);
    return bad;
}

// ---- E5 ------------------------------------------------------------------------------------------------------------

int e5_tests() {
    int bad = 0;
    // Westopolis (stg0100): one entry, authored (R, G, B) = (0, 50, 150): file bytes +0x24 B = 150, +0x25 G = 50,
    // +0x26 R = 0. The guest's word stalls (and is channel-swapped); E5 reaches the authored colour.
    far_world::FogEntry e{};
    e.mask[0] = 2u;
    e.far_plane = 30000.0f;
    e.on = 1u;
    e.start = 0.0f;
    e.end = 3500.0f;
    e.b = 150;
    e.g = 50;
    e.r = 0;
    far_world::FogEntry entries[24] = {e};
    std::uint8_t active[24] = {1};
    far_world::FogErratum erratum;
    fog::Entry guest_entries[24];
    guest_entries[0].mask[0] = 2u;
    guest_entries[0].far_plane = 30000.0f;
    guest_entries[0].on = 1u;
    guest_entries[0].end = 3500.0f;
    guest_entries[0].lane[0] = 150;
    guest_entries[0].lane[1] = 50;
    guest_entries[0].lane[2] = 0;
    fog::EaseInput in;
    in.near_plane = 1.0f;
    in.far_plane = 30000.0f;
    in.first_ready = true;
    for (int f = 0; f < 3000; ++f) {
        erratum.step(entries, active, f == 0);
        const fog::EaseResult r = fog::ease(guest_entries, active, in);
        in.near_plane = r.near_plane;
        in.far_plane = r.far_plane;
        in.fog_start = r.fog_start;
        in.colour_word = r.colour_word;
        in.first_ready = false;
    }
    // The haze policy hooks: the defaults are W-C's values for every colour; black uses black_cap; caps are clamped.
    const far_world::HazePolicy defaults;
    bad += !check(far_world::haze_cap_for(defaults, 0, 50, 150) == far_world::kHazeCap &&
                      far_world::haze_cap_for(defaults, 0, 0, 0) == far_world::kHazeCap,
                  "haze policy: the defaults are not W-C's cap");
    far_world::HazePolicy tuned;
    tuned.cap = 2.0f;
    tuned.black_cap = 0.1f;
    far_world::set_haze_policy(tuned);
    const far_world::HazePolicy got = far_world::haze_policy();
    bad += !check(got.cap == far_world::kHazeCapLimit && got.black_cap == 0.1f &&
                      far_world::haze_cap_for(got, 0, 0, 0) == 0.1f && far_world::haze_cap_for(got, 0, 2, 0) == got.cap,
                  "haze policy: clamp / black selection");
    far_world::set_haze_policy(far_world::HazePolicy{});
    const far_world::FogPlanes planes = far_world::haze_planes(3500.0f, 7000.0f, 100000.0f, 0.2f);
    bad += !check(planes.start == 20000.0f && planes.end == 100000.0f, "haze policy: start share limit");
    // The guest: the lane holding file byte +0x24 (150) stalls at 51 (99 below); the word is (B, G, R) high first.
    bad += !check(((in.colour_word >> 24) & 0xFFu) == 51u, "E5 control: the guest's +0x24 lane does not stall at 51");
    bad += !check(std::fabs(erratum.red() - 0.0f) < 0.01f && std::fabs(erratum.green() - 50.0f) < 0.01f &&
                      std::fabs(erratum.blue() - 150.0f) < 0.01f,
                  "E5: the colour is not the authored (0, 50, 150)");
    bad += !check(std::fabs(erratum.end() - 3500.0f) < 1.0f, "E5: the end does not converge on +0x20");
    std::printf("E5: guest lane +0x24 stalls at %u; E5 colour (%.2f, %.2f, %.2f), end %.1f\n",
                (in.colour_word >> 24) & 0xFFu, static_cast<double>(erratum.red()),
                static_cast<double>(erratum.green()), static_cast<double>(erratum.blue()),
                static_cast<double>(erratum.end()));
    return bad;
}

// A negative control: the fault must produce at least one mismatch in `run`.
void control(const char* name, fog::testing::Fault fault, const std::function<int()>& run) {
    fog::testing::set_fault(fault);
    const int failures_before = g_failures;
    g_quiet = true;
    const int mismatches = run();
    g_quiet = false;
    fog::testing::set_fault(fog::testing::Fault::None);
    g_failures = failures_before;  // the control's expected failures are not the suite's
    if (mismatches == 0) {
        ++g_failures;
        std::printf("FAIL: negative control %s was not caught\n", name);
    } else {
        std::printf("negative control %s: caught (%d mismatching)\n", name, mismatches);
    }
}

// ---- V10a: the void weight (far_world::FogErratum, docs/far-world/REGION_VIS.md 4e) ----------------------------------

int v10a_tests() {
    int bad = 0;
    // Two fog-on entries: 0 a void zone (black), 1 a limit zone. The weight must be the colour lanes' rule exactly: a
    // red lane of 255 for the void entry and 0 for the other runs the same arithmetic in steps of 255.
    far_world::FogEntry entries[24] = {};
    entries[0].mask[0] = 1u;
    entries[0].on = 1u;
    entries[0].far_plane = 30000.0f;
    entries[0].end = 30000.0f;
    entries[1] = entries[0];
    entries[1].mask[0] = 2u;
    far_world::FogEntry lanes[24] = {};
    for (int i = 0; i < 24; ++i)
        lanes[i] = entries[i];
    lanes[0].r = 255;  // the reference: lane = 255 x void
    const std::uint8_t flags[24] = {1, 0};
    far_world::FogErratum e, ref;
    e.set_void_zones(flags);
    // The area sequence: void only (first ready), then both, then the limit zone only, then nothing active (m = 0),
    // then void again.
    struct Phase {
        std::uint8_t a0, a1;
        int frames;
    };
    const Phase phases[] = {{1, 0, 50}, {1, 1, 300}, {0, 1, 400}, {0, 0, 20}, {1, 0, 500}};
    bool first = true;
    float worst = 0.0f, largest_step = 0.0f, prev = 0.0f;
    bool ranged = true;
    for (const Phase& ph : phases)
        for (int f = 0; f < ph.frames; ++f) {
            const std::uint8_t active[24] = {ph.a0, ph.a1};
            e.step(entries, active, first);
            ref.step(lanes, active, first);
            worst = std::max(worst, std::fabs(e.void_weight() * 255.0f - ref.red()));
            if (!first)
                largest_step = std::max(largest_step, std::fabs(e.void_weight() - prev));
            ranged = ranged && e.void_weight() >= 0.0f && e.void_weight() <= 1.0f;
            prev = e.void_weight();
            first = false;
        }
    bad += !check(worst < 1e-3f, "V10a: the void weight is not the colour lanes' easing (x 255)");
    bad += !check(largest_step <= 0.02f + 1e-6f && ranged,
                  "V10a: w moved more than the lanes' 2 % per run (continuity across zone changes) or left [0, 1]");
    // The first ready frame starts at the target; m == 0 leaves w as it is; no flags: w stays 0.
    far_world::FogErratum a;
    a.set_void_zones(flags);
    const std::uint8_t only_void[24] = {1, 0}, none[24] = {};
    a.step(entries, only_void, true);
    bad += !check(a.void_weight() == 1.0f, "V10a: the first ready frame does not start w at its target");
    a.step(entries, none, false);
    bad += !check(a.void_weight() == 1.0f, "V10a: a run without an active fog-on entry changed w");
    far_world::FogErratum b;
    b.step(entries, only_void, true);
    bad += !check(b.void_weight() == 0.0f && !b.has_void_zones(), "V10a: w without the classifier's flags is not 0");
    std::printf("V10a: void weight vs the lanes' easing: worst %.6f (x 255), largest step %.5f\n",
                static_cast<double>(worst), static_cast<double>(largest_step));
    return bad;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc >= 2, "usage: fog_contract_tests <sys/main.dol>");
        const std::vector<u8> dol = read_file(argv[1]);
        require(dol.size() > 0x100u, "cannot read the DOL");
        auto original = std::make_unique<Machine>(dol, false);
        auto native = std::make_unique<Machine>(dol, true);
        auto driver = std::make_unique<Machine>(dol, false, false);  // the original RW driver, GXSetFog recorded
        std::size_t owners = 0;
        fog::Owners::addresses(owners);
        for (std::size_t i = 0; i < owners; ++i)
            check(native->cpu.has_hle(fog::Owners::addresses(owners)[i].address) &&
                      !original->cpu.has_hle(fog::Owners::addresses(owners)[i].address),
                  "owner installation");
        require(fog::exec_owned(), "install did not mark the exec owned");

        exec_tests(*original, *native, 1u, 2000, true);
        small_tests(*original, *native, 2u, 150, true);
        device_tests(*driver, 3u, 300, true);
        tick_tests(*original, 4u, 400);
        e5_tests();
        v10a_tests();
        const int suite_failures = g_failures;

        control("UnfusedEase", fog::testing::Fault::UnfusedEase, [&] { return exec_tests(*original, *native, 11u, 400, false); });
        control("RoundedLanes", fog::testing::Fault::RoundedLanes, [&] { return exec_tests(*original, *native, 12u, 200, false); });
        control("NoNearClamp", fog::testing::Fault::NoNearClamp, [&] { return exec_tests(*original, *native, 13u, 200, false); });
        control("IgnoreFirstReady", fog::testing::Fault::IgnoreFirstReady, [&] { return exec_tests(*original, *native, 14u, 200, false); });
        control("ClearInLaneOrder", fog::testing::Fault::ClearInLaneOrder, [&] { return exec_tests(*original, *native, 15u, 200, false); });
        control("SwapEventFar", fog::testing::Fault::SwapEventFar, [&] { return small_tests(*original, *native, 16u, 20, false); });
        control("DeviceColourRgba", fog::testing::Fault::DeviceColourRgba, [&] { return device_tests(*driver, 17u, 50, false); });

        if (g_failures != 0 || suite_failures != 0) {
            std::printf("FAIL fog_contract_tests: %d failures\n", g_failures);
            return 1;
        }
        std::printf("PASS fog_contract_tests: the native fog owners, the GX fog device model and the event far rule "
                    "match the original instructions; every negative control was caught\n");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL fog_contract_tests: %s\n", e.what());
        return 1;
    }
}
