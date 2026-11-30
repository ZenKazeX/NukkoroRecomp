// The stage fog, native. Contract and evidence: include/gekko/native_fog.h, docs/distance-streaming/fog/README.md.

#include "gekko/native_fog.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "gekko/cpu.h"
#include "gekko/game_errata.h"
#include "gekko/native_guest_call.h"
#include "gekko/ppc_ops.h"
#include "math/floating_point.h"

namespace gekko::fog {
namespace {

using shadow::math::SubnormalMode;
namespace d = shadow::math::detail;

Stats g_stats;
RunObserver g_observer = nullptr;
void* g_observer_context = nullptr;
bool g_exec_owned = false;
Options g_options;
errata::Stats g_errata_stats;
testing::Fault g_fault = testing::Fault::None;
bool faulty(testing::Fault f) { return g_fault == f; }

constexpr u32 kFogPathFormat = 0x804C40A0u;    // "stg%04d/stg%04d.fog"
constexpr u32 kEventPathFormat = 0x804C4E80u;  // "event/event%04d.scr"
constexpr u32 kCr1Eq = 1u << (31u - 6u);      // crclr cr1eq before a variadic call: no FPR arguments

float load_f32(Cpu& c, u32 address) { return d::value(c.mem_read32(address)); }
void store_f32(Cpu& c, u32 address, float v) { c.mem_write32(address, d::bits(v)); }

// ---- the original's stack, word for word ---------------------------------------------------------------------------
// The stack below a caller's r1 is dead, but not without effect: later frames read words they never wrote (the
// gate's state digest covers it, and chara_colli_intrinsic.cpp documents a live case). So every owner leaves the
// stack exactly as the original function would: its prologue (back chain, the LR save word in the caller's frame,
// saved registers), its locals, and the frames of the callees it reproduces natively (the singleton getters, memset,
// BuildPath ...). Callees that do real work are the game's own code, called as `bl` calls them (r1 unchanged, LR the
// original return address, the non-volatile registers holding the values the original holds there).

// stwu r1,-size(r1); mflr r0; stw r0,size+4(r1). Restores r1 and LR (the epilogue's mtlr) on scope exit.
class Frame {
public:
    Frame(Cpu& c, u32 size) : c_(c), sp0_(c.gpr[1]), lr_(c.lr) {
        c_.mem_write32(sp0_ - size, sp0_);
        c_.mem_write32(sp0_ + 4u, lr_);
        c_.gpr[1] = sp0_ - size;
    }
    ~Frame() {
        c_.gpr[1] = sp0_;
        c_.lr = lr_;
    }
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;

private:
    Cpu& c_;
    u32 sp0_, lr_;
};

// Saved non-volatile GPRs (stmw rN, at(r1)), restored on scope exit (lmw): the body may load the original's values
// into them for its callees.
class SavedGprs {
public:
    SavedGprs(Cpu& c, u32 first, u32 at) : c_(c), first_(first) {
        for (u32 r = first; r < 32u; ++r) {
            saved_[r - first] = c.gpr[r];
            c.mem_write32(at + 4u * (r - first), c.gpr[r]);
        }
    }
    ~SavedGprs() {
        for (u32 r = first_; r < 32u; ++r)
            c_.gpr[r] = saved_[r - first_];
    }
    SavedGprs(const SavedGprs&) = delete;
    SavedGprs& operator=(const SavedGprs&) = delete;

private:
    Cpu& c_;
    u32 first_;
    u32 saved_[32] = {};
};

// stfd fN, at(r1); psq_st fN, at+8(r1), 0, 0 ... psq_l / lfd on exit: ps0 comes back exact, ps1 as the single the
// psq_st stored.
class SavedFpr {
public:
    SavedFpr(Cpu& c, u32 reg, u32 at) : c_(c), reg_(reg), at_(at) {
        c.mem_write64(at, c.fpr[reg].bits[0]);
        ppc::psq_store(c, reg, at + 8u, false, 0u);
    }
    ~SavedFpr() {
        ppc::psq_load(c_, reg_, at_ + 8u, false, 0u);
        c_.fpr[reg_].bits[0] = c_.mem_read64(at_);
    }
    SavedFpr(const SavedFpr&) = delete;
    SavedFpr& operator=(const SavedFpr&) = delete;

private:
    Cpu& c_;
    u32 reg_, at_;
};

// `bl target` with the argument registers already set: r1 unchanged, LR = the original's return address.
bool bl(Cpu& c, u32 target, u32 link) { return guest_bl(c, target, link); }

// The frame a leaf-calling getter of the form stwu -0x10 / stw r0,0x14 leaves (0x8000DCC0, 0x8003A868, 0x8016A8AC
// on their cached path).
void getter_frame(Cpu& c, u32 link) {
    c.mem_write32(c.gpr[1] - 0x10u, c.gpr[1]);
    c.mem_write32(c.gpr[1] + 4u, link);
}

// A function-local static getter (0x8000DCC0 / 0x8003A868): once its cache word is set it returns it and leaves only
// its frame; before that, the original runs (it constructs the object).
bool singleton(Cpu& c, u32 cache_offset, u32 getter, u32 link, u32& out) {
    const u32 cached = c.mem_read32(c.gpr[13] + cache_offset);
    if (cached != 0u) {
        getter_frame(c, link);
        out = cached;
        return true;
    }
    if (!bl(c, getter, link))
        return false;
    out = c.gpr[3];
    return true;
}

bool camera(Cpu& c, u32 link, u32& out) {
    u32 manager = 0;
    if (!singleton(c, kCameraManagerCache, kCameraManagerGet, link, manager))
        return false;
    out = c.mem_read32(manager);  // +0: the RwCamera
    return true;
}

bool land(Cpu& c, u32 link, u32& out) { return singleton(c, kLandManagerCache, kLandManagerGet, link, out); }

// RwCameraSetNearClipPlane / SetFarClipPlane (r3 camera, f1 value). `both`: f1 came from lfs (both halves).
bool camera_plane(Cpu& c, u32 setter, u32 cam, u32 value_bits, u32 link, bool both) {
    const u64 value = single_to_double_bits(value_bits);
    c.fpr[1].bits[0] = value;
    if (both)
        c.fpr[1].bits[1] = value;
    c.gpr[3] = cam;
    return bl(c, setter, link);
}

// RwRenderStateSet / Get through RwGlobals (+0x20 / +0x24): bctrl.
bool render_state(Cpu& c, u32 slot, u32 state, u32 value, u32 link) {
    const u32 globals = c.mem_read32(c.gpr[13] + kRwGlobalsPointer);
    const u32 function = c.mem_read32(globals + slot);
    c.gpr[3] = state;
    c.gpr[4] = value;
    c.gpr[5] = globals;   // lwz r5,0x615C(r13)
    c.gpr[12] = function;  // lwz r12,0x20/0x24(r5); mtctr r12; bctrl
    c.ctr = function;
    return bl(c, function, link);
}

// 0x80043D34: in-place u32 byte swap of (n + 3) / 4 words (a leaf: no stack).
void swap_words(Cpu& c, u32 address, u32 bytes) {
    for (u32 i = 0; i < (bytes + 3u) / 4u; ++i)
        c.mem_write32(address + 4u * i, bswap32(c.mem_read32(address + 4u * i)));
}

// sprintf (MSL, 0x803AA248), called as the original calls it.
bool sprintf_call(Cpu& c, u32 out, u32 format, u32 a, u32 b, bool two, u32 link) {
    c.gpr[3] = out;
    c.gpr[4] = format;
    c.gpr[5] = a;
    if (two)
        c.gpr[6] = b;
    c.cr &= ~kCr1Eq;
    return bl(c, kSprintf, link);
}

// ---- the owners' bodies, callable from each other with the original's frames -------------------------------------

u32 manager_get_value(Cpu& c) {
    const u32 cache = c.gpr[13] + kManagerCache;
    if (c.mem_read32(cache) == 0u) {
        const u32 guard = c.gpr[13] + kManagerGuard;
        if (static_cast<s8>(c.mem_read8(guard)) == 0) {
            c.mem_write32(kManager, 0u);  // FogMgr_Init 0x8016A734 (a leaf)
            c.mem_write8(guard, 1u);
        }
        c.mem_write32(cache, kManager);
    }
    return c.mem_read32(cache);
}

// 0x8016A8AC called from `link`: its frame, then the value.
u32 manager_get(Cpu& c, u32 link) {
    getter_frame(c, link);
    return manager_get_value(c);
}

// 0x8016A5E4 (frame 0x10), r3 = the manager. r3 = sprintf's result.
bool build_path(Cpu& c, u32 manager) {
    Frame frame(c, 0x10u);
    const u32 id = c.mem_read32(kGameState + kStageIdOffset);
    return sprintf_call(c, manager + 9u, kFogPathFormat, id, id, true, 0x8016A614u);
}

// 0x8016A624 (frame 0x10). r3 as the original leaves it.
bool release(Cpu& c, u32 manager) {
    Frame frame(c, 0x10u);
    c.mem_write32(c.gpr[1] + 0xCu, c.gpr[31]);
    const u32 saved31 = c.gpr[31];
    c.gpr[31] = manager;
    c.mem_write32(manager, 0u);
    const u32 data = c.mem_read32(manager + 4u);
    c.gpr[3] = data;
    bool ok = true;
    if (data != 0u) {
        ok = bl(c, kRwFree, 0x8016A650u);
        if (ok)
            c.mem_write32(manager + 4u, 0u);
    }
    c.gpr[31] = saved31;
    return ok;
}

// 0x8016A66C (frame 0x30). r3 = 1 when the read was queued.
bool request_load(Cpu& c, u32 manager) {
    Frame frame(c, 0x30u);
    const u32 f = c.gpr[1];
    c.mem_write32(f + 0x2Cu, c.gpr[31]);
    const u32 saved31 = c.gpr[31];
    c.gpr[31] = manager;
    const auto done = [&](bool ok) {
        c.gpr[31] = saved31;
        return ok;
    };
    if (static_cast<s32>(c.mem_read32(manager)) == 1) {
        c.gpr[3] = 0u;
        return done(true);
    }
    c.mem_write8(manager + 8u, 0u);
    c.mem_write32(manager, 0u);
    const u32 data = c.mem_read32(manager + 4u);
    if (data != 0u) {
        c.gpr[3] = data;
        if (!bl(c, kRwFree, 0x8016A6B0u))
            return done(false);
        c.mem_write32(manager + 4u, 0u);
    }
    c.lr = 0x8016A6C0u;
    if (!build_path(c, manager))
        return done(false);
    const u32 request = f + 8u;
    c.mem_write32(request + 4u, 0u);
    c.mem_write32(request + 0u, manager + 9u);
    c.mem_write32(request + 8u, 0u);
    c.mem_write32(request + 0xCu, manager);
    c.mem_write32(request + 0x10u, kOnLoaded);
    if (!bl(c, kFileSystemGet, 0x8016A6E8u))
        return done(false);
    c.gpr[4] = request;
    c.gpr[5] = 1u;
    if (!bl(c, kBackgroundRead, 0x8016A6F4u))
        return done(false);
    c.mem_write32(manager, (c.gpr[3] & 0xFFu) != 0u ? 1u : 0u);
    c.gpr[3] = c.mem_read32(manager) == 1u ? 1u : 0u;
    return done(true);
}

// 0x8016A740 (frame 0x10): the alpha byte is the caller's r31.
bool clear_outputs(Cpu& c) {
    Frame frame(c, 0x10u);
    c.mem_write32(c.gpr[1] + 0xCu, c.gpr[31]);
    u32 land_manager = 0;
    if (!land(c, 0x8016A754u, land_manager))
        return false;
    c.mem_write8(land_manager + kLandFogEnable, 0u);
    c.mem_write8(kGameState + 0u, 0u);
    c.mem_write8(kGameState + 1u, 0u);
    c.mem_write8(kGameState + 2u, 0u);
    c.mem_write8(kGameState + 3u, static_cast<u8>(c.gpr[31]));
    c.gpr[3] = kGameState;
    return true;
}

}  // namespace

// ---- pure rules --------------------------------------------------------------------------------------------------

bool entry_active(const Entry& e, const AreaSet& areas) noexcept {
    for (u32 w = 0; w < kAreaWords; ++w)
        if ((e.mask[w] & areas[w]) != 0u)
            return true;
    return false;
}

s32 fctiwz(double value, bool non_ieee) noexcept {
    if (std::isnan(value) || value < -2147483648.0)
        return static_cast<s32>(0x80000000u);
    if (value >= 2147483648.0)  // invalid: 0x7FFFFFFF, or 0x80000000 in non-IEEE mode (Table 2-22)
        return non_ieee ? static_cast<s32>(0x80000000u) : 0x7FFFFFFF;
    return static_cast<s32>(value);  // truncation toward zero
}

namespace {
// fmadds frD, 0.98, x, p: one rounding.
float madd(float x, float p, SubnormalMode mode) noexcept {
    if (faulty(testing::Fault::UnfusedEase))
        return d::add(d::multiply(kRetain, x, mode), p, mode);
    return d::fused(kRetain, x, p, mode);
}
}  // namespace

namespace testing {
void set_fault(Fault fault) noexcept { g_fault = fault; }
}  // namespace testing

EaseResult ease(const Entry* entries, const u8* active, const EaseInput& in) noexcept {
    const SubnormalMode mode = in.flush ? SubnormalMode::Flush : SubnormalMode::Preserve;
    EaseResult out;
    float near_plane = in.near_plane, far_plane = in.far_plane, fog = in.fog_start;
    if (in.first_ready && !faulty(testing::Fault::IgnoreFirstReady)) {  // 0x8016A9C4..0x8016A9D4
        near_plane = kFirstNear;
        fog = kFirstNear;
        far_plane = kFirstFar;
    }
    const u32 lane[3] = {(in.colour_word >> 24) & 0xFFu, (in.colour_word >> 16) & 0xFFu, (in.colour_word >> 8) & 0xFFu};
    // Sums seeded with the current values, in entry order (fadds; the lanes: add).
    float sum_near = near_plane, sum_far = far_plane, sum_fog = fog;
    s32 sum_lane[3] = {static_cast<s32>(lane[0]), static_cast<s32>(lane[1]), static_cast<s32>(lane[2])};
    for (u32 i = 0; i < kFogEntries; ++i) {
        if (active[i] == 0u)
            continue;
        const Entry& e = entries[i];
        ++out.n;
        sum_near = d::add(sum_near, e.near_plane, mode);
        sum_far = d::add(sum_far, e.far_plane, mode);
        if (e.on == 1u) {
            ++out.m;
            sum_fog = d::add(sum_fog, e.start, mode);
            for (int k = 0; k < 3; ++k)
                sum_lane[k] += static_cast<s32>(e.lane[k]);
        }
    }
    if (out.n != 0u) {  // 0x8016AA7C..0x8016AAD8
        const float divisor = static_cast<float>(out.n + 1u);
        const float near_q = d::divide(sum_near, divisor, mode);
        const float far_q = d::divide(sum_far, divisor, mode);
        float near_next = madd(near_plane, d::multiply(kAdmit, near_q, mode), mode);
        const float far_next = madd(far_plane, d::multiply(kAdmit, far_q, mode), mode);
        if (near_next < kFirstNear && !faulty(testing::Fault::NoNearClamp))  // fcmpo; bge: NaN is kept
            near_next = kFirstNear;
        out.near_plane = near_next;
        out.far_plane = far_next;
    }
    if (out.m != 0u) {  // 0x8016AB04..0x8016AC0C
        const s32 divisor = static_cast<s32>(out.m + 1u);
        const float fog_q = d::divide(sum_fog, static_cast<float>(divisor), mode);
        out.fog_start = madd(fog, d::multiply(kAdmit, fog_q, mode), mode);
        for (int k = 0; k < 3; ++k) {
            const s32 average = sum_lane[k] / divisor;  // divw
            const float admitted = d::multiply(kAdmit, static_cast<float>(average), mode);
            const float eased = madd(static_cast<float>(lane[k]), admitted, mode);
            const s32 whole = faulty(testing::Fault::RoundedLanes)
                                  ? static_cast<s32>(std::nearbyint(static_cast<double>(eased)))
                                  : fctiwz(static_cast<double>(eased), in.flush);
            out.whole[k] = static_cast<u32>(whole);
            out.lane[k] = static_cast<u8>(out.whole[k]);
        }
        out.colour_word = (u32{out.lane[0]} << 24) | (u32{out.lane[1]} << 16) | (u32{out.lane[2]} << 8);
    }
    return out;
}

std::optional<float> event_far_of(u32 word_as_read) noexcept {
    const s32 value = static_cast<s32>(word_as_read);
    if (value <= 1)
        return std::nullopt;
    return static_cast<float>(value);
}

std::string fog_path(s32 stage_id) {
    char buffer[64];
    const int n = std::snprintf(buffer, sizeof(buffer), "stg%04d/stg%04d.fog", stage_id, stage_id);
    return std::string(buffer, n > 0 ? static_cast<std::size_t>(n) : 0u);
}

std::string event_path(s32 event_id) {
    char buffer[64];
    const int n = std::snprintf(buffer, sizeof(buffer), "event/event%04d.scr", event_id);
    return std::string(buffer, n > 0 ? static_cast<std::size_t>(n) : 0u);
}

// ---- the RW GameCube driver's fog states -------------------------------------------------------------------------

namespace {
constexpr u32 kGxFogType[4] = {0u, 2u, 4u, 5u};  // 0x8056FA18
u32 gx_type_of(s32 rw_type) { return rw_type >= 0 && rw_type < 4 ? kGxFogType[rw_type] : 0u; }
}  // namespace

void GxFogDevice::enable(u32 on, const FogCamera* camera, std::optional<GxFogCall>* issued) noexcept {
    if (issued != nullptr)
        issued->reset();
    if (static_cast<s32>(on) != 0) {
        if (enabled != 0)
            return;
        if (camera != nullptr) {
            if (custom_end == 0)
                endz = camera->far_plane;
            startz = camera->fog_start;
            nearz = camera->near_plane;
            farz = camera->far_plane;
        }
        if (issued != nullptr) {
            GxFogCall call{gx_type_of(type), startz, endz, nearz, farz, {}};
            std::memcpy(call.colour, gx_colour, 4);
            *issued = call;
        }
        enabled = 1;
        return;
    }
    if (enabled == 0)
        return;
    if (issued != nullptr) {
        GxFogCall call{0u, 5.0f, 10.0f, 0.05f, 10.0f, {}};  // 0x805FC44C / 50 / 54
        std::memcpy(call.colour, gx_colour, 4);
        *issued = call;
    }
    enabled = 0;
}

u32 GxFogDevice::set(u32 state, u32 value, const FogCamera* camera, std::optional<GxFogCall>* issued) noexcept {
    if (issued != nullptr)
        issued->reset();
    switch (state) {
    case 0xEu:
        enable(value, camera, issued);
        return 1u;
    case 0xFu: {
        if (value == rw_colour)
            return 1u;
        const u32 v = faulty(testing::Fault::DeviceColourRgba) ? (value >> 8) | (value << 24) : value;
        gx_colour[0] = static_cast<u8>(v >> 16);
        gx_colour[1] = static_cast<u8>(v >> 8);
        gx_colour[2] = static_cast<u8>(v);
        gx_colour[3] = static_cast<u8>(v >> 24);
        if (issued != nullptr && camera != nullptr) {
            GxFogCall call{gx_type_of(type), camera->fog_start, camera->far_plane, camera->near_plane,
                           camera->far_plane, {}};
            std::memcpy(call.colour, gx_colour, 4);
            *issued = call;
        }
        rw_colour = value;
        return 1u;
    }
    case 0x10u: {
        if (static_cast<s32>(value) == type)
            return 1u;
        if (value != 1u)
            return 0u;
        if (issued != nullptr && camera != nullptr) {
            GxFogCall call{gx_type_of(1), camera->fog_start, camera->far_plane, camera->near_plane,
                           camera->far_plane, {}};
            std::memcpy(call.colour, gx_colour, 4);
            *issued = call;
        }
        type = 1;
        return 1u;
    }
    case 0x11u:
        return 0u;
    default:
        return 0u;
    }
}

bool GxFogDevice::get(u32 state, u32* out) const noexcept {
    switch (state) {
    case 0xEu:
        *out = static_cast<u32>(enabled);
        return true;
    case 0xFu:
        *out = rw_colour;
        return true;
    case 0x10u:
        *out = static_cast<u32>(type);
        return true;
    default:
        return false;
    }
}

// ---- Far World seam ----------------------------------------------------------------------------------------------

void set_run_observer(RunObserver observer, void* context) noexcept {
    g_observer = observer;
    g_observer_context = context;
}

bool exec_owned() noexcept { return g_exec_owned; }

const Stats& stats() noexcept { return g_stats; }

bool requested() noexcept {
    const char* v = std::getenv("SHADOW_NATIVE_FOG");
    return v == nullptr || v[0] != '0';  // default on; SHADOW_NATIVE_FOG=0: the original guest code
}

// ---- guest owners ------------------------------------------------------------------------------------------------

bool area_visible(Cpu& c, u32 block_manage, u32 area) {
    const u32 buffer = c.mem_read32(block_manage + 0x44u);
    const u32 at = block_manage + buffer * 0x150u + area * 2u + 0x48u;
    return static_cast<s16>(c.mem_read16(at)) != 0;
}

bool select_entries(Cpu& c, u32 task, u8 flags[kFogEntries]) {
    const u32 player = c.mem_read32(task + kTaskPlayer);
    const u32 block_manage = c.mem_read32(kBlockManageTable + (player << 2));
    if (block_manage == 0u)
        return false;
    AreaSet areas{0, 0, 0, 0};
    for (u32 area = 0; area < kAreaWords * 32u; ++area)
        if (area_visible(c, block_manage, area))
            areas[area >> 5] |= 1u << (area & 31u);
    const u32 data = c.mem_read32(manager_get_value(c) + 4u);
    for (u32 i = 0; i < kFogEntries; ++i) {
        flags[i] = 0u;
        for (u32 w = 0; w < kAreaWords; ++w) {
            if ((c.mem_read32(data + i * kFogEntrySize + 4u * w) & areas[w]) != 0u) {
                flags[i] = 1u;
                break;
            }
        }
    }
    return true;
}

Entry read_entry(Cpu& c, u32 data, u32 index) {
    const u32 e = data + index * kFogEntrySize;
    Entry out;
    for (u32 w = 0; w < kAreaWords; ++w)
        out.mask[w] = c.mem_read32(e + 4u * w);
    out.near_plane = load_f32(c, e + 0x10u);
    out.far_plane = load_f32(c, e + 0x14u);
    out.on = c.mem_read32(e + 0x18u);
    out.start = load_f32(c, e + 0x1Cu);
    out.end = load_f32(c, e + 0x20u);
    out.lane[0] = c.mem_read8(e + 0x24u);
    out.lane[1] = c.mem_read8(e + 0x25u);
    out.lane[2] = c.mem_read8(e + 0x26u);
    return out;
}

namespace {

// memset 0x8000540C (dst, 0, n) as the selection calls it: its frame (back chain, LR, the caller's r31) and the bytes.
void memset_zero(Cpu& c, u32 dst, u32 n, u32 link) {
    c.mem_write32(c.gpr[1] - 0x10u, c.gpr[1]);
    c.mem_write32(c.gpr[1] + 4u, link);
    c.mem_write32(c.gpr[1] - 4u, c.gpr[31]);
    for (u32 i = 0; i < n; ++i)
        c.mem_write8(dst + i, 0u);
}

// 0x8016A788 (frame 0x40), r3 = the task, r4 = the 24 flags. Returns whether the flags were written (TBlockManage
// present); `active` gets them (or, for a NULL TBlockManage, what the flags hold).
void select_body(Cpu& c, u32 task, u32 flags, u8 active[kFogEntries]) {
    Frame frame(c, 0x40u);
    const u32 s = c.gpr[1];
    SavedGprs saved(c, 25u, s + 0x24u);
    c.gpr[31] = flags;
    const u32 player = c.mem_read32(task + kTaskPlayer);
    const u32 block_manage = c.mem_read32(kBlockManageTable + (player << 2));
    if (block_manage == 0u) {
        for (u32 i = 0; i < kFogEntries; ++i)
            active[i] = c.mem_read8(flags + i);
        return;
    }
    const u32 mask = s + 8u;
    memset_zero(c, mask, 0x10u, 0x8016A7C8u);
    // Areas 0..167: 128..167 land in the frame words after the 16-byte mask (never compared).
    for (u32 area = 0; area < kAreaScan; ++area) {
        if (!area_visible(c, block_manage, area))
            continue;
        const u32 word = mask + 4u * (area >> 5);
        c.mem_write32(word, c.mem_read32(word) | (1u << (area & 31u)));
    }
    memset_zero(c, flags, kFogEntries, 0x8016A838u);
    getter_frame(c, 0x8016A854u);  // the manager getter, called in the loop (at least once)
    const u32 data = c.mem_read32(manager_get_value(c) + 4u);
    for (u32 i = 0; i < kFogEntries; ++i) {
        active[i] = 0u;
        for (u32 w = 0; w < kAreaWords; ++w) {
            if ((c.mem_read32(mask + 4u * w) & c.mem_read32(data + i * kFogEntrySize + 4u * w)) != 0u) {
                active[i] = 1u;
                c.mem_write8(flags + i, 1u);
                break;
            }
        }
    }
}

}  // namespace

bool serve_manager_get(Cpu& c) {
    c.gpr[3] = manager_get(c, c.lr);
    return true;
}

bool serve_manager_init(Cpu& c) {
    c.mem_write32(c.gpr[3], 0u);
    return true;
}

bool serve_build_path(Cpu& c) { return build_path(c, c.gpr[3]); }

bool serve_release(Cpu& c) { return release(c, c.gpr[3]); }

bool serve_request_load(Cpu& c) { return request_load(c, c.gpr[3]); }

bool serve_clear_outputs(Cpu& c) { return clear_outputs(c); }

bool serve_select(Cpu& c) {
    u8 active[kFogEntries];
    select_body(c, c.gpr[3], c.gpr[4], active);
    return true;
}

bool serve_on_loaded(Cpu& c) {
    const u32 request = c.gpr[3];
    Frame frame(c, 0x20u);
    SavedGprs saved(c, 29u, c.gpr[1] + 0x14u);
    const u32 manager = c.mem_read32(request + 0xCu);
    c.mem_write32(manager, 2u);
    c.mem_write32(manager + 4u, c.mem_read32(request + 4u));
    for (u32 i = 0; i < kFogEntries; ++i) {
        const u32 e = c.mem_read32(manager + 4u) + i * kFogEntrySize;
        swap_words(c, e, 0x10u);
        for (u32 field = 0x10u; field <= 0x20u; field += 4u)
            swap_words(c, e + field, 4u);
    }
    for (u32 i = 0; i < kFogEntries; ++i) {
        const u32 e = c.mem_read32(manager + 4u) + i * kFogEntrySize;
        const float end = load_f32(c, e + 0x20u);
        if (end < kEndDefaultBelow)  // fcmpo; bge: NaN keeps its value
            c.mem_write32(e + 0x20u, c.mem_read32(e + 0x14u));
    }
    c.gpr[3] = kFogEntries * kFogEntrySize;
    return true;
}

bool serve_exec(Cpu& c) {
    ++g_stats.execs;
    const u32 task = c.gpr[3];
    Frame frame(c, 0x100u);
    const u32 f = c.gpr[1];
    // Prologue: f31..f26 (stfd + psq_st), r23..r31.
    SavedFpr f31(c, 31u, f + 0xF0u), f30(c, 30u, f + 0xE0u), f29(c, 29u, f + 0xD0u), f28(c, 28u, f + 0xC0u),
        f27(c, 27u, f + 0xB0u), f26(c, 26u, f + 0xA0u);
    SavedGprs saved(c, 23u, f + 0x7Cu);
    const u32 alpha = c.gpr[31];
    c.gpr[23] = task;
    // The gates (two getter calls).
    const u32 manager = manager_get(c, 0x8016A94Cu);
    if (static_cast<s32>(c.mem_read32(manager)) != 2)
        return true;
    manager_get(c, 0x8016A95Cu);
    if (c.mem_read8(manager + 8u) != 0u)
        return true;
    const u32 flags_at = f + 0x10u, colour_at = f + 0xCu;
    u8 active[kFogEntries];
    c.lr = 0x8016A974u;
    select_body(c, task, flags_at, active);
    ++g_stats.ease_runs;
    EaseInput in;
    in.flush = (c.fpscr & kFpscrNI) != 0u;
    u32 cam = 0;
    if (!camera(c, 0x8016A980u, cam))
        return false;
    const u32 near_bits = c.mem_read32(cam + kCameraNear);
    if (!camera(c, 0x8016A98Cu, cam))
        return false;
    const u32 far_bits = c.mem_read32(cam + kCameraFar);
    if (!camera(c, 0x8016A998u, cam))
        return false;
    const u32 fog_bits = c.mem_read32(cam + kCameraFogStart);
    in.near_plane = d::value(near_bits);
    in.far_plane = d::value(far_bits);
    in.fog_start = d::value(fog_bits);
    const bool first = c.mem_read8(task + kTaskFirstReady) != 0u;
    if (g_observer != nullptr) {
        const Run run{task, c.mem_read32(manager + 4u), active, first};
        g_observer(g_observer_context, c, run);
    }
    if (!render_state(c, kRenderStateGetSlot, kFogColourState, colour_at, 0x8016A9B8u))
        return false;
    in.colour_word = c.mem_read32(colour_at);
    if (first)
        c.mem_write8(task + kTaskFirstReady, 0u);
    in.first_ready = first;
    Entry entries[kFogEntries];
    const u32 data = c.mem_read32(manager + 4u);
    for (u32 i = 0; i < kFogEntries; ++i) {
        if (active[i] == 0u)
            continue;
        getter_frame(c, 0x8016AA0Cu);  // the manager getter, once per active entry
        entries[i] = read_entry(c, data, i);
    }
    const EaseResult r = ease(entries, active, in);
    if (r.n != 0u) {
        // The int -> float conversions' stack words (0x8016AA88..0x8016AAA8).
        c.mem_write32(f + 0x28u, 0x43300000u);
        c.mem_write32(f + 0x2Cu, (r.n + 1u) ^ 0x80000000u);
        c.mem_write32(f + 0x34u, (r.n + 1u) ^ 0x80000000u);
        c.mem_write32(f + 0x30u, 0x43300000u);
        if (!camera(c, 0x8016AAE0u, cam) ||
            !camera_plane(c, kCameraSetNear, cam, d::bits(r.near_plane), 0x8016AAECu, false))
            return false;
        if (!camera(c, 0x8016AAF0u, cam) ||
            !camera_plane(c, kCameraSetFar, cam, d::bits(r.far_plane), 0x8016AAFCu, false))
            return false;
    }
    u32 land_manager = 0;
    if (r.m != 0u) {
        // The lanes' stack words (0x8016AB2C..0x8016AC0C), in the original's order.
        const u32 lane[3] = {(in.colour_word >> 24) & 0xFFu, (in.colour_word >> 16) & 0xFFu,
                             (in.colour_word >> 8) & 0xFFu};
        u32 sum[3] = {lane[0], lane[1], lane[2]};
        for (u32 i = 0; i < kFogEntries; ++i)
            if (active[i] != 0u && entries[i].on == 1u)
                for (int k = 0; k < 3; ++k)
                    sum[k] += entries[i].lane[k];
        const u32 divisor = r.m + 1u;
        const u32 average[3] = {static_cast<u32>(static_cast<s32>(sum[0]) / static_cast<s32>(divisor)),
                                static_cast<u32>(static_cast<s32>(sum[1]) / static_cast<s32>(divisor)),
                                static_cast<u32>(static_cast<s32>(sum[2]) / static_cast<s32>(divisor))};
        const u32 magic = 0x43300000u;
        c.mem_write32(f + 0x34u, divisor ^ 0x80000000u);
        c.mem_write32(f + 0x30u, magic);
        c.mem_write32(f + 0x3Cu, average[0] ^ 0x80000000u);
        c.mem_write32(f + 0x38u, magic);
        c.mem_write32(f + 0x54u, average[1] ^ 0x80000000u);
        c.mem_write32(f + 0x50u, magic);
        c.mem_write32(f + 0x6Cu, average[2] ^ 0x80000000u);
        c.mem_write32(f + 0x68u, magic);
        c.mem_write32(f + 0x2Cu, lane[0]);
        c.mem_write32(f + 0x28u, magic);
        c.mem_write32(f + 0x4Cu, lane[1]);
        c.mem_write32(f + 0x48u, magic);
        c.mem_write32(f + 0x64u, lane[2]);
        c.mem_write32(f + 0x60u, magic);
        // fctiwz results (stfd: 0xFFF80000 above the integer word), then the word's bytes.
        c.mem_write32(f + 0x40u, 0xFFF80000u);
        c.mem_write32(f + 0x44u, r.whole[0]);
        c.mem_write8(f + 0xBu, 0u);
        c.mem_write32(f + 0x58u, 0xFFF80000u);
        c.mem_write32(f + 0x5Cu, r.whole[1]);
        c.mem_write8(f + 0x8u, r.lane[0]);
        c.mem_write32(f + 0x70u, 0xFFF80000u);
        c.mem_write32(f + 0x74u, r.whole[2]);
        c.mem_write8(f + 0x9u, r.lane[1]);
        c.mem_write8(f + 0xAu, r.lane[2]);
        if (!camera(c, 0x8016AC14u, cam))
            return false;
        store_f32(c, cam + kCameraFogStart, r.fog_start);
        u32 unused = 0;
        if (!singleton(c, kCameraManagerCache, kCameraManagerGet, 0x8016AC20u, unused))
            return false;
        if (!render_state(c, kRenderStateSetSlot, kFogColourState, r.colour_word, 0x8016AC38u))
            return false;
        if (!render_state(c, kRenderStateSetSlot, kFogTypeState, 1u, 0x8016AC50u))
            return false;
        if (!land(c, 0x8016AC54u, land_manager))
            return false;
        c.mem_write8(land_manager + kLandFogEnable, 1u);
        const bool lane_order = faulty(testing::Fault::ClearInLaneOrder);
        c.mem_write8(kGameState + 0u, r.lane[lane_order ? 0 : 2]);
        c.mem_write8(kGameState + 1u, r.lane[1]);
        c.mem_write8(kGameState + 2u, r.lane[lane_order ? 2 : 0]);
        c.mem_write8(kGameState + 3u, static_cast<u8>(alpha));
    } else {
        if (!land(c, 0x8016AC84u, land_manager))
            return false;
        c.mem_write8(land_manager + kLandFogEnable, 0u);
    }
    return true;
}

bool serve_constructor(Cpu& c) {
    const u32 self = c.gpr[3], parent = c.gpr[4], player = c.gpr[5];
    Frame frame(c, 0x10u);
    const u32 f = c.gpr[1];
    SavedGprs saved(c, 30u, f + 8u);
    c.gpr[30] = self;
    c.gpr[31] = player;
    c.gpr[3] = self;
    c.gpr[4] = parent;
    if (!bl(c, kTaskConstruct, 0x8016AD58u))
        return false;
    c.mem_write32(self + kTaskVtableOffset, kTFogSetVtable);
    c.mem_write8(self + kTaskFirstReady, 1u);
    c.mem_write32(self, c.mem_read32(c.gpr[13] + kTFogSetName));
    const u32 manager = manager_get(c, 0x8016AD78u);
    c.lr = 0x8016AD7Cu;
    if (!request_load(c, manager))
        return false;
    c.mem_write32(self + kTaskPlayer, player);
    u32 cam = 0;
    if (!camera(c, 0x8016AD84u, cam) ||
        !camera_plane(c, kCameraSetNear, cam, d::bits(kFirstNear), 0x8016AD90u, true))
        return false;
    if (!camera(c, 0x8016AD94u, cam) || !camera_plane(c, kCameraSetFar, cam, d::bits(kFirstFar), 0x8016ADA0u, true))
        return false;
    u32 land_manager = 0;
    if (!land(c, 0x8016ADA4u, land_manager))
        return false;
    c.mem_write8(land_manager + kLandFogEnable, 0u);
    c.gpr[3] = self;
    return true;
}

bool serve_destructor(Cpu& c) {
    const u32 self = c.gpr[3], flag = c.gpr[4];
    Frame frame(c, 0x10u);
    SavedGprs saved(c, 30u, c.gpr[1] + 8u);
    c.gpr[30] = self;
    c.gpr[31] = flag;
    if (self == 0u) {
        c.gpr[3] = 0u;
        return true;
    }
    c.mem_write32(self + kTaskVtableOffset, kTFogSetVtable);
    const u32 manager = manager_get(c, 0x8016ACFCu);
    c.lr = 0x8016AD00u;
    if (!release(c, manager))
        return false;
    c.gpr[3] = self;
    c.lr = 0x8016AD08u;
    if (!clear_outputs(c))  // its alpha byte: r31 = the flag
        return false;
    c.gpr[3] = self;
    c.gpr[4] = 0u;
    if (!bl(c, kTaskDestruct, 0x8016AD14u))
        return false;
    if (static_cast<s16>(flag & 0xFFFFu) > 0) {
        c.gpr[3] = self;
        if (!bl(c, kOperatorDelete, 0x8016AD24u))
            return false;
    }
    c.gpr[3] = self;
    return true;
}

bool serve_event_script_loaded(Cpu& c) {
    if (g_options.e6) {  // erratum E6 at the completion's entry, before the swaps (game_errata.h)
        const u64 before = g_errata_stats.event_far_fixed;
        errata::event_script_loaded_entry(c, g_errata_stats);
        g_stats.event_far_fixed += g_errata_stats.event_far_fixed - before;
    }
    const u32 request = c.gpr[3];
    Frame frame(c, 0x20u);
    SavedGprs saved(c, 29u, c.gpr[1] + 0x14u);
    const u32 event = c.mem_read32(request + 0xCu);
    c.mem_write32(event + kEventScriptState, 2u);
    c.mem_write32(event + kEventScriptBuffer, c.mem_read32(request + 4u));
    const u32 buffer = c.mem_read32(event + kEventScriptBuffer);
    if (buffer == 0u)
        return true;  // r3 is still the request
    swap_words(c, buffer, 4u);
    swap_words(c, buffer + 4u, 4u);
    swap_words(c, buffer + 8u, 0x180u);
    u32 r3 = buffer + 0x188u;
    for (u32 i = 0; static_cast<s32>(i) < static_cast<s32>(c.mem_read32(buffer + 4u)); ++i) {
        const u32 command = buffer + kEventCommands + i * kEventCommandSize;
        for (const u32 field : {0x0u, 0x4u, 0x8u, 0xCu, 0x10u, 0x34u, 0x38u, 0x3Cu, 0x40u})  // not +0x44 (D4)
            swap_words(c, command + field, 4u);
        if (faulty(testing::Fault::SwapEventFar))
            swap_words(c, command + kEventCommandFar, 4u);
        r3 = command + 0x44u;
    }
    c.gpr[3] = r3;
    return true;
}

bool serve_event_start(Cpu& c) {
    const u32 event = c.gpr[3];
    Frame frame(c, 0x30u);
    const u32 f = c.gpr[1];
    SavedGprs saved(c, 30u, f + 0x28u);
    c.gpr[30] = event;
    if (!sprintf_call(c, event + kEventPath, kEventPathFormat, c.mem_read32(c.gpr[13] + kEventIdWord), 0u, false,
                      0x8017452Cu))
        return false;
    const u32 request = f + 8u;
    c.mem_write32(request + 4u, 0u);
    c.mem_write32(request + 0u, event + kEventPath);
    c.mem_write32(request + 8u, 0u);
    c.mem_write32(request + 0xCu, event);
    c.mem_write32(request + 0x10u, kEventScriptLoaded);
    c.gpr[31] = 1u;
    c.mem_write8(manager_get(c, 0x80174558u) + 8u, 1u);  // the fog task freezes, whatever the request does
    u32 cam = 0;
    if (!camera(c, 0x80174560u, cam))
        return false;
    c.mem_write32(event + kEventSavedFar, c.mem_read32(cam + kCameraFar));
    if (!camera(c, 0x80174570u, cam) || !camera_plane(c, kCameraSetFar, cam, d::bits(kEventFar), 0x8017457Cu, true))
        return false;
    if (!bl(c, kFileSystemGet, 0x80174580u))
        return false;
    c.gpr[4] = request;
    c.gpr[5] = 1u;
    if (!bl(c, kBackgroundRead, 0x8017458Cu))
        return false;
    const u32 state = (c.gpr[3] & 0xFFu) != 0u ? 1u : 0u;
    c.mem_write32(event + kEventScriptState, state);
    c.gpr[3] = state;
    return true;
}

bool serve_event_end(Cpu& c) {
    const u32 event = c.gpr[3];
    Frame frame(c, 0x20u);
    const u32 f = c.gpr[1];
    SavedFpr f31(c, 31u, f + 0x10u);
    SavedGprs saved(c, 30u, f + 8u);
    c.gpr[30] = event;
    c.gpr[31] = 0u;
    c.mem_write32(event + kEventScriptState, 0u);
    c.mem_write8(manager_get(c, 0x801744A8u) + 8u, 0u);
    const u32 saved_far = c.mem_read32(event + kEventSavedFar);
    c.fpr[31].bits[0] = c.fpr[31].bits[1] = single_to_double_bits(saved_far);  // lfs f31
    u32 cam = 0;
    if (!camera(c, 0x801744B4u, cam) || !camera_plane(c, kCameraSetFar, cam, saved_far, 0x801744C0u, false))
        return false;
    const u32 buffer = c.mem_read32(event + kEventScriptBuffer);
    if (buffer == 0u) {
        c.gpr[3] = 0u;
        return true;
    }
    c.gpr[3] = buffer;
    if (!bl(c, kRwFree, 0x801744D0u))
        return false;
    c.mem_write32(event + kEventScriptBuffer, 0u);
    c.gpr[3] = 1u;
    return true;
}

// FogMgr_Init 0x8016A734 is not an owner: the generator inlines that leaf into its only caller, the getter
// (ppcrecomp --inline-leaves), so a hook there would never run; the native getter carries its body.
// FogMgr_Get 0x8016A8AC is not hooked either: every owner here runs it natively (manager_get, frame included), and its
// other guest callers (0x801E5CD4) are served by the original, which is the same. Hooking it shared its HLE filter slot
// with PIXELTORGB 0x80492F10 (Cpu::hle_slot_of), sending every call that hashes there to the slow lookup: the
// +0.5 % CPU of the first A/B.
const Owners::Address* Owners::addresses(std::size_t& count) noexcept {
    static constexpr Address kAddresses[] = {
        {kOnLoaded, "TFogSet .fog completion", &serve_on_loaded},
        {kBuildPath, "fog manager BuildPath", &serve_build_path},
        {kRelease, "fog manager Release", &serve_release},
        {kRequestLoad, "fog manager RequestLoad", &serve_request_load},
        {kClearOutputs, "TFogSet ClearOutputs", &serve_clear_outputs},
        {kSelect, "TFogSet SelectEntries", &serve_select},
        {kExec, "TFogSet exec", &serve_exec},
        {kDestructor, "TFogSet dtor", &serve_destructor},
        {kConstructor, "TFogSet ctor", &serve_constructor},
        {kEventScriptLoaded, "event .scr completion", &serve_event_script_loaded},
        {kEventEnd, "Event_End (fog freeze, far restore)", &serve_event_end},
        {kEventStart, "Event_Start (fog freeze, far 30000)", &serve_event_start},
    };
    count = sizeof(kAddresses) / sizeof(kAddresses[0]);
    return kAddresses;
}

void set_e6(bool on) noexcept { g_options.e6 = on; }

void install(Cpu& cpu, const Options& options) {
    g_options = options;
    std::size_t count = 0;
    const Owners::Address* owners = Owners::addresses(count);
    for (std::size_t i = 0; i < count; ++i) {
        bool (*serve)(Cpu&) = owners[i].serve;
        cpu.install_hle(owners[i].address, [serve](Cpu& c) {
            serve(c);  // false: a guest call stopped the run; nothing to resume
            return true;
        }, std::string("native fog: ") + owners[i].name);
    }
    g_exec_owned = true;
}

}  // namespace gekko::fog
