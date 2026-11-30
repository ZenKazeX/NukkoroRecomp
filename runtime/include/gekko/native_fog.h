#pragma once

// The stage fog, native (docs/distance-streaming/fog/README.md; evidence distance-streaming-re\05-fog\README.md,
// fog-colour-intel\NOTES.md). Shadow the Hedgehog GC PAL main.dol.
//
// What the original does (VERIFIED from the DOL words; addresses are the original functions this module owns):
//   TFogSet, one 0x30-byte task per stage under RenderLevel_Opeq (ctor 0x8016AD3C, exec 0x8016A904, dtor 0x8016ACD0),
//   a static fog manager (0x80581230, getter 0x8016A8AC) holding stgNNNN.fog (24 entries of 0x28 bytes, swapped in
//   place by the read completion 0x8016A4EC). Every frame past its gates (data ready, no event freeze) the task picks
//   the entries whose 128-bit area mask meets TBlockManage[player]'s current area set (0x8016A788) and eases the
//   RwCamera near / far (n active entries) and fog start + the RW FOGCOLOR word (m active fog-on entries) toward
//   their average with x' = fmadds(0.98, x, 0.02 * ((x + sum) / (k + 1))); the colour lanes are integers averaged
//   with divw and truncated by fctiwz; FOGTYPE = 1; land +0x1809 = (m > 0); the clear colour 0x8057E760 gets the
//   lanes in R,G,B order and, as byte 3, the low byte of the caller's r31 (a register the exec never sets).
//   Events freeze it (manager +8, Event_Start 0x80174500 / Event_End 0x80174480), the .scr loader 0x8017438C swaps
//   every used command word but the far plane +0x44 (deviation D4).
//
// What is native here:
//   1. The pure rules (no guest memory): `ease` (the exec's arithmetic, bit for bit: float32 sums in entry order, fdivs,
//      fmuls, single-rounding fmadds in FPSCR[NI] mode, the near clamp, divw + fctiwz lanes), `entry_active`,
//      `event_far_of`, `fog_path`, and `GxFogDevice` (the RW GameCube driver's fog render states 0xE..0x11 and the
//      GXSetFog parameters they issue, 0x80498954 / 0x804984C4 / 0x804986B8).
//   2. Guest owners (`install`): every function of the TFogSet family (Get and Init run natively inside
//      the owners, not hooked: Init is an inlined leaf, Get's hook would share PIXELTORGB's HLE slot) and the event .scr completion / start / end,
//      on guest memory, calling the game's own callees (RwCameraSetNear/FarClipPlane, the RW render-state dispatch
//      through RwGlobals, Task::Task / ~Task, RwFree, the TBGRead request) through guest_call in the original order.
//      Proven against the original instructions in the reference interpreter (fog_contract_tests, with negative
//      controls). Installed by default; SHADOW_NATIVE_FOG=0 runs the original (the A/B baseline).
//   3. The Far World seam: a run observer called once per exec that passes its gates (twice per frame in split
//      screen, as the original), with the active flags the exec computed - the input of erratum E5
//      (far_world/haze.h FogErratum) - and nothing written back.
//
// Exact, including the stack: every owner leaves the stack as the original function would - its prologue (back
// chain, the LR save word in the caller's frame, saved GPRs / FPRs, the FPRs' psq_l restore that rounds ps1 to a
// single), its locals (the area mask, the flags, the int -> float conversion words, the fctiwz doubles) and the frames
// of the callees it reproduces natively (the getters on their cached path, memset). The tape gate digests the stack
// (a dead frame word is read by later code: chara_colli_intrinsic.cpp). Callees doing real work run the game's code,
// called as `bl` / `bctrl` call them, with the original's register values where they reach memory (MSL sprintf's
// varargs prologue spills r3..r10).
//
// Contracts that differ from the original on purpose (none reaches guest memory):
//   - FPSCR status bits are not updated, volatile registers (r0, r3..r12, f0..f13, cr0/cr1/cr5-7, ctr, xer) hold
//     other values at return (no code reads them; ABI).
//   - The area test (0x8003AA58 mode 1, area 03's function) is read natively instead of being called 168 times: a
//     pure read of TBlockManage's current visibility buffer. Seam with ds-landstream: `area_visible`.
//   - FogMgr_Init 0x8016A734 is carried by the getter owner (the generator inlines that leaf).

