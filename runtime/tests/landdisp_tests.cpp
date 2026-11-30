// Oracle for the native land display / culling piece (runtime/include/landdisp/*.h,
// docs/distance-streaming/landdisp/README.md): the ORIGINAL functions of PAL main.dol run in the reference interpreter
// on one copy of the game (side A), the native functions on a second, identical copy (side B, through a port whose
// guest calls run in that copy's interpreter). Every guest function either side calls outside this piece is a host stub
// that records its arguments (and answers deterministically from them), so the two sides are compared by
//   - every recorded call, in order, with its arguments (and f1 where a float is passed), and
//   - every byte of the guest memory the cases use: the objects (cameras, frames, worlds, sectors, atomics, land,
//     texture sets), the RenderWare engine block, the guest heap behind RwMalloc / RwRealloc, and the game's globals
//     the functions write.
// Input domains are stated per suite. Each negative control (landdisp::Mutation, one plausible wrong reading of an
// original) must be detected by its suite; the run fails if one is not.
//
// One hardware difference is outside every domain: a NaN the arithmetic GENERATES (inf - inf, inf x 0) is 0x7FC00000 on
// the Gekko and 0xFFC00000 on x86. The sector walk keeps or rejects a leaf on the sign of a plane distance's bits, so
// plane normals and boxes stay finite and small enough that no distance overflows (|box| <= 2^12, |n| <= 2^3); NaN and
// infinities appear only as INPUT values (plane distances), which both propagate alike.
//
// Then the host band (landdisp/host_band.h): the read-only host walk with the guest's frustum equals the original walk's
// list (order included) on random worlds and on cameras synced by the original CameraSync; the host-computed world
// sphere equals the original 0x80457720's; the band of a farther render distance never contains a listed sector and
// contains every sector the farther frustum keeps that the guest did not; nothing the host functions do changes guest
// memory.
//
// liveness-roots: reference-interpreter-only
//
// Usage: landdisp_tests <main.dol>
#include "landdisp/cpu_port.h"
#include "landdisp/culling.h"
#include "landdisp/host_band.h"
#include "landdisp/install.h"
#include "landdisp/land_display.h"
#include "landdisp/land_material.h"
#include "rwcore_oracle.h"

#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace rworacle;
namespace ld = landdisp;
namespace L = landdisp::layout;
using ld::Mutation;

