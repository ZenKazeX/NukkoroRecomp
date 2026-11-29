// The layout-object manager, served natively. Contract: include/gekko/native_set_manager.h,
// docs/distance-streaming/setobj/README.md. Every function below names the original it serves and follows its
// instruction order where the order is observable (stores that a later load of the same function re-reads, guest
// calls, the order of slots); the comments cite the instructions where the behaviour is not obvious.

#include "gekko/native_set_manager.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

#include "gekko/cpu.h"
#include "gekko/native_guest_call.h"
#include "gekko/native_object_range.h"

namespace gekko {

namespace {

using setobj::flag::kAlwaysInRange;
using setobj::flag::kDataError;
using setobj::flag::kDetach;
using setobj::flag::kEdited;
using setobj::flag::kEnabled;
using setobj::flag::kHeld;
using setobj::flag::kKilled;
using setobj::flag::kKilledForGood;
using setobj::flag::kLayerDs1;
using setobj::flag::kLeaveRequest;
using setobj::flag::kLive;
using setobj::flag::kOwnedMisc;
using setobj::flag::kRespawnArmed;
using setobj::flag::kRespawnWhenOut;
using setobj::flag::kResurrect;
using setobj::flag::kStaysOffAfterRestart;
using setobj::flag::kSurvivesRestart;

// ---- guest layout (area 01 section 4) ----------------------------------------------------------------------------
// SetManager (0x42C).
constexpr u32 kMgrCount = 0x000u, kMgrFactoryCount = 0x004u, kMgrLive = 0x008u, kMgrSetIdCount = 0x00Cu,
              kMgrSetIdRecords = 0x010u, kMgrTable = 0x014u, kMgrSlots = 0x018u, kMgrHeads = 0x01Cu,
              kMgrEntries = 0x41Cu, kMgrPool = 0x420u, kMgrPoolUsed = 0x424u, kMgrMode = 0x428u;
constexpr u32 kSlotCount = 0x800u, kSlotBytes = 0x20u, kEntryBytes = 0x2Cu, kLinkGroups = 0x100u;
constexpr u32 kEntriesBytes = kSlotCount * kEntryBytes;  // 0x16000
constexpr u32 kPoolBytes = 0x10000u;
// Slot (0x20).
constexpr u32 kSlotEntry = 0x00u, kSlotPrev = 0x04u, kSlotNext = 0x08u, kSlotObject = 0x0Cu, kSlotFactory = 0x10u,
              kSlotAux = 0x14u, kSlotHandle = 0x18u;
// Entry (0x2C).
constexpr u32 kEntryRot = 0x0Cu, kEntryFlags = 0x18u, kEntrySaved = 0x1Cu, kEntryClass = 0x20u, kEntryLink = 0x22u,
              kEntryRange = 0x23u, kEntryMiscSize = 0x24u, kEntryMisc = 0x28u;
// Factory (0x28).
constexpr u32 kFactoryPreload = 0x04u, kFactoryRelease = 0x08u, kFactoryCreate = 0x0Cu, kFactoryId = 0x18u,
              kFactoryUsed = 0x1Bu, kFactoryParams = 0x20u;
// Small data (r13 = 0x805EC500 in the game; read from the CPU).
constexpr u32 kSdaGlobalLeave = 0x3274u, kSdaHolderGuard = 0x3278u, kSdaHolder = 0x327Cu, kSdaHolderCache = 0x3284u,
              kSdaEntryFormat = 0x3288u, kSdaEntryFormatGuard = 0x328Cu, kSdaHeaderFormat = 0x3290u,
              kSdaHeaderFormatGuard = 0x3294u, kSdaSwitchGuard = 0x3298u, kSdaSwitch = 0x329Cu, kSdaSwitchCache = 0x32A0u,
              kSdaCameraList = 0x2B34u, kSdaResource = 0x2B7Cu, kSdaStage = 0x3EC8u;
constexpr u32 kSdaGadgetBase = 0xFFFFB158u;  // r13 - 0x4EA8: the word the Gadget ctor stores at +0
constexpr u32 kR2HeaderFormat = 0xFFFF9A04u;  // r2 - 0x65FC: "ccccii"
// Globals.
constexpr u32 kFactoryTable = 0x8052C1A0u;
constexpr u32 kStageStruct = 0x8057E760u, kStageTwoCameras = 0xB2u, kStageHard = 0x125u;
constexpr u32 kEntryFormat = 0x804B7768u;  // "ffffffiisccii"
constexpr u32 kSetIdName = 0x804B77E8u;    // "setid.bin"
constexpr u32 kSetAdapterStateVtable = 0x80523D20u, kGadgetVtable = 0x8052BFFCu;
constexpr u32 kLinkCtxVtable = 0x8053EF10u, kLinkCtxNearVtable = 0x8053EF04u;
constexpr u32 kHolderDtor = 0x800CBD88u, kHolderDtorRecord = 0x8057B928u;
constexpr u32 kSwitchDtor = 0x800CBB04u, kSwitchDtorRecord = 0x8057B938u;

// Guest functions this code calls (never owned here; the comment names the owner area).
constexpr u32 kInRange = 0x800CA970u;          // NativeObjectRange (Far World's FarPolicy seam)
constexpr u32 kOutOfRange = 0x800C9D54u;       // NativeObjectRange (Far World's FarPolicy seam)
constexpr u32 kRebuildAllLinks = 0x800CAEACu;  // NativeLinkGroups
constexpr u32 kWeakReset = 0x8008D78Cu;        // boost weak_ptr reset
constexpr u32 kHeapFree = 0x80049B5Cu, kHeapAlloc = 0x80049BB8u;  // area 06 allocators
constexpr u32 kFileSystem = 0x80037200u, kReadWholeFile = 0x800450C4u;  // area 07 / 08
constexpr u32 kTaskRoot = 0x8001C4F8u, kMarkGroupsDone = 0x801EB5D4u;
constexpr u32 kTaskCtor = 0x8004F014u, kTaskDtor = 0x8004EF18u, kOperatorDelete = 0x803A1334u;
constexpr u32 kRegisterGlobal = 0x803A1210u, kHolderCtor = 0x800CBDF0u;
constexpr u32 kResourceManager = 0x800122D4u;
constexpr u32 kCameraList = 0x80009548u, kCameraElement = 0x80010244u;
constexpr u32 kSwitchResetUncommitted = 0x80169558u, kSwitchResetAll = 0x801695D8u;

// The owned addresses.
enum : u32 {
    kSetDataError = 0x800C9A78u, kGlobalLeaveClear = 0x800C9A8Cu, kGlobalLeaveSet = 0x800C9AB4u,
    kGlobalLeaveClearAll = 0x800C9ADCu, kGlobalLeaveClearAll2 = 0x800C9B00u, kMarkKilled = 0x800C9C44u,
    kIsGoneForGood = 0x800C9C58u, kDeleteAux = 0x800C9C7Cu, kSetAdapterStateDtor = 0x800C9CD0u, kSetAux = 0x800C9D18u,
    kSlotReset = 0x800C9DD4u, kLeaveRequested = 0x800C9E4Cu, kRemoveRespawnable = 0x800C9EBCu,
    kRemoveKilled = 0x800C9EECu, kRemove = 0x800C9F1Cu, kHolderGet = 0x800C9F6Cu, kRelease = 0x800C9FD0u,
    kBind = 0x800CA0B8u, kClearEdited = 0x800CA0E0u, kEditorActive = 0x800CA0F4u, kIsEdited = 0x800CA0FCu,
    kClassId = 0x800CA10Cu, kMiscPtr = 0x800CA118u, kWriteMisc = 0x800CA150u, kReadMisc = 0x800CA1A4u,
    kLinkU32 = 0x800CA238u, kLinkU8 = 0x800CA248u, kSavedFlags = 0x800CA258u, kFlagsAll = 0x800CA268u,
    kFlagsClear = 0x800CA284u, kFlagsSet = 0x800CA298u, kFlags = 0x800CA2ACu, kRotationRad = 0x800CA2BCu,
    kPosition = 0x800CA2FCu, kForEachSaved = 0x800CA350u, kRestrictClear = 0x800CA430u, kRestrictSet = 0x800CA458u,
    kCommitKills = 0x800CA480u, kRestart = 0x800CA4B4u, kAllLeaveA = 0x800CA57Cu, kFullReset = 0x800CA5C8u,
    kAllLeaveB = 0x800CA640u, kLinkHead = 0x800CA68Cu, kAssignFactories = 0x800CA6B4u,
    kFactoriesRelease = 0x800CA720u, kFactoriesPreload = 0x800CA780u, kFactoriesMarkUsed = 0x800CA7F0u,
    kTrySpawn = 0x800CA8D8u, kSpawnPass2 = 0x800CAA2Cu, kSpawnPass = 0x800CAC08u, kLinkUnlink = 0x800CADB0u,
    kLinkRebuild = 0x800CAE24u, kSetIdFree = 0x800CAEF0u, kClear = 0x800CAF38u, kSetIdLoad = 0x800CB044u,
    kLoadLayer = 0x800CB0ECu, kLoadFile = 0x800CB1A4u, kPathDs1 = 0x800CB62Cu, kPathHrd = 0x800CB65Cu,
    kPathNrm = 0x800CB68Cu, kPathCmn = 0x800CB6BCu, kSetIdRecordSwap = 0x800CB6ECu, kSetIdHeaderSwap = 0x800CB728u,
    kLayoutHeaderSwap = 0x800CB750u, kTaskExec = 0x800CB794u, kHolderForEach = 0x800CB864u,
    kHolderEndEvent = 0x800CB890u, kHolderBeginEvent = 0x800CB8C0u, kHolderCommitKills = 0x800CB8F0u,
    kHolderUnlink = 0x800CB91Cu, kHolderLinkHead = 0x800CB948u, kSpawnGate = 0x800CB97Cu,
    kHolderRestart = 0x800CBA3Cu, kSwitchGet = 0x800CBA84u, kSwitchInstance = 0x800CBAB8u,
    kHolderAllLeaveA = 0x800CBB40u, kHolderFullReset = 0x800CBB80u, kHolderAllLeaveB = 0x800CBBC8u,
    kHolderUnload = 0x800CBC08u, kHolderLoad = 0x800CBC54u,
    kGadgetKill = 0x8015AB4Cu, kGadgetRemove = 0x8015AB78u, kGadgetRemoveRespawnable = 0x8015ABA4u,
    kGadgetSetDataError = 0x8015ABD0u, kGadgetIsOutOfRange = 0x8015ABFCu, kGadgetLeaveRequested = 0x8015AC3Cu,
    kGadgetIsFinished = 0x8015AC7Cu, kGadgetUpdate = 0x8015AD28u, kGadgetDtor = 0x8015AD8Cu, kGadgetCtor = 0x8015AE00u,
    kOutsideAllCameras = 0x80169FC8u,
    kLinkHold = 0x801ED720u, kLinkCtxDtor = 0x801ED778u, kLinkReleaseNear = 0x801ED7C0u, kLinkCtxNearDtor = 0x801ED838u,
    kLinkCtxNearCtor = 0x801ED894u, kLinkRelease = 0x801ED8B8u, kCbHold = 0x801ED910u, kCbReleaseNear = 0x801ED970u,
    kCbRelease = 0x801EDA30u,
};

// The original's own stack frame (stwu r1, -size(r1)), where an owner passes the address of a frame slot to a callee
// that records it: the slot then lies at the original's address whatever r1's alignment.
class OriginalFrame {
public:
    OriginalFrame(Cpu& c, u32 size) : c_(c), sp0_(c.gpr[1]) {
        c_.gpr[1] = sp0_ - size;
        c_.mem_write32(c_.gpr[1], sp0_);
    }
    ~OriginalFrame() { c_.gpr[1] = sp0_; }
    OriginalFrame(const OriginalFrame&) = delete;
    OriginalFrame& operator=(const OriginalFrame&) = delete;

private:
    Cpu& c_;
    u32 sp0_;
};

// A guest call that did not return stops the owner (the run is already stopped by guest_call).
struct Stopped {};

double fpr_double(const Cpu& c, int index) noexcept {
    double d;
    std::memcpy(&d, &c.fpr[index].bits[0], sizeof d);
    return d;
}
// A single-precision result in f1, as the FPU leaves it in both halves (NativeObjectRange's convention).
void return_f32(Cpu& c, float value) noexcept {
    const double wide = static_cast<double>(value);
    u64 bits;
    std::memcpy(&bits, &wide, sizeof bits);
    c.fpr[1].bits[0] = bits;
    c.fpr[1].bits[1] = bits;
}

// The execution context of one owner call.
struct X {
    Cpu& c;
    NativeSetManager& m;

