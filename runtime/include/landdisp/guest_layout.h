#pragma once

// Guest (PAL main.dol, GUPP8P) layout of everything the land display / culling piece reads or writes: RenderWare 3.7's
// RwGlobals, RwCamera, its world extension, RpWorld, world sectors, atomics, frames, and the game's land tables.
// Every offset is VERIFIED against the listing named beside it (distance-streaming-re 04 sections 4-6, re-read for this
// rewrite in docs/distance-streaming/landdisp/README.md). These are guest addresses / offsets: the code that uses them
// reads and writes big-endian guest memory through a port (guest_port.h), never host structures.

#include "gekko/types.h"

namespace landdisp::layout {
using gekko::u32;

// ---- small-data globals (r13 = 0x805EC500, r2 = 0x805FA780) -------------------------------------------------------
constexpr u32 kRwEngineInstance = 0x805F265Cu;     // r13+0x615C: RwGlobals* (every RW function)
constexpr u32 kCameraWorldExtOffset = 0x805F25B0u; // r13+0x60B0: offset of the world plugin's camera extension
constexpr u32 kVectorModuleOffset = 0x805F2640u;   // r13+0x6140: vectorModule.globalsOffset (_rwSqrt 0x80483390)
constexpr u32 kEnvMapScale = 0x805EF184u;          // r13+0x2C84: env-map scale (0x80038148 / 0x80038184 store 0.45)
constexpr u32 kEnvMapScaleValue = 0x805F2B2Cu;     // r2-0x7C54: 0.45f
constexpr u32 kFloatZero = 0x805F2B30u;            // r2-0x7C50: 0.0f (0x800390A0 lower clamp)
constexpr u32 kFloatOne = 0x805F2B50u;             // r2-0x7C30: 1.0f (0x800390A0 upper clamp)
constexpr u32 kCutsceneTextureClock = 0x805E4A60u; // r13-0x7AA0: global texture clock, -1 = off (0x8004F0FC)
constexpr u32 kTextureClockZero = 0x805F2DA8u;     // r2-0x79D8: 0.0f (0x8004F0FC)
constexpr u32 kTextureClockRate = 0x805F2DC0u;     // r2-0x79C0: 60.0f (0x8004F3C4)
constexpr u32 kCameraOne = 0x805FC358u;            // r2+0x1BD8: 1.0f (RwCameraSetFar/Near/ViewWindow)
constexpr u32 kCameraZEpsilon = 0x805FC35Cu;       // r2+0x1BDC: 1e-4f
constexpr u32 kCameraHalf = 0x805FC360u;           // r2+0x1BE0: 0.5f
constexpr u32 kGcnDriverState = 0x805E42D0u;       // RW GC driver state; +0x4D = cached alpha-compare ref1 byte
constexpr u32 kLandBlockManage = 0x8051DFA8u;      // TBlockManage* (area 03), read by 0x800471BC
constexpr u32 kLayerTable = 0x8051E328u;           // 15 x 0x18 land layer records

// ---- RwGlobals (0x805F265C points here) -----------------------------------------------------------------------------
namespace globals {
constexpr u32 kCurCamera = 0x00u;
constexpr u32 kCurWorld = 0x04u;
constexpr u32 kRenderFrame = 0x08u;     // u16, incremented by the world camera begin hook 0x80461B6C
constexpr u32 kZBufferNear = 0x18u;
constexpr u32 kZBufferFar = 0x1Cu;
constexpr u32 kRenderStateSet = 0x20u;  // fn(state, value)
constexpr u32 kDeviceHint = 0xA0u;      // fn(0, 0, frontToBack) called by 0x80461BF4 (GC: returns 0, r2-04 3a)
constexpr u32 kDirtyFrameList = 0xBCu;  // rwLinkList of dirty frames (RwFrameUpdateObjects 0x8048827C)
constexpr u32 kMalloc = 0x108u;         // fn(size, hint)
constexpr u32 kRealloc = 0x110u;        // fn(ptr, size, hint)
}  // namespace globals

// ---- RwCamera (0x80486AA8 and the setters) ---------------------------------------------------------------------------
namespace camera {
constexpr u32 kFrame = 0x04u;
constexpr u32 kSync = 0x10u;
constexpr u32 kProjection = 0x14u;      // 1 perspective, 2 parallel
constexpr u32 kBeginUpdate = 0x18u;
constexpr u32 kEndUpdate = 0x1Cu;
constexpr u32 kViewWindow = 0x68u;      // x, y
constexpr u32 kRecipViewWindow = 0x70u; // 1/x, 1/y
constexpr u32 kViewOffset = 0x78u;
constexpr u32 kNear = 0x80u;
constexpr u32 kFar = 0x84u;
constexpr u32 kFogPlane = 0x88u;
constexpr u32 kZScale = 0x8Cu;
constexpr u32 kZShift = 0x90u;
constexpr u32 kPlanes = 0x94u;          // 6 x {normal xyz, distance, closest x/y/z bytes, pad} = 0x14; 0 far, 1 near
constexpr u32 kPlaneStride = 0x14u;
constexpr u32 kBBoxSup = 0x10Cu;
constexpr u32 kBBoxInf = 0x118u;
constexpr u32 kCorners = 0x124u;        // 8 x V3d: 4 near, then 4 far (+0x154)
constexpr u32 kFarCorners = 0x154u;
}  // namespace camera

// ---- the world plugin's camera extension (camera + [0x805F25B0]; 0x80461C98) ------------------------------------------
namespace camext {
constexpr u32 kSectors = 0x00u;     // RpWorldSector** (heap, grows by 50, never shrinks)
constexpr u32 kCapacity = 0x04u;
constexpr u32 kCount = 0x08u;
constexpr u32 kWorld = 0x0Cu;
constexpr u32 kOrigBegin = 0x10u;
constexpr u32 kOrigEnd = 0x14u;
constexpr u32 kOrigSync = 0x18u;
constexpr u32 kGrowStep = 50u;            // 0x80462850 addi r0,r4,0x32
constexpr u32 kAllocHint = 0x01030507u;   // rwID_WORLDMODULE-based hint (0x80462870)
}  // namespace camext

// ---- RpWorld / sectors -------------------------------------------------------------------------------------------------
namespace world {
constexpr u32 kFlags = 0x08u;            // 0x80046D80 sets / clears 0x30 (lit)
constexpr u32 kRenderOrder = 0x0Cu;      // 2 = back to front (0x804626A8)
constexpr u32 kMaterials = 0x10u;
constexpr u32 kNumMaterials = 0x14u;
constexpr u32 kRootSector = 0x1Cu;
constexpr u32 kNumClumps = 0x24u;
constexpr u32 kSectorRenderCallBack = 0x68u;
}  // namespace world
namespace sector {
constexpr u32 kType = 0x00u;         // < 0: atomic sector; else plane sector, axis byte offset 0 / 4 / 8
constexpr u32 kValue = 0x04u;        // plane sector
constexpr u32 kLeft = 0x08u;
constexpr u32 kRight = 0x0Cu;
constexpr u32 kLeftValue = 0x10u;
constexpr u32 kRightValue = 0x14u;
constexpr u32 kAtomicTies = 0x38u;   // atomic sector: list head of ties {next +0, atomic +8}
constexpr u32 kBBox = 0x48u;         // atomic sector: sup at +0x48, inf at +0x54
}  // namespace sector
namespace tie {
constexpr u32 kNext = 0x00u;
constexpr u32 kAtomic = 0x08u;
}  // namespace tie

// ---- RpAtomic / RpGeometry / RwFrame (0x80457720, 0x804603E0, 0x8048827C, 0x804882E8) ------------------------------------
namespace atomic {
constexpr u32 kFlags = 0x02u;            // u8, 0x04 rpATOMICRENDER
constexpr u32 kPrivate = 0x03u;          // u8, bit 0 world bound dirty
constexpr u32 kFrame = 0x04u;
constexpr u32 kGeometry = 0x18u;
constexpr u32 kLocalSphere = 0x1Cu;      // centre xyz, radius
constexpr u32 kWorldSphere = 0x2Cu;      // centre xyz, radius (+0x38)
constexpr u32 kRenderCallBack = 0x48u;
constexpr u32 kInterpFlags = 0x4Cu;      // bit 0x2 sphere dirty
constexpr u32 kStartMorph = 0x50u;       // s16
constexpr u32 kEndMorph = 0x52u;         // s16
constexpr u32 kRecipTime = 0x58u;
constexpr u32 kPosition = 0x5Cu;
constexpr u32 kRenderStamp = 0x60u;      // u16 (renderFrame of the last pass that tested it)
}  // namespace atomic
namespace geometry {
constexpr u32 kNumMorphTargets = 0x18u;
constexpr u32 kMorphTargets = 0x5Cu;     // array, 0x1C each, bounding sphere at +4
constexpr u32 kMorphStride = 0x1Cu;
}  // namespace geometry
namespace frame {
constexpr u32 kPrivate = 0x03u;          // u8
constexpr u32 kLtm = 0x50u;              // RwMatrix: right +0, flags +0xC, up +0x10, at +0x20, pos +0x30
constexpr u32 kRoot = 0xA0u;
}  // namespace frame

// ---- the game's land objects --------------------------------------------------------------------------------------------
namespace land {
constexpr u32 kSlotStride = 0xC0u;       // 32 block slots at land + 0xC0 i
constexpr u32 kSlotCount = 32u;
constexpr u32 kSlotState = 0x00u;        // 5 = resident
constexpr u32 kSlotLayers = 0x04u;       // + 0xC L: {RpWorld*, _TEXnn set, TTextureChange handle}
constexpr u32 kSlotLayerStride = 0x0Cu;
constexpr u32 kSlotColiWorld = 0xB8u;
constexpr u32 kSlotBlock = 0xBCu;
constexpr u32 kDrawColi = 0x1808u;       // u8: draw the COLI world in every layer (never set by the game)
constexpr u32 kFogActive = 0x1809u;      // u8: TFogSet's "fog on" (area 05)
}  // namespace land
namespace layer_record {
constexpr u32 kSuffix = 0x00u;
constexpr u32 kTaskName = 0x04u;
constexpr u32 kFlags = 0x08u;
constexpr u32 kRenderLevel = 0x0Cu;
constexpr u32 kObjectWorld = 0x10u;
constexpr u32 kTask = 0x14u;
constexpr u32 kStride = 0x18u;
}  // namespace layer_record
namespace texchange {
constexpr u32 kCount = 0x30u;            // TTextureChange
constexpr u32 kClock = 0x34u;
constexpr u32 kEntries = 0x44u;          // 0x14 each {ADB*, material, current texture, frame textures*, current frame}
constexpr u32 kEntryStride = 0x14u;
constexpr u32 kEntryAdb = 0x00u;
constexpr u32 kEntryMaterial = 0x04u;
constexpr u32 kEntryFrames = 0x0Cu;
constexpr u32 kEntryCurrent = 0x10u;
constexpr u32 kAdbPeriod = 0x00u;        // ADB (swapped to native order at load by 0x8004FEE0)
constexpr u32 kAdbKeyCount = 0x48u;
constexpr u32 kAdbKeys = 0x4Cu;          // {u32 start frame, u32 frame number}
}  // namespace texchange
namespace task {
constexpr u32 kLayer = 0x30u;            // LandDispManager: layer index; CameraRender: level flags
}  // namespace task
namespace lightmgr {
constexpr u32 kWorld = 0x45Cu;           // light manager's own world (CameraRender 0x801D04D4)
}  // namespace lightmgr

// ---- guest functions this piece calls (its seams), by entry -----------------------------------------------------------
namespace fn {
constexpr u32 kFrameSyncHierarchyLTM = 0x8048C628u;  // RwFrameGetLTM's sync of a dirty root
constexpr u32 kRwError = 0x8047EC78u;                // _rwerror(code, ...) (variadic)
constexpr u32 kRwErrorSet = 0x8047EBD4u;
constexpr u32 kFrameUpdateObjects = 0x8048827Cu;
constexpr u32 kRpWorldAddCamera = 0x80463180u;
constexpr u32 kRpWorldRemoveCamera = 0x804631D4u;
constexpr u32 kRwCameraBeginUpdate = 0x8048652Cu;
constexpr u32 kRwCameraEndUpdate = 0x80486504u;
constexpr u32 kRpWorldRender = 0x80460FACu;
constexpr u32 kSectorRenderAtomics = 0x804603E0u;
constexpr u32 kLayerStates = 0x80046D80u;
constexpr u32 kLandDrawLayer = 0x800471BCu;
constexpr u32 kLandManagerGet = 0x8003A868u;         // area 03
constexpr u32 kBlockInMask = 0x8003AA58u;            // area 03 (bm, block, mode)
constexpr u32 kCameraManagerGet = 0x8000DCC0u;
constexpr u32 kLightManagerGet = 0x800289B0u;
constexpr u32 kLightManagerAttachWorld = 0x80047E24u;
constexpr u32 kGcnSetAlphaCompare = 0x80498F74u;
constexpr u32 kGcnSetZCompLoc = 0x804987C8u;
constexpr u32 kMatFXGetEffects = 0x804A3334u;
constexpr u32 kMatFXGetEnvCoefficient = 0x804A39F8u;
constexpr u32 kMatFXSetEnvCoefficient = 0x804A38D8u;
constexpr u32 kRpClumpForAllAtomics = 0x80457CA4u;
constexpr u32 kRpGeometryForAllMaterials = 0x8045A138u;
constexpr u32 kMaterialEnvMapScale = 0x800390A0u;
constexpr u32 kAtomicEnvMapScale = 0x80039058u;
constexpr u32 kRpMaterialSetTexture = 0x8045C2C0u;
constexpr u32 kCameraRenderStates = 0x801D0554u;
}  // namespace fn

}  // namespace landdisp::layout