// ---- the originals, pinned ---------------------------------------------------------------------------------------------
constexpr Original kTestSphere{"RwCameraFrustumTestSphere", 0x80486718u, 0xF4u, 0xC104000Cu, 0x4E800020u};
constexpr Original kWorldSync{"WorldSyncCamera", 0x804626A8u, 0x370u, 0x9421FE90u, 0x4E800020u};
constexpr Original kSphere{"RpAtomicGetWorldBoundingSphere", 0x80457720u, 0x2C4u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kSectorLoop{"world sector render callback", 0x804603E0u, 0xC8u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kSectorRender{"RpWorldSectorRender", 0x80460318u, 0x30u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kBeginHook{"world camera begin hook", 0x80461B6Cu, 0x4Cu, 0x9421FFF0u, 0x4E800020u};
constexpr Original kEndHook{"world camera end hook", 0x80461BB8u, 0x3Cu, 0x9421FFF0u, 0x4E800020u};
constexpr Original kSyncHook{"world camera sync hook", 0x80461BF4u, 0xA4u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kAddCamera{"RpWorldAddCamera", 0x80463180u, 0x54u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kRemoveCamera{"RpWorldRemoveCamera", 0x804631D4u, 0x2Cu, 0x800D60B0u, 0x4E800020u};
constexpr Original kForAllSectors{"RwCameraForAllSectorsInFrustum", 0x80463538u, 0x84u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kWorldRender{"RpWorldRender", 0x80460FACu, 0x44u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kSetFar{"RwCameraSetFarClipPlane", 0x8048665Cu, 0xBCu, 0x9421FFF0u, 0x4E800020u};
constexpr Original kSetNear{"RwCameraSetNearClipPlane", 0x804865A0u, 0xBCu, 0x9421FFF0u, 0x4E800020u};
constexpr Original kSetWindow{"RwCameraSetViewWindow", 0x804869A0u, 0x68u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kLayerStates{"LandLayerStates", 0x80046D80u, 0x43Cu, 0x9421FFE0u, 0x4E800020u};
constexpr Original kDrawLayer{"LandDrawLayer", 0x800471BCu, 0x17Cu, 0x9421FFD0u, 0x4E800020u};
constexpr Original kDispExec{"LandDispManager::Exec", 0x8004620Cu, 0x50u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kCamRender{"CameraRender::Exec", 0x801D04D4u, 0x80u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kCamRenderStates{"CameraRender_States", 0x801D0554u, 0x38u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kCamRenderClose{"CameraRenderClose::Exec", 0x801D0418u, 0x54u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kLandEnv{"LandEnvMapScale", 0x80038148u, 0x3Cu, 0x9421FFF0u, 0x4E800020u};
constexpr Original kClumpEnv{"ClumpEnvMapScale", 0x80038184u, 0x3Cu, 0x9421FFF0u, 0x4E800020u};
constexpr Original kMaterialEnv{"MaterialEnvMapScale", 0x800390A0u, 0x70u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kAtomicEnv{"AtomicEnvMapScale", 0x80039058u, 0x48u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kForAllMaterials{"RpWorldForAllMaterials", 0x804616BCu, 0x84u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kFrameAt{"TTextureChange::FrameAt", 0x8004F0FCu, 0xC8u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kApplyEntry{"TTextureChange::ApplyEntry", 0x8004F1C4u, 0x64u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kTexExec{"TTextureChange::Exec", 0x8004F3C4u, 0x5Cu, 0x9421FFF0u, 0x4E800020u};
constexpr Original kVectorOpen{"_rwVectorOpen", 0x8048363Cu, 0x398u, 0x9421FFB0u, 0x4E800020u};
constexpr Original kCameraSync{"CameraSync", 0x804862DCu, 0x64u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kFrustumBuild{"CameraBuildPerspClipPlanes", 0x80485318u, 0x7E4u, 0x9421FF70u, 0x4E800020u};
constexpr Original kBBoxCalculate{"RwBBoxCalculate", 0x804844ECu, 0xB8u, 0x80E40000u, 0x4E800020u};

// ---- guest addresses used by the cases -----------------------------------------------------------------------------------
constexpr u32 kTemp = 0x81002000u;                     // the native side's guest scratch (port.temp)
constexpr u32 kTables = 0x81004000u;                   // copies of the vector module's _rwSqrt / _rwInvSqrt tables
constexpr u32 kData = 0x81010000u, kDataEnd = 0x810F0000u;
constexpr u32 kExtOffset = 0x1A0u;                     // the camera world-extension offset the cases install
constexpr u32 kCameraBytes = kExtOffset + 0x20u;
constexpr u32 kGuestVectorOffset = 0x210u;             // vector module globals in the engine block
constexpr u32 kStubBase = 0x817F1000u;                 // fake function addresses (recorded stubs)
constexpr u32 kHeapCompare = 0x00080000u;              // heap bytes compared from kHeap

u32 fake(unsigned i) { return kStubBase + 0x10u * i; }
enum FakeFn : unsigned {
    kOrigBegin, kOrigEnd, kOrigSync, kDeviceHint, kSectorCB, kRenderCB0, kRenderCB1, kRenderCB2, kStateSet, kErrSet,
    kFakeCount
};

u64 mix(u64 x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

struct Rec {
    u32 fn = 0, n = 0;
    std::array<u32, 6> a{};
    u32 f = 0;
    bool operator==(const Rec&) const = default;
};

struct Side {
    Guest g;
    std::vector<Rec> log;
    u64 seed = 0;
    explicit Side(const char* dol) : g(dol) {}
    GuestMemory& m() { return g.memory(); }
};

/// Side B's port: memory of that copy, guest calls in its interpreter.
struct MemPort {
    Side& s;
    u8 r8(u32 a) { return s.m().read8(a); }
    u16 r16(u32 a) { return s.m().read16(a); }
    u32 r32(u32 a) { return s.m().read32(a); }
    float rf(u32 a) { return std::bit_cast<float>(r32(a)); }
    void w8(u32 a, u8 v) { s.m().write8(a, v); }
    void w16(u32 a, u16 v) { s.m().write16(a, v); }
    void w32(u32 a, u32 v) { s.m().write32(a, v); }
    void wf(u32 a, float v) { w32(a, std::bit_cast<u32>(v)); }
    u32 call(u32 fn, std::initializer_list<u32> args) {
        s.g.call(fn, args);
        return s.g.r3();
    }
    u32 call_f(u32 fn, std::initializer_list<u32> args, float f1) {
        s.g.call(fn, args, {static_cast<double>(f1)});
        return s.g.r3();
    }
    float f1() { return s.g.f1(); }
    u32 temp(u32) { return kTemp; }
    bool ok() const { return true; }
};

/// Writes to both copies.
struct Both {
    Side& A;
    Side& B;
    void w8(u32 a, u8 v) { A.m().write8(a, v), B.m().write8(a, v); }
    void w16(u32 a, u16 v) { A.m().write16(a, v), B.m().write16(a, v); }
    void w32(u32 a, u32 v) { A.m().write32(a, v), B.m().write32(a, v); }
    void wf(u32 a, float v) { w32(a, std::bit_cast<u32>(v)); }
    void zero(u32 a, u32 n) {
        std::vector<u8> z(n, 0);
        A.m().write_block(a, z.data(), n);
        B.m().write_block(a, z.data(), n);
    }
};

struct Bump {
    u32 next = kData;
    u32 take(u32 n) {
        const u32 a = (next + 15u) & ~15u;
        next = a + n;
        require(next < kDataEnd, "test data region exhausted");
        return a;
    }
};

using Answer = std::function<u32(Side&, Cpu&, const Rec&)>;

/// A recorded stub on one side: `n` argument registers, `with_f1` records f1 (as a float's bits).
void stub(Side& s, u32 fn, unsigned n, Answer answer = {}, bool with_f1 = false) {
    s.g.stub(fn, [&s, fn, n, answer, with_f1](Cpu& c) {
        Rec r;
        r.fn = fn;
        r.n = n;
        for (unsigned i = 0; i < n; ++i) r.a[i] = c.gpr[3 + i];
        if (with_f1) r.f = std::bit_cast<u32>(static_cast<float>(std::bit_cast<double>(c.fpr[1].bits[0])));
        const u32 result = answer ? answer(s, c, r) : 0u;
        s.log.push_back(r);
        c.gpr[3] = result;
    });
}
/// Deterministic answer from the call and its index.
u64 key(Side& s, const Rec& r) {
    u64 h = mix(s.seed ^ r.fn ^ (static_cast<u64>(s.log.size()) << 32));
    for (unsigned i = 0; i < r.n; ++i) h = mix(h ^ r.a[i]);
    return h;
}

// ---- comparison --------------------------------------------------------------------------------------------------------
struct Compare {
    bool verbose;
    u64 mismatches = 0;
    std::string first;
    void fail(const std::string& what) {
        if (mismatches++ == 0) first = what;
        if (verbose && mismatches <= 5) std::printf("    MISMATCH %s\n", what.c_str());
    }
};

std::string hex(u32 v) {
    char b[16];
    std::snprintf(b, sizeof b, "%08X", v);
    return b;
}

void compare_range(Compare& c, Side& A, Side& B, u32 from, u32 to, const char* what) {
    if (to <= from) return;
    std::vector<u8> a(to - from), b(to - from);
    A.m().peek_block(from, a.data(), a.size());
    B.m().peek_block(from, b.data(), b.size());
    if (a == b) return;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) {
            const u32 at = (from + static_cast<u32>(i)) & ~3u;
            c.fail(std::string(what) + " differs at " + hex(at) + ": original " + hex(A.m().peek32(at)) + ", native " +
                   hex(B.m().peek32(at)));
            return;
        }
}

void compare_logs(Compare& c, Side& A, Side& B, const char* what) {
    if (A.log == B.log) return;
    std::size_t i = 0;
    while (i < A.log.size() && i < B.log.size() && A.log[i] == B.log[i]) ++i;
    std::string s = std::string(what) + ": calls differ at #" + std::to_string(i) + " (original " +
                    std::to_string(A.log.size()) + " calls, native " + std::to_string(B.log.size()) + ")";
    if (i < A.log.size()) s += " original fn " + hex(A.log[i].fn) + " a0 " + hex(A.log[i].a[0]) + " a1 " + hex(A.log[i].a[1]);
    if (i < B.log.size()) s += " native fn " + hex(B.log[i].fn) + " a0 " + hex(B.log[i].a[0]) + " a1 " + hex(B.log[i].a[1]);
    c.fail(s);
}

constexpr u32 kGlobalsWatched[] = {L::kEnvMapScale,         L::kCutsceneTextureClock, L::kLandBlockManage,
                                   L::kCameraWorldExtOffset, L::kVectorModuleOffset,   L::kGcnDriverState + 0x4Cu};

void compare_all(Compare& c, Side& A, Side& B, const Bump& bump, const char* what) {
    compare_logs(c, A, B, what);
    compare_range(c, A, B, kData, bump.next, what);
    compare_range(c, A, B, kEngine, kEngine + 0x400u, what);
    compare_range(c, A, B, kHeap, kHeap + kHeapCompare, what);
    compare_range(c, A, B, L::kLayerTable, L::kLayerTable + 15u * 0x18u, what);
    for (u32 a : kGlobalsWatched) compare_range(c, A, B, a, a + 4u, what);
    if (A.g.mallocs.size() != B.g.mallocs.size() || A.g.reallocs.size() != B.g.reallocs.size()) {
        c.fail(std::string(what) + ": allocation count");
        return;
    }
    for (std::size_t i = 0; i < A.g.mallocs.size(); ++i)
        if (A.g.mallocs[i].size != B.g.mallocs[i].size || A.g.mallocs[i].hint != B.g.mallocs[i].hint)
            c.fail(std::string(what) + ": malloc #" + std::to_string(i));
    for (std::size_t i = 0; i < A.g.reallocs.size(); ++i)
        if (A.g.reallocs[i].size != B.g.reallocs[i].size || A.g.reallocs[i].hint != B.g.reallocs[i].hint)
            c.fail(std::string(what) + ": realloc #" + std::to_string(i));
}

// ---- the two copies and their common environment ------------------------------------------------------------------------
struct Pair {
    Side A, B;
    Both both{A, B};
    Bump bump;
    Rng rng;
    explicit Pair(const char* dol) : A(dol), B(dol) {
        for (Side* s : {&A, &B}) {
            Guest& g = s->g;
            for (const Original& f :
                 {kTestSphere, kWorldSync, kSphere, kSectorLoop, kSectorRender, kBeginHook, kEndHook, kSyncHook, kAddCamera,
                  kRemoveCamera, kForAllSectors, kWorldRender, kSetFar, kSetNear, kSetWindow, kLayerStates, kDrawLayer,
                  kDispExec, kCamRender, kCamRenderStates, kCamRenderClose, kLandEnv, kClumpEnv, kMaterialEnv, kAtomicEnv,
                  kForAllMaterials, kFrameAt, kApplyEntry, kTexExec, kVectorOpen, kCameraSync, kFrustumBuild,
                  kBBoxCalculate})
                g.check_pinned(f);
            // the vector module's real tables (_rwSqrt / _rwInvSqrt), built once by the original open
            g.reset_engine();
            s->m().write32(kVectorModule, 0), s->m().write32(kVectorModule + 4u, 0);
            g.call(kVectorOpen.entry, {kEngine, kGuestVectorOffset, 8});
            require(g.r3() != 0, "_rwVectorOpen");
            // keep the tables out of the heap the cases reuse
            for (u32 t = 0; t < 2u; ++t) {
                std::vector<u8> table(0x4000);
                s->m().peek_block(s->m().read32(kEngine + kGuestVectorOffset + 4u * t), table.data(), table.size());
                s->m().write_block(kTables + 0x4000u * t, table.data(), table.size());
            }
        }
        both.w32(L::kCameraWorldExtOffset, kExtOffset);
    }

    /// A fresh case: logs empty, the data region zeroed, the engine reset (keeping the vector tables), same seed.
    void begin_case(u64 seed) {
        both.zero(kData, bump.next - kData);
        bump = Bump{};
        for (Side* s : {&A, &B}) {
            s->g.reset_engine();
            s->m().write32(kEngine + kGuestVectorOffset, kTables);
            s->m().write32(kEngine + kGuestVectorOffset + 4u, kTables + 0x4000u);
            s->log.clear();
            s->seed = seed;
        }
        // engine fields the cases use
        both.w32(kEngine + L::globals::kRenderStateSet, fake(kStateSet));
        both.w32(kEngine + L::globals::kDeviceHint, fake(kDeviceHint));
        both.w32(kEngine + L::globals::kDirtyFrameList, kEngine + L::globals::kDirtyFrameList);
        both.w32(kEngine + L::globals::kDirtyFrameList + 4u, kEngine + L::globals::kDirtyFrameList);
    }

    float real(int lo, int hi) { return rng.real(lo, hi); }
    float uniform(float lo, float hi) {
        return lo + (hi - lo) * static_cast<float>(rng.next() & 0xFFFFFFu) / static_cast<float>(0x1000000);
    }
    u32 pick(u32 n) { return rng.next() % n; }
};

// ---- builders ------------------------------------------------------------------------------------------------------------

/// A frame that is its own root, with an LTM: a rotation scaled per axis (or not) and a translation.
u32 make_frame(Pair& p, bool may_be_dirty) {
    const u32 f = p.bump.take(0xB0);
    p.both.w32(f + L::frame::kRoot, f);
    p.both.w8(f + L::frame::kPrivate, static_cast<u8>(may_be_dirty ? (p.pick(4) == 0 ? p.pick(4) : 0) : 0));
    const float yaw = p.uniform(-3.2f, 3.2f), pitch = p.uniform(-1.5f, 1.5f);
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    float sx = 1, sy2 = 1, sz = 1;
    if (p.pick(3) == 0) sx = p.uniform(0.25f, 4.0f), sy2 = p.uniform(0.25f, 4.0f), sz = p.uniform(0.25f, 4.0f);
    const float right[3] = {cy * sx, 0, -sy * sx}, up[3] = {sy * sp * sy2, cp * sy2, cy * sp * sy2},
                at[3] = {sy * cp * sz, -sp * sz, cy * cp * sz};
    const u32 m = f + L::frame::kLtm;
    for (u32 a = 0; a < 3u; ++a) {
        p.both.wf(m + 4u * a, right[a]);
        p.both.wf(m + 0x10u + 4u * a, up[a]);
        p.both.wf(m + 0x20u + 4u * a, at[a]);
        p.both.wf(m + 0x30u + 4u * a, p.uniform(-3000.0f, 3000.0f));
    }
    p.both.w32(m + 0xCu, p.pick(2) ? 3u : p.pick(8));
    return f;
}

/// A camera with random planes / box (the walk's domain: finite, |n| <= 8, distances finite or, now and then, an
/// infinity or a NaN as an input) and its world extension.
u32 make_camera(Pair& p, bool random_planes) {
    const u32 cam = p.bump.take(kCameraBytes);
    const u32 frame = make_frame(p, true);
    p.both.w32(cam + L::camera::kFrame, frame);
    p.both.w32(cam + L::camera::kProjection, 1u);
    if (random_planes) {
        for (u32 i = 0; i < 6u; ++i) {
            const u32 pl = cam + L::camera::kPlanes + i * L::camera::kPlaneStride;
            float n[3];
            for (float& v : n) v = p.pick(16) == 0 ? (p.pick(2) ? 0.0f : -0.0f) : p.uniform(-1.0f, 1.0f);
            for (u32 a = 0; a < 3u; ++a) p.both.wf(pl + 4u * a, n[a]);
            float d = p.uniform(-2500.0f, 2500.0f);
            const u32 special = p.pick(40);
            if (special == 0) d = std::bit_cast<float>(0x7FC00000u | p.pick(0x400000));   // +NaN input
            if (special == 1) d = std::bit_cast<float>(0xFFC00000u | p.pick(0x400000));   // -NaN input
            if (special == 2) d = p.pick(2) ? INFINITY : -INFINITY;
            if (special == 3) d = p.pick(2) ? 0.0f : -0.0f;
            p.both.wf(pl + 12u, d);
            for (u32 a = 0; a < 3u; ++a)
                p.both.w8(pl + 0x10u + a, static_cast<u8>(p.pick(10) == 0 ? p.pick(2) : (std::signbit(n[a]) ? 0 : 1)));
        }
        for (u32 a = 0; a < 3u; ++a) {
            float lo = p.uniform(-3000.0f, 1000.0f), hi = lo + p.uniform(0.0f, 3000.0f);
            if (p.pick(30) == 0) lo = -0.0f;
            if (p.pick(30) == 0) std::swap(lo, hi);
            p.both.wf(cam + L::camera::kBBoxInf + 4u * a, lo);
            p.both.wf(cam + L::camera::kBBoxSup + 4u * a, hi);
        }
    }
    const u32 ext = cam + kExtOffset;
    p.both.w32(ext + L::camext::kOrigBegin, fake(kOrigBegin));
    p.both.w32(ext + L::camext::kOrigEnd, fake(kOrigEnd));
    p.both.w32(ext + L::camext::kOrigSync, fake(kOrigSync));
    const u32 shape = p.pick(4);
    if (shape != 0) {
        const u32 capacity = shape == 1 ? 0u : p.pick(80);
        const u32 bytes = capacity * 4u;
        const u32 a = p.A.g.heap_alloc(bytes), b = p.B.g.heap_alloc(bytes);
        require(a == b, "heaps in step");
        p.both.w32(ext + L::camext::kSectors, a);
        p.both.w32(ext + L::camext::kCapacity, capacity);
    }
    p.both.w32(ext + L::camext::kCount, p.rng.next());
    return cam;
}

struct WorldShape {
    u32 world = 0;
    std::vector<u32> leaves;
};

u32 build_sector(Pair& p, int depth, WorldShape& w, float lo, float hi) {
    if (depth <= 0 || p.pick(6) == 0) {
        const u32 s = p.bump.take(0x90);
        p.both.w32(s + L::sector::kType, p.pick(4) == 0 ? (0x80000000u | p.rng.next()) : 0xFFFFFFFFu);
        for (u32 a = 0; a < 3u; ++a) {
            const float c = p.uniform(lo, hi), h = p.uniform(0.0f, 600.0f);
            p.both.wf(s + L::sector::kBBox + 4u * a, c + h);
            p.both.wf(s + L::sector::kBBox + 12u + 4u * a, c - h);
        }
        p.both.w32(s + L::sector::kAtomicTies, s + L::sector::kAtomicTies);
        p.both.w32(s + L::sector::kAtomicTies + 4u, s + L::sector::kAtomicTies);
        w.leaves.push_back(s);
        return s;
    }
    const u32 s = p.bump.take(0x20);
    p.both.w32(s + L::sector::kType, 4u * p.pick(3));
    const float v = p.uniform(lo, hi);
    float lv = v + p.uniform(-400.0f, 400.0f), rv = v + p.uniform(-400.0f, 400.0f);
    if (p.pick(25) == 0) lv = 0.0f;
    if (p.pick(25) == 0) rv = -0.0f;
    p.both.wf(s + L::sector::kValue, v);
    p.both.wf(s + L::sector::kLeftValue, lv);
    p.both.wf(s + L::sector::kRightValue, rv);
    const u32 left = build_sector(p, depth - 1, w, lo, v);
    const u32 right = build_sector(p, depth - 1, w, v, hi);
    p.both.w32(s + L::sector::kLeft, left);
    p.both.w32(s + L::sector::kRight, right);
    return s;
}

WorldShape make_world(Pair& p, int depth) {
    WorldShape w;
    w.world = p.bump.take(0x80);
    p.both.w32(w.world + L::world::kRenderOrder, p.pick(4));
    p.both.w32(w.world + L::world::kSectorRenderCallBack, fake(kSectorCB));
    p.both.w32(w.world + L::world::kRootSector, build_sector(p, depth, w, -3500.0f, 3500.0f));
    return w;
}

/// An atomic with a geometry of 1..3 morph targets, interpolator state, a frame (own or shared) and a render callback.
u32 make_atomic(Pair& p, u32 shared_frame) {
    const u32 at = p.bump.take(0x70);
    p.both.w8(at + L::atomic::kFlags, static_cast<u8>(p.pick(5) == 0 ? p.pick(256) & ~4u : (p.pick(256) | 4u)));
    p.both.w8(at + L::atomic::kPrivate, static_cast<u8>(p.pick(256)));
    p.both.w32(at + L::atomic::kFrame, shared_frame != 0 && p.pick(2) ? shared_frame : make_frame(p, true));
    if (p.pick(6) != 0) {
        const u32 geom = p.bump.take(0x60);
        const u32 targets = 1u + p.pick(3);
        const u32 mt = p.bump.take(targets * L::geometry::kMorphStride);
        p.both.w32(geom + L::geometry::kNumMorphTargets, targets);
        p.both.w32(geom + L::geometry::kMorphTargets, mt);
        for (u32 i = 0; i < targets; ++i)
            for (u32 w = 0; w < 4u; ++w)
                p.both.wf(mt + i * L::geometry::kMorphStride + 4u + 4u * w,
                          w < 3u ? p.uniform(-50.0f, 50.0f) : p.uniform(0.0f, 80.0f));
        p.both.w32(at + L::atomic::kGeometry, geom);
    }
    for (u32 w = 0; w < 4u; ++w) {
        p.both.wf(at + L::atomic::kLocalSphere + 4u * w, w < 3u ? p.uniform(-50.0f, 50.0f) : p.uniform(0.0f, 80.0f));
        p.both.wf(at + L::atomic::kWorldSphere + 4u * w, p.uniform(-3000.0f, 3000.0f));
    }
    p.both.w32(at + L::atomic::kRenderCallBack, fake(kRenderCB0 + p.pick(3)));
    p.both.w32(at + L::atomic::kInterpFlags, p.rng.next());
    p.both.w16(at + L::atomic::kStartMorph, static_cast<u16>(static_cast<s16>(static_cast<int>(p.pick(5)) - 1)));
    p.both.w16(at + L::atomic::kEndMorph, static_cast<u16>(static_cast<s16>(static_cast<int>(p.pick(5)) - 1)));
    p.both.wf(at + L::atomic::kRecipTime, p.uniform(0.0f, 2.0f));
    p.both.wf(at + L::atomic::kPosition, p.uniform(0.0f, 1.5f));
    p.both.w16(at + L::atomic::kRenderStamp, static_cast<u16>(p.rng.next()));
    return at;
}

/// Ties atomics to leaves (circular lists at sector +0x38: head.next = first, last.next = head), some atomics in
/// several leaves.
std::vector<u32> tie_atomics(Pair& p, const WorldShape& w) {
    std::vector<u32> atomics;
    const u32 frame = make_frame(p, true);
    for (u32 leaf : w.leaves) {
        const u32 head = leaf + L::sector::kAtomicTies;
        u32 prev = head;
        const u32 n = p.pick(4);
        for (u32 i = 0; i < n; ++i) {
            u32 atomic;
            if (!atomics.empty() && p.pick(4) == 0) {
                atomic = atomics[p.pick(static_cast<u32>(atomics.size()))];
            } else {
                atomic = make_atomic(p, frame);
                atomics.push_back(atomic);
            }
            const u32 tie = p.bump.take(0x10);
            p.both.w32(tie + L::tie::kAtomic, atomic);
            p.both.w32(prev + L::tie::kNext, tie);
            prev = tie;
        }
        p.both.w32(prev + L::tie::kNext, head);
    }
    return atomics;
}

void install_common_stubs(Pair& p) {
    for (Side* s : {&p.A, &p.B}) {
        Side& S = *s;
        stub(S, L::fn::kFrameSyncHierarchyLTM, 1);
        stub(S, L::fn::kRwError, 2, [](Side& x, Cpu&, const Rec& r) { return static_cast<u32>(key(x, r)) | 0x80000000u; });
        S.g.stub(L::fn::kRwErrorSet, [&S](Cpu& c) {
            Rec r;
            r.fn = L::fn::kRwErrorSet;
            r.n = 2;
            r.a[0] = S.m().read32(c.gpr[3]);
            r.a[1] = S.m().read32(c.gpr[3] + 4u);
            S.log.push_back(r);
            c.gpr[3] = c.gpr[3] != 0 ? 1u : 0u;
        });
        stub(S, fake(kOrigBegin), 1, [](Side& x, Cpu&, const Rec& r) { return key(x, r) % 5 ? r.a[0] : 0u; });
        stub(S, fake(kOrigEnd), 1, [](Side& x, Cpu&, const Rec& r) { return key(x, r) % 5 ? r.a[0] : 0u; });
        stub(S, fake(kOrigSync), 1, [](Side& x, Cpu&, const Rec& r) { return key(x, r) % 6 ? r.a[0] : 0u; });
        stub(S, fake(kDeviceHint), 3);
        stub(S, fake(kSectorCB), 2, [](Side& x, Cpu&, const Rec& r) { return key(x, r) % 7 ? r.a[0] : 0u; });
        for (unsigned k : {kRenderCB0, kRenderCB1, kRenderCB2})
            stub(S, fake(k), 1, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
        stub(S, fake(kStateSet), 2, [](Side&, Cpu&, const Rec&) { return 1u; });
    }
}

template <class F>
void run_native(Pair& p, F&& f) {
    MemPort port{p.B};
    f(port);
}

// ---- suites ----------------------------------------------------------------------------------------------------------------
// Each returns the comparison; with Mutation::None it must hold no mismatch.

template <Mutation M>
Compare suite_test_sphere(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_common_stubs(p);
    for (unsigned k = 0; k < 20000; ++k) {
        p.begin_case(k);
        const u32 cam = p.bump.take(kCameraBytes), sphere = p.bump.take(16);
        for (u32 i = 0; i < 6u; ++i)
            for (u32 w = 0; w < 4u; ++w) {
                float v = w < 3u ? p.uniform(-1.0f, 1.0f) : p.uniform(-2000.0f, 2000.0f);
                if (p.pick(50) == 0) v = p.real(-30, 30);
                if (p.pick(200) == 0) v = std::bit_cast<float>(0x7FC00000u | p.rng.next());
                p.both.wf(cam + L::camera::kPlanes + i * L::camera::kPlaneStride + 4u * w, v);
            }
        for (u32 w = 0; w < 4u; ++w) {
            float v = w < 3u ? p.uniform(-2500.0f, 2500.0f) : p.uniform(0.0f, 400.0f);
            if (p.pick(40) == 0) v = p.real(-20, 20);
            if (p.pick(300) == 0) v = p.pick(2) ? INFINITY : std::bit_cast<float>(0xFFC00001u);
            p.both.wf(sphere + 4u * w, v);
        }
        if (p.pick(3) == 0) {
            // a sphere exactly on a plane's boundary: radius = |the fused distance to plane k| (the original keeps a
            // sphere at d == r; an unfused distance differs from the fused one in the last bits)
            const u32 pl = cam + L::camera::kPlanes + p.pick(6) * L::camera::kPlaneStride;
            const auto rf = [&p](u32 a) { return std::bit_cast<float>(p.A.m().read32(a)); };
            const float d = ld::plane_dot(rf(sphere), rf(sphere + 4u), rf(sphere + 8u), rf(pl), rf(pl + 4u), rf(pl + 8u)) -
                            rf(pl + 12u);
            if (std::isfinite(d)) p.both.wf(sphere + 12u, std::fabs(d));
        }
        p.A.g.call(kTestSphere.entry, {cam, sphere});
        u32 native = 0;
        run_native(p, [&](MemPort& port) { native = ld::frustum_test_sphere<M>(port, cam, sphere); });
        if (p.A.g.r3() != native)
            c.fail("test sphere case " + std::to_string(k) + ": original " + std::to_string(p.A.g.r3()) + ", native " +
                   std::to_string(native));
    }
    return c;
}

template <Mutation M>
Compare suite_world_sync(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_common_stubs(p);
    for (unsigned k = 0; k < 3000; ++k) {
        p.begin_case(1000000 + k);
        const WorldShape w = make_world(p, 2 + static_cast<int>(p.pick(9)));
        const u32 cam = make_camera(p, true);
        p.both.w32(cam + kExtOffset + L::camext::kWorld, w.world);
        const int fail_kind = static_cast<int>(p.pick(8));
        for (Side* s : {&p.A, &p.B}) {
            s->g.fail_call = fail_kind == 0 ? 0 : -1;
            s->g.fail_realloc = fail_kind == 1 ? 0 : (fail_kind == 2 ? 1 : -1);
        }
        p.A.g.call(kWorldSync.entry, {w.world, cam});
        const u32 original = p.A.g.r3();
        u32 native = 0;
        run_native(p, [&](MemPort& port) { native = ld::world_sync_camera<M>(port, w.world, cam); });
        if (original != native) c.fail("world sync result case " + std::to_string(k));
        compare_all(c, p.A, p.B, p.bump, ("world sync case " + std::to_string(k)).c_str());
    }
    return c;
}

template <Mutation M>
Compare suite_sphere(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_common_stubs(p);
    for (unsigned k = 0; k < 5000; ++k) {
        p.begin_case(2000000 + k);
        const u32 at = make_atomic(p, 0);
        p.A.g.call(kSphere.entry, {at});
        const u32 original = p.A.g.r3();
        u32 native = 0;
        run_native(p, [&](MemPort& port) { native = ld::atomic_world_sphere<M>(port, at); });
        if (original != native) c.fail("sphere result case " + std::to_string(k));
        compare_all(c, p.A, p.B, p.bump, ("sphere case " + std::to_string(k)).c_str());
    }
    return c;
}

/// Whole world passes: AddCamera, begin hook, sync hook (walk), RpWorldRender (sector loop), end hook, RemoveCamera,
/// repeated with the same world and camera (stamps, renderFrame, the grown array), plus ForAllSectors with a guest
/// callback and the sector loop alone.
template <Mutation M>
Compare suite_world_pass(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_common_stubs(p);
    for (unsigned k = 0; k < 1500; ++k) {
        p.begin_case(3000000 + k);
        const WorldShape w = make_world(p, 2 + static_cast<int>(p.pick(7)));
        tie_atomics(p, w);
        const u32 cam = make_camera(p, true);
        p.both.w32(cam + kExtOffset + L::camext::kCount, 0u);   // a pass whose original sync fails renders the old list
        p.both.w32(kEngine + L::globals::kCurCamera, cam);
        p.both.w16(kEngine + L::globals::kRenderFrame, static_cast<u16>(p.pick(4) == 0 ? 0xFFFFu : p.rng.next()));
        const unsigned passes = 1 + p.pick(3);
        for (unsigned pass = 0; pass < passes; ++pass) {
            Guest& g = p.A.g;
            u32 ra[6];
            g.call(kAddCamera.entry, {w.world, cam}), ra[0] = g.r3();
            g.call(kBeginHook.entry, {cam}), ra[1] = g.r3();
            g.call(kSyncHook.entry, {cam}), ra[2] = g.r3();
            g.call(kWorldRender.entry, {w.world}), ra[3] = g.r3();
            g.call(kEndHook.entry, {cam}), ra[4] = g.r3();
            g.call(kRemoveCamera.entry, {w.world, cam}), ra[5] = g.r3();
            u32 rb[6];
            run_native(p, [&](MemPort& port) {
                rb[0] = ld::world_add_camera(port, w.world, cam);
                rb[1] = ld::world_camera_begin<M>(port, cam);
                rb[2] = ld::world_camera_sync<M>(port, cam);
                rb[3] = ld::world_render<M>(port, w.world);
                rb[4] = ld::world_camera_end(port, cam);
                rb[5] = ld::world_remove_camera<M>(port, w.world, cam);
            });
            for (int i = 0; i < 6; ++i)
                if (ra[i] != rb[i]) c.fail("world pass result " + std::to_string(i) + " case " + std::to_string(k));
        }
        // ForAllSectors with a guest callback (the sector-render stub), after a fresh walk
        p.A.g.call(kAddCamera.entry, {w.world, cam});
        p.A.g.call(kSyncHook.entry, {cam});
        p.A.g.call(kForAllSectors.entry, {cam, fake(kSectorCB), 0x1234u});
        const u32 fa = p.A.g.r3();
        u32 fb = 0;
        run_native(p, [&](MemPort& port) {
            ld::world_add_camera(port, w.world, cam);
            ld::world_camera_sync<M>(port, cam);
            fb = ld::for_all_sectors_in_frustum_guest<M>(port, cam, fake(kSectorCB), 0x1234u);
        });
        if (fa != fb) c.fail("for all sectors result case " + std::to_string(k));
        // the sector loop alone on every leaf (curWorld set)
        p.both.w32(kEngine + L::globals::kCurWorld, w.world);
        for (u32 leaf : w.leaves) {
            p.A.g.call(kSectorLoop.entry, {leaf});
            const u32 la = p.A.g.r3();
            u32 lb = 0;
            run_native(p, [&](MemPort& port) { lb = ld::sector_render_atomics<M>(port, leaf); });
            if (la != lb) c.fail("sector loop result case " + std::to_string(k));
        }
        compare_all(c, p.A, p.B, p.bump, ("world pass case " + std::to_string(k)).c_str());
    }
    return c;
}

template <Mutation M>
Compare suite_setters(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_common_stubs(p);
    for (unsigned k = 0; k < 4000; ++k) {
        p.begin_case(4000000 + k);
        const u32 cam = p.bump.take(kCameraBytes);
        const u32 frame = p.pick(4) == 0 ? 0u : make_frame(p, true);
        p.both.w32(cam + L::camera::kFrame, frame);
        const u32 projections[] = {1u, 2u, 0u, 3u, 0xFFFFFFFFu};
        p.both.w32(cam + L::camera::kProjection, projections[p.pick(5)]);
        const auto clip = [&p]() {
            switch (p.pick(10)) {
                case 0: return 0.0f;
                case 1: return -p.uniform(0.0f, 10.0f);
                case 2: return p.real(-20, 30);
                default: return p.uniform(0.01f, 40000.0f);
            }
        };
        p.both.wf(cam + L::camera::kNear, clip());
        p.both.wf(cam + L::camera::kFar, clip());
        p.both.wf(kEngine + L::globals::kZBufferNear, p.pick(3) ? 0.0f : p.uniform(-1.0f, 1.0f));
        p.both.wf(kEngine + L::globals::kZBufferFar, p.pick(3) ? 16777215.0f : p.uniform(-2.0f, 2.0f));
        const float value = clip();
        const u32 window = p.bump.take(8);
        p.both.wf(window, p.pick(10) == 0 ? 0.0f : p.uniform(0.1f, 2.0f));
        p.both.wf(window + 4u, p.pick(10) == 0 ? -0.0f : p.uniform(0.1f, 2.0f));
        const u32 which = p.pick(3);
        if (which == 0) p.A.g.call(kSetFar.entry, {cam}, {static_cast<double>(value)});
        if (which == 1) p.A.g.call(kSetNear.entry, {cam}, {static_cast<double>(value)});
        if (which == 2) p.A.g.call(kSetWindow.entry, {cam, window});
        const u32 original = p.A.g.r3();
        u32 native = 0;
        run_native(p, [&](MemPort& port) {
            if (which == 0) native = ld::camera_set_far<M>(port, cam, value);
            if (which == 1) native = ld::camera_set_near<M>(port, cam, value);
            if (which == 2) native = ld::camera_set_view_window(port, cam, window);
        });
        if (original != native) c.fail("setter result case " + std::to_string(k));
        compare_all(c, p.A, p.B, p.bump, ("setter case " + std::to_string(k)).c_str());
    }
    return c;
}

void install_display_stubs(Pair& p, u32 land, u32 camera_manager, u32 light_manager) {
    for (Side* s : {&p.A, &p.B}) {
        Side& S = *s;
        stub(S, L::fn::kLightManagerGet, 0, [light_manager](Side&, Cpu&, const Rec&) { return light_manager; });
        stub(S, L::fn::kLightManagerAttachWorld, 2);
        stub(S, L::fn::kGcnSetAlphaCompare, 5);
        stub(S, L::fn::kGcnSetZCompLoc, 1);
        stub(S, L::fn::kBlockInMask, 3, [](Side& x, Cpu&, const Rec& r) {
            const u64 h = key(x, r);
            return h % 3 == 0 ? 0u : (h % 3 == 1 ? 1u : static_cast<u32>(h & 0xFFFFFF00u));
        });
        stub(S, L::fn::kRpWorldAddCamera, 2, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
        stub(S, L::fn::kRwCameraBeginUpdate, 1, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
        stub(S, L::fn::kRwCameraEndUpdate, 1, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
        stub(S, L::fn::kRpWorldRender, 1, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
        stub(S, L::fn::kRpWorldRemoveCamera, 2, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
        stub(S, L::fn::kLandManagerGet, 0, [land](Side&, Cpu&, const Rec&) { return land; });
        stub(S, L::fn::kCameraManagerGet, 0, [camera_manager](Side&, Cpu&, const Rec&) { return camera_manager; });
    }
}

template <Mutation M>
Compare suite_layer_states(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_common_stubs(p);
    for (unsigned k = 0; k < 3000; ++k) {
        p.begin_case(5000000 + k);
        const u32 land = p.bump.take(0x1810), mgr = p.bump.take(0x460);
        install_display_stubs(p, land, 0, mgr);
        p.both.w8(land + L::land::kFogActive, static_cast<u8>(p.pick(3) == 0 ? p.pick(256) : p.pick(2)));
        p.both.w8(L::kGcnDriverState + 0x4Du, static_cast<u8>(p.pick(256)));
        const u32 world = p.pick(3) == 0 ? 0u : p.bump.take(0x80);
        if (world) p.both.w32(world + L::world::kFlags, p.rng.next());
        u32 flags = p.pick(2) ? ld::kLayers[p.pick(ld::kLayerCount)].flags : (p.rng.next() & 0xFFFu);
        if (p.pick(8) == 0) flags = p.rng.next();
        p.A.g.call(kLayerStates.entry, {land, flags, world});
        run_native(p, [&](MemPort& port) { ld::layer_states<M>(port, land, flags, world); });
        compare_all(c, p.A, p.B, p.bump, ("layer states case " + std::to_string(k)).c_str());
    }
    return c;
}

template <Mutation M>
Compare suite_layer_draw(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_common_stubs(p);
    for (unsigned k = 0; k < 3000; ++k) {
        p.begin_case(6000000 + k);
        const u32 land = p.bump.take(0x1810), cm = p.bump.take(0x70), mgr = p.bump.take(0x460);
        install_display_stubs(p, land, cm, mgr);
        for (Side* s : {&p.A, &p.B}) stub(*s, L::fn::kLayerStates, 3);
        const u32 camera = p.bump.take(0x20);
        p.both.w32(cm, camera);
        p.both.w32(L::kLandBlockManage, p.pick(12) == 0 ? 0u : p.bump.take(0x10));
        p.both.w8(land + L::land::kDrawColi, static_cast<u8>(p.pick(10) == 0 ? 1 + p.pick(255) : 0));
        for (u32 i = 0; i < 32u; ++i) {
            const u32 slot = land + i * L::land::kSlotStride;
            p.both.w32(slot + L::land::kSlotState, p.pick(3) ? 5u : p.pick(9));
            for (u32 l = 0; l < 15u; ++l)
                p.both.w32(slot + L::land::kSlotLayers + l * L::land::kSlotLayerStride,
                           p.pick(3) ? 0x81500000u + 0x100u * (i * 16u + l) : 0u);
            p.both.w32(slot + L::land::kSlotColiWorld, p.pick(4) ? 0x81600000u + 0x100u * i : 0u);
            p.both.w32(slot + L::land::kSlotBlock, p.pick(80));
        }
        for (u32 l = 0; l < 15u; ++l) {
            const u32 rec = L::kLayerTable + l * L::layer_record::kStride;
            const u32 objects = p.pick(3) ? p.bump.take(0x30) : 0u;
            if (objects) p.both.w32(objects + L::world::kNumClumps, p.pick(3) ? p.pick(20) : p.rng.next());
            p.both.w32(rec + L::layer_record::kObjectWorld, objects);
            p.both.w32(rec + L::layer_record::kFlags, p.pick(2) ? ld::kLayers[l].flags : p.rng.next());
        }
        const u32 task = p.bump.take(0x38);
        s32 layer = static_cast<s32>(p.pick(15));
        if (p.pick(10) == 0) layer |= 0x200;
        p.both.w32(task + L::task::kLayer, static_cast<u32>(layer));
        if (p.pick(2)) {
            p.A.g.call(kDrawLayer.entry, {land, camera, static_cast<u32>(layer)});
            run_native(p, [&](MemPort& port) { ld::land_draw_layer<M>(port, land, camera, layer); });
        } else {
            if (layer & 0x200) layer &= ~0x200, p.both.w32(task + L::task::kLayer, static_cast<u32>(layer));
            p.A.g.call(kDispExec.entry, {task});
            run_native(p, [&](MemPort& port) { ld::land_disp_exec<M>(port, task); });
        }
        compare_all(c, p.A, p.B, p.bump, ("layer draw case " + std::to_string(k)).c_str());
    }
    return c;
}

Compare suite_camera_render(const char* dol, bool verbose) {
    Compare c{verbose};
    // one copy pair per variant: the exec variant stubs 0x801D0554, which the states variant runs as the original
    for (u32 which = 0; which < 3u; ++which) {
        Pair p(dol);
        install_common_stubs(p);
        for (unsigned k = 0; k < 400; ++k) {
            p.begin_case(7000000 + 1000 * which + k);
            const u32 land = p.bump.take(0x1810), cm = p.bump.take(0x70), mgr = p.bump.take(0x460);
            install_display_stubs(p, land, cm, mgr);
            if (which == 0)
                for (Side* s : {&p.A, &p.B}) stub(*s, L::fn::kCameraRenderStates, 1);
            if (which == 2)
                for (Side* s : {&p.A, &p.B}) stub(*s, L::fn::kLayerStates, 3);
            p.both.w32(cm, p.bump.take(0x20));
            const u32 light_world = p.pick(3) ? p.bump.take(0x40) : 0u;
            if (light_world) p.both.w32(light_world + L::world::kFlags, p.rng.next());
            p.both.w32(mgr + L::lightmgr::kWorld, light_world);
            const u32 task = p.bump.take(0x40);
            p.both.w32(task + L::task::kLayer, p.rng.next() & 0xFFFu);
            if (which == 0) p.A.g.call(kCamRender.entry, {task});
            if (which == 1) p.A.g.call(kCamRenderClose.entry, {task});
            if (which == 2) p.A.g.call(kCamRenderStates.entry, {task});
            run_native(p, [&](MemPort& port) {
                if (which == 0) ld::camera_render_exec(port, task);
                if (which == 1) ld::camera_render_close_exec(port);
                if (which == 2) ld::camera_render_states(port, task);
            });
            compare_all(c, p.A, p.B, p.bump, ("camera render case " + std::to_string(k)).c_str());
        }
    }
    return c;
}

void install_material_stubs(Pair& p) {
    for (Side* s : {&p.A, &p.B}) {
        Side& S = *s;
        stub(S, L::fn::kMatFXGetEffects, 1, [](Side& x, Cpu&, const Rec& r) {
            const u64 h = key(x, r);
            return h % 5 < 3 ? 2u : static_cast<u32>(h % 5);
        });
        stub(S, L::fn::kMatFXGetEnvCoefficient, 1, [](Side& x, Cpu& c, const Rec& r) {
            const u64 h = key(x, r);
            float v;
            switch (h % 12) {
                case 0: v = std::bit_cast<float>(0x7FC00000u | static_cast<u32>(h >> 40)); break;
                case 1: v = -static_cast<float>((h >> 20) & 0xFFFF) / 1000.0f; break;
                case 2: v = static_cast<float>((h >> 20) & 0xFFFF) / 100.0f; break;
                case 3: v = INFINITY; break;
                default: v = static_cast<float>((h >> 20) & 0xFFFFFF) / static_cast<float>(0x800000); break;
            }
            const double d = v;
            c.fpr[1].bits[0] = c.fpr[1].bits[1] = std::bit_cast<u64>(d);
            return r.a[0];
        });
        stub(S, L::fn::kMatFXSetEnvCoefficient, 1, [](Side&, Cpu&, const Rec& r) { return r.a[0]; }, true);
        stub(S, L::fn::kRpClumpForAllAtomics, 3, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
        stub(S, L::fn::kRpGeometryForAllMaterials, 3, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
        stub(S, L::fn::kRpMaterialSetTexture, 2, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
    }
}

template <Mutation M>
Compare suite_env_map(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_common_stubs(p);
    install_material_stubs(p);
    for (unsigned k = 0; k < 3000; ++k) {
        p.begin_case(8000000 + k);
        p.both.wf(L::kEnvMapScale, p.uniform(-1.0f, 2.0f));
        const u32 which = p.pick(4);
        if (which == 0) {
            const u32 world = p.pick(10) == 0 ? 0u : p.bump.take(0x40);
            if (world) {
                const s32 count = p.pick(10) == 0 ? -static_cast<s32>(p.pick(3)) : static_cast<s32>(p.pick(9));
                const u32 list = p.bump.take(4u * 9u);
                for (u32 i = 0; i < 9u; ++i) p.both.w32(list + 4u * i, p.pick(12) == 0 ? 0u : 0x81500000u + 0x40u * i);
                p.both.w32(world + L::world::kMaterials, list);
                p.both.w32(world + L::world::kNumMaterials, static_cast<u32>(count));
            }
            p.A.g.call(kLandEnv.entry, {world});
            run_native(p, [&](MemPort& port) { ld::land_env_map_scale<M>(port, world); });
        } else if (which == 1) {
            const u32 material = 0x81500000u + 0x40u * p.pick(64);
            p.A.g.call(kMaterialEnv.entry, {material});
            const u32 a = p.A.g.r3();
            u32 b = 0;
            run_native(p, [&](MemPort& port) { b = ld::material_env_map_scale<M>(port, material); });
            if (a != b) c.fail("material env result case " + std::to_string(k));
        } else if (which == 2) {
            const u32 clump = p.pick(5) == 0 ? 0u : p.bump.take(0x20);
            p.A.g.call(kClumpEnv.entry, {clump});
            run_native(p, [&](MemPort& port) { ld::clump_env_map_scale(port, clump); });
        } else {
            const u32 atomic = p.bump.take(0x70);
            p.both.w32(atomic + L::atomic::kGeometry, p.pick(4) == 0 ? 0u : p.bump.take(0x20));
            p.A.g.call(kAtomicEnv.entry, {atomic});
            const u32 a = p.A.g.r3();
            u32 b = 0;
            run_native(p, [&](MemPort& port) { b = ld::atomic_env_map_scale(port, atomic); });
            if (a != b) c.fail("atomic env result case " + std::to_string(k));
        }
        compare_all(c, p.A, p.B, p.bump, ("env map case " + std::to_string(k)).c_str());
    }
    return c;
}

template <Mutation M>
Compare suite_texture_change(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_common_stubs(p);
    install_material_stubs(p);
    for (unsigned k = 0; k < 4000; ++k) {
        p.begin_case(9000000 + k);
        const auto clock = [&p]() {
            switch (p.pick(12)) {
                case 0: return -1.0f;
                case 1: return -p.uniform(0.0f, 100000.0f);
                case 2: return p.real(-10, 40);
                case 3: return 0.0f;
                default: return p.uniform(0.0f, 200000.0f);
            }
        };
        p.both.wf(L::kCutsceneTextureClock, p.pick(3) ? -1.0f : clock());
        const u32 set = p.bump.take(0x2C8);
        const u32 count = p.pick(6);
        p.both.w32(set + L::texchange::kCount, p.pick(15) == 0 ? p.rng.next() % 3u : count);
        p.both.wf(set + L::texchange::kClock, clock());
        for (u32 i = 0; i < 6u; ++i) {
            const u32 entry = set + L::texchange::kEntries + i * L::texchange::kEntryStride;
            const u32 keys = p.pick(6);
            const u32 adb = p.bump.take(0x4Cu + 8u * keys);
            s32 period;
            switch (p.pick(10)) {
                case 0: period = 0; break;
                case 1: period = -static_cast<s32>(p.pick(100)); break;
                case 2: period = static_cast<s32>(p.rng.next()); break;
                default: period = 1 + static_cast<s32>(p.pick(128)); break;
            }
            p.both.w32(adb + L::texchange::kAdbPeriod, static_cast<u32>(period));
            p.both.w32(adb + L::texchange::kAdbKeyCount, p.pick(12) == 0 ? static_cast<u32>(-1) : keys);
            u32 start = p.pick(3) ? 0u : p.pick(10);
            for (u32 j = 0; j < keys; ++j) {
                p.both.w32(adb + L::texchange::kAdbKeys + 8u * j, p.pick(10) == 0 ? p.rng.next() : start);
                p.both.w32(adb + L::texchange::kAdbKeys + 8u * j + 4u, j);
                start += p.pick(20);
            }
            const u32 frames = p.bump.take(4u * 8u);
            for (u32 j = 0; j < 8u; ++j) p.both.w32(frames + 4u * j, 0x81700000u + 0x100u * j);
            p.both.w32(entry + L::texchange::kEntryAdb, adb);
            p.both.w32(entry + L::texchange::kEntryMaterial, 0x81500000u + 0x40u * i);
            p.both.w32(entry + L::texchange::kEntryFrames, frames);
            p.both.w32(entry + L::texchange::kEntryCurrent, p.pick(3) ? static_cast<u32>(-1) : p.pick(6));
        }
        const u32 which = p.pick(3);
        if (which == 0) {
            const u32 entry = set + L::texchange::kEntries + p.pick(6) * L::texchange::kEntryStride;
            p.A.g.call(kFrameAt.entry, {set, entry});
            const u32 a = p.A.g.r3();
            s32 b = 0;
            run_native(p, [&](MemPort& port) { b = ld::texture_change_frame_at<M>(port, set, entry); });
            if (a != static_cast<u32>(b)) c.fail("frame at case " + std::to_string(k));
        } else if (which == 1) {
            const s32 index = static_cast<s32>(p.pick(6));
            p.A.g.call(kApplyEntry.entry, {set, static_cast<u32>(index)});
            run_native(p, [&](MemPort& port) { ld::texture_change_apply<M>(port, set, index); });
        } else {
            const float dt = p.pick(8) == 0 ? p.real(-20, 10) : p.uniform(0.0f, 0.05f);
            p.A.g.call(kTexExec.entry, {set}, {static_cast<double>(dt)});
            run_native(p, [&](MemPort& port) { ld::texture_change_exec<M>(port, set, dt); });
        }
        compare_all(c, p.A, p.B, p.bump, ("texture change case " + std::to_string(k)).c_str());
    }
    return c;
}

// ---- host band ------------------------------------------------------------------------------------------------------------

u64 digest(Side& s, u32 from, u32 to) {
    std::vector<u8> b(to - from);
    s.m().peek_block(from, b.data(), b.size());
    u64 h = 0x1234;
    for (u8 v : b) h = mix(h ^ v);
    return h;
}

struct SideReader {
    Side& s;
    u8 r8(u32 a) { return s.m().read8(a); }
    u16 r16(u32 a) { return s.m().read16(a); }
    u32 r32(u32 a) { return s.m().read32(a); }
    float rf(u32 a) { return std::bit_cast<float>(r32(a)); }
};

/// A realistic camera: frame LTM orthonormal, view window of a common aspect, near 1, a far plane, synced by the
/// ORIGINAL CameraSync (planes, corners, box) on both copies.
u32 make_synced_camera(Pair& p, float far_clip) {
    const u32 cam = p.bump.take(kCameraBytes);
    const u32 frame = make_frame(p, false);
    p.both.w32(frame + L::frame::kLtm + 0xCu, 3u);
    // re-orthonormalise (make_frame may scale): rebuild from yaw / pitch only
    const float yaw = p.uniform(-3.2f, 3.2f), pitch = p.uniform(-0.6f, 0.6f);
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    const float right[3] = {cy, 0, -sy}, up[3] = {sy * sp, cp, cy * sp}, at[3] = {sy * cp, -sp, cy * cp};
    for (u32 a = 0; a < 3u; ++a) {
        p.both.wf(frame + L::frame::kLtm + 4u * a, right[a]);
        p.both.wf(frame + L::frame::kLtm + 0x10u + 4u * a, up[a]);
        p.both.wf(frame + L::frame::kLtm + 0x20u + 4u * a, at[a]);
    }
    p.both.w32(cam + L::camera::kFrame, frame);
    p.both.w32(cam + L::camera::kProjection, 1u);
    const float aspects[] = {4.0f / 3.0f, 16.0f / 9.0f, 21.0f / 9.0f};
    const float h = p.uniform(0.35f, 0.7f);
    p.both.wf(cam + L::camera::kViewWindow, h * aspects[p.pick(3)]);
    p.both.wf(cam + L::camera::kViewWindow + 4u, h);
    p.both.wf(cam + L::camera::kNear, 1.0f);
    p.both.wf(cam + L::camera::kFar, far_clip);
    // the original perspective frustum build (corners, planes) and the corners' box - CameraSync 0x804862DC without
    // the view matrix, which nothing here reads
    for (Side* s : {&p.A, &p.B}) {
        s->g.call(kFrustumBuild.entry, {cam});
        s->g.call(kBBoxCalculate.entry, {cam + L::camera::kBBoxSup, cam + L::camera::kCorners, 8u});
    }
    const u32 ext = cam + kExtOffset;
    p.both.w32(ext + L::camext::kOrigBegin, fake(kOrigBegin));
    p.both.w32(ext + L::camext::kOrigEnd, fake(kOrigEnd));
    p.both.w32(ext + L::camext::kOrigSync, fake(kOrigSync));
    return cam;
}

Compare suite_host_band(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_common_stubs(p);
    u64 band_sectors = 0, band_atomics = 0, listed_total = 0;
    for (unsigned k = 0; k < 1500; ++k) {
        p.begin_case(10000000 + k);
        const bool realistic = k % 2 == 0;
        const WorldShape w = make_world(p, 3 + static_cast<int>(p.pick(7)));
        tie_atomics(p, w);
        const u32 cam = realistic ? make_synced_camera(p, p.uniform(800.0f, 4000.0f)) : make_camera(p, true);
        p.both.w32(cam + kExtOffset + L::camext::kWorld, w.world);
        // the guest walk (original) on A
        p.A.g.call(kWorldSync.entry, {w.world, cam});
        SideReader reader{p.A};
        ld::host::ReadOnly<SideReader> ro(reader);
        const u64 before = digest(p.A, kData, p.bump.next) ^ digest(p.A, kHeap, kHeap + kHeapCompare);
        // 1. alignment: the host walk with the guest frustum lists exactly what the original listed
        const std::vector<u32> listed = ld::host::guest_listed(ro, cam);
        std::vector<u32> host;
        ld::host::walk(ro, w.world, ld::host::guest_frustum(ro, cam), [&](u32 s) { host.push_back(s); });
        if (host != listed) c.fail("host walk != original walk, case " + std::to_string(k));
        listed_total += listed.size();
        // 2. host world spheres equal the original's (computed before the original touches them on B)
        for (u32 leaf : w.leaves) {
            const u32 head = leaf + L::sector::kAtomicTies;
            for (u32 t = reader.r32(head); t != head; t = reader.r32(t + L::tie::kNext)) {
                const u32 atomic = reader.r32(t + L::tie::kAtomic);
                SideReader rb{p.B};
                ld::host::ReadOnly<SideReader> rob(rb);
                const std::array<float, 4> hs = ld::host::world_sphere(rob, atomic);
                p.B.g.call(kSphere.entry, {atomic});
                const u32 s = p.B.g.r3();
                for (u32 i = 0; i < 4u; ++i)
                    if (std::bit_cast<u32>(hs[i]) != p.B.m().read32(s + 4u * i))
                        c.fail("host sphere != original sphere, case " + std::to_string(k));
            }
        }
        // 3. the band of a farther render distance
        const float guest_far = reader.rf(cam + L::camera::kFar);
        const ld::host::Band same = ld::host::band(ro, w.world, cam, guest_far);
        if (!same.sectors.empty() || !same.atomics.empty()) c.fail("band at the guest far is not empty, case " + std::to_string(k));
        if (realistic) {
            const float far4 = ld::host::render_far(guest_far, guest_far * 4.0f);
            const ld::host::Band b = ld::host::band(ro, w.world, cam, far4);
            const std::set<u32> listed_set(listed.begin(), listed.end());
            for (u32 s : b.sectors)
                if (listed_set.count(s)) c.fail("band holds a listed sector, case " + std::to_string(k));
            std::vector<u32> wide;
            ld::host::walk(ro, w.world, ld::host::host_frustum(ro, cam, far4), [&](u32 s) { wide.push_back(s); });
            const std::set<u32> wide_set(wide.begin(), wide.end());
            for (u32 s : listed)
                if (!wide_set.count(s)) c.fail("the farther frustum drops a listed sector, case " + std::to_string(k));
            if (wide.size() != listed.size() + b.sectors.size()) c.fail("band != wide - listed, case " + std::to_string(k));
            band_sectors += b.sectors.size();
            band_atomics += b.atomics.size();
        }
        const u64 after = digest(p.A, kData, p.bump.next) ^ digest(p.A, kHeap, kHeap + kHeapCompare);
        if (before != after) c.fail("host functions changed guest memory, case " + std::to_string(k));
    }
    if (verbose)
        std::printf("    host band: %llu listed sectors, %llu band sectors, %llu band atomics over the realistic cases\n",
                    static_cast<unsigned long long>(listed_total), static_cast<unsigned long long>(band_sectors),
                    static_cast<unsigned long long>(band_atomics));
    if (band_sectors == 0) c.fail("the far band never held a sector (the test does not exercise it)");
    return c;
}

// The running game's port compiles with every function (instantiated here; run by the installed owners, not here: a
// nested guest_call does not see this harness's stubs).
[[maybe_unused]] const void* const kCpuPortInstances[] = {
    reinterpret_cast<const void*>(&ld::world_sync_camera<Mutation::None, ld::CpuPort>),
    reinterpret_cast<const void*>(&ld::world_camera_sync<Mutation::None, ld::CpuPort>),
    reinterpret_cast<const void*>(&ld::world_render<Mutation::None, ld::CpuPort>),
    reinterpret_cast<const void*>(&ld::land_draw_layer<Mutation::None, ld::CpuPort>),
    reinterpret_cast<const void*>(&ld::land_disp_exec<Mutation::None, ld::CpuPort>),
    reinterpret_cast<const void*>(&ld::land_env_map_scale<Mutation::None, ld::CpuPort>),
    reinterpret_cast<const void*>(&ld::texture_change_exec<Mutation::None, ld::CpuPort>),
    reinterpret_cast<const void*>(&ld::camera_set_far<Mutation::None, ld::CpuPort>),
};

// ---- the installed owners, faithful to the guest stack (landdisp/install.h owner::) --------------------------------------
// The owners' bodies against the originals with everything a call leaves behind: the recorded calls, every byte of the
// case's objects, engine, heap and globals, AND the stack below the caller's r1 (pre-filled with the same random bytes
// on both sides, so a word one side does not write shows), r1, LR and r13..r31 after the return. Every outside function
// is an HLE stub here (installed on both copies), so that the native side's guest_bl and the original's own calls reach
// the same stubs; the caller's non-volatile registers r14..r31 are random and the same on both sides.

constexpr u32 kStackCompare = 0x3000u;

struct Regs {
    std::array<u32, 32> gpr{};
};

Regs random_regs(Pair& p) {
    Regs r;
    for (u32 i = 14; i < 32; ++i) r.gpr[i] = p.rng.next();
    return r;
}

void prepare_cpu(Side& s, const Regs& r, u32 entry) {
    Cpu& c = s.g.cpu();
    c.reset();
    c.set_msr(c.msr() | kMsrFP);
    for (unsigned i = 0; i < 8; ++i) c.spr[SPR_GQR0 + i] = 0;
    for (u32 i = 0; i < 32; ++i) c.gpr[i] = r.gpr[i];
    c.gpr[1] = kStack;
    c.gpr[2] = kR2;
    c.gpr[13] = kR13;
    c.lr = kReturn;
    c.pc = entry;
    c.npc = entry + 4u;
}

void run_original_at(Side& s, const Regs& r, u32 entry) {
    prepare_cpu(s, r, entry);
    Cpu& c = s.g.cpu();
    u64 steps = 0;
    while (c.pc != kReturn && !c.stopped() && steps < 50'000'000u) {
        c.run_steps(1);
        ++steps;
    }
    require(!c.stopped() && c.pc == kReturn && c.gpr[1] == kStack, "original did not return cleanly");
}

template <class F>
void run_owner_at(Side& s, const Regs& r, u32 entry, F&& body) {
    prepare_cpu(s, r, entry);
    Cpu& c = s.g.cpu();
    require(body(c), "owner declined");
    require(!c.stopped(), "owner stopped the machine");
    c.pc = c.lr;
}

void hle_stub(Side& S, u32 fn, unsigned n, Answer answer = {}, bool with_f1 = false) {
    S.g.cpu().install_hle(
        fn,
        [&S, fn, n, answer, with_f1](Cpu& c) {
            Rec r;
            r.fn = fn;
            r.n = n;
            for (unsigned i = 0; i < n; ++i) r.a[i] = c.gpr[3 + i];
            if (with_f1) r.f = std::bit_cast<u32>(static_cast<float>(std::bit_cast<double>(c.fpr[1].bits[0])));
            const u32 result = answer ? answer(S, c, r) : 0u;
            S.log.push_back(r);
            c.gpr[3] = result;
            return true;
        },
        "landdisp test stub");
}

void install_faithful_stubs(Pair& p) {
    for (Side* s : {&p.A, &p.B}) {
        Side& S = *s;
        hle_stub(S, L::fn::kFrameSyncHierarchyLTM, 1);
        hle_stub(S, L::fn::kRwError, 2, [](Side& x, Cpu&, const Rec& r) { return static_cast<u32>(key(x, r)) | 0x80000000u; });
        S.g.cpu().install_hle(
            L::fn::kRwErrorSet,
            [&S](Cpu& c) {
                Rec r;
                r.fn = L::fn::kRwErrorSet;
                r.n = 2;
                r.a[0] = S.m().read32(c.gpr[3]);
                r.a[1] = S.m().read32(c.gpr[3] + 4u);
                S.log.push_back(r);
                c.gpr[3] = 1u;
                return true;
            },
            "landdisp test RwErrorSet");
        hle_stub(S, fake(kOrigBegin), 1, [](Side& x, Cpu&, const Rec& r) { return key(x, r) % 5 ? r.a[0] : 0u; });
        hle_stub(S, fake(kOrigEnd), 1, [](Side& x, Cpu&, const Rec& r) { return key(x, r) % 5 ? r.a[0] : 0u; });
        hle_stub(S, fake(kOrigSync), 1, [](Side& x, Cpu&, const Rec& r) { return key(x, r) % 6 ? r.a[0] : 0u; });
        hle_stub(S, fake(kDeviceHint), 3);
        hle_stub(S, fake(kSectorCB), 2, [](Side& x, Cpu&, const Rec& r) { return key(x, r) % 7 ? r.a[0] : 0u; });
        for (unsigned k : {kRenderCB0, kRenderCB1, kRenderCB2})
            hle_stub(S, fake(k), 1, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
        hle_stub(S, fake(kStateSet), 2, [](Side&, Cpu&, const Rec&) { return 1u; });
        // RwMalloc / RwRealloc as the harness's stubs answer them (failures scripted per case)
        Guest& g = S.g;
        S.g.cpu().install_hle(
            kMallocStub,
            [&g](Cpu& c) {
                const u32 size = c.gpr[3], hint = c.gpr[4];
                g.mallocs.push_back({size, hint});
                c.gpr[3] = static_cast<int>(g.mallocs.size()) - 1 != g.fail_call ? g.heap_alloc(size) : 0u;
                return true;
            },
            "landdisp test malloc");
        S.g.cpu().install_hle(
            kReallocStub,
            [&g](Cpu& c) {
                const u32 old = c.gpr[3], size = c.gpr[4], hint = c.gpr[5];
                g.reallocs.push_back({size, hint});
                if (static_cast<int>(g.reallocs.size()) - 1 == g.fail_realloc) {
                    c.gpr[3] = 0;
                    return true;
                }
                const u32 fresh = g.heap_alloc(size);
                // the harness copies min(old block, size) bytes and frees the old block; its sizes are its own: copy
                // `size` bytes as far as the old block reaches by reading both (same on both sides)
                std::vector<u8> bytes(size);
                g.memory().peek_block(old, bytes.data(), bytes.size());
                g.memory().write_block(fresh, bytes.data(), bytes.size());
                g.heap_free(old);
                c.gpr[3] = fresh;
                return true;
            },
            "landdisp test realloc");
        // display / land stubs
        hle_stub(S, L::fn::kLightManagerAttachWorld, 2);
        hle_stub(S, L::fn::kGcnSetAlphaCompare, 5);
        hle_stub(S, L::fn::kGcnSetZCompLoc, 1);
        hle_stub(S, L::fn::kBlockInMask, 3, [](Side& x, Cpu&, const Rec& r) {
            const u64 h = key(x, r);
            return h % 3 == 0 ? 0u : (h % 3 == 1 ? 1u : static_cast<u32>(h & 0xFFFFFF00u));
        });
        hle_stub(S, L::fn::kRwCameraBeginUpdate, 1, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
        hle_stub(S, L::fn::kRwCameraEndUpdate, 1, [](Side&, Cpu&, const Rec& r) { return r.a[0]; });
    }
}

// The getters' answers for the current case (HLE stubs are installed once per copy; a second install would add a
// second entry, not replace the first).
u32 g_case_land = 0, g_case_cameras = 0, g_case_lights = 0;

void install_faithful_getters(Pair& p) {
    for (Side* s : {&p.A, &p.B}) {
        hle_stub(*s, L::fn::kLightManagerGet, 0, [](Side&, Cpu&, const Rec&) { return g_case_lights; });
        hle_stub(*s, L::fn::kLandManagerGet, 0, [](Side&, Cpu&, const Rec&) { return g_case_land; });
        hle_stub(*s, L::fn::kCameraManagerGet, 0, [](Side&, Cpu&, const Rec&) { return g_case_cameras; });
    }
}

void set_case_getters(u32 land, u32 camera_manager, u32 light_manager) {
    g_case_land = land;
    g_case_cameras = camera_manager;
    g_case_lights = light_manager;
}

void fill_stack(Pair& p) {
    std::vector<u8> bytes(kStackCompare + 0x40u);
    for (u8& b : bytes) b = static_cast<u8>(p.rng.next());
    p.A.m().write_block(kStack - kStackCompare, bytes.data(), bytes.size());
    p.B.m().write_block(kStack - kStackCompare, bytes.data(), bytes.size());
}

void compare_faithful(Compare& c, Pair& p, const char* what) {
    compare_all(c, p.A, p.B, p.bump, what);
    compare_range(c, p.A, p.B, kStack - kStackCompare, kStack + 0x40u, (std::string(what) + " [stack]").c_str());
    Cpu& a = p.A.g.cpu();
    Cpu& b = p.B.g.cpu();
    if (a.lr != b.lr) c.fail(std::string(what) + ": LR " + hex(a.lr) + " vs " + hex(b.lr));
    for (u32 i : {1u, 2u})
        if (a.gpr[i] != b.gpr[i]) c.fail(std::string(what) + ": r" + std::to_string(i));
    for (u32 i = 13; i < 32; ++i)
        if (a.gpr[i] != b.gpr[i]) c.fail(std::string(what) + ": r" + std::to_string(i) + " " + hex(a.gpr[i]) + " vs " + hex(b.gpr[i]));
}

Compare suite_owner_sync(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_faithful_stubs(p);
    for (unsigned k = 0; k < 1500; ++k) {
        p.begin_case(20000000 + k);
        const WorldShape w = make_world(p, 2 + static_cast<int>(p.pick(9)));
        const u32 cam = make_camera(p, true);
        p.both.w32(cam + kExtOffset + L::camext::kWorld, p.pick(8) == 0 ? 0u : w.world);
        const int fail_kind = static_cast<int>(p.pick(8));
        for (Side* s : {&p.A, &p.B}) {
            s->g.fail_call = fail_kind == 0 ? 0 : -1;
            s->g.fail_realloc = fail_kind == 1 ? 0 : (fail_kind == 2 ? 1 : -1);
        }
        fill_stack(p);
        Regs r = random_regs(p);
        r.gpr[3] = cam;
        run_original_at(p.A, r, 0x80461BF4u);
        run_owner_at(p.B, r, 0x80461BF4u, [](Cpu& cpu) { return ld::owner::sync(cpu); });
        if (p.A.g.cpu().gpr[3] != p.B.g.cpu().gpr[3]) c.fail("owner sync result case " + std::to_string(k));
        compare_faithful(c, p, ("owner sync case " + std::to_string(k)).c_str());
    }
    return c;
}

Compare suite_owner_recipe(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_faithful_stubs(p);
    install_faithful_getters(p);
    ld::owner::set_sink(nullptr);
    for (unsigned k = 0; k < 2000; ++k) {
        p.begin_case(21000000 + k);
        const u32 land = p.bump.take(0x1810), mgr = p.bump.take(0x460);
        set_case_getters(land, 0, mgr);
        p.both.w8(land + L::land::kFogActive, static_cast<u8>(p.pick(3) == 0 ? p.pick(256) : p.pick(2)));
        p.both.w8(L::kGcnDriverState + 0x4Du, static_cast<u8>(p.pick(256)));
        const u32 world = p.pick(3) == 0 ? 0u : p.bump.take(0x80);
        if (world) p.both.w32(world + L::world::kFlags, p.rng.next());
        u32 flags = p.pick(2) ? ld::kLayers[p.pick(ld::kLayerCount)].flags : (p.rng.next() & 0xFFFu);
        fill_stack(p);
        Regs r = random_regs(p);
        r.gpr[3] = land, r.gpr[4] = flags, r.gpr[5] = world;
        run_original_at(p.A, r, 0x80046D80u);
        run_owner_at(p.B, r, 0x80046D80u, [](Cpu& cpu) { return ld::owner::recipe_entry(cpu); });
        compare_faithful(c, p, ("owner recipe case " + std::to_string(k)).c_str());
    }
    return c;
}

Compare suite_owner_exec(const char* dol, bool verbose) {
    Compare c{verbose};
    Pair p(dol);
    install_faithful_stubs(p);
    install_faithful_getters(p);
    ld::owner::set_sink(nullptr);
    for (unsigned k = 0; k < 1500; ++k) {
        p.begin_case(22000000 + k);
        const u32 land = p.bump.take(0x1810), cm = p.bump.take(0x70), mgr = p.bump.take(0x460);
        set_case_getters(land, cm, mgr);
        // a world with ties; the camera's sector list (BeginUpdate is a stub here: no walk) a subset of its leaves
        const WorldShape w = make_world(p, 2 + static_cast<int>(p.pick(6)));
        tie_atomics(p, w);
        const u32 cam = make_camera(p, true);
        p.both.w32(cm, cam);
        {
            const u32 ext = cam + kExtOffset;
            const u32 n = static_cast<u32>(std::min<std::size_t>(w.leaves.size(), 40u));
            const u32 a = p.A.g.heap_alloc(4u * 40u), b = p.B.g.heap_alloc(4u * 40u);
            require(a == b, "heaps in step");
            u32 count = 0;
            for (u32 i = 0; i < n; ++i)
                if (p.pick(3)) p.both.w32(a + 4u * count++, w.leaves[i]);
            p.both.w32(ext + L::camext::kSectors, a);
            p.both.w32(ext + L::camext::kCapacity, 40u);
            p.both.w32(ext + L::camext::kCount, count);
        }
        p.both.w32(kEngine + L::globals::kCurCamera, cam);
        p.both.w32(kEngine + L::globals::kCurWorld, w.world);
        p.both.w16(kEngine + L::globals::kRenderFrame, static_cast<u16>(p.rng.next()));
        // a few world structures sharing the sector callback; slots point at them
        u32 worlds[3];
        for (u32& wd : worlds) {
            wd = p.bump.take(0x80);
            p.both.w32(wd + L::world::kSectorRenderCallBack, fake(kSectorCB));
            p.both.w32(wd + L::world::kFlags, p.rng.next());
            p.both.w32(wd + L::world::kNumClumps, p.pick(3) ? 1u + p.pick(5) : 0u);
        }
        p.both.w32(L::kLandBlockManage, p.pick(12) == 0 ? 0u : p.bump.take(0x10));
        p.both.w8(land + L::land::kDrawColi, static_cast<u8>(p.pick(12) == 0 ? 1 : 0));
        p.both.w8(land + L::land::kFogActive, static_cast<u8>(p.pick(2)));
        for (u32 i = 0; i < 32u; ++i) {
            const u32 slot = land + i * L::land::kSlotStride;
            p.both.w32(slot + L::land::kSlotState, p.pick(4) == 0 ? 5u : p.pick(9));
            for (u32 l = 0; l < 15u; ++l)
                p.both.w32(slot + L::land::kSlotLayers + l * L::land::kSlotLayerStride, p.pick(3) ? worlds[p.pick(3)] : 0u);
            p.both.w32(slot + L::land::kSlotColiWorld, p.pick(4) ? worlds[p.pick(3)] : 0u);
            p.both.w32(slot + L::land::kSlotBlock, p.pick(80));
        }
        for (u32 l = 0; l < 15u; ++l) {
            const u32 rec = L::kLayerTable + l * L::layer_record::kStride;
            p.both.w32(rec + L::layer_record::kObjectWorld, p.pick(3) ? worlds[p.pick(3)] : 0u);
            p.both.w32(rec + L::layer_record::kFlags, p.pick(3) ? ld::kLayers[l].flags : (p.rng.next() & 0xFFFu));
        }
        const u32 task = p.bump.take(0x38);
        u32 layer = p.pick(15);
        if (p.pick(10) == 0) layer |= 0x200u;
        p.both.w32(task + L::task::kLayer, layer);
        fill_stack(p);
        Regs r = random_regs(p);
        r.gpr[3] = task;
        run_original_at(p.A, r, 0x8004620Cu);
        run_owner_at(p.B, r, 0x8004620Cu, [](Cpu& cpu) { return ld::owner::exec(cpu); });
        compare_faithful(c, p, ("owner exec case " + std::to_string(k)).c_str());
    }
    return c;
}

// ---- driver -----------------------------------------------------------------------------------------------------------------

struct Suite {
    const char* name;
    std::function<Compare(const char*, bool)> run;
};

template <Mutation M>
std::vector<Suite> suites_for() {
    return {{"frustum test sphere 0x80486718", suite_test_sphere<M>},
            {"world sync 0x804626A8", suite_world_sync<M>},
            {"atomic world sphere 0x80457720", suite_sphere<M>},
            {"world pass (0x80463180 0x80461B6C 0x80461BF4 0x80460FAC 0x804603E0 0x80460318 0x80461BB8 0x804631D4 0x80463538)",
             suite_world_pass<M>},
            {"camera setters 0x8048665C 0x804865A0 0x804869A0", suite_setters<M>},
            {"layer states 0x80046D80", suite_layer_states<M>},
            {"layer draw 0x800471BC / exec 0x8004620C", suite_layer_draw<M>},
            {"env map 0x80038148 0x80038184 0x800390A0 0x80039058 0x804616BC", suite_env_map<M>},
            {"texture change 0x8004F0FC 0x8004F1C4 0x8004F3C4", suite_texture_change<M>}};
}

template <Mutation M>
bool negative(const char* dol, Compare (*suite)(const char*, bool), const char* what) {
    const Compare c = suite(dol, false);
    std::printf("  negative control %-28s %s (%llu mismatches)\n", what, c.mismatches ? "detected" : "NOT DETECTED",
                static_cast<unsigned long long>(c.mismatches));
    return c.mismatches != 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "usage: landdisp_tests main.dol");
        const char* dol = argv[1];
        bool ok = true;
        for (const Suite& s : suites_for<Mutation::None>()) {
            const Compare c = s.run(dol, true);
            std::printf("%-6s %s\n", c.mismatches ? "FAIL" : "ok", s.name);
            if (c.mismatches) std::printf("    first: %s\n", c.first.c_str());
            ok = ok && c.mismatches == 0;
        }
        {
            const Compare c = suite_camera_render(dol, true);
            std::printf("%-6s %s\n", c.mismatches ? "FAIL" : "ok", "camera render 0x801D04D4 0x801D0418 0x801D0554");
            if (c.mismatches) std::printf("    first: %s\n", c.first.c_str());
            ok = ok && c.mismatches == 0;
        }
        {
            const Compare c = suite_host_band(dol, true);
            std::printf("%-6s %s\n", c.mismatches ? "FAIL" : "ok", "host band (read-only walk, spheres, far band)");
            if (c.mismatches) std::printf("    first: %s\n", c.first.c_str());
            ok = ok && c.mismatches == 0;
        }
        for (const auto& [name, suite] : std::initializer_list<std::pair<const char*, Compare (*)(const char*, bool)>>{
                 {"owner 0x80461BF4 sync + walk (stack, registers)", suite_owner_sync},
                 {"owner 0x80046D80 recipe (stack, registers)", suite_owner_recipe},
                 {"owner 0x8004620C exec, whole layer (stack, registers)", suite_owner_exec}}) {
            const Compare c = suite(dol, true);
            std::printf("%-6s %s\n", c.mismatches ? "FAIL" : "ok", name);
            if (c.mismatches) std::printf("    first: %s\n", c.first.c_str());
            ok = ok && c.mismatches == 0;
        }
        std::printf("negative controls (each must be detected):\n");
        bool nc = true;
        nc &= negative<Mutation::TestSphereOutsideInclusive>(dol, suite_test_sphere<Mutation::TestSphereOutsideInclusive>, "TestSphereOutsideInclusive");
        nc &= negative<Mutation::TestSphereUnfused>(dol, suite_test_sphere<Mutation::TestSphereUnfused>, "TestSphereUnfused");
        nc &= negative<Mutation::WalkFloatCompare>(dol, suite_world_sync<Mutation::WalkFloatCompare>, "WalkFloatCompare");
        nc &= negative<Mutation::WalkGrowBy49>(dol, suite_world_sync<Mutation::WalkGrowBy49>, "WalkGrowBy49");
        nc &= negative<Mutation::WalkOrderInverted>(dol, suite_world_sync<Mutation::WalkOrderInverted>, "WalkOrderInverted");
        nc &= negative<Mutation::SphereBlendUnfused>(dol, suite_sphere<Mutation::SphereBlendUnfused>, "SphereBlendUnfused");
        nc &= negative<Mutation::SphereIgnoreOrthonormal>(dol, suite_sphere<Mutation::SphereIgnoreOrthonormal>, "SphereIgnoreOrthonormal");
        nc &= negative<Mutation::LoopStampVisibleOnly>(dol, suite_world_pass<Mutation::LoopStampVisibleOnly>, "LoopStampVisibleOnly");
        nc &= negative<Mutation::BeginNoRenderFrame>(dol, suite_world_pass<Mutation::BeginNoRenderFrame>, "BeginNoRenderFrame");
        nc &= negative<Mutation::RemoveKeepsCount>(dol, suite_world_pass<Mutation::RemoveKeepsCount>, "RemoveKeepsCount");
        nc &= negative<Mutation::SetterZShiftSign>(dol, suite_setters<Mutation::SetterZShiftSign>, "SetterZShiftSign");
        nc &= negative<Mutation::RecipeZOrderSwapped>(dol, suite_layer_states<Mutation::RecipeZOrderSwapped>, "RecipeZOrderSwapped");
        nc &= negative<Mutation::LayerMaskModeZero>(dol, suite_layer_draw<Mutation::LayerMaskModeZero>, "LayerMaskModeZero");
        nc &= negative<Mutation::EnvClampNaNToOne>(dol, suite_env_map<Mutation::EnvClampNaNToOne>, "EnvClampNaNToOne");
        nc &= negative<Mutation::FrameAtFmod>(dol, suite_texture_change<Mutation::FrameAtFmod>, "FrameAtFmod");
        ok = ok && nc;
        std::printf("%s\n", ok ? "landdisp_tests: PASS" : "landdisp_tests: FAIL");
        return ok ? 0 : 1;
    } catch (const std::exception& e) {
        std::printf("landdisp_tests: error: %s\n", e.what());
        return 2;
    }
}