#include "gekko/types.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>

namespace gekko {
class Cpu;
}

namespace gekko::fog {

// ---- guest addresses (VERIFIED, distance-streaming-re\05-fog\README.md sections 3, 4) -----------------------------
constexpr u32 kOnLoaded = 0x8016A4ECu;       // .fog read completion (r3 = the request)
constexpr u32 kBuildPath = 0x8016A5E4u;      // sprintf(mgr + 9, "stg%04d/stg%04d.fog", id, id)
constexpr u32 kRelease = 0x8016A624u;        // mgr state 0, free the data
constexpr u32 kRequestLoad = 0x8016A66Cu;    // queue the .fog read
constexpr u32 kManagerInit = 0x8016A734u;    // mgr state 0 (inlined leaf: not hooked)  // liveness-roots: value-only
constexpr u32 kClearOutputs = 0x8016A740u;   // +0x1809 = 0, clear colour = (0, 0, 0, r31)
constexpr u32 kSelect = 0x8016A788u;         // the 24 active-entry flags
constexpr u32 kManagerGet = 0x8016A8ACu;     // the fog manager singleton
constexpr u32 kExec = 0x8016A904u;           // TFogSet exec (vtable slot +0xC)
constexpr u32 kDestructor = 0x8016ACD0u;     // TFogSet dtor (vtable slot +0x8)
constexpr u32 kConstructor = 0x8016AD3Cu;    // TFogSet(parent, player)
constexpr u32 kEventTick = 0x801740B8u;      // EventScr_Tick (not owned: other systems' actions; far rule `event_far_of`)
constexpr u32 kEventScriptLoaded = 0x8017438Cu;
constexpr u32 kEventEnd = 0x80174480u;
constexpr u32 kEventStart = 0x80174500u;

constexpr u32 kManager = 0x80581230u;        // fog manager: +0 state, +4 data, +8 event freeze, +9 path
constexpr u32 kManagerCache = 0x3DF8u;       // r13 + : the getter's cached pointer
constexpr u32 kManagerGuard = 0x3E00u;       // r13 + : its init guard byte
constexpr u32 kTFogSetVtable = 0x8052C84Cu;
constexpr u32 kTFogSetName = 0u - 0x4D28u;   // r13 + (wraps): the word holding the "TFogSet" name pointer
constexpr u32 kTaskSize = 0x30u;
constexpr u32 kTaskVtableOffset = 0x18u, kTaskPlayer = 0x28u, kTaskFirstReady = 0x2Cu;
constexpr u32 kGameState = 0x8057E760u;      // +0..+3 clear colour, +0xA8 stage id
constexpr u32 kStageIdOffset = 0xA8u;
constexpr u32 kLandFogEnable = 0x1809u;      // land manager + : fog enable byte
constexpr u32 kBlockManageTable = 0x8051DFA8u;
constexpr u32 kFogEntries = 24u, kFogEntrySize = 0x28u, kFogFileSize = kFogEntries * kFogEntrySize;
constexpr u32 kAreaWords = 4u;               // the masks: areas 0..127
constexpr u32 kAreaScan = 0xA8u;             // the original asks about areas 0..167

// Callees (not owned here).
constexpr u32 kCameraManagerGet = 0x8000DCC0u;   // cache r13 + 0x2B68
constexpr u32 kCameraManagerCache = 0x2B68u;
constexpr u32 kLandManagerGet = 0x8003A868u;     // cache r13 + 0x2B5C
constexpr u32 kLandManagerCache = 0x2B5Cu;
constexpr u32 kAreaVisible = 0x8003AA58u;        // (TBlockManage*, area, mode)
constexpr u32 kSwapWords = 0x80043D34u;          // in-place u32 byte swap
constexpr u32 kFileSystemGet = 0x80037200u;
constexpr u32 kBackgroundRead = 0x8004506Cu;     // (fs, request*, 1) -> u8 ok
constexpr u32 kRwFree = 0x80049B5Cu;
constexpr u32 kTaskConstruct = 0x8004F014u;
constexpr u32 kTaskDestruct = 0x8004EF18u;
constexpr u32 kOperatorDelete = 0x803A1334u;
constexpr u32 kSprintf = 0x803AA248u;
constexpr u32 kCameraSetNear = 0x804865A0u;
constexpr u32 kCameraSetFar = 0x8048665Cu;
constexpr u32 kRwGlobalsPointer = 0x615Cu;       // r13 + : RwGlobals*; +0x20 RenderStateSet, +0x24 RenderStateGet
constexpr u32 kRenderStateSetSlot = 0x20u, kRenderStateGetSlot = 0x24u;
constexpr u32 kFogColourState = 0xFu, kFogTypeState = 0x10u;
constexpr u32 kCameraNear = 0x80u, kCameraFar = 0x84u, kCameraFogStart = 0x88u;
constexpr u32 kEventScriptState = 0x04u, kEventScriptBuffer = 0x08u, kEventSavedFar = 0x0Cu, kEventPath = 0x10u;
constexpr u32 kEventIdWord = 0x3E48u;            // r13 + : the event id
constexpr u32 kEventCommands = 0x188u, kEventCommandSize = 0x80u, kEventCommandFar = 0x44u;

// Constants (VERIFIED: r2 = 0x805FA780).
constexpr float kRetain = 0.98f;         // 0x805F5C50 = 0x3F7AE148
constexpr float kAdmit = 0.02f;          // 0x805F5C54 = 0x3CA3D70A
constexpr float kFirstNear = 1.0f;       // 0x805F5C48 (also the near clamp and the fog start of the first frame)
constexpr float kFirstFar = 30000.0f;    // 0x805F5C4C
constexpr float kEndDefaultBelow = 1.0f; // 0x805F5C30: +0x20 < 1 -> far
constexpr float kEventFar = 30000.0f;    // 0x805F5E68

// ---- pure rules --------------------------------------------------------------------------------------------------

// One .fog entry as the guest holds it after the loader (words in host order).
struct Entry {
    u32 mask[kAreaWords] = {0, 0, 0, 0};
    float near_plane = 0.0f, far_plane = 0.0f;
    u32 on = 0;                 // exactly 1 counts as fog on
    float start = 0.0f, end = 0.0f;
    u8 lane[3] = {0, 0, 0};     // +0x24, +0x25, +0x26 (the file's B, G, R)
};

// The area set the selection reads: bit (a & 31) of word (a >> 5) for areas 0..127.
using AreaSet = std::array<u32, kAreaWords>;

// 0x8016A858..0x8016A864: entry i is active iff any of its mask words meets the area set.
bool entry_active(const Entry& e, const AreaSet& areas) noexcept;

struct EaseInput {
    float near_plane = 0.0f, far_plane = 0.0f, fog_start = 0.0f;  // the camera's +0x80 / +0x84 / +0x88
    u32 colour_word = 0;                                          // FOGCOLOR as read back
    bool first_ready = false;                                     // task +0x2C
    bool flush = true;                                            // FPSCR[NI] (OSInit sets it)
};
struct EaseResult {
    unsigned n = 0, m = 0;
    float near_plane = 0.0f, far_plane = 0.0f;  // valid when n > 0 (SetNear then SetFar)
    float fog_start = 0.0f;                     // valid when m > 0
    u8 lane[3] = {0, 0, 0};                     // valid when m > 0: the bytes of the new FOGCOLOR word, high first
    u32 whole[3] = {0, 0, 0};                   // the fctiwz integers the bytes come from (stored whole on the stack)
    u32 colour_word = 0;                        // lane0 << 24 | lane1 << 16 | lane2 << 8 (byte 3 = 0)
};
// 0x8016A9B8..0x8016AC0C, bit for bit.
EaseResult ease(const Entry* entries, const u8* active, const EaseInput& in) noexcept;

// fctiwz on a single held in a double register: truncation, NaN and below -2^31 -> 0x80000000, at or above 2^31 ->
// 0x7FFFFFFF (0x80000000 in non-IEEE mode).
s32 fctiwz(double value, bool non_ieee) noexcept;

// EventScr_Tick 0x80174254..0x80174288: a command's far plane, from the word at +0x44 as the tick reads it
// (big-endian `lwz`): SetFar((float)(s32)word) when (s32)word > 1, nothing otherwise.
std::optional<float> event_far_of(u32 word_as_read) noexcept;

// "stg%04d/stg%04d.fog" / "event/event%04d.scr" as MSL's sprintf writes them (NUL included).
std::string fog_path(s32 stage_id);
std::string event_path(s32 event_id);

// The RW GameCube driver's fog state block (static 0x805E42D0 +0x10..+0x30) and its handlers.
struct GxFogCall {
    u32 type = 0;  // GX fog type (0 none, 2 perspective linear)
    float startz = 0.0f, endz = 0.0f, nearz = 0.0f, farz = 0.0f;
    u8 colour[4] = {0, 0, 0, 0};  // GXColor r, g, b, a
};
struct FogCamera {      // RwGlobals->curCamera (+0x80 near, +0x84 far, +0x88 fog start)
    float near_plane = 0.0f, far_plane = 0.0f, fog_start = 0.0f;
};
class GxFogDevice {
public:
    // _rwGCDeviceStart 0x804981E8's fog part: no GXSetFog.
    void reset() noexcept { *this = GxFogDevice{}; }
    // RenderStateSet cases 0xE..0x11 (0x80498990 / 0x80498A80 / 0x80498AF8 / 0x80498B64). `camera` NULL = no current
    // camera (FOGENABLE tests it; FOGCOLOR / FOGTYPE dereference it without a test: the caller must pass one).
    // Returns the handler's result (1 / 0) and the GXSetFog it issued, if any.
    u32 set(u32 state, u32 value, const FogCamera* camera, std::optional<GxFogCall>* issued) noexcept;
    // The internal enable 0x804986B8 (the camera clear's off / re-arm): case 0xE's body.
    void enable(u32 on, const FogCamera* camera, std::optional<GxFogCall>* issued) noexcept;
    // RenderStateGet cases 0xE..0x11: true and *out when the case writes, false (nothing written) for FOGDENSITY.
    bool get(u32 state, u32* out) const noexcept;

