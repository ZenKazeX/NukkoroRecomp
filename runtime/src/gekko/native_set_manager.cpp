// The layout-object manager, served natively. Contract: include/gekko/native_set_manager.h,
// docs/distance-streaming/setobj/README.md. Every function below names the original it serves and follows its
// instruction order where the order is observable (stores that a later load of the same function re-reads, guest
// calls, the order of slots); the comments cite the instructions where the behaviour is not obvious.

#include "gekko/native_set_manager.h"

#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <vector>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

#include "gekko/cpu.h"
#include "gekko/far_life_hook.h"
#include "gekko/native_guest_call.h"
#include "gekko/native_object_range.h"
#include "stageload/stage_switches.h"

namespace gekko {

namespace {

namespace sw = ::stageload::sw;  // stage-loading debug switches B23..B26, B33, B62, B93 (docs/STAGE_LOADING_SWITCHES.md)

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
constexpr u32 kMemset = 0x8000540Cu, kSprintf = 0x803AA248u;  // MSL memset / sprintf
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

// Return addresses inside the original functions: the callee's LR at each call (never fetched).
constexpr u32 kLink800C9CB4 = 0x800C9CB4u;  // liveness-roots: value-only
constexpr u32 kLink800C9D00 = 0x800C9D00u;  // liveness-roots: value-only
constexpr u32 kLink800C9E0C = 0x800C9E0Cu;  // liveness-roots: value-only
constexpr u32 kLink800C9E30 = 0x800C9E30u;  // liveness-roots: value-only
constexpr u32 kLink800C9EDC = 0x800C9EDCu;  // liveness-roots: value-only
constexpr u32 kLink800C9F0C = 0x800C9F0Cu;  // liveness-roots: value-only
constexpr u32 kLink800C9F44 = 0x800C9F44u;  // liveness-roots: value-only
constexpr u32 kLink800C9F48 = 0x800C9F48u;  // liveness-roots: value-only
constexpr u32 kLink800C9F58 = 0x800C9F58u;  // liveness-roots: value-only
constexpr u32 kLink800C9F98 = 0x800C9F98u;  // liveness-roots: value-only
constexpr u32 kLink800C9FAC = 0x800C9FACu;  // liveness-roots: value-only
constexpr u32 kLink800CA038 = 0x800CA038u;  // liveness-roots: value-only
constexpr u32 kLink800CA060 = 0x800CA060u;  // liveness-roots: value-only
constexpr u32 kLink800CA0A4 = 0x800CA0A4u;  // liveness-roots: value-only
constexpr u32 kLink800CA3B8 = 0x800CA3B8u;  // liveness-roots: value-only
constexpr u32 kLink800CA404 = 0x800CA404u;  // liveness-roots: value-only
constexpr u32 kLink800CA54C = 0x800CA54Cu;  // liveness-roots: value-only
constexpr u32 kLink800CA568 = 0x800CA568u;  // liveness-roots: value-only
constexpr u32 kLink800CA5B4 = 0x800CA5B4u;  // liveness-roots: value-only
constexpr u32 kLink800CA5B8 = 0x800CA5B8u;  // liveness-roots: value-only
constexpr u32 kLink800CA614 = 0x800CA614u;  // liveness-roots: value-only
constexpr u32 kLink800CA62C = 0x800CA62Cu;  // liveness-roots: value-only
constexpr u32 kLink800CA678 = 0x800CA678u;  // liveness-roots: value-only
constexpr u32 kLink800CA67C = 0x800CA67Cu;  // liveness-roots: value-only
constexpr u32 kLink800CA75C = 0x800CA75Cu;  // liveness-roots: value-only
constexpr u32 kLink800CA7C4 = 0x800CA7C4u;  // liveness-roots: value-only
constexpr u32 kLink800CA914 = 0x800CA914u;  // liveness-roots: value-only
constexpr u32 kLink800CA950 = 0x800CA950u;  // liveness-roots: value-only
constexpr u32 kLink800CAB80 = 0x800CAB80u;  // liveness-roots: value-only
constexpr u32 kLink800CAB98 = 0x800CAB98u;  // liveness-roots: value-only
constexpr u32 kLink800CABCC = 0x800CABCCu;  // liveness-roots: value-only
constexpr u32 kLink800CABE4 = 0x800CABE4u;  // liveness-roots: value-only
constexpr u32 kLink800CAD58 = 0x800CAD58u;  // liveness-roots: value-only
constexpr u32 kLink800CAD8C = 0x800CAD8Cu;  // liveness-roots: value-only
constexpr u32 kLink800CAF14 = 0x800CAF14u;  // liveness-roots: value-only
constexpr u32 kLink800CAF78 = 0x800CAF78u;  // liveness-roots: value-only
constexpr u32 kLink800CAFB4 = 0x800CAFB4u;  // liveness-roots: value-only
constexpr u32 kLink800CAFC8 = 0x800CAFC8u;  // liveness-roots: value-only
constexpr u32 kLink800CAFF8 = 0x800CAFF8u;  // liveness-roots: value-only
constexpr u32 kLink800CB030 = 0x800CB030u;  // liveness-roots: value-only
constexpr u32 kLink800CB060 = 0x800CB060u;  // liveness-roots: value-only
constexpr u32 kLink800CB06C = 0x800CB06Cu;  // liveness-roots: value-only
constexpr u32 kLink800CB08C = 0x800CB08Cu;  // liveness-roots: value-only
constexpr u32 kLink800CB0D4 = 0x800CB0D4u;  // liveness-roots: value-only
constexpr u32 kLink800CB110 = 0x800CB110u;  // liveness-roots: value-only
constexpr u32 kLink800CB1C0 = 0x800CB1C0u;  // liveness-roots: value-only
constexpr u32 kLink800CB1CC = 0x800CB1CCu;  // liveness-roots: value-only
constexpr u32 kLink800CB1D8 = 0x800CB1D8u;  // liveness-roots: value-only
constexpr u32 kLink800CB1F8 = 0x800CB1F8u;  // liveness-roots: value-only
constexpr u32 kLink800CB350 = 0x800CB350u;  // liveness-roots: value-only
constexpr u32 kLink800CB358 = 0x800CB358u;  // liveness-roots: value-only
constexpr u32 kLink800CB64C = 0x800CB64Cu;  // liveness-roots: value-only
constexpr u32 kLink800CB67C = 0x800CB67Cu;  // liveness-roots: value-only
constexpr u32 kLink800CB6AC = 0x800CB6ACu;  // liveness-roots: value-only
constexpr u32 kLink800CB6DC = 0x800CB6DCu;  // liveness-roots: value-only
constexpr u32 kLink800CB7AC = 0x800CB7ACu;  // liveness-roots: value-only
constexpr u32 kLink800CB7B4 = 0x800CB7B4u;  // liveness-roots: value-only
constexpr u32 kLink800CB880 = 0x800CB880u;  // liveness-roots: value-only
constexpr u32 kLink800CB8AC = 0x800CB8ACu;  // liveness-roots: value-only
constexpr u32 kLink800CB8B0 = 0x800CB8B0u;  // liveness-roots: value-only
constexpr u32 kLink800CB8DC = 0x800CB8DCu;  // liveness-roots: value-only
constexpr u32 kLink800CB8E0 = 0x800CB8E0u;  // liveness-roots: value-only
constexpr u32 kLink800CB9B8 = 0x800CB9B8u;  // liveness-roots: value-only
constexpr u32 kLink800CB9DC = 0x800CB9DCu;  // liveness-roots: value-only
constexpr u32 kLink800CB9E4 = 0x800CB9E4u;  // liveness-roots: value-only
constexpr u32 kLink800CB9EC = 0x800CB9ECu;  // liveness-roots: value-only
constexpr u32 kLink800CB9F4 = 0x800CB9F4u;  // liveness-roots: value-only
constexpr u32 kLink800CBA08 = 0x800CBA08u;  // liveness-roots: value-only
constexpr u32 kLink800CBA10 = 0x800CBA10u;  // liveness-roots: value-only
constexpr u32 kLink800CBA18 = 0x800CBA18u;  // liveness-roots: value-only
constexpr u32 kLink800CBA28 = 0x800CBA28u;  // liveness-roots: value-only
constexpr u32 kLink800CBA60 = 0x800CBA60u;  // liveness-roots: value-only
constexpr u32 kLink800CBA6C = 0x800CBA6Cu;  // liveness-roots: value-only
constexpr u32 kLink800CBA70 = 0x800CBA70u;  // liveness-roots: value-only
constexpr u32 kLink800CBAA0 = 0x800CBAA0u;  // liveness-roots: value-only
constexpr u32 kLink800CBAE8 = 0x800CBAE8u;  // liveness-roots: value-only
constexpr u32 kLink800CBB64 = 0x800CBB64u;  // liveness-roots: value-only
constexpr u32 kLink800CBBA4 = 0x800CBBA4u;  // liveness-roots: value-only
constexpr u32 kLink800CBBB0 = 0x800CBBB0u;  // liveness-roots: value-only
constexpr u32 kLink800CBBB4 = 0x800CBBB4u;  // liveness-roots: value-only
constexpr u32 kLink800CBBEC = 0x800CBBECu;  // liveness-roots: value-only
constexpr u32 kLink800CBC2C = 0x800CBC2Cu;  // liveness-roots: value-only
constexpr u32 kLink800CBC34 = 0x800CBC34u;  // liveness-roots: value-only
constexpr u32 kLink800CBC3C = 0x800CBC3Cu;  // liveness-roots: value-only
constexpr u32 kLink800CBC40 = 0x800CBC40u;  // liveness-roots: value-only
constexpr u32 kLink800CBC74 = 0x800CBC74u;  // liveness-roots: value-only
constexpr u32 kLink800CBC84 = 0x800CBC84u;  // liveness-roots: value-only
constexpr u32 kLink800CBCA8 = 0x800CBCA8u;  // liveness-roots: value-only
constexpr u32 kLink800CBCB4 = 0x800CBCB4u;  // liveness-roots: value-only
constexpr u32 kLink800CBCD8 = 0x800CBCD8u;  // liveness-roots: value-only
constexpr u32 kLink800CBCF0 = 0x800CBCF0u;  // liveness-roots: value-only
constexpr u32 kLink800CBD04 = 0x800CBD04u;  // liveness-roots: value-only
constexpr u32 kLink800CBD1C = 0x800CBD1Cu;  // liveness-roots: value-only
constexpr u32 kLink800CBD2C = 0x800CBD2Cu;  // liveness-roots: value-only
constexpr u32 kLink800CBD44 = 0x800CBD44u;  // liveness-roots: value-only
constexpr u32 kLink800CBD54 = 0x800CBD54u;  // liveness-roots: value-only
constexpr u32 kLink8015AB68 = 0x8015AB68u;  // liveness-roots: value-only
constexpr u32 kLink8015AB94 = 0x8015AB94u;  // liveness-roots: value-only
constexpr u32 kLink8015ABC0 = 0x8015ABC0u;  // liveness-roots: value-only
constexpr u32 kLink8015AC18 = 0x8015AC18u;  // liveness-roots: value-only
constexpr u32 kLink8015AC58 = 0x8015AC58u;  // liveness-roots: value-only
constexpr u32 kLink8015ACA0 = 0x8015ACA0u;  // liveness-roots: value-only
constexpr u32 kLink8015ACE0 = 0x8015ACE0u;  // liveness-roots: value-only
constexpr u32 kLink8015AD54 = 0x8015AD54u;  // liveness-roots: value-only
constexpr u32 kLink8015AD74 = 0x8015AD74u;  // liveness-roots: value-only
constexpr u32 kLink8015ADC4 = 0x8015ADC4u;  // liveness-roots: value-only
constexpr u32 kLink8015ADD8 = 0x8015ADD8u;  // liveness-roots: value-only
constexpr u32 kLink8015ADE8 = 0x8015ADE8u;  // liveness-roots: value-only
constexpr u32 kLink8015AE1C = 0x8015AE1Cu;  // liveness-roots: value-only
constexpr u32 kLink8016A000 = 0x8016A000u;  // liveness-roots: value-only
constexpr u32 kLink8016A008 = 0x8016A008u;  // liveness-roots: value-only
constexpr u32 kLink8016A030 = 0x8016A030u;  // liveness-roots: value-only
constexpr u32 kLink8016A038 = 0x8016A038u;  // liveness-roots: value-only
constexpr u32 kLink8016A068 = 0x8016A068u;  // liveness-roots: value-only
constexpr u32 kLink8016A070 = 0x8016A070u;  // liveness-roots: value-only
constexpr u32 kLink801ED74C = 0x801ED74Cu;  // liveness-roots: value-only
constexpr u32 kLink801ED75C = 0x801ED75Cu;  // liveness-roots: value-only
constexpr u32 kLink801ED7A8 = 0x801ED7A8u;  // liveness-roots: value-only
constexpr u32 kLink801ED804 = 0x801ED804u;  // liveness-roots: value-only
constexpr u32 kLink801ED814 = 0x801ED814u;  // liveness-roots: value-only
constexpr u32 kLink801ED820 = 0x801ED820u;  // liveness-roots: value-only
constexpr u32 kLink801ED87C = 0x801ED87Cu;  // liveness-roots: value-only
constexpr u32 kLink801ED8E4 = 0x801ED8E4u;  // liveness-roots: value-only
constexpr u32 kLink801ED8F4 = 0x801ED8F4u;  // liveness-roots: value-only
constexpr u32 kLink801ED9C8 = 0x801ED9C8u;  // liveness-roots: value-only

// A guest call that did not return stops the owner (the run is already stopped).
struct Stopped {};

double fpr_double(const Cpu& c, int index) noexcept {
    double d;
    std::memcpy(&d, &c.fpr[index].bits[0], sizeof d);
    return d;
}

// stfs of a double: the reference interpreter (the Gekko's store conversion) drops the low mantissa bits, it does not
// round (setobj_contract_tests, LinkGroup_ReleaseNear with a radius^2 that is not a single).
float store_single(double d) noexcept {
    float f = static_cast<float>(d);
    if (std::isfinite(f) && std::fabs(static_cast<double>(f)) > std::fabs(d)) f = std::nextafter(f, 0.0f);
    return f;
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
    void or32(u32 a, u32 bits) { w32(a, r32(a) | bits); }
    void and32(u32 a, u32 mask) { w32(a, r32(a) & mask); }
    // Non-volatile registers as the original holds them at the next call (the callee's prologue saves them).
    void nv(u32 r, u32 value) { c.gpr[r] = value; }
    // A guest call from the current frame (the original's): r1 as it is, LR = the original's return site.
    u32 call(u32 target, u32 link, std::initializer_list<u32> args) {
        u32 result = 0;
        if (!guest_call_in_frame(c, target, link, args, result)) throw Stopped{};
        return result;
    }
    // InRange 0x800CA970 / the leave test 0x800C9D54 from the original call site `site`: NativeObjectRange's handler
    // directly when the game has it (it writes no frame, as in the game), a guest call otherwise.
    u32 range_call(u32 target, u32 site, std::initializer_list<u32> args) {
        NativeObjectRange* range = m.object_range();
        if (range == nullptr) return call(target, site, args);
        u32 r = 3;
        for (u32 a : args) c.gpr[r++] = a;
        const u32 lr = c.lr;
        c.lr = site;
        if (target == kInRange) range->serve_in_range(c);
        else range->serve_out_of_range(c);
        c.lr = lr;
        if (c.stopped()) throw Stopped{};
        return c.gpr[3];
    }
    // Before a native call of another owned non-leaf function: its prologue stores LR (the return site) and its saved
    // registers from what the caller holds.
    void link(u32 site) { c.lr = site; }
    void copy(u32 dst, u32 src, u32 size) {  // MSL memcpy 0x800054F4 (a leaf) on non-overlapping blocks
        for (u32 i = 0; i < size; ++i) w8(dst + i, r8(src + i));
    }
    void swap32_block(u32 at, s32 bytes) {  // 0x80043D34 (a leaf): (bytes + 3) / 4 words, nothing for bytes <= 0
        if (bytes <= 0) return;
        const u32 words = (static_cast<u32>(bytes) + 3u) >> 2;
        for (u32 i = 0; i < words; ++i) {
            const u32 v = r32(at + 4u * i);
            w32(at + 4u * i, (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24));
        }
    }
    // 0x80043C80 (a leaf) with a fixed format: 'c' one byte, 's' a halfword aligned to 2, 'i' / 'f' a word aligned to 4.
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

// The original function's own frame: stwu r1, -size(r1); mflr r0; stw r0, size + 4(r1). On leaving, r1 and LR are
// as at entry, and so are the registers the original saves (its stmw / stw set, and f31 where it saves it) - the only
// ones it changes, and the only ones the owner changes (X::nv), by the same rule.
class Frame {
public:
    Frame(X& x, u32 size) : x_(x), sp0_(x.c.gpr[1]), lr_(x.c.lr) {
        sp_ = sp0_ - size;
        x_.w32(sp_, sp0_);
        x_.w32(sp0_ + 4u, lr_);
        x_.c.gpr[1] = sp_;
    }
    ~Frame() {
        for (u32 r = first_; r <= 31u; ++r) x_.c.gpr[r] = saved_[r - 14u];
        if (f31_saved_) x_.c.fpr[31] = f31_;
        x_.c.lr = lr_;
        x_.c.gpr[1] = sp0_;
    }
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;
    u32 sp() const { return sp_; }
    // stmw rFirst, offset(r1): the registers as the caller left them.
    void stmw(u32 first, u32 offset) {
        for (u32 r = first; r <= 31u; ++r) {
            saved_[r - 14u] = x_.c.gpr[r];
            x_.w32(sp_ + offset + 4u * (r - first), saved_[r - 14u]);
        }
        first_ = first;
    }
    void stw(u32 reg, u32 offset) {  // stw r31, offset(r1) (the only single save the originals here make)
        saved_[reg - 14u] = x_.c.gpr[reg];
        x_.w32(sp_ + offset, saved_[reg - 14u]);
        first_ = reg;
    }
    // stfd f31, offset(r1): the caller's f31 (ps0) as a double.
    void stfd31(u32 offset) {
        f31_ = x_.c.fpr[31];
        f31_saved_ = true;
        x_.w32(sp_ + offset, static_cast<u32>(f31_.bits[0] >> 32));
        x_.w32(sp_ + offset + 4u, static_cast<u32>(f31_.bits[0]));
    }
    // fmr f31, f1 (the original keeps f1 there across its calls; f31 was saved by stfd31).
    void keep_f1_in_f31() { x_.c.fpr[31].bits[0] = x_.c.fpr[1].bits[0]; }

private:
    X& x_;
    u32 sp0_, lr_, sp_ = 0;
    u32 first_ = 32u;
    bool f31_saved_ = false;
    FpReg f31_{};
    u32 saved_[18];
};

// ---- leaves (no frame) -------------------------------------------------------------------------------------------

u32 entry_of(X& x, u32 slot) { return x.r32(slot + kSlotEntry); }

void slot_bind(X& x, u32 slot, u32 object) {  // 0x800CA0B8
    x.or32(entry_of(x, slot) + kEntryFlags, kLive);
    x.and32(entry_of(x, slot) + kEntryFlags, ~kLeaveRequest);
    x.w32(slot + kSlotObject, object);
}

// 0x800CADB0: remove a slot from link list `group` (removing the tail leaves the head's prev on the removed slot).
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

// 0x800CA480.
void commit_kills(X& x, u32 manager) {
    for (u32 i = 0; i < kSlotCount; ++i) {
        const u32 at = x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryFlags;
        const u32 f = x.r32(at);
        if ((f & kKilled) != 0u) x.w32(at, f | kKilledForGood);
    }
}

u32 link_head(X& x, u32 manager, u32 group) {  // 0x800CA68C
    const s32 g = static_cast<s32>(group);
    return (g >= 0 && g < static_cast<s32>(kLinkGroups)) ? x.r32(manager + (static_cast<u32>(g) << 2) + kMgrHeads) : 0u;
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

// 0x800CA6B4 (a leaf): slot +0x10 = the first factory index of the entry's class, -1 for none.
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

// 0x800CA7F0 Factories_MarkUsed(manager, table, stage index) (a leaf).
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
        const u32 record = x.r32(manager + kMgrSetIdRecords) + static_cast<u32>(n) * 0xCu;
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

setobj::Vec3 read_vec(X& x, u32 at) { return {x.rf(at), x.rf(at + 4u), x.rf(at + 8u)}; }
void write_vec(X& x, u32 at, const setobj::Vec3& v) {
    x.wf(at, v.x);
    x.wf(at + 4u, v.y);
    x.wf(at + 8u, v.z);
}

// ---- small non-leaf helpers with a 0x10 frame and nothing saved but LR ---------------------------------------------

void global_leave(X& x, int op) {  // 0x800C9A8C clear bit, 0x800C9AB4 set bit, 0x800C9ADC / 0x800C9B00 clear all
    Frame f(x, 0x10u);
    if (op == 0) x.and32(x.sda(kSdaGlobalLeave), ~1u);
    else if (op == 1) x.or32(x.sda(kSdaGlobalLeave), 1u);
    else x.w32(x.sda(kSdaGlobalLeave), 0u);
}

void restrict_mode(X& x, u32 manager, bool on) {  // 0x800CA430 / 0x800CA458
    Frame f(x, 0x10u);
    if (on) x.or32(manager + kMgrMode, 1u);
    else x.and32(manager + kMgrMode, ~1u);
}

// 0x800C9C7C: delete the slot's aux object (vtable +8, argument 1) and clear the pointer.
void delete_aux(X& x, u32 slot) {
    Frame f(x, 0x10u);
    f.stw(31, 0xCu);
    x.nv(31, slot);
    const u32 aux = x.r32(slot + kSlotAux);
    if (aux == 0u) return;
    x.call(x.r32(x.r32(aux) + 8u), kLink800C9CB4, {aux, 1u});
    x.w32(slot + kSlotAux, 0u);
}

// 0x800C9F6C: the holder {SetManager*, u8 enabled} at r13+0x327C, created on first use.
u32 holder_get(X& x) {
    Frame f(x, 0x10u);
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
    Frame f(x, 0x10u);
    f.stw(31, 0xCu);
    x.nv(31, slot);
    x.and32(entry_of(x, slot) + kEntryFlags, ~kLive);
    x.and32(entry_of(x, slot) + kEntryFlags, ~kLeaveRequest);
    if ((x.r32(entry_of(x, slot) + kEntryFlags) & kDetach) != 0u) {  // no setter in retail (area 01 4.2)
        const u32 aux = x.r32(slot + kSlotAux);
        if (aux != 0u) {
            x.call(x.r32(x.r32(aux) + 8u), kLink800CA038, {aux, 1u});
            x.w32(slot + kSlotAux, 0u);
        }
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

void holder_unlink(X& x, u32 holder, u32 group, u32 slot) {  // 0x800CB91C
    Frame f(x, 0x10u);
    const u32 manager = x.r32(holder);
    if (manager != 0u) link_unlink(x, manager, group, slot);
}

// 0x800C9F1C: disable, release, unlink.
void slot_remove(X& x, u32 slot) {
    Frame f(x, 0x10u);
    f.stw(31, 0xCu);
    x.nv(31, slot);
    x.and32(entry_of(x, slot) + kEntryFlags, ~kEnabled);
    x.link(kLink800C9F44);
    slot_release(x, slot);
    x.link(kLink800C9F48);
    const u32 holder = holder_get(x);
    x.link(kLink800C9F58);
    holder_unlink(x, holder, x.r8(entry_of(x, slot) + kEntryLink), slot);
}

// 0x800C9EBC / 0x800C9EEC: mark, then remove.
void slot_remove_with(X& x, u32 slot, u32 bit, u32 site) {
    Frame f(x, 0x10u);
    x.or32(entry_of(x, slot) + kEntryFlags, bit);
    x.link(site);
    slot_remove(x, slot);
}

// 0x800C9E4C.
bool leave_requested(X& x, u32 slot) {
    Frame f(x, 0x10u);
    f.stw(31, 0xCu);
    x.nv(31, slot);
    if ((x.r32(x.sda(kSdaGlobalLeave)) & 1u) != 0u && (x.r32(entry_of(x, slot) + kEntryFlags) & kLayerDs1) == 0u)
        return true;
    return (x.r32(entry_of(x, slot) + kEntryFlags) & kLeaveRequest) != 0u;
}

// 0x800C9DD4.
void slot_reset(X& x, u32 slot) {
    Frame f(x, 0x10u);
    f.stw(31, 0xCu);
    x.nv(31, slot);
    x.w32(slot + kSlotEntry, 0u);
    x.w32(slot + kSlotPrev, 0u);
    x.w32(slot + kSlotNext, 0u);
    x.w32(slot + kSlotObject, 0u);
    x.w32(slot + kSlotFactory, 0xFFFFFFFFu);
    x.call(kWeakReset, kLink800C9E0C, {slot + kSlotHandle, 0u});
    const u32 aux = x.r32(slot + kSlotAux);
    if (aux == 0u) return;
    x.call(x.r32(x.r32(aux) + 8u), kLink800C9E30, {aux, 1u});
    x.w32(slot + kSlotAux, 0u);
}

// 0x800CA150 / 0x800CA1A4 (frame 0x10; memcpy is a leaf).
void misc_transfer(X& x, u32 slot, u32 buffer, u32 size, bool write) {
    Frame f(x, 0x10u);
    const u32 e = entry_of(x, slot);
    if (static_cast<s32>(size) == static_cast<s32>(x.r32(e + kEntryMiscSize))) {
        x.and32(e + kEntryFlags, ~kDataError);
        const u32 misc = x.r32(entry_of(x, slot) + kEntryMisc);
        if (write) {
            x.copy(misc, buffer, size);
            x.c.gpr[3] = misc;
        } else {
            x.copy(buffer, misc, size);
            x.c.gpr[3] = buffer;
        }
    } else {
        x.or32(e + kEntryFlags, kDataError);
    }
}

// ---- the pass ----------------------------------------------------------------------------------------------------

// 0x800CA8D8 TrySpawn(manager, slot, point): frame 0x20, r29..r31 at +0x14 (r29 = manager, r30 = slot, r31 = entry).
bool try_spawn(X& x, u32 manager, u32 slot, u32 point) {
    Frame f(x, 0x20u);
    f.stmw(29, 0x14u);
    x.nv(30, slot);
    x.nv(29, manager);
    const u32 e = x.r32(slot);
    x.nv(31, e);
    const u32 flags = x.r32(e + kEntryFlags);
    if ((flags & kLive) != 0u || (flags & kHeld) != 0u) return false;
    // InRange through its address: NativeObjectRange owns it and keys its spawn bookkeeping (and Far World's spawn
    // policy) on this return address.
    if ((x.range_call(kInRange, kLink800CA914, {manager, slot, point}) & 0xFFu) == 0u) return false;
    x.w32(e + kEntryFlags, x.r32(e + kEntryFlags) & setobj::flag::kTrySpawnClear);
    const u32 index = x.r32(slot + kSlotFactory);
    const u32 factory = x.r32(x.r32(manager + kMgrTable) + (index << 2));
    x.call(x.r32(factory + kFactoryCreate), kLink800CA950, {slot, factory, point, flags});
    ++x.m.mutable_stats().creates;
    return true;
}

// The decision of a TrySpawn call that cannot spawn, without the call: flags 0x2 / 0x20000, or InRange's answer (the
// arithmetic of NativeObjectRange::in_range; only when nothing observes the range tests). Returns true when the call
// could spawn (the full try_spawn must run).
bool try_spawn_could_spawn(X& x, u32 slot, u32 point) {
    const u32 e = x.r32(slot);
    const u32 flags = x.r32(e + kEntryFlags);
    if ((flags & kLive) != 0u || (flags & kHeld) != 0u) return false;
    return setobj::spawn_in_range(flags, read_vec(x, e), read_vec(x, point), x.r8(e + kEntryRange));
}

// The frame words a TrySpawn call leaves (its prologue: back chain, LR in the pass's frame, r29..r31 = the pass's index,
// entry, slot). Every TrySpawn call of a pass writes the same five words, so only the last call's values remain and
// a call that spawns writes them itself: the pass writes them once, for the last call that did not spawn (as the
// s1/core scan does for its quiet frames).
struct TryFrame {
    bool pending = false;
    u32 link = 0, index = 0, entry = 0, slot = 0;
    void flush(X& x) {
        if (!pending) return;
        const u32 sp = x.c.gpr[1], frame = sp - 0x20u;
        x.w32(frame, sp);
        x.w32(sp + 4u, link);
        x.w32(frame + 0x14u, index);
        x.w32(frame + 0x18u, entry);
        x.w32(frame + 0x1Cu, slot);
        pending = false;
    }
};

// 0x800CAC08 (one eye: frame 0x20, r27..r31 at +0xC: r27 manager, r28 point, r29 index, r30 entry, r31 slot) and
// 0x800CAA2C (two eyes: r26..r31 at +8: r26 manager, r27 eye 0, r28 eye 1, r29 index, r30 entry, r31 slot).
void spawn_pass(X& x, u32 manager, const u32* eyes, u32 eye_count) {
    const bool two = eye_count == 2u;
    Frame f(x, 0x20u);
    if (two) {
        f.stmw(26, 0x8u);
        x.nv(26, manager);
        x.nv(27, eyes[0]);
        x.nv(28, eyes[1]);
    } else {
        f.stmw(27, 0xCu);
        x.nv(27, manager);
        x.nv(28, eyes[0]);
    }
    setobj::ExtendedRange* const policy = x.m.extended_range();
    if (policy != nullptr) policy->pass_starting(manager, std::span<const u32>(eyes, eye_count));
    if (x.r32(manager + kMgrTable) == 0u) return;
    ++x.m.mutable_stats().passes;
    u32 slot = x.r32(manager + kMgrSlots);
    x.w32(manager + kMgrLive, 0u);
    // Non-spawning TrySpawn calls decided inline when nothing observes the range tests (Far World off, no trace).
    NativeObjectRange* const range = x.m.object_range();
    const bool quick = range != nullptr && !range->observed();
    TryFrame last_try;
    // The loop keeps in host registers what only its own calls could change: the live count (stored before every
    // call and at the end; nothing reads +8 meanwhile - r2-02 2.2: write-only), the restricted bit (re-read after
    // every call) and the original's r29..r31 (written to the CPU right before a call, whose prologue saves them).
    u32 live = 0;
    bool restricted = (x.r32(manager + kMgrMode) & 1u) != 0u;
    const auto before_call = [&](u32 i, u32 e, u32 s) {
        x.w32(manager + kMgrLive, live);
        x.nv(29, i);
        x.nv(30, e);
        x.nv(31, s);
    };
    const auto after_call = [&] {
        live = x.r32(manager + kMgrLive);
        restricted = (x.r32(manager + kMgrMode) & 1u) != 0u;
    };
    for (u32 i = 0; i < kSlotCount; ++i, slot += kSlotBytes) {
        const u32 e = x.r32(slot);
        const u32 flags = x.r32(e + kEntryFlags);
        if (restricted && e != 0u && (flags & kLayerDs1) == 0u) continue;
        if (e != 0u && (flags & kLive) != 0u) {
            ++live;
            continue;
        }
        if ((flags & kEnabled) != 0u) {
            if (static_cast<s32>(x.r32(slot + kSlotFactory)) >= 0) {
                const u32 links[2] = {two ? kLink800CABCC : kLink800CAD8C, kLink800CABE4};
                for (u32 k = 0; k < eye_count; ++k) {
                    if (quick && !try_spawn_could_spawn(x, slot, eyes[k])) {
                        last_try = {true, links[k], i, e, slot};
                        continue;  // two eyes: the original tries eye 1 after a refusal
                    }
                    last_try.pending = false;  // this call writes the frame words itself
                    before_call(i, e, slot);
                    x.link(links[k]);
                    const bool spawned = try_spawn(x, manager, slot, eyes[k]);
                    after_call();
                    if (spawned) break;
                }
            }
            continue;
        }
        const u32 saved = x.r32(e + kEntrySaved);
        if ((saved & 1u) == 0u) continue;
        if ((flags & kRespawnArmed) != 0u) {
            const u32 carry = flags & setobj::flag::kRestoreCarry;
            x.w32(e + kEntryFlags, saved);
            x.w32(e + kEntryFlags, x.r32(e + kEntryFlags) | (carry | kEnabled));
            x.and32(e + kEntryFlags, ~kRespawnArmed);
            link_rebuild(x, manager, x.r8(e + kEntryLink));
            ++x.m.mutable_stats().restores;
            continue;
        }
        if ((flags & kResurrect) != 0u) {
            x.w32(e + kEntryFlags, saved);
            x.or32(e + kEntryFlags, kEnabled);
            x.and32(e + kEntryFlags, setobj::flag::kResurrectClear);
            link_rebuild(x, manager, x.r8(e + kEntryLink));
            ++x.m.mutable_stats().restores;
            continue;
        }
        if ((flags & kRespawnWhenOut) != 0u) {
            const auto in_range = [&](u32 k, u32 site) {
                if (quick) return setobj::spawn_in_range(flags, read_vec(x, e), read_vec(x, eyes[k]), x.r8(e + kEntryRange));
                before_call(i, e, slot);
                const bool in = (x.range_call(kInRange, site, {manager, slot, eyes[k]}) & 0xFFu) != 0u;
                after_call();
                return in;
            };
            if (in_range(0u, two ? kLink800CAB80 : kLink800CAD58)) continue;
            if (two && in_range(1u, kLink800CAB98)) continue;
            x.or32(e + kEntryFlags, kRespawnArmed);
            ++x.m.mutable_stats().arms;
        }
    }
    x.w32(manager + kMgrLive, live);
    last_try.flush(x);
    if (policy != nullptr) policy->extended_pass(manager, std::span<const u32>(eyes, eye_count));
}

// 0x800CB97C SpawnGate(holder): frame 0x10, r30..r31 at +8 (r30 = holder; r31 = eye 0 on the two-eye path).
void spawn_gate(X& x, u32 holder) {
    Frame f(x, 0x10u);
    f.stmw(30, 0x8u);
    x.nv(30, holder);
    if (x.r8(holder + 4u) == 0u || x.r32(holder) == 0u) {
        ++x.m.mutable_stats().gate_closed;
        return;
    }
    // 0x801780AC (a leaf, area 06): the stage object's running byte.
    const u32 stage = x.r32(x.sda(kSdaStage));
    if (stage == 0u || x.r8(stage + 0x14u) == 0u) {
        ++x.m.mutable_stats().gate_closed;
        return;
    }
    const u32 resources = x.call(kResourceManager, kLink800CB9B8, {});
    s32 pending = static_cast<s32>(x.r32(resources + 0x10u));
    if (sw::tracing(sw::B62)) {
        static s32 last = -1;
        if ((pending != 0) != (last != 0) || last < 0)
            sw::trace_line(sw::B62, "gate %s (ResourceManager pending %d)", pending != 0 ? "closed" : "open", pending);
        last = pending;
    }
    // B62 alt (SHADOW_SL_SPAWN_GATE=alt): the pending count is ignored.
    if (pending != 0 && !sw::is_alt(sw::B62)) {
        ++x.m.mutable_stats().gate_closed;
        return;
    }
    if (x.r8(kStageStruct + kStageTwoCameras) != 0u) {
        u32 list = x.call(kCameraList, kLink800CB9DC, {});
        const u32 eye0 = x.call(kCameraElement, kLink800CB9E4, {list, 0u});
        x.nv(31, eye0);
        list = x.call(kCameraList, kLink800CB9EC, {});
        const u32 eye1 = x.call(kCameraElement, kLink800CB9F4, {list, 1u});
        const u32 eyes[2] = {eye0, eye1};
        x.link(kLink800CBA08);
        spawn_pass(x, x.r32(holder), eyes, 2u);
    } else {
        const u32 list = x.call(kCameraList, kLink800CBA10, {});
        const u32 eye0 = x.call(kCameraElement, kLink800CBA18, {list, 0u});
        x.link(kLink800CBA28);
        spawn_pass(x, x.r32(holder), &eye0, 1u);
    }
}

// ---- manager-wide operations -------------------------------------------------------------------------------------

u32 cb_hold(X& x, u32 slot, u32 context);
u32 cb_release_near(X& x, u32 slot, u32 context);
u32 cb_release(X& x, u32 slot, u32 context);

// 0x800CA350 ForEachSaved(manager, callback, context): frame 0x20, r26..r31 at +8 (r26 index, r27 link & 0xFF on the
// one-link path, r28 index * 0x20, r29 manager, r30 callback, r31 context).
void for_each_saved(X& x, u32 manager, u32 callback, u32 context) {
    Frame f(x, 0x20u);
    f.stmw(26, 0x8u);
    x.nv(31, context);
    x.nv(29, manager);
    x.nv(30, callback);
    const s32 link = static_cast<s32>(x.r32(context));
    const bool any = link < 0;
    const u32 group = static_cast<u32>(link) & 0xFFu;
    if (!any) x.nv(27, group);
    for (u32 i = 0; i < kSlotCount; ++i) {
        x.nv(26, i);
        x.nv(28, i * kSlotBytes);
        const u32 slot = x.r32(manager + kMgrSlots) + i * kSlotBytes;
        const u32 e = x.r32(slot);
        if ((x.r32(e + kEntrySaved) & 1u) == 0u) continue;
        if (!any && group != x.r8(e + kEntryLink)) continue;
        const u32 site = any ? kLink800CA404 : kLink800CA3B8;
        u32 result;
        switch (callback) {
            case kCbHold: x.link(site); result = cb_hold(x, slot, context); break;
            case kCbReleaseNear: x.link(site); result = cb_release_near(x, slot, context); break;
            case kCbRelease: x.link(site); result = cb_release(x, slot, context); break;
            default: result = x.call(callback, site, {slot, context}); break;
        }
        if (result == 0u) return;
    }
}

// 0x800CA4B4: checkpoint restart. Frame 0x20, r28..r31 at +0x10 (r28 index * 0x2C, r29 index * 0x20, r30 manager,
// r31 index).
void restart_from_checkpoint(X& x, u32 manager) {
    Frame f(x, 0x20u);
    f.stmw(28, 0x10u);
    x.nv(30, manager);
    u32 i = 0;
    for (; i < kSlotCount; ++i) {
        x.nv(31, i);
        x.nv(29, i * kSlotBytes);
        x.nv(28, i * kEntryBytes);
        const u32 e = x.r32(manager + kMgrEntries) + i * kEntryBytes;
        const u32 s = x.r32(e + kEntrySaved);
        if ((s & kKilledForGood) != 0u) continue;
        const u32 fl = x.r32(e + kEntryFlags);
        if ((fl & kKilledForGood) != 0u) continue;
        if ((s & kStaysOffAfterRestart) != 0u) {
            x.w32(e + kEntryFlags, s);
            x.and32(x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryFlags, ~kEnabled);
        } else if ((fl & kSurvivesRestart) != 0u) {
            x.w32(e + kEntryFlags, s);
            x.or32(x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryFlags, kSurvivesRestart);
        } else {
            x.w32(e + kEntryFlags, s);
            x.link(kLink800CA54C);
            delete_aux(x, x.r32(manager + kMgrSlots) + i * kSlotBytes);
        }
    }
    x.nv(31, i);
    x.nv(29, i * kSlotBytes);
    x.nv(28, i * kEntryBytes);
    x.call(kRebuildAllLinks, kLink800CA568, {manager});
}

// 0x800CA57C / 0x800CA640: every entry asked to leave, every task under groups 11 / 12 / 14 marked done.
void all_leave(X& x, u32 manager, u32 link_root, u32 link_mark) {
    Frame f(x, 0x10u);
    for (u32 i = 0; i < kSlotCount; ++i) x.or32(x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryFlags, kLeaveRequest);
    const u32 root = x.call(kTaskRoot, link_root, {});
    x.call(kMarkGroupsDone, link_mark, {root});
}

// 0x800CA5C8: frame 0x20, r29..r31 at +0x14 (r29 manager, r30 index, r31 index * 0x20).
void full_reset(X& x, u32 manager) {
    Frame f(x, 0x20u);
    f.stmw(29, 0x14u);
    x.nv(29, manager);
    for (u32 i = 0; i < kSlotCount; ++i) {
        const u32 e = x.r32(manager + kMgrEntries) + i * kEntryBytes;
        x.w32(e + kEntryFlags, x.r32(e + kEntrySaved));
    }
    u32 i = 0;
    for (; i < kSlotCount; ++i) {
        x.nv(30, i);
        x.nv(31, i * kSlotBytes);
        x.link(kLink800CA614);
        delete_aux(x, x.r32(manager + kMgrSlots) + i * kSlotBytes);
    }
    x.nv(30, i);
    x.nv(31, i * kSlotBytes);
    x.call(kRebuildAllLinks, kLink800CA62C, {manager});
}

// 0x800CA720 (frame 0x10, r30..r31 at +8: r30 table, r31 k * 4) / 0x800CA780 (frame 0x20, r28..r31 at +0x10: r28
// manager, r29 table, r30 count, r31 k * 4): the used factories' release / preload, in table order.
void factories_call(X& x, u32 manager, u32 table, bool preload) {
    Frame f(x, preload ? 0x20u : 0x10u);
    if (preload) {
        f.stmw(28, 0x10u);
        x.nv(28, manager);
        x.nv(29, table);
    } else {
        f.stmw(30, 0x8u);
        x.nv(30, table);
    }
    u32 count = 0;
    for (u32 k = 0;; ++k) {
        if (preload) x.nv(30, count);
        x.nv(31, 4u * k);
        const u32 fac = x.r32(table + 4u * k);
        if (fac == 0u) break;
        if ((x.r8(fac + kFactoryUsed) & 1u) != 0u) {
            const u32 fn = x.r32(fac + (preload ? kFactoryPreload : kFactoryRelease));
            if (fn != 0u) x.call(fn, preload ? kLink800CA7C4 : kLink800CA75C, {fac, table});
        }
        ++count;
    }
    if (preload) x.w32(manager + kMgrFactoryCount, count);
}

// 0x800CAEF0: frame 0x10, r31 at +0xC (r31 = manager).
void setid_free(X& x, u32 manager) {
    Frame f(x, 0x10u);
    f.stw(31, 0xCu);
    x.nv(31, manager);
    const u32 records = x.r32(manager + kMgrSetIdRecords);
    if (records != 0u) {
        x.call(kHeapFree, kLink800CAF14, {records});
        x.w32(manager + kMgrSetIdRecords, 0u);
    }
    x.w32(manager + kMgrSetIdCount, 0u);
}

// 0x800CAF38: frame 0x20, r27..r31 at +0xC. Free owned misc, clear entries (memset 0x8000540C, called), reset and
// rebind every slot.
void manager_clear(X& x, u32 manager) {
    Frame f(x, 0x20u);
    f.stmw(27, 0xCu);
    x.nv(31, manager);
    x.nv(28, 0u);
    x.nv(30, 0u);
    u32 i = 0;
    for (; i < kSlotCount; ++i) {
        x.nv(27, i);
        x.nv(29, i * kEntryBytes);
        const u32 e = x.r32(manager + kMgrEntries) + i * kEntryBytes;
        if ((x.r32(e + kEntrySaved) & kOwnedMisc) == 0u) continue;
        x.call(kHeapFree, kLink800CAF78, {x.r32(e + kEntryMisc)});
        x.w32(x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryMisc, 0u);
        x.w32(x.r32(manager + kMgrEntries) + i * kEntryBytes + kEntryMiscSize, 0u);
    }
    x.nv(27, i);
    x.nv(29, i * kEntryBytes);
    x.call(kMemset, kLink800CAFB4, {x.r32(manager + kMgrEntries), 0u, kEntriesBytes});
    for (i = 0; i < kSlotCount; ++i) {
        x.nv(27, i);
        x.nv(29, i * kSlotBytes);
        x.link(kLink800CAFC8);
        slot_reset(x, x.r32(manager + kMgrSlots) + i * kSlotBytes);
    }
    x.nv(27, i);
    x.nv(28, 0u);
    x.nv(30, 0u);
    x.w32(manager + kMgrCount, 0u);
    x.nv(29, 0u);
    x.w32(manager + kMgrPoolUsed, 0u);
    for (i = 0; i < kSlotCount; ++i) {
        x.nv(28, i);
        x.nv(29, i * kSlotBytes);
        x.nv(30, i * kEntryBytes);
        x.link(kLink800CAFF8);
        slot_reset(x, x.r32(manager + kMgrSlots) + i * kSlotBytes);
        x.w32(x.r32(manager + kMgrSlots) + i * kSlotBytes, x.r32(manager + kMgrEntries) + i * kEntryBytes);
    }
    x.nv(28, i);
    x.nv(29, i * kSlotBytes);
    x.nv(30, i * kEntryBytes);
    x.call(kMemset, kLink800CB030, {x.r32(manager + kMgrEntries), 0u, kEntriesBytes});
}

// ---- loading (not installed in the game: the whole-file reader can yield the thread) -------------------------------

void stop(X& x, const std::string& why) {
    x.c.request_stop(StopReason::ExecutionFault, "set manager: " + why);
    throw Stopped{};
}

// 0x800CB750: the layout header swap ("ccccii" once; the format pointer is a lazily set static).
void layout_header_swap(X& x, u32 header) {
    Frame f(x, 0x10u);
    if (static_cast<s8>(x.r8(x.sda(kSdaHeaderFormatGuard))) == 0) {
        x.w32(x.sda(kSdaHeaderFormat), x.c.gpr[2] + kR2HeaderFormat);
        x.w8(x.sda(kSdaHeaderFormatGuard), 1u);
    }
    x.swap_format(header, "ccccii", 1);
}

// 0x800CB1A4 Layout_LoadFile(manager, name).
u32 load_file(X& x, u32 manager, u32 name) {
    Frame f(x, 0x20u);
    f.stmw(27, 0xCu);
    const u32 fs = x.call(kFileSystem, kLink800CB1C0, {manager, name});
    const u32 file = x.call(kReadWholeFile, kLink800CB1CC, {fs, name, 0u});
    if (file == 0u) return 0u;
    x.link(kLink800CB1D8);
    layout_header_swap(x, file);
    if (!(x.r8(file) == 's' && x.r8(file + 1u) == 'k' && x.r8(file + 2u) == 'y' && x.r8(file + 3u) == '2')) {
        x.call(kHeapFree, kLink800CB1F8, {file});
        return 0u;
    }
    const u32 count0 = x.r32(manager + kMgrCount);
    const u32 used = x.r32(manager + kMgrPoolUsed);
    const u32 n = x.r32(file + 4u);
    // Bounds the original does not check (retail data is within them: area 01 6.3).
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
    Frame f(x, 0x20u);
    f.stmw(28, 0x10u);
    const u32 first = x.r32(manager + kMgrCount);
    x.link(kLink800CB110);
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
    Frame f(x, 0x20u);
    f.stmw(28, 0x10u);
    const u32 fs = x.call(kFileSystem, kLink800CB060, {manager, name});
    const u32 file = x.call(kReadWholeFile, kLink800CB06C, {fs, name, f.sp() + 8u});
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

// The four path formatters: sprintf(buffer, "stg%04d/stg%04d_xxx.dat", stage, stage) through MSL's sprintf (cr1eq
// cleared: no floating-point arguments).
u32 write_path(X& x, u32 buffer, setobj::LayerKind kind, s32 stage, u32 site) {
    Frame f(x, 0x10u);
    static const u32 formats[] = {0x804B77C0u, 0x804B77A8u, 0x804B7790u, 0x804B7778u};  // cmn, nrm, hrd, ds1
    x.c.cr &= ~0x02000000u;  // crclr cr1eq
    return x.call(kSprintf, site, {buffer, formats[static_cast<int>(kind)], static_cast<u32>(stage), static_cast<u32>(stage)});
}

// 0x800CBC54 Holder_LoadLayout(holder, stage number, stage index): frame 0xA0, r29..r31 at +0x94, the four name
// buffers at r1 + 8 / 0x28 / 0x48 / 0x68.
void holder_load(X& x, u32 holder, s32 stage, s32 stage_index) {
    Frame f(x, 0xA0u);
    f.stmw(29, 0x94u);
    x.nv(31, holder);
    x.nv(29, static_cast<u32>(stage));
    x.nv(30, static_cast<u32>(stage_index));
    x.link(kLink800CBC74);
    global_leave(x, 2);
    x.link(kLink800CBC84);
    setid_load(x, x.r32(holder), kSetIdName);
    if (sw::tracing(sw::B23)) sw::trace_line(sw::B23, "stage %d: setid.bin read, manager 0x%08X", stage, x.r32(holder));
    {
        const u32 marked = factories_mark_used(x, x.r32(holder), kFactoryTable, stage_index);
        if (sw::tracing(sw::B24)) sw::trace_line(sw::B24, "stage index %d: marks result %u", stage_index, marked);
    }
    const u32 sp = f.sp();
    const u32 ds1 = sp + 0x08u, nrm = sp + 0x28u, hrd = sp + 0x48u, cmn = sp + 0x68u;
    x.link(kLink800CBCA8);
    write_path(x, cmn, setobj::LayerKind::Cmn, stage, kLink800CB6DC);
    x.link(kLink800CBCB4);
    {
        const u32 result = load_file(x, x.r32(holder), cmn);
        if (sw::tracing(sw::B25)) sw::trace_line(sw::B25, "cmn layout of stage %d: result %u", stage, result);
    }
    if (sw::tracing(sw::B25))
        sw::trace_line(sw::B25, "stage %d: %s layer, then ds1", stage, x.r8(kStageStruct + kStageHard) != 0u ? "hrd" : "nrm");
    if (x.r8(kStageStruct + kStageHard) != 0u) {
        x.link(kLink800CBCD8);
        write_path(x, hrd, setobj::LayerKind::Hrd, stage, kLink800CB67C);
        x.link(kLink800CBCF0);
        load_layer(x, x.r32(holder), hrd, 0x4000u, 0xB000u);
    } else {
        x.link(kLink800CBD04);
        write_path(x, nrm, setobj::LayerKind::Nrm, stage, kLink800CB6AC);
        x.link(kLink800CBD1C);
        load_layer(x, x.r32(holder), nrm, 0x2000u, 0xD000u);
    }
    x.link(kLink800CBD2C);
    write_path(x, ds1, setobj::LayerKind::Ds1, stage, kLink800CB64C);
    x.link(kLink800CBD44);
    load_layer(x, x.r32(holder), ds1, 0x8000u, 0x7000u);
    x.link(kLink800CBD54);
    if (sw::tracing(sw::B26)) sw::trace_line(sw::B26, "preload of the marked types (table 0x%08X)", kFactoryTable);
    factories_call(x, x.r32(holder), kFactoryTable, true);
    x.w32(x.r32(holder) + kMgrTable, kFactoryTable);
    assign_factory_indices(x, x.r32(holder));
    if (sw::tracing(sw::B33)) sw::trace_line(sw::B33, "factory indices assigned (manager 0x%08X)", x.r32(holder));
    x.w8(holder + 4u, 1u);
}

// 0x800CBAB8 / 0x800CBA84: the link-switch table (a function-local static).
u32 switch_instance(X& x) {
    Frame f(x, 0x10u);
    if (static_cast<s8>(x.r8(x.sda(kSdaSwitchGuard))) == 0) {
        x.call(kRegisterGlobal, kLink800CBAE8, {x.sda(kSdaSwitch), kSwitchDtor, kSwitchDtorRecord});
        x.w8(x.sda(kSdaSwitchGuard), 1u);
    }
    return x.sda(kSdaSwitch);
}
u32 switch_get(X& x) {
    Frame f(x, 0x10u);
    if (x.r32(x.sda(kSdaSwitchCache)) == 0u) {
        x.link(kLink800CBAA0);
        x.w32(x.sda(kSdaSwitchCache), switch_instance(x));
    }
    return x.r32(x.sda(kSdaSwitchCache));
}

// ---- link-group API ----------------------------------------------------------------------------------------------

// 0x801ED910: live -> leave request; always held. Frame 0x20, r31 at +0x1C, the flags word at r1 + 8.
u32 cb_hold(X& x, u32 slot, u32) {
    Frame f(x, 0x20u);
    f.stw(31, 0x1Cu);
    x.nv(31, slot);
    x.w32(f.sp() + 8u, 0u);
    x.w32(f.sp() + 8u, x.r32(entry_of(x, slot) + kEntryFlags));  // 0x800CA2AC
    if ((x.r32(f.sp() + 8u) & kLive) != 0u) x.or32(entry_of(x, slot) + kEntryFlags, kLeaveRequest);
    x.or32(entry_of(x, slot) + kEntryFlags, kHeld);
    return slot;
}

// 0x801EDA30: a disabled entry is asked to resurrect; the hold is lifted. Frame 0x20, r31 at +0x1C, flags at r1 + 8.
u32 cb_release(X& x, u32 slot, u32) {
    Frame f(x, 0x20u);
    f.stw(31, 0x1Cu);
    x.nv(31, slot);
    x.w32(f.sp() + 8u, 0u);
    x.w32(f.sp() + 8u, x.r32(entry_of(x, slot) + kEntryFlags));
    if ((x.r32(f.sp() + 8u) & kEnabled) == 0u) x.or32(entry_of(x, slot) + kEntryFlags, kResurrect);
    x.and32(entry_of(x, slot) + kEntryFlags, ~kHeld);
    return slot;
}

// 0x801ED970: as cb_release, for entries within the context's XZ radius that the original leave test keeps and that
// are not live. Frame 0x20, r30..r31 at +0x18 (r30 slot, r31 context), flags at r1 + 8, the difference at r1 + 0xC.
u32 cb_release_near(X& x, u32 slot, u32 context) {
    Frame f(x, 0x20u);
    f.stmw(30, 0x18u);
    x.nv(31, context);
    x.nv(30, slot);
    const u32 sp = f.sp();
    x.w32(sp + 8u, 0u);
    const u32 e = entry_of(x, slot);  // 0x800CA2FC to r1 + 0xC (lfs / stfs: the bits)
    x.w32(sp + 0xCu, x.r32(e));
    x.w32(sp + 0x10u, x.r32(e + 4u));
    x.w32(sp + 0x14u, x.r32(e + 8u));
    const setobj::Vec3 position = read_vec(x, sp + 0xCu);
    const setobj::Vec3 point = read_vec(x, context + 8u);
    write_vec(x, sp + 0xCu, {position.x - point.x, position.y - point.y, position.z - point.z});  // 0x8040DE54
    x.wf(sp + 0x10u, 0.0f);                                                                      // [0x805F71D0]
    const float d2 = setobj::xz_distance_squared(position, point);
    if (d2 > x.rf(context + 0x14u)) return slot;
    // The leave test through its address (NativeObjectRange; Far World keeps the original test for this caller).
    if ((x.range_call(kOutOfRange, kLink801ED9C8, {slot}) & 0xFFu) != 0u) return slot;
    x.w32(sp + 8u, x.r32(entry_of(x, slot) + kEntryFlags));
    const u32 fl = x.r32(sp + 8u);
    if ((fl & kLive) != 0u) return slot;
    if ((fl & kEnabled) == 0u) x.or32(entry_of(x, slot) + kEntryFlags, kResurrect);
    x.and32(entry_of(x, slot) + kEntryFlags, ~kHeld);
    return slot;
}

void holder_for_each(X& x, u32 holder, u32 callback, u32 context) {  // 0x800CB864
    Frame f(x, 0x10u);
    const u32 manager = x.r32(holder);
    if (manager != 0u) {
        x.link(kLink800CB880);
        for_each_saved(x, manager, callback, context);
    }
}

// 0x801ED720 / 0x801ED8B8: hold / release a link group; the context {link, vtable} at r1 + 8 of a 0x10 frame.
void link_group(X& x, u32 link, u32 callback, bool hold) {
    Frame f(x, 0x10u);
    const u32 ctx = f.sp() + 8u;
    x.w32(ctx, 0u);
    x.w32(ctx + 4u, kLinkCtxVtable);
    x.w32(ctx, link & 0xFFu);
    x.link(hold ? kLink801ED74C : kLink801ED8E4);
    const u32 holder = holder_get(x);
    x.link(hold ? kLink801ED75C : kLink801ED8F4);
    holder_for_each(x, holder, callback, ctx);
    x.w32(ctx + 4u, kLinkCtxVtable);
}

// 0x801ED838: the radius context's dtor. Frame 0x10, r31 at +0xC.
void ctx_near_dtor(X& x, u32 ctx, u32 how_word) {
    Frame f(x, 0x10u);
    f.stw(31, 0xCu);
    x.nv(31, ctx);
    if (ctx == 0u) return;
    x.w32(ctx + 4u, kLinkCtxNearVtable);
    x.w32(ctx + 4u, kLinkCtxVtable);
    if (static_cast<s16>(how_word & 0xFFFFu) > 0) x.call(kOperatorDelete, kLink801ED87C, {ctx});
}

// 0x801ED7C0 LinkGroup_ReleaseNear(link, point*, f1 = radius^2): frame 0x30, f31 at +0x28, r30..r31 at +0x20 (r30
// link, r31 point); the context at r1 + 8 (link, vtable, point, r2).
void link_release_near(X& x, u32 link, u32 point) {
    Frame f(x, 0x30u);
    f.stfd31(0x28u);
    f.stmw(30, 0x20u);
    f.keep_f1_in_f31();
    x.nv(30, link);
    x.nv(31, point);
    const u32 ctx = f.sp() + 8u;
    x.w32(ctx + 4u, kLinkCtxVtable);  // 0x801ED894
    x.w32(ctx, 0u);
    x.w32(ctx + 4u, kLinkCtxNearVtable);
    x.w32(ctx, link & 0xFFu);
    x.w32(ctx + 8u, x.r32(point));  // 0x800091D0: vector assign (lfs / stfs)
    x.w32(ctx + 0xCu, x.r32(point + 4u));
    x.w32(ctx + 0x10u, x.r32(point + 8u));
    x.wf(ctx + 0x14u, store_single(fpr_double(x.c, 31)));  // stfs f31
    x.link(kLink801ED804);
    const u32 holder = holder_get(x);
    x.link(kLink801ED814);
    holder_for_each(x, holder, kCbReleaseNear, ctx);
    x.link(kLink801ED820);
    ctx_near_dtor(x, ctx, 0xFFFFFFFFu);
}

// ---- the camera leave core ---------------------------------------------------------------------------------------

// 0x80169FC8(pos, f1 = R2): frame 0x40, f31 at +0x38, r30..r31 at +0x30 (r30 pos, r31 the answer on the two-eye path);
// the differences eye - pos at r1 + 0x20 / + 0x14 (two eyes) or r1 + 8 (one).
u32 outside_all_cameras(X& x, u32 position) {
    Frame f(x, 0x40u);
    f.stfd31(0x38u);
    f.stmw(30, 0x30u);
    f.keep_f1_in_f31();
    x.nv(30, position);
    const double limit = fpr_double(x.c, 31);
    const auto measure = [&](u32 index, u32 at, u32 link_list, u32 link_element) {
        const u32 list = x.call(kCameraList, link_list, {});
        const u32 eye = x.call(kCameraElement, link_element, {list, index});
        const setobj::Vec3 e = read_vec(x, eye), p = read_vec(x, position);
        const setobj::Vec3 d{e.x - p.x, e.y - p.y, e.z - p.z};  // 0x8040DDC4
        write_vec(x, f.sp() + at, d);
        return static_cast<double>(setobj::distance_squared(d, setobj::Vec3{})) < limit;
    };
    if (x.r8(kStageStruct + kStageTwoCameras) != 0u) {
        u32 out = 1u;
        x.nv(31, out);
        if (measure(0u, 0x20u, kLink8016A000, kLink8016A008)) out = 0u;
        x.nv(31, out);
        if (measure(1u, 0x14u, kLink8016A030, kLink8016A038)) out = 0u;
        return out;
    }
    return measure(0u, 0x8u, kLink8016A068, kLink8016A070) ? 0u : 1u;
}

// ---- Gadget base methods -----------------------------------------------------------------------------------------

// 0x8015AC7C Gadget::IsFinished: frame 0x10, r31 at +0xC (r31 = the object).
u32 gadget_is_finished(X& x, u32 object) {
    Frame f(x, 0x10u);
    f.stw(31, 0xCu);
    x.nv(31, object);
    u32 slot = x.r32(object + 0x28u);
    bool done = false;
    if (slot != 0u) {
        x.link(kLink8015ACA0);
        done = leave_requested(x, slot);
    }
    if (!done) {
        slot = x.r32(object + 0x28u);
        done = slot != 0u && (x.range_call(kOutOfRange, kLink8015ACE0, {slot}) & 0xFFu) != 0u;
    }
    if (done) x.w16(object + 4u, static_cast<u16>(x.r16(object + 4u) | 1u));
    return done ? 1u : 0u;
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

// A Gadget method that forwards its slot (obj+0x28) to a slot function: frame 0x10, nothing saved but LR.
template <void (*Fn)(X&, u32)>
void gadget_forward(X& x, u32 site) {
    Frame f(x, 0x10u);
    const u32 slot = x.r32(R3 + 0x28u);
    if (slot == 0u) return;
    x.link(site);
    Fn(x, slot);
}
void remove_killed(X& x, u32 slot) { slot_remove_with(x, slot, kKilled, kLink800C9F0C); }
void remove_respawnable(X& x, u32 slot) { slot_remove_with(x, slot, kRespawnWhenOut, kLink800C9EDC); }
void remove_plain(X& x, u32 slot) { slot_remove(x, slot); }
void set_data_error(X& x, u32 slot) { x.or32(entry_of(x, slot) + kEntryFlags, kDataError); }

const Owner kOwners[] = {
    {kSetDataError, "Slot_SetDataError", [](X& x) { set_data_error(x, R3); }},
    {kGlobalLeaveClear, "GlobalLeave_Clear", [](X& x) { global_leave(x, 0); }},
    {kGlobalLeaveSet, "GlobalLeave_Set", [](X& x) { global_leave(x, 1); }},
    {kGlobalLeaveClearAll, "GlobalLeave_ClearAll", [](X& x) { global_leave(x, 2); }},
    {kGlobalLeaveClearAll2, "GlobalLeave_ClearAll2", [](X& x) { global_leave(x, 2); }},
    {kMarkKilled, "Slot_MarkKilled", [](X& x) { x.or32(entry_of(x, R3) + kEntryFlags, kKilled); }},
    {kIsGoneForGood, "Slot_IsGoneForGood", [](X& x) {
         const u32 fl = x.r32(entry_of(x, R3) + kEntryFlags);
         R3 = (fl & kRespawnWhenOut) != 0u ? 0u : ((fl & 1u) ^ 1u);
     }},
    {kDeleteAux, "Slot_DeleteAux", [](X& x) { delete_aux(x, R3); }},
    {kSetAdapterStateDtor, "SetAdapterState::~SetAdapterState", [](X& x) {
         const u32 obj = R3;
         const s16 how = static_cast<s16>(R4 & 0xFFFFu);
         Frame f(x, 0x10u);
         f.stw(31, 0xCu);
         x.nv(31, obj);
         if (obj != 0u) {
             x.w32(obj, kSetAdapterStateVtable);
             if (how > 0) x.call(kOperatorDelete, kLink800C9D00, {obj});
         }
         R3 = obj;
     }},
    {kSetAux, "Slot_SetAux", [](X& x) { x.w32(R3 + kSlotAux, R4); }},
    {kSlotReset, "Slot_Reset", [](X& x) { slot_reset(x, R3); }},
    {kLeaveRequested, "Slot_LeaveRequested", [](X& x) {
         const u32 slot = R3;
         R3 = leave_requested(x, slot) ? 1u : 0u;
     }},
    {kRemoveRespawnable, "Slot_RemoveRespawnable", [](X& x) { remove_respawnable(x, R3); }},
    {kRemoveKilled, "Slot_RemoveKilled", [](X& x) { remove_killed(x, R3); }},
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
    {kWriteMisc, "Slot_WriteMisc", [](X& x) { misc_transfer(x, R3, R4, R5, true); }},
    {kReadMisc, "Slot_ReadMisc", [](X& x) { misc_transfer(x, R3, R4, R5, false); }},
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
    {kRestrictClear, "Restrict_Clear", [](X& x) { restrict_mode(x, R3, false); }},
    {kRestrictSet, "Restrict_Set", [](X& x) { restrict_mode(x, R3, true); }},
    {kCommitKills, "CommitKills", [](X& x) { commit_kills(x, R3); }},
    {kRestart, "RestartFromCheckpoint", [](X& x) { restart_from_checkpoint(x, R3); }},
    {kAllLeaveA, "AllLeave_A", [](X& x) { all_leave(x, R3, kLink800CA5B4, kLink800CA5B8); }},
    {kFullReset, "FullReset", [](X& x) { full_reset(x, R3); }},
    {kAllLeaveB, "AllLeave_B", [](X& x) { all_leave(x, R3, kLink800CA678, kLink800CA67C); }},
    {kLinkHead, "LinkHead", [](X& x) { R3 = link_head(x, R3, R4); }},
    {kAssignFactories, "AssignFactoryIndices", [](X& x) { assign_factory_indices(x, R3); }},
    {kFactoriesRelease, "Factories_Release", [](X& x) { factories_call(x, R3, R4, false); }},
    {kFactoriesPreload, "Factories_Preload", [](X& x) { factories_call(x, R3, R4, true); }},
    {kFactoriesMarkUsed, "Factories_MarkUsed", [](X& x) { R3 = factories_mark_used(x, R3, R4, static_cast<s32>(R5)); }},
    {kTrySpawn, "TrySpawn", [](X& x) {
         const u32 manager = R3, slot = R4, point = R5;
         R3 = try_spawn(x, manager, slot, point) ? 1u : 0u;
     }},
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
    {kSetIdLoad, "SetId_Load", [](X& x) {
         const u32 manager = R3, name = R4;
         R3 = setid_load(x, manager, name);
     }},
    {kLoadLayer, "Layout_LoadLayer", [](X& x) {
         const u32 manager = R3, name = R4, set = R5, mask = R6;
         R3 = load_layer(x, manager, name, set, mask);
     }},
    {kLoadFile, "Layout_LoadFile", [](X& x) {
         const u32 manager = R3, name = R4;
         R3 = load_file(x, manager, name);
     }},
    {kPathDs1, "Path_ds1", [](X& x) { R3 = write_path(x, R3, setobj::LayerKind::Ds1, static_cast<s32>(R5), kLink800CB64C); }},
    {kPathHrd, "Path_hrd", [](X& x) { R3 = write_path(x, R3, setobj::LayerKind::Hrd, static_cast<s32>(R5), kLink800CB67C); }},
    {kPathNrm, "Path_nrm", [](X& x) { R3 = write_path(x, R3, setobj::LayerKind::Nrm, static_cast<s32>(R5), kLink800CB6AC); }},
    {kPathCmn, "Path_cmn", [](X& x) { R3 = write_path(x, R3, setobj::LayerKind::Cmn, static_cast<s32>(R5), kLink800CB6DC); }},
    {kSetIdRecordSwap, "SetIdRecord_Swap", [](X& x) {
         const u32 record = R3;
         Frame f(x, 0x10u);
         f.stw(31, 0xCu);
         x.swap32_block(record, 4);
         x.swap32_block(record + 4u, 8);
     }},
    {kSetIdHeaderSwap, "SetIdHeader_Swap", [](X& x) {
         Frame f(x, 0x10u);
         x.swap32_block(R3 + 4u, 4);
     }},
    {kLayoutHeaderSwap, "LayoutHeader_Swap", [](X& x) { layout_header_swap(x, R3); }},
    {kTaskExec, "SetManagerTask::Exec", [](X& x) {
         Frame f(x, 0x10u);
         f.stfd31(0x8u);
         f.keep_f1_in_f31();
         x.link(kLink800CB7AC);
         const u32 holder = holder_get(x);
         x.c.fpr[1].bits[0] = x.c.fpr[31].bits[0];  // fmr f1, f31
         x.link(kLink800CB7B4);
         spawn_gate(x, holder);
     }},
    {kHolderForEach, "Holder_ForEachSaved", [](X& x) { holder_for_each(x, R3, R4, R5); }},
    {kHolderEndEvent, "Holder_EndEvent", [](X& x) {
         Frame f(x, 0x10u);
         const u32 manager = x.r32(R3);
         if (manager != 0u) {
             x.link(kLink800CB8AC);
             restrict_mode(x, manager, false);
         }
         x.link(kLink800CB8B0);
         global_leave(x, 0);
     }},
    {kHolderBeginEvent, "Holder_BeginEvent", [](X& x) {
         Frame f(x, 0x10u);
         const u32 manager = x.r32(R3);
         if (manager != 0u) {
             x.link(kLink800CB8DC);
             restrict_mode(x, manager, true);
         }
         x.link(kLink800CB8E0);
         global_leave(x, 1);
     }},
    {kHolderCommitKills, "Holder_CommitKills", [](X& x) {
         Frame f(x, 0x10u);
         const u32 manager = x.r32(R3);
         if (manager != 0u) commit_kills(x, manager);
     }},
    {kHolderUnlink, "Holder_Unlink", [](X& x) { holder_unlink(x, R3, R4, R5); }},
    {kHolderLinkHead, "Holder_LinkHead", [](X& x) {
         Frame f(x, 0x10u);
         const u32 manager = x.r32(R3);
         R3 = manager != 0u ? link_head(x, manager, R4) : 0u;
     }},
    {kSpawnGate, "SpawnGate", [](X& x) { spawn_gate(x, R3); }},
    {kHolderRestart, "Holder_RestartFromCheckpoint", [](X& x) {
         const u32 holder = R3;
         Frame f(x, 0x10u);
         f.stw(31, 0xCu);
         x.nv(31, holder);
         if (x.r32(holder) != 0u) {
             x.link(kLink800CBA60);
             restart_from_checkpoint(x, x.r32(holder));
             x.w8(holder + 4u, 1u);
         }
         x.link(kLink800CBA6C);
         const u32 table = switch_get(x);
         x.call(kSwitchResetUncommitted, kLink800CBA70, {table});
     }},
    {kSwitchGet, "LinkSwitchTable_Get", [](X& x) { R3 = switch_get(x); }},
    {kSwitchInstance, "LinkSwitchTable_Instance", [](X& x) { R3 = switch_instance(x); }},
    {kHolderAllLeaveA, "Holder_AllLeave_A", [](X& x) {
         const u32 holder = R3;
         Frame f(x, 0x10u);
         f.stw(31, 0xCu);
         x.nv(31, holder);
         if (x.r32(holder) != 0u) {
             x.link(kLink800CBB64);
             all_leave(x, x.r32(holder), kLink800CA5B4, kLink800CA5B8);
             x.w8(holder + 4u, 0u);
         }
     }},
    {kHolderFullReset, "Holder_FullReset", [](X& x) {
         const u32 holder = R3;
         Frame f(x, 0x10u);
         f.stw(31, 0xCu);
         x.nv(31, holder);
         if (x.r32(holder) != 0u) {
             x.link(kLink800CBBA4);
             full_reset(x, x.r32(holder));
             x.w8(holder + 4u, 1u);
         }
         x.link(kLink800CBBB0);
         const u32 table = switch_get(x);
         x.call(kSwitchResetAll, kLink800CBBB4, {table});
     }},
    {kHolderAllLeaveB, "Holder_AllLeave_B", [](X& x) {
         const u32 holder = R3;
         Frame f(x, 0x10u);
         f.stw(31, 0xCu);
         x.nv(31, holder);
         if (x.r32(holder) != 0u) {
             x.link(kLink800CBBEC);
             all_leave(x, x.r32(holder), kLink800CA678, kLink800CA67C);
             x.w8(holder + 4u, 0u);
         }
     }},
    {kHolderUnload, "Holder_Unload", [](X& x) {
         const u32 holder = R3;
         Frame f(x, 0x10u);
         f.stw(31, 0xCu);
         x.nv(31, holder);
         if (sw::tracing(sw::B93)) sw::trace_line(sw::B93, "set data release (manager 0x%08X)", x.r32(holder));
         x.link(kLink800CBC2C);
         factories_call(x, x.r32(holder), kFactoryTable, false);
         x.link(kLink800CBC34);
         manager_clear(x, x.r32(holder));
         x.link(kLink800CBC3C);
         setid_free(x, x.r32(holder));
         x.link(kLink800CBC40);
         global_leave(x, 2);
     }},
    {kHolderLoad, "Holder_LoadLayout", [](X& x) {
         const u32 holder = R3, stage = R4, index = R5;
         holder_load(x, holder, static_cast<s32>(stage), static_cast<s32>(index));
     }},
    {kGadgetKill, "Gadget::Kill", [](X& x) { gadget_forward<remove_killed>(x, kLink8015AB68); }},
    {kGadgetRemove, "Gadget::Remove", [](X& x) { gadget_forward<remove_plain>(x, kLink8015AB94); }},
    {kGadgetRemoveRespawnable, "Gadget::RemoveRespawnable", [](X& x) { gadget_forward<remove_respawnable>(x, kLink8015ABC0); }},
    {kGadgetSetDataError, "Gadget::SetDataError", [](X& x) { gadget_forward<set_data_error>(x, 0u); }},
    {kGadgetIsOutOfRange, "Gadget::IsOutOfRange", [](X& x) {
         Frame f(x, 0x10u);
         const u32 slot = x.r32(R3 + 0x28u);
         R3 = (slot != 0u && (x.range_call(kOutOfRange, kLink8015AC18, {slot}) & 0xFFu) != 0u) ? 1u : 0u;
     }},
    {kGadgetLeaveRequested, "Gadget::LeaveRequested", [](X& x) {
         Frame f(x, 0x10u);
         const u32 slot = x.r32(R3 + 0x28u);
         bool out = false;
         if (slot != 0u) {
             x.link(kLink8015AC58);
             out = leave_requested(x, slot);
         }
         R3 = out ? 1u : 0u;
     }},
    {kGadgetIsFinished, "Gadget::IsFinished", [](X& x) {
         const u32 object = R3;
         R3 = gadget_is_finished(x, object);
     }},
    {kGadgetUpdate, "Gadget::Update", [](X& x) {
         const u32 object = R3;
         Frame f(x, 0x20u);
         f.stfd31(0x18u);
         f.stw(31, 0x14u);
         f.keep_f1_in_f31();
         x.nv(31, object);
         const u32 gate = x.r32(x.r32(object + 0x18u) + 0x1Cu);
         if ((x.call(gate, kLink8015AD54, {object}) & 0xFFu) != 0u) return;
         x.c.fpr[1].bits[0] = x.c.fpr[31].bits[0];  // fmr f1, f31
         x.call(x.r32(x.r32(object + 0x18u) + 0x10u), kLink8015AD74, {object});
     }},
    {kGadgetDtor, "Gadget::~Gadget", [](X& x) {
         const u32 object = R3, how_word = R4;
         Frame f(x, 0x10u);
         f.stmw(30, 0x8u);
         x.nv(30, object);
         x.nv(31, how_word);
         if (object != 0u) {
             x.w32(object + 0x18u, kGadgetVtable);
             const u32 slot = x.r32(object + 0x28u);
             u32 released = 0u, flags_before = 0u;
             if (far_life_hook::active) {
                 // An inactive far entity ends (gekko/far_life_hook.h): it is not bound to its slot (never bound, or
                 // its deactivation released the slot already): nothing to release.
                 x.w32(object + 0x28u, 0u);
             } else if (slot != 0u) {
                 released = slot;
                 flags_before = x.r32(entry_of(x, slot) + kEntryFlags);
                 x.link(kLink8015ADC4);
                 slot_release(x, slot);
                 x.w32(object + 0x28u, 0u);
             }
             x.call(kTaskDtor, kLink8015ADD8, {object, 0u});
             if (static_cast<s16>(how_word & 0xFFFFu) > 0) x.call(kOperatorDelete, kLink8015ADE8, {object});
             // Far World: the original object is gone; the entry's far life may begin now (gekko/far_life_hook.h).
             if (released != 0u && far_life_hook::slot_released != nullptr)
                 far_life_hook::slot_released(x.c, released, flags_before);
         }
         R3 = object;
     }},
    {kGadgetCtor, "Gadget::Gadget", [](X& x) {
         const u32 object = R3, parent = R4, slot = R5;
         Frame f(x, 0x10u);
         f.stmw(30, 0x8u);
         x.nv(30, object);
         x.nv(31, slot);
         // A far life (gekko/far_life_hook.h): its task joins no part of the task tree and its slot is not bound - the
         // object reads its entry through +0x28 like any other, but the layout state stays the original's.
         const bool far = far_life_hook::active;
         x.call(kTaskCtor, kLink8015AE1C, {object, far ? 0u : parent, slot});
         x.w32(object + 0x18u, kGadgetVtable);
         x.w32(object, x.r32(x.c.gpr[13] + kSdaGadgetBase));
         x.w32(object + 0x28u, 0u);
         if (slot != 0u) {
             x.w32(object + 0x28u, slot);
             if (!far) slot_bind(x, x.r32(object + 0x28u), object);
             else if (slot == far_life_hook::constructing_slot && far_life_hook::constructed_object == 0u) {
                 far_life_hook::constructed_object = object;
                 far_life_hook::constructed_parent = parent;  // the task parent its activation links it under
             }
         }
         R3 = object;
     }},
    {kOutsideAllCameras, "OutsideAllCameras", [](X& x) {
         const u32 position = R3;
         R3 = outside_all_cameras(x, position);
     }},
    {kLinkHold, "LinkGroup_Hold", [](X& x) { link_group(x, R3, kCbHold, true); }},
    {kLinkCtxDtor, "LinkCtx::~LinkCtx", [](X& x) {
         const u32 ctx = R3;
         const s16 how = static_cast<s16>(R4 & 0xFFFFu);
         Frame f(x, 0x10u);
         f.stw(31, 0xCu);
         x.nv(31, ctx);
         if (ctx != 0u) {
             x.w32(ctx + 4u, kLinkCtxVtable);
             if (how > 0) x.call(kOperatorDelete, kLink801ED7A8, {ctx});
         }
         R3 = ctx;
     }},
    {kLinkReleaseNear, "LinkGroup_ReleaseNear", [](X& x) { link_release_near(x, R3, R4); }},
    {kLinkCtxNearDtor, "LinkCtxNear::~LinkCtxNear", [](X& x) {
         const u32 ctx = R3;
         ctx_near_dtor(x, ctx, R4);
         R3 = ctx;
     }},
    {kLinkCtxNearCtor, "LinkCtxNear::LinkCtxNear", [](X& x) {
         const u32 ctx = R3;
         x.w32(ctx + 4u, kLinkCtxVtable);
         x.w32(ctx, 0u);
         x.w32(ctx + 4u, kLinkCtxNearVtable);
     }},
    {kLinkRelease, "LinkGroup_Release", [](X& x) { link_group(x, R3, kCbRelease, false); }},
    {kCbHold, "LinkCb_Hold", [](X& x) {
         const u32 slot = R3, ctx = R4;
         R3 = cb_hold(x, slot, ctx);
     }},
    {kCbReleaseNear, "LinkCb_ReleaseNear", [](X& x) {
         const u32 slot = R3, ctx = R4;
         R3 = cb_release_near(x, slot, ctx);
     }},
    {kCbRelease, "LinkCb_Release", [](X& x) {
         const u32 slot = R3, ctx = R4;
         R3 = cb_release(x, slot, ctx);
     }},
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

// Far World (gekko/far_life_hook.h): the owners that write persistent layout state - entry flags, misc, slot aux, the
// global leave flag, kills - write nothing while a far life's constructor or destructor runs; a far life exists outside
// the original game's layout state. Slot_ReadMisc copies without its data-error flag writes. Returns true when the
// call was served that way.
bool serve_far_life(X& x, u32 address) {
    switch (address) {
        case kSetDataError: case kGlobalLeaveClear: case kGlobalLeaveSet: case kGlobalLeaveClearAll:
        case kGlobalLeaveClearAll2: case kMarkKilled: case kDeleteAux: case kSetAux: case kSlotReset:
        case kRemoveRespawnable: case kRemoveKilled: case kRemove: case kRelease: case kBind: case kClearEdited:
        case kFlagsClear: case kFlagsSet: case kCommitKills: case kGadgetKill: case kGadgetRemove:
        case kGadgetRemoveRespawnable: case kGadgetSetDataError:
            ++x.m.mutable_stats().far_life_writes_suppressed;
            // Held for the entity's activation, which makes it at orig_seen (gekko/far_life_hook.h).
            if (far_life_hook::write_observed != nullptr)
                far_life_hook::write_observed(x.c, address, x.c.gpr[3], x.c.gpr[4], x.c.gpr[5], x.c.gpr[6], true);
            return true;
        case kWriteMisc: {
            const u32 e = entry_of(x, x.c.gpr[3]);
            ++x.m.mutable_stats().far_life_writes_suppressed;
            if (far_life_hook::write_observed != nullptr)
                far_life_hook::write_observed(x.c, address, x.c.gpr[3], x.c.gpr[4], x.c.gpr[5], x.c.gpr[6], true);
            x.c.gpr[3] = x.r32(e + kEntryMisc);
            return true;
        }
        case kReadMisc: {
            const u32 slot = x.c.gpr[3], buffer = x.c.gpr[4], size = x.c.gpr[5];
            const u32 e = entry_of(x, slot);
            if (static_cast<s32>(size) == static_cast<s32>(x.r32(e + kEntryMiscSize)))
                x.copy(buffer, x.r32(e + kEntryMisc), size);
            x.c.gpr[3] = buffer;
            return true;
        }
        default:
            return false;
    }
}

// The owners that make every live object leave or reset the layout: the entity range ends every far life first.
bool resets_layout(u32 address) {
    switch (address) {
        case kRestart: case kAllLeaveA: case kFullReset: case kAllLeaveB: case kHolderRestart: case kHolderAllLeaveA:
        case kHolderFullReset: case kHolderAllLeaveB: case kHolderUnload:
            return true;
        default:
            return false;
    }
}

void run_owner(NativeSetManager& manager, const Owner& owner, Cpu& c) {
    X x{c, manager};
    try {
        if (far_life_hook::active && serve_far_life(x, owner.address)) return;
        if (far_life_hook::layout_reset != nullptr && resets_layout(owner.address)) far_life_hook::layout_reset(c);
        // Far World: a layout-state write an original construction makes is noted for the entity's reactivations
        // (the original game makes it again at every spawn; gekko/far_life_hook.h).
        if (far_life_hook::recording && far_life_hook::write_observed != nullptr &&
            (owner.address == kFlagsClear || owner.address == kFlagsSet || owner.address == kSetAux ||
             owner.address == kWriteMisc)) {
            const u32 r3 = c.gpr[3], r4 = c.gpr[4], r5 = c.gpr[5], r6 = c.gpr[6];
            owner.serve(x);
            far_life_hook::write_observed(c, owner.address, r3, r4, r5, r6, false);
            return;
        }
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
        // The per-object leave gate and its helpers: Gadget::IsFinished / IsOutOfRange / LeaveRequested, the slot's
        // leave request and the link-switch getter run for every live gadget every frame (about 1.1 M calls on the
        // Westopolis tape) and are a few loads each; an owner's dispatch costs more than their translated bodies
        // (measured: +0.58 % game-thread cycles with them owned, ab\west-s5). They stay game code; they call the owned
        // slot API and NativeObjectRange's leave test.
        case kGadgetIsFinished:
        case kGadgetIsOutOfRange:
        case kGadgetLeaveRequested:
        case kLeaveRequested:
        case kSwitchGet:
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
