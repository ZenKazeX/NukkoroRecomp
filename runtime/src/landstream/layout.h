#pragma once

// Landscape block streaming (distance-streaming-re/03, r2-04, r2-03): the guest layouts and addresses the native
// rewrite reproduces, in one place. The native module (block_manage.h, land_manager.h, land_loader.h) does not read
// guest memory; these constants are for the oracle tests, for a future installer that maps the native state onto the
// guest objects, and for read-only observers (Far World's FrameInput). Every value is VERIFIED in the RE record at
// the address given (PAL GUPP8P main.dol).

#include <cstdint>

namespace landstream::guest {

// Small-data bases (03 header, __init_registers 0x8000332C).
inline constexpr std::uint32_t kR2 = 0x805FA780u, kR13 = 0x805EC500u;

// ---- TBlockManage (0x980 bytes; ctor 0x8003ADB4, exec 0x8003AAE8; 03 4.1) -------------------------------------------
inline constexpr std::uint32_t kTbmSize = 0x980u;
inline constexpr std::uint32_t kTbmHandleUser = 0x28u;  // HandleUser sub-object (handle at +0x2C)
inline constexpr std::uint32_t kTbmIndex = 0x30u;       // s32 registry index (always 0)
inline constexpr std::uint32_t kTbmBdt = 0x34u;         // BDT*
inline constexpr std::uint32_t kTbmForceFlip = 0x38u;   // u8
inline constexpr std::uint32_t kTbmPoint = 0x3Cu;       // f32[3]*; 0 = player 0
inline constexpr std::uint32_t kTbmGrace = 0x40u;       // s32
inline constexpr std::uint32_t kTbmCurrent = 0x44u;     // s32 current mask buffer 0 / 1
inline constexpr std::uint32_t kTbmMasks = 0x48u;       // s16[168] x 2
inline constexpr std::uint32_t kTbmMaskBytes = 0x150u;
inline constexpr std::uint32_t kTbmOverride = 0x2E8u;   // s32[168]
inline constexpr std::uint32_t kTbmSlot = 0x588u;       // LandSlot*[168]
inline constexpr std::uint32_t kTbmList = 0x828u;       // s16[], -1 terminated
inline constexpr std::uint32_t kTbmNotReady = 0x978u;   // u8
inline constexpr std::uint32_t kTbmReadyLatch = 0x979u; // u8
inline constexpr std::uint32_t kRegistry = 0x8051DFA8u; // TBlockManage* [4], only [0] set
inline constexpr std::uint32_t kHandles = 0x80572544u;  // {u16, s16} [4]

// ---- BDT (STGnnnn.BDT, member of stgNNNN_dat.one; 03 10.1) ----------------------------------------------------------
inline constexpr std::uint32_t kBdtName = 0x00u, kBdtNameBytes = 0x40u;
inline constexpr std::uint32_t kBdtCount = 0x40u;
inline constexpr std::uint32_t kBdtRecords = 0x44u, kBdtRecordStride = 0x20u;

// ---- land manager (static 0x80572560, 0x1814 bytes; 03 4.2) --------------------------------------------------------
inline constexpr std::uint32_t kLandManager = 0x80572560u;
inline constexpr std::uint32_t kLandSlotStride = 0xC0u;
inline constexpr std::uint32_t kLandTexCM = 0x1804u;
inline constexpr std::uint32_t kLandColiDebug = 0x1808u;
inline constexpr std::uint32_t kLandFogEnable = 0x1809u;
inline constexpr std::uint32_t kLandPauseMirror = 0x180Au;
inline constexpr std::uint32_t kLandStageFloat = 0x180Cu;
inline constexpr std::uint32_t kLandFrozen = 0x1810u;
inline constexpr std::uint32_t kLandPointer = 0x805EF05Cu;  // [r13+0x2B5C]
// LandSlot (0xC0): +0 s32 state, +4 + 0xC L LayerRec {+0 RpWorld*, +4 s32 tex set, +8 u16 / +0xA s16 anim handle},
// +0xB8 RpWorld* COLI, +0xBC s32 block id.
inline constexpr std::uint32_t kSlotState = 0x00u, kSlotLayers = 0x04u, kLayerRecStride = 0x0Cu;
inline constexpr std::uint32_t kSlotColi = 0xB8u, kSlotBlock = 0xBCu;
// The `_TEXnn` set table: [10] {s32 count, RwTexDictionary*} (index 0 unused).
inline constexpr std::uint32_t kTexSetTable = 0x805742E0u;
// The layer table (15 x 0x18, shared with area 04): +0 tag string pointer.
inline constexpr std::uint32_t kLayerTable = 0x8051E328u, kLayerTableStride = 0x18u;

// ---- LandALoadMananger (0xD8 bytes; ctor 0x80046AF0, exec 0x800466B4; 03 4.3) --------------------------------------
inline constexpr std::uint32_t kLoaderSize = 0xD8u;
inline constexpr std::uint32_t kLoaderStage = 0x28u;    // char[0x40]
inline constexpr std::uint32_t kLoaderPath = 0x68u;     // char[0x40] "stgNNNN/stgNNNN_NN.one"
inline constexpr std::uint32_t kLoaderSlot = 0xA8u;     // LandSlot*
inline constexpr std::uint32_t kLoaderArchive = 0xACu;  // ONE*
inline constexpr std::uint32_t kLoaderTexArchive = 0xB0u;
inline constexpr std::uint32_t kLoaderState = 0xB4u;
inline constexpr std::uint32_t kLoaderCursor = 0xB8u;
inline constexpr std::uint32_t kLoaderTexSet = 0xBCu;
inline constexpr std::uint32_t kLoaderBlock = 0xC0u;
inline constexpr std::uint32_t kLoaderPending = 0xC4u;  // u8[15]

// ---- the baked disc file table (03 8, 0x801E2A28 / 0x801E2B88) -----------------------------------------------------
inline constexpr std::uint32_t kFileTable = 0x8053F638u;       // char*[count]
inline constexpr std::uint32_t kFileTableCount = 0x805F7520u;  // [r2-0x3260]
inline constexpr std::uint32_t kFileTableIndex = 0x80584B60u;  // s32[27] per-letter start + total

// ---- original functions (entry points; the inventory lists every one) ---------------------------------------------
inline constexpr std::uint32_t kAnyLoading = 0x80039F04u;
inline constexpr std::uint32_t kMakeBlockListAt = 0x8003A17Cu;
inline constexpr std::uint32_t kBlocksAtPoint = 0x8003A3A8u;
inline constexpr std::uint32_t kIsLoading = 0x8003A4E8u;
inline constexpr std::uint32_t kIsResident = 0x8003A524u;
inline constexpr std::uint32_t kForceFlip = 0x8003A554u;
inline constexpr std::uint32_t kGetSlot = 0x8003A568u;
inline constexpr std::uint32_t kPointInBox = 0x8003A578u;
inline constexpr std::uint32_t kStream = 0x8003A6DCu;
inline constexpr std::uint32_t kGetLandManager = 0x8003A868u;
inline constexpr std::uint32_t kBuildMask = 0x8003A8D4u;
inline constexpr std::uint32_t kIsInMask = 0x8003AA58u;
inline constexpr std::uint32_t kSetOverride = 0x8003AAD8u;
inline constexpr std::uint32_t kExec = 0x8003AAE8u;
inline constexpr std::uint32_t kReset = 0x8003AB30u;
inline constexpr std::uint32_t kSetBdt = 0x8003AB90u;
inline constexpr std::uint32_t kInit = 0x8003AC74u;
inline constexpr std::uint32_t kSetPoint = 0x8003ACD0u;
inline constexpr std::uint32_t kRequest = 0x800462ECu;
inline constexpr std::uint32_t kTexDictLoaded = 0x800463A8u;
inline constexpr std::uint32_t kColiLoaded = 0x80046418u;
inline constexpr std::uint32_t kLayerLoaded = 0x80046438u;
inline constexpr std::uint32_t kStartLayers = 0x8004652Cu;
inline constexpr std::uint32_t kLoaderExec = 0x800466B4u;
inline constexpr std::uint32_t kLoaderDtor = 0x80046A60u;
inline constexpr std::uint32_t kLoaderCtor = 0x80046AF0u;
inline constexpr std::uint32_t kLoadTexCM = 0x80046BB4u;
inline constexpr std::uint32_t kUnloadAll = 0x80047338u;
inline constexpr std::uint32_t kUnloadSlot = 0x800473A8u;
inline constexpr std::uint32_t kFileExists = 0x801E2A28u;
inline constexpr std::uint32_t kFileIndexBuild = 0x801E2B88u;
inline constexpr std::uint32_t kSweepSphere = 0x80021934u;   // collision facades (r2-03 1.1)
inline constexpr std::uint32_t kOverlapSphere = 0x80021CA4u;
inline constexpr std::uint32_t kRayNearest = 0x80021E24u;
inline constexpr std::uint32_t kRayAll = 0x80021FE4u;

}  // namespace landstream::guest