    // The block, as 0x805E42D0 holds it.
    s32 enabled = 0;           // +0x10
    s32 type = 1;              // +0x14 (RW: 1 linear)
    u32 rw_colour = 0;         // +0x18 the raw FOGCOLOR word
    u8 gx_colour[4] = {0, 0, 0, 0};  // +0x1C r, g, b, a decoded from 0xAARRGGBB
    s32 custom_end = 0;        // +0x20 (never set by the game)
    float startz = 5.0f, endz = 10.0f, nearz = 0.05f, farz = 10.0f;  // +0x24 .. +0x30
};
constexpr u32 kGxFogDeviceBlock = 0x805E42D0u;
constexpr u32 kGxFogTypeTable = 0x8056FA18u;  // {0, 2, 4, 5}
constexpr u32 kRenderStateSet = 0x80498954u, kRenderStateGet = 0x804984C4u, kDriverFogEnable = 0x804986B8u;
constexpr u32 kGxSetFog = 0x80399A0Cu;

// ---- the Far World seam ------------------------------------------------------------------------------------------

struct Run {
    u32 task = 0;          // the TFogSet
    u32 data = 0;          // the .fog data (manager +4)
    const u8* active = nullptr;  // the 24 flags this run computed
    bool first_ready = false;    // task +0x2C as the run found it
};
using RunObserver = void (*)(void* context, Cpu& c, const Run& run);
// One observer (the RW driver's erratum E5); nullptr removes it. Called by the native exec after the selection, at the
// point of the original FOGCOLOR read-back.
void set_run_observer(RunObserver observer, void* context) noexcept;
// Whether the native exec owns 0x8016A904 (the driver then does not step E5 from the read-back).
bool exec_owned() noexcept;

// ---- guest owners ------------------------------------------------------------------------------------------------

// 0x8003AA58 mode 1 (area 03): TBlockManage's current buffer says the area is visible.
bool area_visible(Cpu& c, u32 block_manage, u32 area);
// The selection (0x8016A788's effect without its stack): the flags for TFogSet `task`. Returns false when the
// TBlockManage pointer is NULL (the original then leaves the flags untouched).
bool select_entries(Cpu& c, u32 task, u8 flags[kFogEntries]);
// Reads entry i of the guest .fog data.
Entry read_entry(Cpu& c, u32 data, u32 index);

// The owner bodies (r3.. as the original's arguments; results in r3). Each returns false only when a guest call
// stopped the run.
bool serve_exec(Cpu& c);
bool serve_select(Cpu& c);
bool serve_manager_get(Cpu& c);
bool serve_manager_init(Cpu& c);
bool serve_build_path(Cpu& c);
bool serve_release(Cpu& c);
bool serve_request_load(Cpu& c);
bool serve_clear_outputs(Cpu& c);
bool serve_on_loaded(Cpu& c);
bool serve_constructor(Cpu& c);
bool serve_destructor(Cpu& c);
bool serve_event_script_loaded(Cpu& c);
bool serve_event_start(Cpu& c);
bool serve_event_end(Cpu& c);

struct Owners {
    struct Address {
        u32 address;
        const char* name;
        bool (*serve)(Cpu&);
    };
    static const Address* addresses(std::size_t& count) noexcept;
};

struct Options {
    bool e6 = false;  // erratum E6 (D4) inside the .scr completion owner (game_errata.h)
};
// Installs every owner. `options.e6`: the .scr owner stores the authored far planes first (E6).
void install(Cpu& cpu, const Options& options);
void set_e6(bool on) noexcept;
// Default on; SHADOW_NATIVE_FOG=0 leaves the original guest code (the baseline for an A/B).
bool requested() noexcept;

struct Stats {
    u64 execs = 0, ease_runs = 0, event_far_fixed = 0;
};
const Stats& stats() noexcept;

// Negative controls for fog_contract_tests only: each fault is a plausible wrong implementation the oracle must catch.
namespace testing {
enum class Fault : u8 {
    None,
    UnfusedEase,       // 0.98 * x rounded, then + 0.02 * q (two roundings)
    RoundedLanes,      // lanes rounded to nearest instead of fctiwz's truncation
    NoNearClamp,       // near may fall below 1
    IgnoreFirstReady,  // the first ready frame does not start from (1, 30000, 1)
    ClearInLaneOrder,  // clear colour bytes in lane order (the authored order) instead of R,G,B = lanes 2,1,0
    SwapEventFar,      // the .scr completion swaps +0x44 too (D4 "fixed" in the guest)
    DeviceColourRgba,  // the driver decodes FOGCOLOR as 0xRRGGBBAA
};
void set_fault(Fault fault) noexcept;
}  // namespace testing

}  // namespace gekko::fog