    u32 r32(u32 a) { return c.mem_read32(a); }
    u16 r16(u32 a) { return c.mem_read16(a); }
    u8 r8(u32 a) { return c.mem_read8(a); }
    void w32(u32 a, u32 v) { c.mem_write32(a, v); }
    void w16(u32 a, u16 v) { c.mem_write16(a, v); }
    void w8(u32 a, u8 v) { c.mem_write8(a, v); }
    float rf(u32 a) { return bits_to_float(r32(a)); }
    void wf(u32 a, float v) { w32(a, float_to_bits(v)); }
    u32 sda(u32 offset) const { return c.gpr[13] + offset; }
    u32 call(u32 target, u32 link, std::initializer_list<u32> args) {
        u32 result = 0;
        if (!guest_call(c, target, link, args, result)) throw Stopped{};
        return result;
    }
    void or32(u32 a, u32 bits) { w32(a, r32(a) | bits); }
    void and32(u32 a, u32 mask) { w32(a, r32(a) & mask); }
    void copy(u32 dst, u32 src, u32 size) {  // MSL memcpy on non-overlapping blocks (the domain of every caller here)
        for (u32 i = 0; i < size; ++i) w8(dst + i, r8(src + i));
    }
    void fill(u32 dst, u8 value, u32 size) {
        for (u32 i = 0; i < size; ++i) w8(dst + i, value);
    }
    void swap32_block(u32 at, s32 bytes) {  // 0x80043D34: (bytes + 3) / 4 words, nothing for bytes <= 0
        if (bytes <= 0) return;
        const u32 words = (static_cast<u32>(bytes) + 3u) >> 2;
        for (u32 i = 0; i < words; ++i) {
            const u32 v = r32(at + 4u * i);
            w32(at + 4u * i, (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24));
        }
    }
    // 0x80043C80 with a fixed format: 'c' one byte, 's' a halfword aligned to 2, 'i' / 'f' a word aligned to 4.
    void swap_format(u32 at, const char* format, s32 count) {
        for (s32 n = 0; n < count; ++n) {
            for (const char* f = format; *f != 0; ++f) {
                if (*f == 'c') {
                    at += 1u;
                } else if (*f == 's') {
                    at = (at + 1u) & ~1u;
                    const u16 v = r16(at);
                    w16(at, static_cast<u16>((v >> 8) | (v << 8)));
                    at += 2u;
                } else {
                    at = (at + 3u) & ~3u;
                    swap32_block(at, 4);
                    at += 4u;
                }
            }
        }
    }
};

// Return addresses inside the original functions, handed to guest_call as the callee's LR (never fetched).
constexpr u32 kLink800C9CB4 = 0x800C9CB4u;  // liveness-roots: value-only
constexpr u32 kLink800C9D00 = 0x800C9D00u;  // liveness-roots: value-only
constexpr u32 kLink800C9E0C = 0x800C9E0Cu;  // liveness-roots: value-only
constexpr u32 kLink800C9E30 = 0x800C9E30u;  // liveness-roots: value-only
constexpr u32 kLink800C9F98 = 0x800C9F98u;  // liveness-roots: value-only
constexpr u32 kLink800C9FAC = 0x800C9FACu;  // liveness-roots: value-only
constexpr u32 kLink800CA038 = 0x800CA038u;  // liveness-roots: value-only
constexpr u32 kLink800CA060 = 0x800CA060u;  // liveness-roots: value-only
constexpr u32 kLink800CA0A4 = 0x800CA0A4u;  // liveness-roots: value-only
constexpr u32 kLink800CA3B8 = 0x800CA3B8u;  // liveness-roots: value-only
constexpr u32 kLink800CA404 = 0x800CA404u;  // liveness-roots: value-only
constexpr u32 kLink800CA568 = 0x800CA568u;  // liveness-roots: value-only
constexpr u32 kLink800CA5B4 = 0x800CA5B4u;  // liveness-roots: value-only
constexpr u32 kLink800CA5B8 = 0x800CA5B8u;  // liveness-roots: value-only
constexpr u32 kLink800CA62C = 0x800CA62Cu;  // liveness-roots: value-only
constexpr u32 kLink800CA678 = 0x800CA678u;  // liveness-roots: value-only
constexpr u32 kLink800CA67C = 0x800CA67Cu;  // liveness-roots: value-only
constexpr u32 kLink800CA75C = 0x800CA75Cu;  // liveness-roots: value-only
constexpr u32 kLink800CA7C4 = 0x800CA7C4u;  // liveness-roots: value-only
constexpr u32 kLink800CA914 = 0x800CA914u;  // liveness-roots: value-only
constexpr u32 kLink800CA950 = 0x800CA950u;  // liveness-roots: value-only
constexpr u32 kLink800CAB80 = 0x800CAB80u;  // liveness-roots: value-only
constexpr u32 kLink800CAB98 = 0x800CAB98u;  // liveness-roots: value-only
constexpr u32 kLink800CAD58 = 0x800CAD58u;  // liveness-roots: value-only
constexpr u32 kLink800CAF14 = 0x800CAF14u;  // liveness-roots: value-only
constexpr u32 kLink800CAF78 = 0x800CAF78u;  // liveness-roots: value-only
constexpr u32 kLink800CB060 = 0x800CB060u;  // liveness-roots: value-only
constexpr u32 kLink800CB06C = 0x800CB06Cu;  // liveness-roots: value-only
constexpr u32 kLink800CB08C = 0x800CB08Cu;  // liveness-roots: value-only
constexpr u32 kLink800CB0D4 = 0x800CB0D4u;  // liveness-roots: value-only
constexpr u32 kLink800CB1C0 = 0x800CB1C0u;  // liveness-roots: value-only
constexpr u32 kLink800CB1CC = 0x800CB1CCu;  // liveness-roots: value-only
constexpr u32 kLink800CB1F8 = 0x800CB1F8u;  // liveness-roots: value-only
constexpr u32 kLink800CB350 = 0x800CB350u;  // liveness-roots: value-only
constexpr u32 kLink800CB358 = 0x800CB358u;  // liveness-roots: value-only
constexpr u32 kLink800CB9B8 = 0x800CB9B8u;  // liveness-roots: value-only
constexpr u32 kLink800CB9DC = 0x800CB9DCu;  // liveness-roots: value-only
constexpr u32 kLink800CB9E4 = 0x800CB9E4u;  // liveness-roots: value-only
constexpr u32 kLink800CB9EC = 0x800CB9ECu;  // liveness-roots: value-only
constexpr u32 kLink800CB9F4 = 0x800CB9F4u;  // liveness-roots: value-only
constexpr u32 kLink800CBA10 = 0x800CBA10u;  // liveness-roots: value-only
constexpr u32 kLink800CBA18 = 0x800CBA18u;  // liveness-roots: value-only
constexpr u32 kLink800CBA70 = 0x800CBA70u;  // liveness-roots: value-only
constexpr u32 kLink800CBAE8 = 0x800CBAE8u;  // liveness-roots: value-only
constexpr u32 kLink800CBBB4 = 0x800CBBB4u;  // liveness-roots: value-only
constexpr u32 kLink8015AC18 = 0x8015AC18u;  // liveness-roots: value-only
constexpr u32 kLink8015ACE0 = 0x8015ACE0u;  // liveness-roots: value-only
constexpr u32 kLink8015AD54 = 0x8015AD54u;  // liveness-roots: value-only
constexpr u32 kLink8015AD74 = 0x8015AD74u;  // liveness-roots: value-only
constexpr u32 kLink8015ADD8 = 0x8015ADD8u;  // liveness-roots: value-only
constexpr u32 kLink8015ADE8 = 0x8015ADE8u;  // liveness-roots: value-only
constexpr u32 kLink8015AE1C = 0x8015AE1Cu;  // liveness-roots: value-only
constexpr u32 kLink8016A000 = 0x8016A000u;  // liveness-roots: value-only
constexpr u32 kLink8016A008 = 0x8016A008u;  // liveness-roots: value-only
constexpr u32 kLink8016A030 = 0x8016A030u;  // liveness-roots: value-only
constexpr u32 kLink8016A038 = 0x8016A038u;  // liveness-roots: value-only
constexpr u32 kLink8016A068 = 0x8016A068u;  // liveness-roots: value-only
constexpr u32 kLink8016A070 = 0x8016A070u;  // liveness-roots: value-only
constexpr u32 kLink801ED7A8 = 0x801ED7A8u;  // liveness-roots: value-only
constexpr u32 kLink801ED87C = 0x801ED87Cu;  // liveness-roots: value-only
constexpr u32 kLink801ED9C8 = 0x801ED9C8u;  // liveness-roots: value-only

// ---- slot API --------------------------------------------------------------------------------------------------

u32 entry_of(X& x, u32 slot) { return x.r32(slot + kSlotEntry); }

// 0x800C9C7C: delete the slot's aux object (vtable +8, argument 1) and clear the pointer. `link` is the return address
// of the virtual call in the original function that runs this sequence.
void delete_aux(X& x, u32 slot, u32 link) {
    const u32 aux = x.r32(slot + kSlotAux);
    if (aux == 0u) return;
    const u32 dtor = x.r32(x.r32(aux) + 8u);
    x.call(dtor, link, {aux, 1u});
    x.w32(slot + kSlotAux, 0u);
}

// 0x800C9F6C: the holder {SetManager*, u8 enabled} at r13+0x327C, created on first use.
u32 holder_get(X& x) {
    if (x.r32(x.sda(kSdaHolderCache)) == 0u) {
        if (static_cast<s8>(x.r8(x.sda(kSdaHolderGuard))) == 0) {
            const u32 holder = x.call(kHolderCtor, kLink800C9F98, {x.sda(kSdaHolder)});
            x.call(kRegisterGlobal, kLink800C9FAC, {holder, kHolderDtor, kHolderDtorRecord});
            x.w8(x.sda(kSdaHolderGuard), 1u);
        }
        x.w32(x.sda(kSdaHolderCache), x.sda(kSdaHolder));
    }
    return x.r32(x.sda(kSdaHolderCache));
}

// 0x800C9FD0: the object leaves its slot.
void slot_release(X& x, u32 slot) {
    x.and32(entry_of(x, slot) + kEntryFlags, ~kLive);
    x.and32(entry_of(x, slot) + kEntryFlags, ~kLeaveRequest);
    if ((x.r32(entry_of(x, slot) + kEntryFlags) & kDetach) != 0u) {  // no setter in retail (area 01 4.2)
        delete_aux(x, slot, kLink800CA038);
        const u32 e = entry_of(x, slot);
        const u32 misc = x.r32(e + kEntryMisc);
        if (misc != 0u) {
            if ((x.r32(e + kEntrySaved) & kOwnedMisc) != 0u) {
                x.call(kHeapFree, kLink800CA060, {misc, e});
                x.and32(entry_of(x, slot) + kEntrySaved, ~kOwnedMisc);
            }
            x.w32(entry_of(x, slot) + kEntryMiscSize, 0u);
            x.w32(entry_of(x, slot) + kEntryMisc, 0u);
        }
        x.and32(entry_of(x, slot) + kEntryFlags, ~kDetach);
    }
    x.w32(slot + kSlotObject, 0u);
    x.call(kWeakReset, kLink800CA0A4, {slot + kSlotHandle});
}

// 0x800CADB0: remove a slot from link list `group` (the head's prev is the tail; removing the tail leaves the head's
// prev pointing at the removed slot - kept).
void link_unlink(X& x, u32 manager, u32 group, u32 slot) {
    if (slot == 0u) return;
    const u32 prev = x.r32(slot + kSlotPrev);
    if (prev == 0u) return;
    const u32 head_at = manager + (group << 2) + kMgrHeads;
    if (x.r32(head_at) == slot) {
        const u32 tail = x.r32(slot + kSlotPrev);
        x.w32(head_at, x.r32(slot + kSlotNext));
        const u32 head = x.r32(head_at);
        if (head != 0u) x.w32(head + kSlotPrev, tail);
    } else {
        x.w32(prev + kSlotNext, x.r32(slot + kSlotNext));
        const u32 next = x.r32(slot + kSlotNext);
        if (next != 0u) x.w32(next + kSlotPrev, x.r32(slot + kSlotPrev));
    }
    x.w32(slot + kSlotPrev, 0u);
    x.w32(slot + kSlotNext, 0u);
}

// 0x800CAE24: rebuild list `group` from every enabled slot of that link id, in slot order.
void link_rebuild(X& x, u32 manager, u32 group) {
    const u32 head_at = manager + (group << 2) + kMgrHeads;
    x.w32(head_at, 0u);
    for (u32 i = 0; i < kSlotCount; ++i) {
        const u32 slot = x.r32(manager + kMgrSlots) + i * kSlotBytes;
        const u32 e = x.r32(slot);
        if ((x.r32(e + kEntryFlags) & kEnabled) == 0u) continue;
        if (static_cast<s32>(group) != static_cast<s32>(x.r8(e + kEntryLink))) continue;
        const u32 head = x.r32(head_at);
        if (head == 0u) {
            x.w32(head_at, slot);
            x.w32(slot + kSlotPrev, slot);
            x.w32(slot + kSlotNext, 0u);
        } else {
            const u32 tail = x.r32(head + kSlotPrev);
            x.w32(tail + kSlotNext, slot);
            x.w32(slot + kSlotPrev, tail);
            x.w32(slot + kSlotNext, 0u);
            x.w32(x.r32(head_at) + kSlotPrev, slot);
        }
    }
}

// 0x800C9F1C: disable, release, unlink.
void slot_remove(X& x, u32 slot) {
    x.and32(entry_of(x, slot) + kEntryFlags, ~kEnabled);
    slot_release(x, slot);
    const u32 holder = holder_get(x);
    const u32 group = x.r8(entry_of(x, slot) + kEntryLink);
    const u32 manager = x.r32(holder);
    if (manager != 0u) link_unlink(x, manager, group, slot);
}

// 0x800C9E4C.
bool leave_requested(X& x, u32 slot) {
    if ((x.r32(x.sda(kSdaGlobalLeave)) & 1u) != 0u && (x.r32(entry_of(x, slot) + kEntryFlags) & kLayerDs1) == 0u)
        return true;
    return (x.r32(entry_of(x, slot) + kEntryFlags) & kLeaveRequest) != 0u;
}

// 0x800C9DD4.
void slot_reset(X& x, u32 slot) {
    x.w32(slot + kSlotEntry, 0u);
    x.w32(slot + kSlotPrev, 0u);
    x.w32(slot + kSlotNext, 0u);
    x.w32(slot + kSlotObject, 0u);
    x.w32(slot + kSlotFactory, 0xFFFFFFFFu);
    x.call(kWeakReset, kLink800C9E0C, {slot + kSlotHandle, 0u});
    delete_aux(x, slot, kLink800C9E30);
}

void slot_bind(X& x, u32 slot, u32 object) {
    x.or32(entry_of(x, slot) + kEntryFlags, kLive);
    x.and32(entry_of(x, slot) + kEntryFlags, ~kLeaveRequest);
    x.w32(slot + kSlotObject, object);
}

// The camera-list eye i (0x80009548 then 0x80010244: element i's object + 8). Read directly when the list exists and
// holds the element (the copy / release of the element's shared_ptr is net zero); otherwise the original getters run
// (the list is created on first use; a missing element stops in the original's assert).
u32 camera_eye(X& x, u32 index, u32 link_list, u32 link_element) {
    const u32 list = x.r32(x.sda(kSdaCameraList));
    if (list != 0u && index < x.r32(list + 8u)) return x.r32(x.r32(list + 0xCu) + index * 8u) + 8u;
    const u32 l = x.call(kCameraList, link_list, {});
    return x.call(kCameraElement, link_element, {l, index});
}

setobj::Vec3 read_vec(X& x, u32 at) { return {x.rf(at), x.rf(at + 4u), x.rf(at + 8u)}; }

// ---- the pass ------------------------------------------------------------------------------------------------

// 0x800CA8D8 TrySpawn(manager, slot, point).
bool try_spawn(X& x, u32 manager, u32 slot, u32 point) {
    const u32 e = x.r32(slot);
    const u32 f = x.r32(e + kEntryFlags);
    if ((f & kLive) != 0u || (f & kHeld) != 0u) return false;
    // InRange through its address: NativeObjectRange owns it in the game and keys its spawn bookkeeping (and Far
    // World's spawn policy) on this return address.
    if ((x.call(kInRange, kLink800CA914, {manager, slot, point}) & 0xFFu) == 0u) return false;
    x.w32(e + kEntryFlags, x.r32(e + kEntryFlags) & setobj::flag::kTrySpawnClear);
    const u32 index = x.r32(slot + kSlotFactory);
    const u32 factory = x.r32(x.r32(manager + kMgrTable) + (index << 2));
    const u32 create = x.r32(factory + kFactoryCreate);
    x.call(create, kLink800CA950, {slot, factory, point, f});
    ++x.m.mutable_stats().creates;
    return true;
}

// 0x800CAC08 (one eye) and 0x800CAA2C (two eyes).
void spawn_pass(X& x, u32 manager, const u32* eyes, u32 eye_count) {
    if (setobj::ExtendedRange* policy = x.m.extended_range())
        policy->pass_starting(manager, std::span<const u32>(eyes, eye_count));
    if (x.r32(manager + kMgrTable) == 0u) return;
    ++x.m.mutable_stats().passes;
    setobj::ExtendedRange* const policy = x.m.extended_range();
    const bool two = eye_count == 2u;
    u32 slot = x.r32(manager + kMgrSlots);
    x.w32(manager + kMgrLive, 0u);
    for (u32 i = 0; i < kSlotCount; ++i, slot += kSlotBytes) {
        const u32 e = x.r32(slot);
        const bool restricted = (x.r32(manager + kMgrMode) & 1u) != 0u;
        if (restricted && e != 0u && (x.r32(e + kEntryFlags) & kLayerDs1) == 0u) continue;
        if (e != 0u && (x.r32(e + kEntryFlags) & kLive) != 0u) {
            x.w32(manager + kMgrLive, x.r32(manager + kMgrLive) + 1u);
            if (policy != nullptr) {
                const setobj::SlotView view{slot, e, i, x.r32(e + kEntryFlags)};
                if (policy->holds_extended_life(view) &&
                    NativeSetManager::original_would_spawn(x.c, manager, slot, eyes, eye_count)) {
                    ++x.m.mutable_stats().orig_seen;
                    policy->orig_seen(view);
                }
            }
            continue;
        }
        const u32 f = x.r32(e + kEntryFlags);
        if ((f & kEnabled) != 0u) {
            if (static_cast<s32>(x.r32(slot + kSlotFactory)) >= 0) {
                if (!try_spawn(x, manager, slot, eyes[0]) && two) try_spawn(x, manager, slot, eyes[1]);
            }
            continue;
        }
        const u32 s = x.r32(e + kEntrySaved);
        if ((s & 1u) == 0u) continue;
        if ((f & kRespawnArmed) != 0u) {
            const u32 carry = f & setobj::flag::kRestoreCarry;
            x.w32(e + kEntryFlags, s);
            x.w32(e + kEntryFlags, x.r32(e + kEntryFlags) | (carry | kEnabled));
            x.and32(e + kEntryFlags, ~kRespawnArmed);
            link_rebuild(x, manager, x.r8(e + kEntryLink));
            ++x.m.mutable_stats().restores;
            continue;
        }
        if ((f & kResurrect) != 0u) {
            x.w32(e + kEntryFlags, s);
            x.or32(e + kEntryFlags, kEnabled);
            x.and32(e + kEntryFlags, setobj::flag::kResurrectClear);
            link_rebuild(x, manager, x.r8(e + kEntryLink));
            ++x.m.mutable_stats().restores;
            continue;
        }
        if ((f & kRespawnWhenOut) != 0u) {
            if ((x.call(kInRange, two ? kLink800CAB80 : kLink800CAD58, {manager, slot, eyes[0]}) & 0xFFu) != 0u) continue;
            if (two && (x.call(kInRange, kLink800CAB98, {manager, slot, eyes[1]}) & 0xFFu) != 0u) continue;
            x.or32(e + kEntryFlags, kRespawnArmed);
            ++x.m.mutable_stats().arms;
        }
    }
    if (policy != nullptr) policy->extended_pass(manager, std::span<const u32>(eyes, eye_count));
}

// 0x800CB97C SpawnGate(holder): holder enabled, a manager, the stage running, no resource pending; then the pass with
// camera-list eye 0 (and 1 with two viewports, byte 0x8057E812).
void spawn_gate(X& x, u32 holder) {
    if (x.r8(holder + 4u) == 0u || x.r32(holder) == 0u) {
        ++x.m.mutable_stats().gate_closed;
        return;
    }
    // 0x801780AC (area 06): the stage object's running byte.
    const u32 stage = x.r32(x.sda(kSdaStage));
    if (stage == 0u || x.r8(stage + 0x14u) == 0u) {
        ++x.m.mutable_stats().gate_closed;
        return;
    }
    u32 resources = x.r32(x.sda(kSdaResource));
    if (resources == 0u) resources = x.call(kResourceManager, kLink800CB9B8, {});
    s32 pending = static_cast<s32>(x.r32(resources + 0x10u));
    if (setobj::ExtendedRange* policy = x.m.extended_range()) pending -= static_cast<s32>(policy->extended_pending());
    if (pending != 0) {
        ++x.m.mutable_stats().gate_closed;
        return;
    }
    if (x.r8(kStageStruct + kStageTwoCameras) != 0u) {
        const u32 eye0 = camera_eye(x, 0u, kLink800CB9DC, kLink800CB9E4);
        const u32 eye1 = camera_eye(x, 1u, kLink800CB9EC, kLink800CB9F4);
        const u32 eyes[2] = {eye0, eye1};
        spawn_pass(x, x.r32(holder), eyes, 2u);
    } else {
        const u32 eye0 = camera_eye(x, 0u, kLink800CBA10, kLink800CBA18);
        spawn_pass(x, x.r32(holder), &eye0, 1u);
    }
}

// ---- manager-wide operations -------------------------------------------------------------------------------------

// 0x800CA350 ForEachSaved(manager, callback, context): every slot whose SAVED flags have bit 0 and (link < 0, or the
// entry's link == link & 0xFF); stops when the callback returns 0. The link API's three callbacks run natively.
u32 cb_hold(X& x, u32 slot, u32 context);
u32 cb_release_near(X& x, u32 slot, u32 context);
u32 cb_release(X& x, u32 slot, u32 context);

u32 run_callback(X& x, u32 callback, u32 slot, u32 context, u32 link) {
    switch (callback) {
        case kCbHold: return cb_hold(x, slot, context);
        case kCbReleaseNear: return cb_release_near(x, slot, context);
        case kCbRelease: return cb_release(x, slot, context);
        default: return x.call(callback, link, {slot, context});
    }
}

void for_each_saved(X& x, u32 manager, u32 callback, u32 context) {
    const s32 link = static_cast<s32>(x.r32(context));
    const bool any = link < 0;
    const u32 group = static_cast<u32>(link) & 0xFFu;
    for (u32 i = 0; i < kSlotCount; ++i) {
        const u32 slot = x.r32(manager + kMgrSlots) + i * kSlotBytes;
        const u32 e = x.r32(slot);
        if ((x.r32(e + kEntrySaved) & 1u) == 0u) continue;
        if (!any && group != x.r8(e + kEntryLink)) continue;
        if (run_callback(x, callback, slot, context, any ? kLink800CA404 : kLink800CA3B8) == 0u) return;
    }
}

// 0x800CA4B4: checkpoint restart.
void restart_from_checkpoint(X& x, u32 manager) {
    for (u32 i = 0; i < kSlotCount; ++i) {
        const u32 e = x.r32(manager + kMgrEntries) + i * kEntryBytes;
        const u32 s = x.r32(e + kEntrySaved);
        if ((s & kKilledForGood) != 0u) continue;
        const u32 f = x.r32(e + kEntryFlags);
        if ((f & kKilledForGood) != 0u) continue;
        if ((s & kStaysOffAfterRestart) != 0u) {
            x.w32(e + kEntryFlags, s);
            x.and32(x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryFlags, ~kEnabled);
        } else if ((f & kSurvivesRestart) != 0u) {
            x.w32(e + kEntryFlags, s);
            x.or32(x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryFlags, kSurvivesRestart);
        } else {
            x.w32(e + kEntryFlags, s);
            delete_aux(x, x.r32(manager + kMgrSlots) + i * kSlotBytes, kLink800C9CB4);
        }
    }
    x.call(kRebuildAllLinks, kLink800CA568, {manager});
}

// 0x800CA57C / 0x800CA640: every entry asked to leave, every task under groups 11 / 12 / 14 marked done.
void all_leave(X& x, u32 manager, u32 link_root, u32 link_mark) {
    for (u32 i = 0; i < kSlotCount; ++i) x.or32(x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryFlags, kLeaveRequest);
    const u32 root = x.call(kTaskRoot, link_root, {});
    x.call(kMarkGroupsDone, link_mark, {root});
}

// 0x800CA5C8: flags = saved for all, every aux deleted, links rebuilt.
void full_reset(X& x, u32 manager) {
    for (u32 i = 0; i < kSlotCount; ++i) {
        const u32 e = x.r32(manager + kMgrEntries) + i * kEntryBytes;
        x.w32(e + kEntryFlags, x.r32(e + kEntrySaved));
    }
    for (u32 i = 0; i < kSlotCount; ++i) delete_aux(x, x.r32(manager + kMgrSlots) + i * kSlotBytes, kLink800C9CB4);
    x.call(kRebuildAllLinks, kLink800CA62C, {manager});
}

// 0x800CA480.
void commit_kills(X& x, u32 manager) {
    for (u32 i = 0; i < kSlotCount; ++i) {
        const u32 at = x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryFlags;
        const u32 f = x.r32(at);
        if ((f & kKilled) != 0u) x.w32(at, f | kKilledForGood);
    }
}

// The factory table's first-match index per class id, read once (the modern lookup of 0x800CA6B4 / 0x800CA7F0).
struct FactoryIndex {
    std::unordered_map<u32, s32> first;  // id (halfword) -> index
    std::vector<u32> factories;
    FactoryIndex(X& x, u32 table) {
        for (u32 k = 0;; ++k) {
            const u32 f = x.r32(table + 4u * k);
            if (f == 0u) break;
            factories.push_back(f);
            first.try_emplace(x.r16(f + kFactoryId), static_cast<s32>(k));
        }
    }
    s32 index_of(u32 id) const {
        const auto it = first.find(id);
        return it == first.end() ? -1 : it->second;
    }
};

// 0x800CA6B4: slot +0x10 = the first factory index of the entry's class, -1 for none (null entries are skipped).
void assign_factory_indices(X& x, u32 manager) {
    std::optional<FactoryIndex> index;
    for (u32 i = 0; i < kSlotCount; ++i) {
        const u32 slot = x.r32(manager + kMgrSlots) + i * kSlotBytes;
        const u32 e = x.r32(slot);
        if (e == 0u) continue;
        const u32 id = x.r16(e + kEntryClass);
        if (!index) index.emplace(x, x.r32(manager + kMgrTable));
        x.w32(slot + kSlotFactory, static_cast<u32>(index->index_of(id)));
    }
}

// 0x800CA720 / 0x800CA780: the used factories' release / preload, in table order.
void factories_call(X& x, u32 manager, u32 table, bool preload) {
    u32 count = 0;
    for (u32 k = 0;; ++k) {
        const u32 f = x.r32(table + 4u * k);
        if (f == 0u) break;
        ++count;
        if ((x.r8(f + kFactoryUsed) & 1u) == 0u) continue;
        const u32 fn = x.r32(f + (preload ? kFactoryPreload : kFactoryRelease));
        if (fn != 0u) x.call(fn, preload ? kLink800CA7C4 : kLink800CA75C, {f, table});
    }
    if (preload) x.w32(manager + kMgrFactoryCount, count);
}

// 0x800CA7F0 Factories_MarkUsed(manager, table, stage index).
u32 factories_mark_used(X& x, u32 manager, u32 table, s32 stage_index) {
    if (x.r32(manager + kMgrSetIdRecords) == 0u) return 0u;
    for (u32 k = 0;; ++k) {
        const u32 f = x.r32(table + 4u * k);
        if (f == 0u) break;
        x.w8(f + kFactoryUsed, static_cast<u8>(x.r8(f + kFactoryUsed) & 0xFEu));
    }
    const setobj::StageBit bit = setobj::stage_bit(stage_index);
    std::optional<FactoryIndex> index;
    for (s32 n = 0; n < static_cast<s32>(x.r32(manager + kMgrSetIdCount)); ++n) {
        const u32 records = x.r32(manager + kMgrSetIdRecords);
        const u32 record = records + static_cast<u32>(n) * 0xCu;
        if ((x.r32(static_cast<u32>(bit.word_offset) + record + 4u) & bit.mask) == 0u) continue;
        const u32 id = x.r32(record);  // compared as a whole word with the factory's halfword id
        if (!index) index.emplace(x, table);
        if (id > 0xFFFFu) continue;
        const s32 k = index->index_of(id);
        if (k < 0) continue;
        const u32 f = index->factories[static_cast<std::size_t>(k)];
        x.w8(f + kFactoryUsed, static_cast<u8>(x.r8(f + kFactoryUsed) | 1u));
    }
    return 1u;
}

// 0x800CAEF0.
void setid_free(X& x, u32 manager) {
    const u32 records = x.r32(manager + kMgrSetIdRecords);
    if (records != 0u) {
        x.call(kHeapFree, kLink800CAF14, {records});
        x.w32(manager + kMgrSetIdRecords, 0u);
    }
    x.w32(manager + kMgrSetIdCount, 0u);
}

// 0x800CAF38: free owned misc, clear entries, reset and rebind every slot.
void manager_clear(X& x, u32 manager) {
    for (u32 i = 0; i < kSlotCount; ++i) {
        const u32 e = x.r32(manager + kMgrEntries) + i * kEntryBytes;
        if ((x.r32(e + kEntrySaved) & kOwnedMisc) == 0u) continue;
        x.call(kHeapFree, kLink800CAF78, {x.r32(e + kEntryMisc)});
        x.w32(x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryMisc, 0u);
        x.w32(x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryMiscSize, 0u);
    }
    x.fill(x.r32(manager + kMgrEntries), 0u, kEntriesBytes);
    for (u32 i = 0; i < kSlotCount; ++i) slot_reset(x, x.r32(manager + kMgrSlots) + i * kSlotBytes);
    x.w32(manager + kMgrCount, 0u);
    x.w32(manager + kMgrPoolUsed, 0u);
    for (u32 i = 0; i < kSlotCount; ++i) {
        slot_reset(x, x.r32(manager + kMgrSlots) + i * kSlotBytes);
        x.w32(x.r32(manager + kMgrSlots) + i * kSlotBytes, x.r32(manager + kMgrEntries) + i * kEntryBytes);
    }
    x.fill(x.r32(manager + kMgrEntries), 0u, kEntriesBytes);
}

// ---- loading -----------------------------------------------------------------------------------------------------

void stop(X& x, const std::string& why) {
    x.c.request_stop(StopReason::ExecutionFault, "set manager: " + why);
    throw Stopped{};
}

// 0x800CB750: the layout header swap ("ccccii" once; the format pointer is a lazily set static).
void layout_header_swap(X& x, u32 header) {
    if (static_cast<s8>(x.r8(x.sda(kSdaHeaderFormatGuard))) == 0) {
        x.w32(x.sda(kSdaHeaderFormat), x.c.gpr[2] + kR2HeaderFormat);
        x.w8(x.sda(kSdaHeaderFormatGuard), 1u);
    }
    x.swap_format(header, "ccccii", 1);
}

// 0x800CB1A4 Layout_LoadFile(manager, name).
u32 load_file(X& x, u32 manager, u32 name) {
    const u32 fs = x.call(kFileSystem, kLink800CB1C0, {manager, name});
    const u32 file = x.call(kReadWholeFile, kLink800CB1CC, {fs, name, 0u});
    if (file == 0u) return 0u;
    layout_header_swap(x, file);
    if (!(x.r8(file) == 's' && x.r8(file + 1u) == 'k' && x.r8(file + 2u) == 'y' && x.r8(file + 3u) == '2')) {
        x.call(kHeapFree, kLink800CB1F8, {file});
        return 0u;
    }
    const u32 count0 = x.r32(manager + kMgrCount);
    const u32 used = x.r32(manager + kMgrPoolUsed);
    const u32 n = x.r32(file + 4u);
    // Bounds the original does not check (retail data is within them: area 01 6.3); a native stop instead of a heap
    // overrun.
    if (static_cast<u64>(count0) + n > kSlotCount) stop(x, "a layout file overflows the 0x800 entries");
    if (n != 0u) {
        const u32 dst = x.r32(manager + kMgrEntries) + count0 * kEntryBytes;
        x.copy(dst, file + 0xCu, n * kEntryBytes);
        x.w32(manager + kMgrCount, x.r32(manager + kMgrCount) + x.r32(file + 4u));
        if (static_cast<s8>(x.r8(x.sda(kSdaEntryFormatGuard))) == 0) {
            x.w8(x.sda(kSdaEntryFormatGuard), 1u);
            x.w32(x.sda(kSdaEntryFormat), kEntryFormat);
        }
        x.swap_format(x.r32(manager + kMgrEntries) + count0 * kEntryBytes, "ffffffiisccii", static_cast<s32>(x.r32(file + 4u)));
        const u32 total = x.r32(file + 4u);
        if (static_cast<s32>(total) > 0) {
            for (u32 k = 0; k < total; ++k) {
                const u32 e = x.r32(manager + kMgrEntries) + (count0 + k) * kEntryBytes;
                x.w32(e + kEntryFlags, x.r32(e + kEntrySaved));
            }
        }
    }
    const u32 misc_bytes = x.r32(file + 8u);
    if (misc_bytes != 0u) {
        s32 cursor = static_cast<s32>(used) / 4;
        if (static_cast<u64>(static_cast<u32>(cursor)) * 4u + misc_bytes > kPoolBytes)
            stop(x, "a layout file overflows the 0x10000-byte misc pool");
        const u32 at = x.r32(manager + kMgrPool) + static_cast<u32>(cursor) * 4u;
        x.copy(at, file + x.r32(file + 4u) * kEntryBytes + 0xCu, misc_bytes);
        x.swap32_block(x.r32(manager + kMgrPool) + static_cast<u32>(cursor) * 4u, static_cast<s32>(x.r32(file + 8u)));
        const u32 total = x.r32(file + 4u);
        if (static_cast<s32>(total) > 0) {
            for (u32 k = 0; k < total; ++k) {
                const u32 off = (count0 + k) * kEntryBytes;
                x.w32(x.r32(manager + kMgrEntries) + off + kEntryMisc, x.r32(manager + kMgrPool) + static_cast<u32>(cursor) * 4u);
                const u32 size = x.r32(x.r32(manager + kMgrEntries) + off + kEntryMiscSize);
                x.w32(manager + kMgrPoolUsed, x.r32(manager + kMgrPoolUsed) + size);
                cursor += static_cast<s32>(size) / 4;
            }
        }
    }
    x.call(kHeapFree, kLink800CB350, {file});
    x.call(kRebuildAllLinks, kLink800CB358, {manager});
    return 1u;
}

// 0x800CB0EC Layout_LoadLayer(manager, name, set, mask).
u32 load_layer(X& x, u32 manager, u32 name, u32 set, u32 mask) {
    const u32 first = x.r32(manager + kMgrCount);
    if ((load_file(x, manager, name) & 0xFFu) == 0u) return 0u;
    for (u32 k = first; static_cast<s32>(k) < static_cast<s32>(x.r32(manager + kMgrCount)); ++k) {
        const u32 off = k * kEntryBytes;
        x.or32(x.r32(manager + kMgrEntries) + off + kEntryFlags, set);
        x.and32(x.r32(manager + kMgrEntries) + off + kEntryFlags, ~mask);
        x.or32(x.r32(manager + kMgrEntries) + off + kEntrySaved, set);
        x.and32(x.r32(manager + kMgrEntries) + off + kEntrySaved, ~mask);
    }
    return 1u;
}

// 0x800CB044 SetId_Load(manager, name).
u32 setid_load(X& x, u32 manager, u32 name) {
    const u32 fs = x.call(kFileSystem, kLink800CB060, {manager, name});
    u32 file = 0;
    {
        OriginalFrame frame(x.c, 0x20u);  // the original's 0x20-byte frame; it passes r1 + 8 for the size it does not read
        file = x.call(kReadWholeFile, kLink800CB06C, {fs, name, x.c.gpr[1] + 8u});
    }
    x.swap32_block(file + 4u, 4);  // 0x800CB728 (no null check on the file: the original reads through it)
    const u32 count = x.r32(file + 4u);
    x.w32(manager + kMgrSetIdCount, count);
    const u32 bytes = count * 0xCu;
    x.w32(manager + kMgrSetIdRecords, x.call(kHeapAlloc, kLink800CB08C, {bytes, 2u}));
    x.copy(x.r32(manager + kMgrSetIdRecords), file + 8u, bytes);
    for (s32 n = 0; n < static_cast<s32>(x.r32(manager + kMgrSetIdCount)); ++n) {
        const u32 record = x.r32(manager + kMgrSetIdRecords) + static_cast<u32>(n) * 0xCu;
        x.swap32_block(record, 4);       // 0x800CB6EC: the class word,
        x.swap32_block(record + 4u, 8);  // then the two mask words
    }
    x.call(kHeapFree, kLink800CB0D4, {file});
    return 1u;
}

// The four path formatters (sprintf(buffer, "stg%04d/stg%04d_xxx.dat", stage, stage)); returns the character count.
u32 write_path(X& x, u32 buffer, setobj::LayerKind kind, s32 stage) {
    const std::string text = setobj::layout_path(kind, stage);
    for (std::size_t i = 0; i < text.size(); ++i) x.w8(buffer + static_cast<u32>(i), static_cast<u8>(text[i]));
    x.w8(buffer + static_cast<u32>(text.size()), 0u);
    return static_cast<u32>(text.size());
}

// 0x800CBC54 Holder_LoadLayout(holder, stage number, stage index).
void holder_load(X& x, u32 holder, s32 stage, s32 stage_index) {
    x.w32(x.sda(kSdaGlobalLeave), 0u);
    setid_load(x, x.r32(holder), kSetIdName);
    factories_mark_used(x, x.r32(holder), kFactoryTable, stage_index);
    // The original's 0xA0-byte frame and its four 0x20-byte name buffers at r1 + 8 / 0x28 / 0x48 / 0x68: the file
    // system getter and the reader receive their addresses, so they sit where the original puts them.
    OriginalFrame frame(x.c, 0xA0u);
    const u32 sp = x.c.gpr[1];
    const u32 ds1 = sp + 0x08u, nrm = sp + 0x28u, hrd = sp + 0x48u, cmn = sp + 0x68u;
    write_path(x, cmn, setobj::LayerKind::Cmn, stage);
    load_file(x, x.r32(holder), cmn);
    if (x.r8(kStageStruct + kStageHard) != 0u) {
        write_path(x, hrd, setobj::LayerKind::Hrd, stage);
        load_layer(x, x.r32(holder), hrd, 0x4000u, 0xB000u);
    } else {
        write_path(x, nrm, setobj::LayerKind::Nrm, stage);
        load_layer(x, x.r32(holder), nrm, 0x2000u, 0xD000u);
    }
    write_path(x, ds1, setobj::LayerKind::Ds1, stage);
    load_layer(x, x.r32(holder), ds1, 0x8000u, 0x7000u);
    factories_call(x, x.r32(holder), kFactoryTable, true);
    x.w32(x.r32(holder) + kMgrTable, kFactoryTable);
    assign_factory_indices(x, x.r32(holder));
    x.w8(holder + 4u, 1u);
}

// 0x800CBAB8 / 0x800CBA84: the link-switch table (a function-local static).
u32 switch_instance(X& x) {
    if (static_cast<s8>(x.r8(x.sda(kSdaSwitchGuard))) == 0) {
        x.call(kRegisterGlobal, kLink800CBAE8, {x.sda(kSdaSwitch), kSwitchDtor, kSwitchDtorRecord});
        x.w8(x.sda(kSdaSwitchGuard), 1u);
    }
    return x.sda(kSdaSwitch);
}
u32 switch_get(X& x) {
    if (x.r32(x.sda(kSdaSwitchCache)) == 0u) x.w32(x.sda(kSdaSwitchCache), switch_instance(x));
    return x.r32(x.sda(kSdaSwitchCache));
}

// ---- link-group API ----------------------------------------------------------------------------------------------

// 0x801ED910: live -> leave request; always held.
u32 cb_hold(X& x, u32 slot, u32) {
    if ((x.r32(entry_of(x, slot) + kEntryFlags) & kLive) != 0u) x.or32(entry_of(x, slot) + kEntryFlags, kLeaveRequest);
    x.or32(entry_of(x, slot) + kEntryFlags, kHeld);
    return slot;
}

// 0x801EDA30: a disabled entry is asked to resurrect; the hold is lifted.
u32 cb_release(X& x, u32 slot, u32) {
    if ((x.r32(entry_of(x, slot) + kEntryFlags) & kEnabled) == 0u) x.or32(entry_of(x, slot) + kEntryFlags, kResurrect);
    x.and32(entry_of(x, slot) + kEntryFlags, ~kHeld);
    return slot;
}

// 0x801ED970: as cb_release, for entries within the context's XZ radius that the original leave test keeps and that
// are not live.
u32 cb_release_near(X& x, u32 slot, u32 context) {
    const setobj::Vec3 position = read_vec(x, entry_of(x, slot));
    const setobj::Vec3 point = read_vec(x, context + 8u);
    const float d2 = setobj::xz_distance_squared(position, point);
    if (d2 > x.rf(context + 0x14u)) return slot;
    // The leave test through its address (NativeObjectRange; Far World keeps the original test for this caller).
    if ((x.call(kOutOfRange, kLink801ED9C8, {slot}) & 0xFFu) != 0u) return slot;
    const u32 f = x.r32(entry_of(x, slot) + kEntryFlags);
    if ((f & kLive) != 0u) return slot;
    if ((f & kEnabled) == 0u) x.or32(entry_of(x, slot) + kEntryFlags, kResurrect);
    x.and32(entry_of(x, slot) + kEntryFlags, ~kHeld);
    return slot;
}

void holder_for_each(X& x, u32 holder, u32 callback, u32 context) {
    const u32 manager = x.r32(holder);
    if (manager != 0u) for_each_saved(x, manager, callback, context);
}

// 0x801ED720 / 0x801ED8B8: hold / release a link group (the context lives on the guest stack, as the original's).
void link_group(X& x, u32 link, u32 callback) {
    GuestFrame frame(x.c, 0x10u);
    const u32 ctx = frame.base();
    x.w32(ctx, 0u);
    x.w32(ctx + 4u, kLinkCtxVtable);
    x.w32(ctx, link & 0xFFu);
    holder_for_each(x, holder_get(x), callback, ctx);
    x.w32(ctx + 4u, kLinkCtxVtable);
}

// 0x801ED7C0 LinkGroup_ReleaseNear(link, point*, f1 = radius^2).
void link_release_near(X& x, u32 link, u32 point) {
    const float r2 = static_cast<float>(fpr_double(x.c, 1));  // stfs f31: f1 rounded to single
    GuestFrame frame(x.c, 0x20u);
    const u32 ctx = frame.base();
    x.w32(ctx + 4u, kLinkCtxVtable);  // 0x801ED894
    x.w32(ctx, 0u);
    x.w32(ctx + 4u, kLinkCtxNearVtable);
    x.w32(ctx, link & 0xFFu);
    x.w32(ctx + 8u, x.r32(point));  // 0x800091D0: vector assign
    x.w32(ctx + 0xCu, x.r32(point + 4u));
    x.w32(ctx + 0x10u, x.r32(point + 8u));
    x.wf(ctx + 0x14u, r2);
    holder_for_each(x, holder_get(x), kCbReleaseNear, ctx);
    x.w32(ctx + 4u, kLinkCtxNearVtable);  // 0x801ED838(ctx, -1)
    x.w32(ctx + 4u, kLinkCtxVtable);
}

// ---- the camera leave core ---------------------------------------------------------------------------------------

// 0x80169FC8(pos, f1 = R2): 1 iff every measured camera is at least R2 away (fcmpu against f1 as a double).
u32 outside_all_cameras(X& x, u32 position) {
    const double limit = fpr_double(x.c, 1);
    const setobj::Vec3 pos = read_vec(x, position);
    const bool two = x.r8(kStageStruct + kStageTwoCameras) != 0u;
    if (two) {
        u32 out = 1u;
        const u32 eye0 = camera_eye(x, 0u, kLink8016A000, kLink8016A008);
        if (static_cast<double>(setobj::distance_squared(read_vec(x, eye0), pos)) < limit) out = 0u;
        const u32 eye1 = camera_eye(x, 1u, kLink8016A030, kLink8016A038);
        if (static_cast<double>(setobj::distance_squared(read_vec(x, eye1), pos)) < limit) out = 0u;
        return out;
    }
    const u32 eye0 = camera_eye(x, 0u, kLink8016A068, kLink8016A070);
    return static_cast<double>(setobj::distance_squared(read_vec(x, eye0), pos)) < limit ? 0u : 1u;
}

// ---- dispatch ------------------------------------------------------------------------------------------------------

using Serve = void (*)(X&);

struct Owner {
    u32 address;
    const char* name;
    Serve serve;
};

#define R3 x.c.gpr[3]
#define R4 x.c.gpr[4]
#define R5 x.c.gpr[5]
#define R6 x.c.gpr[6]

const Owner kOwners[] = {
    {kSetDataError, "Slot_SetDataError", [](X& x) { x.or32(entry_of(x, R3) + kEntryFlags, kDataError); }},
    {kGlobalLeaveClear, "GlobalLeave_Clear", [](X& x) { x.and32(x.sda(kSdaGlobalLeave), ~1u); }},
    {kGlobalLeaveSet, "GlobalLeave_Set", [](X& x) { x.or32(x.sda(kSdaGlobalLeave), 1u); }},
    {kGlobalLeaveClearAll, "GlobalLeave_ClearAll", [](X& x) { x.w32(x.sda(kSdaGlobalLeave), 0u); }},
    {kGlobalLeaveClearAll2, "GlobalLeave_ClearAll2", [](X& x) { x.w32(x.sda(kSdaGlobalLeave), 0u); }},
    {kMarkKilled, "Slot_MarkKilled", [](X& x) { x.or32(entry_of(x, R3) + kEntryFlags, kKilled); }},
    {kIsGoneForGood, "Slot_IsGoneForGood", [](X& x) {
         const u32 f = x.r32(entry_of(x, R3) + kEntryFlags);
         R3 = (f & kRespawnWhenOut) != 0u ? 0u : ((f & 1u) ^ 1u);
     }},
    {kDeleteAux, "Slot_DeleteAux", [](X& x) { delete_aux(x, R3, kLink800C9CB4); }},
    {kSetAdapterStateDtor, "SetAdapterState::~SetAdapterState", [](X& x) {
         const u32 obj = R3;
         const s16 how = static_cast<s16>(R4 & 0xFFFFu);
         if (obj != 0u) {
             x.w32(obj, kSetAdapterStateVtable);
             if (how > 0) x.call(kOperatorDelete, kLink800C9D00, {obj});
         }
         R3 = obj;
     }},
    {kSetAux, "Slot_SetAux", [](X& x) { x.w32(R3 + kSlotAux, R4); }},
    {kSlotReset, "Slot_Reset", [](X& x) { slot_reset(x, R3); }},
    {kLeaveRequested, "Slot_LeaveRequested", [](X& x) { R3 = leave_requested(x, R3) ? 1u : 0u; }},
    {kRemoveRespawnable, "Slot_RemoveRespawnable", [](X& x) {
         const u32 slot = R3;
         x.or32(entry_of(x, slot) + kEntryFlags, kRespawnWhenOut);
         slot_remove(x, slot);
     }},
    {kRemoveKilled, "Slot_RemoveKilled", [](X& x) {
         const u32 slot = R3;
         x.or32(entry_of(x, slot) + kEntryFlags, kKilled);
         slot_remove(x, slot);
     }},
    {kRemove, "Slot_Remove", [](X& x) { slot_remove(x, R3); }},
    {kHolderGet, "SetManagerHolder_Get", [](X& x) { R3 = holder_get(x); }},
    {kRelease, "Slot_Release", [](X& x) { slot_release(x, R3); }},
    {kBind, "Slot_Bind", [](X& x) { slot_bind(x, R3, R4); }},
    {kClearEdited, "Slot_ClearEdited", [](X& x) { x.and32(entry_of(x, R3) + kEntryFlags, ~kEdited); }},
    {kEditorActive, "Editor_IsActive", [](X& x) { R3 = 0u; }},
    {kIsEdited, "Slot_IsEdited", [](X& x) { R3 = (x.r32(entry_of(x, R3) + kEntryFlags) >> 8) & 1u; }},
    {kClassId, "Slot_ClassId", [](X& x) { R3 = x.r16(entry_of(x, R3) + kEntryClass); }},
    {kMiscPtr, "Slot_MiscPtr", [](X& x) {
         const u32 slot = R3;
         const u32 factory = x.r32(kFactoryTable + (x.r32(slot + kSlotFactory) << 2));
         u32 result = 0u;
         if (x.r32(factory + kFactoryParams) != 0u) result = x.r32(entry_of(x, slot) + kEntryMisc);
         R3 = result;
     }},
    {kWriteMisc, "Slot_WriteMisc", [](X& x) {
         const u32 slot = R3, source = R4, size = R5;
         const u32 e = entry_of(x, slot);
         if (static_cast<s32>(size) == static_cast<s32>(x.r32(e + kEntryMiscSize))) {
             x.and32(e + kEntryFlags, ~kDataError);
             const u32 misc = x.r32(entry_of(x, slot) + kEntryMisc);
             x.copy(misc, source, size);
             R3 = misc;
         } else {
             x.or32(e + kEntryFlags, kDataError);
         }
     }},
    {kReadMisc, "Slot_ReadMisc", [](X& x) {
         const u32 slot = R3, destination = R4, size = R5;
         const u32 e = entry_of(x, slot);
         if (static_cast<s32>(size) == static_cast<s32>(x.r32(e + kEntryMiscSize))) {
             x.and32(e + kEntryFlags, ~kDataError);
             x.copy(destination, x.r32(entry_of(x, slot) + kEntryMisc), size);
             R3 = destination;
         } else {
             x.or32(e + kEntryFlags, kDataError);
         }
     }},
    {kLinkU32, "Slot_LinkU32", [](X& x) { x.w32(R4, x.r8(entry_of(x, R3) + kEntryLink)); }},
    {kLinkU8, "Slot_LinkU8", [](X& x) { x.w8(R4, x.r8(entry_of(x, R3) + kEntryLink)); }},
    {kSavedFlags, "Slot_SavedFlags", [](X& x) { x.w32(R4, x.r32(entry_of(x, R3) + kEntrySaved)); }},
    {kFlagsAll, "Slot_FlagsAll", [](X& x) {
         const u32 mask = R4;
         R3 = (x.r32(entry_of(x, R3) + kEntryFlags) & mask) == mask ? 1u : 0u;
     }},
    {kFlagsClear, "Slot_FlagsClear", [](X& x) { x.and32(entry_of(x, R3) + kEntryFlags, ~R4); }},
    {kFlagsSet, "Slot_FlagsSet", [](X& x) { x.or32(entry_of(x, R3) + kEntryFlags, R4); }},
    {kFlags, "Slot_Flags", [](X& x) { x.w32(R4, x.r32(entry_of(x, R3) + kEntryFlags)); }},
    {kRotationRad, "Slot_RotationRad", [](X& x) {
         const u32 slot = R3, out = R4;
         const float k = setobj::degrees_to_radians_factor();
         x.wf(out, x.rf(entry_of(x, slot) + kEntryRot) * k);
         x.wf(out + 4u, x.rf(entry_of(x, slot) + kEntryRot + 4u) * k);
         x.wf(out + 8u, x.rf(entry_of(x, slot) + kEntryRot + 8u) * k);
     }},
    {kPosition, "Slot_Position", [](X& x) {
         const u32 slot = R3, out = R4;
         x.w32(out, x.r32(entry_of(x, slot)));
         x.w32(out + 4u, x.r32(entry_of(x, slot) + 4u));
         x.w32(out + 8u, x.r32(entry_of(x, slot) + 8u));
     }},
    {kForEachSaved, "SetManager_ForEachSaved", [](X& x) { for_each_saved(x, R3, R4, R5); }},
    {kRestrictClear, "Restrict_Clear", [](X& x) { x.and32(R3 + kMgrMode, ~1u); }},
    {kRestrictSet, "Restrict_Set", [](X& x) { x.or32(R3 + kMgrMode, 1u); }},
    {kCommitKills, "CommitKills", [](X& x) { commit_kills(x, R3); }},
    {kRestart, "RestartFromCheckpoint", [](X& x) { restart_from_checkpoint(x, R3); }},
    {kAllLeaveA, "AllLeave_A", [](X& x) { all_leave(x, R3, kLink800CA5B4, kLink800CA5B8); }},
    {kFullReset, "FullReset", [](X& x) { full_reset(x, R3); }},
    {kAllLeaveB, "AllLeave_B", [](X& x) { all_leave(x, R3, kLink800CA678, kLink800CA67C); }},
    {kLinkHead, "LinkHead", [](X& x) {
         const s32 group = static_cast<s32>(R4);
         R3 = (group >= 0 && group < static_cast<s32>(kLinkGroups)) ? x.r32(R3 + (static_cast<u32>(group) << 2) + kMgrHeads) : 0u;
     }},
    {kAssignFactories, "AssignFactoryIndices", [](X& x) { assign_factory_indices(x, R3); }},
    {kFactoriesRelease, "Factories_Release", [](X& x) { factories_call(x, R3, R4, false); }},
    {kFactoriesPreload, "Factories_Preload", [](X& x) { factories_call(x, R3, R4, true); }},
    {kFactoriesMarkUsed, "Factories_MarkUsed", [](X& x) { R3 = factories_mark_used(x, R3, R4, static_cast<s32>(R5)); }},
    {kTrySpawn, "TrySpawn", [](X& x) { R3 = try_spawn(x, R3, R4, R5) ? 1u : 0u; }},
    {kSpawnPass2, "SpawnPass2P", [](X& x) {
         const u32 eyes[2] = {R4, R5};
         spawn_pass(x, R3, eyes, 2u);
     }},
    {kSpawnPass, "SpawnPass", [](X& x) {
         const u32 eye = R4;
         spawn_pass(x, R3, &eye, 1u);
     }},
    {kLinkUnlink, "LinkList_Unlink", [](X& x) { link_unlink(x, R3, R4, R5); }},
    {kLinkRebuild, "LinkList_Rebuild", [](X& x) { link_rebuild(x, R3, R4); }},
    {kSetIdFree, "SetId_Free", [](X& x) { setid_free(x, R3); }},
    {kClear, "SetManager_Clear", [](X& x) { manager_clear(x, R3); }},
    {kSetIdLoad, "SetId_Load", [](X& x) { R3 = setid_load(x, R3, R4); }},
    {kLoadLayer, "Layout_LoadLayer", [](X& x) { R3 = load_layer(x, R3, R4, R5, R6); }},
    {kLoadFile, "Layout_LoadFile", [](X& x) { R3 = load_file(x, R3, R4); }},
    {kPathDs1, "Path_ds1", [](X& x) { R3 = write_path(x, R3, setobj::LayerKind::Ds1, static_cast<s32>(R5)); }},
    {kPathHrd, "Path_hrd", [](X& x) { R3 = write_path(x, R3, setobj::LayerKind::Hrd, static_cast<s32>(R5)); }},
    {kPathNrm, "Path_nrm", [](X& x) { R3 = write_path(x, R3, setobj::LayerKind::Nrm, static_cast<s32>(R5)); }},
    {kPathCmn, "Path_cmn", [](X& x) { R3 = write_path(x, R3, setobj::LayerKind::Cmn, static_cast<s32>(R5)); }},
    {kSetIdRecordSwap, "SetIdRecord_Swap", [](X& x) {
         const u32 record = R3;
         x.swap32_block(record, 4);
         x.swap32_block(record + 4u, 8);
     }},
    {kSetIdHeaderSwap, "SetIdHeader_Swap", [](X& x) { x.swap32_block(R3 + 4u, 4); }},
    {kLayoutHeaderSwap, "LayoutHeader_Swap", [](X& x) { layout_header_swap(x, R3); }},
    {kTaskExec, "SetManagerTask::Exec", [](X& x) { spawn_gate(x, holder_get(x)); }},
    {kHolderForEach, "Holder_ForEachSaved", [](X& x) { holder_for_each(x, R3, R4, R5); }},
    {kHolderEndEvent, "Holder_EndEvent", [](X& x) {
         const u32 manager = x.r32(R3);
         if (manager != 0u) x.and32(manager + kMgrMode, ~1u);
         x.and32(x.sda(kSdaGlobalLeave), ~1u);
     }},
    {kHolderBeginEvent, "Holder_BeginEvent", [](X& x) {
         const u32 manager = x.r32(R3);
         if (manager != 0u) x.or32(manager + kMgrMode, 1u);
         x.or32(x.sda(kSdaGlobalLeave), 1u);
     }},
    {kHolderCommitKills, "Holder_CommitKills", [](X& x) {
         const u32 manager = x.r32(R3);
         if (manager != 0u) commit_kills(x, manager);
     }},
    {kHolderUnlink, "Holder_Unlink", [](X& x) {
         const u32 manager = x.r32(R3);
         if (manager != 0u) link_unlink(x, manager, R4, R5);
     }},
    {kHolderLinkHead, "Holder_LinkHead", [](X& x) {
         const u32 manager = x.r32(R3);
         const s32 group = static_cast<s32>(R4);
         R3 = (manager != 0u && group >= 0 && group < static_cast<s32>(kLinkGroups))
                  ? x.r32(manager + (static_cast<u32>(group) << 2) + kMgrHeads)
                  : 0u;
     }},
    {kSpawnGate, "SpawnGate", [](X& x) { spawn_gate(x, R3); }},
    {kHolderRestart, "Holder_RestartFromCheckpoint", [](X& x) {
         const u32 holder = R3;
         if (x.r32(holder) != 0u) {
             restart_from_checkpoint(x, x.r32(holder));
             x.w8(holder + 4u, 1u);
         }
         x.call(kSwitchResetUncommitted, kLink800CBA70, {switch_get(x)});
     }},
    {kSwitchGet, "LinkSwitchTable_Get", [](X& x) { R3 = switch_get(x); }},
    {kSwitchInstance, "LinkSwitchTable_Instance", [](X& x) { R3 = switch_instance(x); }},
    {kHolderAllLeaveA, "Holder_AllLeave_A", [](X& x) {
         const u32 holder = R3;
         if (x.r32(holder) != 0u) {
             all_leave(x, x.r32(holder), kLink800CA5B4, kLink800CA5B8);
             x.w8(holder + 4u, 0u);
         }
     }},
    {kHolderFullReset, "Holder_FullReset", [](X& x) {
         const u32 holder = R3;
         if (x.r32(holder) != 0u) {
             full_reset(x, x.r32(holder));
             x.w8(holder + 4u, 1u);
         }
         x.call(kSwitchResetAll, kLink800CBBB4, {switch_get(x)});
     }},
    {kHolderAllLeaveB, "Holder_AllLeave_B", [](X& x) {
         const u32 holder = R3;
         if (x.r32(holder) != 0u) {
             all_leave(x, x.r32(holder), kLink800CA678, kLink800CA67C);
             x.w8(holder + 4u, 0u);
         }
     }},
    {kHolderUnload, "Holder_Unload", [](X& x) {
         const u32 holder = R3;
         factories_call(x, x.r32(holder), kFactoryTable, false);
         manager_clear(x, x.r32(holder));
         setid_free(x, x.r32(holder));
         x.w32(x.sda(kSdaGlobalLeave), 0u);
     }},
    {kHolderLoad, "Holder_LoadLayout", [](X& x) { holder_load(x, R3, static_cast<s32>(R4), static_cast<s32>(R5)); }},
    {kGadgetKill, "Gadget::Kill", [](X& x) {
         const u32 slot = x.r32(R3 + 0x28u);
         if (slot != 0u) {
             x.or32(entry_of(x, slot) + kEntryFlags, kKilled);
             slot_remove(x, slot);
         }
     }},
    {kGadgetRemove, "Gadget::Remove", [](X& x) {
         const u32 slot = x.r32(R3 + 0x28u);
         if (slot != 0u) slot_remove(x, slot);
     }},
    {kGadgetRemoveRespawnable, "Gadget::RemoveRespawnable", [](X& x) {
         const u32 slot = x.r32(R3 + 0x28u);
         if (slot != 0u) {
             x.or32(entry_of(x, slot) + kEntryFlags, kRespawnWhenOut);
             slot_remove(x, slot);
         }
     }},
    {kGadgetSetDataError, "Gadget::SetDataError", [](X& x) {
         const u32 slot = x.r32(R3 + 0x28u);
         if (slot != 0u) x.or32(entry_of(x, slot) + kEntryFlags, kDataError);
     }},
    {kGadgetIsOutOfRange, "Gadget::IsOutOfRange", [](X& x) {
         const u32 slot = x.r32(R3 + 0x28u);
         R3 = (slot != 0u && (x.call(kOutOfRange, kLink8015AC18, {slot}) & 0xFFu) != 0u) ? 1u : 0u;
     }},
    {kGadgetLeaveRequested, "Gadget::LeaveRequested", [](X& x) {
         const u32 slot = x.r32(R3 + 0x28u);
         R3 = (slot != 0u && leave_requested(x, slot)) ? 1u : 0u;
     }},
    {kGadgetIsFinished, "Gadget::IsFinished", [](X& x) {
         const u32 object = R3;
         u32 slot = x.r32(object + 0x28u);
         bool done = slot != 0u && leave_requested(x, slot);
         if (!done) {
             slot = x.r32(object + 0x28u);
             done = slot != 0u && (x.call(kOutOfRange, kLink8015ACE0, {slot}) & 0xFFu) != 0u;
         }
         if (done) x.w16(object + 4u, static_cast<u16>(x.r16(object + 4u) | 1u));
         R3 = done ? 1u : 0u;
     }},
    {kGadgetUpdate, "Gadget::Update", [](X& x) {
         const u32 object = R3;
         const FpReg dt = x.c.fpr[1];  // f31 in the original
         const u32 gate = x.r32(x.r32(object + 0x18u) + 0x1Cu);
         if ((x.call(gate, kLink8015AD54, {object}) & 0xFFu) != 0u) return;
         x.c.fpr[1] = dt;
         const u32 update = x.r32(x.r32(object + 0x18u) + 0x10u);
         x.call(update, kLink8015AD74, {object});
     }},
    {kGadgetDtor, "Gadget::~Gadget", [](X& x) {
         const u32 object = R3;
         const s16 how = static_cast<s16>(R4 & 0xFFFFu);
         if (object != 0u) {
             x.w32(object + 0x18u, kGadgetVtable);
             const u32 slot = x.r32(object + 0x28u);
             if (slot != 0u) {
                 slot_release(x, slot);
                 x.w32(object + 0x28u, 0u);
             }
             x.call(kTaskDtor, kLink8015ADD8, {object, 0u});
             if (how > 0) x.call(kOperatorDelete, kLink8015ADE8, {object});
         }
         R3 = object;
     }},
    {kGadgetCtor, "Gadget::Gadget", [](X& x) {
         const u32 object = R3, parent = R4, slot = R5;
         x.call(kTaskCtor, kLink8015AE1C, {object, parent, slot});
         x.w32(object + 0x18u, kGadgetVtable);
         x.w32(object, x.r32(x.c.gpr[13] + kSdaGadgetBase));
         x.w32(object + 0x28u, 0u);
         if (slot != 0u) {
             x.w32(object + 0x28u, slot);
             slot_bind(x, x.r32(object + 0x28u), object);
         }
         R3 = object;
     }},
    {kOutsideAllCameras, "OutsideAllCameras", [](X& x) { R3 = outside_all_cameras(x, R3); }},
    {kLinkHold, "LinkGroup_Hold", [](X& x) { link_group(x, R3, kCbHold); }},
    {kLinkCtxDtor, "LinkCtx::~LinkCtx", [](X& x) {
         const u32 ctx = R3;
         const s16 how = static_cast<s16>(R4 & 0xFFFFu);
         if (ctx != 0u) {
             x.w32(ctx + 4u, kLinkCtxVtable);
             if (how > 0) x.call(kOperatorDelete, kLink801ED7A8, {ctx});
         }
         R3 = ctx;
     }},
    {kLinkReleaseNear, "LinkGroup_ReleaseNear", [](X& x) { link_release_near(x, R3, R4); }},
    {kLinkCtxNearDtor, "LinkCtxNear::~LinkCtxNear", [](X& x) {
         const u32 ctx = R3;
         const s16 how = static_cast<s16>(R4 & 0xFFFFu);
         if (ctx != 0u) {
             x.w32(ctx + 4u, kLinkCtxNearVtable);
             x.w32(ctx + 4u, kLinkCtxVtable);
             if (how > 0) x.call(kOperatorDelete, kLink801ED87C, {ctx});
         }
         R3 = ctx;
     }},
    {kLinkCtxNearCtor, "LinkCtxNear::LinkCtxNear", [](X& x) {
         const u32 ctx = R3;
         x.w32(ctx + 4u, kLinkCtxVtable);
         x.w32(ctx, 0u);
         x.w32(ctx + 4u, kLinkCtxNearVtable);
     }},
    {kLinkRelease, "LinkGroup_Release", [](X& x) { link_group(x, R3, kCbRelease); }},
    {kCbHold, "LinkCb_Hold", [](X& x) { R3 = cb_hold(x, R3, R4); }},
    {kCbReleaseNear, "LinkCb_ReleaseNear", [](X& x) { R3 = cb_release_near(x, R3, R4); }},
    {kCbRelease, "LinkCb_Release", [](X& x) { R3 = cb_release(x, R3, R4); }},
};

#undef R3
#undef R4
#undef R5
#undef R6

constexpr std::size_t kOwnerCount = sizeof(kOwners) / sizeof(kOwners[0]);

const std::array<NativeSetManager::Address, kOwnerCount>& address_table() {
    static const std::array<NativeSetManager::Address, kOwnerCount> table = [] {
        std::array<NativeSetManager::Address, kOwnerCount> t{};
        for (std::size_t i = 0; i < kOwnerCount; ++i) t[i] = {kOwners[i].address, kOwners[i].name};
        return t;
    }();
    return table;
}

const Owner* find_owner(u32 address) {
    for (const Owner& o : kOwners)
        if (o.address == address) return &o;
    return nullptr;
}

void run_owner(NativeSetManager& manager, const Owner& owner, Cpu& c) {
    X x{c, manager};
    try {
        owner.serve(x);
    } catch (const Stopped&) {
        // The run is stopped (guest_call or a bounds stop); nothing more is written.
    }
}

}  // namespace

const NativeSetManager::Address* NativeSetManager::addresses(std::size_t& count) noexcept {
    count = kOwnerCount;
    return address_table().data();
}

bool NativeSetManager::installed_in_game(u32 address) noexcept {
    switch (address) {
        // Gadget::Update is the exec of 158 vtables: owning it puts two guest calls on every gadget's every frame for
        // no rule of this area (it only sequences the gate and the class update); it stays game code.
        case kGadgetUpdate:
        // The file-reading load path: 0x800450C4 yields the guest thread whenever another thread of its priority is
        // ready (NativeOne declines then and the RtGCNFS read yields), and guest_call cannot cross a yield. These four
        // stay game code; everything they call in this area (mark used, preload, factory indices, paths, swaps,
        // relink) is owned.
        case kHolderLoad:
        case kSetIdLoad:
        case kLoadLayer:
        case kLoadFile:
            return false;
        default:
            return find_owner(address) != nullptr;
    }
}

void NativeSetManager::install(bool every_owner) {
    for (const Owner& owner : kOwners) {
        if (!every_owner && !installed_in_game(owner.address)) continue;
        const Owner* o = &owner;
        cpu_.install_hle(owner.address, [this, o](Cpu& c) {
            run_owner(*this, *o, c);
            return true;  // an owner never declines
        }, std::string("set manager: ") + owner.name);
    }
}

bool NativeSetManager::serve(u32 address, Cpu& c) {
    const Owner* owner = find_owner(address);
    if (owner == nullptr) return false;
    run_owner(*this, *owner, c);
    return true;
}

bool NativeSetManager::original_out_of_range(Cpu& c, u32 slot, bool& out, std::string& error) {
    const u32 entry = c.mem_read32(slot);
    if ((c.mem_read32(entry + kEntryFlags) & kAlwaysInRange) != 0u) {
        out = false;
        return true;
    }
    const float position[3] = {bits_to_float(c.mem_read32(entry)), bits_to_float(c.mem_read32(entry + 4u)),
                               bits_to_float(c.mem_read32(entry + 8u))};
    const float margin = bits_to_float(c.mem_read32(c.gpr[13] + 0x3270u));
    const float limit = setobj::leave_limit(c.mem_read8(entry + kEntryRange), margin);
    return NativeObjectRange::every_player_outside(c, position, limit, out, error);
}

bool NativeSetManager::original_would_spawn(Cpu& c, u32 manager, u32 slot, const u32* eyes, u32 eye_count) {
    const u32 entry = c.mem_read32(slot);
    const u32 f = c.mem_read32(entry + kEntryFlags);
    if ((f & kEnabled) == 0u || (f & kHeld) != 0u) return false;
    if (static_cast<s32>(c.mem_read32(slot + kSlotFactory)) < 0) return false;
    if ((c.mem_read32(manager + kMgrMode) & 1u) != 0u && (f & kLayerDs1) == 0u) return false;
    const setobj::Vec3 position{bits_to_float(c.mem_read32(entry)), bits_to_float(c.mem_read32(entry + 4u)),
                                bits_to_float(c.mem_read32(entry + 8u))};
    const u8 range = c.mem_read8(entry + kEntryRange);
    for (u32 k = 0; k < eye_count; ++k) {
        const setobj::Vec3 eye{bits_to_float(c.mem_read32(eyes[k])), bits_to_float(c.mem_read32(eyes[k] + 4u)),
                               bits_to_float(c.mem_read32(eyes[k] + 8u))};
        if (setobj::spawn_in_range(f, position, eye, range)) return true;
    }
    return false;
}

}  // namespace gekko
