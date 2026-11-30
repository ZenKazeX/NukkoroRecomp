// io-callers: the game-side file users rewritten natively. Contract: include/gekko/io_callers.h,
// docs/io/io-callers/README.md (design, the publication rule, proofs) and INVENTORY.md.
//
// Every owner below is the original function's work written in C++ from its instructions (the addresses in the
// comments are the original's), operating on the guest's own register file so that every frame word, every guest
// call's r1 / LR / non-volatile registers and every record field is the original's. io_callers_tests runs each one
// against the ORIGINAL words in the reference interpreter.

#include "gekko/io_callers.h"

#include <cstdio>
#include <string>

#include "gekko/asset_mount.h"
#include "gekko/cpu.h"
#include "gekko/ds_asyncio.h"
#include "gekko/native_rtgcnfs.h"
#include "gekko/recomp.h"

namespace gekko::io_callers {

namespace {

// ---- the owners' addresses
constexpr u32 kFsFileExists = 0x8047A840u;   // _rtFSFileExists(fs, name)
constexpr u32 kIsEof = 0x8047A898u;          // the RtFS generic isEOF (slot fs+0x44)
constexpr u32 kFOpenOnFs = 0x8047AE1Cu;      // _rtFSManagerFOpenOnFS(fs, name, access, cb, data)
constexpr u32 kFsManagerFOpen = 0x8047AFA0u; // RtFSManagerFOpen(name, access, cb, data)
constexpr u32 kFsFromFileName = 0x8047B094u; // RtFSManagerGetFileSystemFromFileName(name)
constexpr u32 kRwFopen = 0x8047B1C8u;
constexpr u32 kRwFclose = 0x8047B3D8u;
constexpr u32 kRwFread = 0x8047B430u;
constexpr u32 kRwFreadAfterRead = 0x8047B460u;  // entry: the read slot returned (RwFread's bctrl return)
constexpr u32 kRwFwrite = 0x8047B478u;
constexpr u32 kRwFseek = 0x8047B4C0u;
constexpr u32 kRwFgets = 0x8047B568u;
constexpr u32 kRwFgetsAfterRead = 0x8047B5ACu;  // entry: the read slot returned (RwFgets's bctrl return)
constexpr u32 kRwFeof = 0x8047B6A0u;
constexpr u32 kRwFexist = 0x8047B6CCu;
constexpr u32 kGcnWrite = 0x8047C0A0u;
constexpr u32 kGcnSetPosition = 0x8047C0B0u;
constexpr u32 kGcnGetStatus = 0x8047C3FCu;
constexpr u32 kGcnFileExists = 0x8047C43Cu;
constexpr u32 kBgRequest = 0x8004506Cu;      // TBGReadManager request(manager, request, list)
constexpr u32 kBgEnqueue = 0x80045520u;      // its enqueue(request, list)
constexpr u32 kFileTaskUpdate = 0x8004580Cu; // TFileControlAsycManager::update (the completion Task)
constexpr u32 kFileTaskAfterCallback = 0x80045868u;  // entry: the requester's callback returned

const Address kAddresses[] = {
    {kBgRequest, "TBGReadManager request", false},
    {kBgEnqueue, "TBGReadManager enqueue", false},
    {kFileTaskUpdate, "TFileControlAsycManager::update", false},
    {kFileTaskAfterCallback, "TFileControlAsycManager::update: the requester's callback returned", true},
    {kFsFileExists, "_rtFSFileExists", false},
    {kIsEof, "RtFS isEOF", false},
    {kFOpenOnFs, "_rtFSManagerFOpenOnFS", false},
    {kFsManagerFOpen, "RtFSManagerFOpen", false},
    {kFsFromFileName, "RtFSManagerGetFileSystemFromFileName", false},
    {kRwFopen, "RwFopen", false},
    {kRwFclose, "RwFclose", false},
    {kRwFread, "RwFread", false},
    {kRwFreadAfterRead, "RwFread: the read slot returned", true},
    {kRwFwrite, "RwFwrite", false},
    {kRwFseek, "RwFseek", false},
    {kRwFgets, "RwFgets", false},
    {kRwFgetsAfterRead, "RwFgets: the read slot returned", true},
    {kRwFeof, "RwFeof", false},
    {kRwFexist, "RwFexist", false},
    {kGcnWrite, "RtGCNFS write", false},
    {kGcnSetPosition, "RtGCNFS setPosition", false},
    {kGcnGetStatus, "RtGCNFS getStatus", false},
    {kGcnFileExists, "RtGCNFS fExists", false},
};

// ---- what they call
constexpr u32 kDisableInterrupts = 0x8037611Cu;  // OSDisableInterrupts
constexpr u32 kEnableInterrupts = 0x80376130u;   // OSEnableInterrupts
constexpr u32 kMemmove = 0x800054F4u;            // memmove
constexpr u32 kRwMalloc = 0x80049BB8u;           // RwMalloc(size, hint)
constexpr u32 kGcnSync = 0x8047C1A4u;            // RtGCNFS sync (a native owner)
constexpr u32 kManager = 0x805E3B00u;            // the RtFS manager (0x8047B014 returns it)
constexpr u32 kReadLists = 0x805742A0u;          // TBGReadManager's three request lists
constexpr u32 kEngineOffset = 0x615Cu, eStrcmp = 0xF0u, eStrlen = 0xF4u;  // RwEngineInstance (0x615C(r13)) slots
constexpr u32 kDefaultFsOffset = 0x60F0u;        // the default file system (r13)
constexpr u32 kModePlus = 0x2A28u, kModeB = 0x2A2Cu, kModeR = 0x2A30u, kModeW = 0x2A34u, kModeA = 0x2A38u;  // (r13)
// RtFS manager fields, RtFileSystem slots and RtFile fields (docs/RTGCNFS_SPEC.md section 3).
constexpr u32 mHead = 0x0u, mCount = 0x8u, mError = 0x10u, mErrorCallback = 0x14u;
constexpr u32 sMaxFiles = 0x04u, sDefaultAsync = 0x10u, sGetObject = 0x14u, sDevice = 0x0Cu;
constexpr u32 sOpen = 0x28u, sClose = 0x2Cu, sRead = 0x30u, sWrite = 0x34u, sSetPosition = 0x38u, sIsEof = 0x44u;
constexpr u32 sFileExists = 0x4Cu;
constexpr u32 fLengthHi = 0x00u, fLengthLo = 0x04u, fPositionHi = 0x08u, fPositionLo = 0x0Cu, fAsync = 0x18u;
constexpr u32 fPriority = 0x1Cu, fStatus = 0x20u, fError = 0x24u, fOp = 0x28u, fOpCallback = 0x30u, fOpData = 0x34u;
constexpr u32 fFileSystem = 0x38u, fCacheValid = 0x80u, fCacheOffset = 0x84u, fCacheSize = 0x88u;

// Return sites (each the original's `bl` / `bctrl` return address, handed to the callee as its LR; never entered).
constexpr u32 kFopenStrlenSite = 0x8047B2CCu;    // liveness-roots: value-only
constexpr u32 kFopenStrcmpSite = 0x8047B328u;    // liveness-roots: value-only
constexpr u32 kFopenErrorSite = 0x8047B394u;     // liveness-roots: value-only
constexpr u32 kFopenOnFsSite = 0x8047B3B8u;      // liveness-roots: value-only
constexpr u32 kOnFsDisableSite = 0x8047AE50u;    // liveness-roots: value-only
constexpr u32 kOnFsObjectSite = 0x8047AE6Cu;     // liveness-roots: value-only
constexpr u32 kOnFsEnableSite = 0x8047AE9Cu;     // liveness-roots: value-only
constexpr u32 kOnFsFullSite = 0x8047AED0u;       // liveness-roots: value-only
constexpr u32 kOnFsOpenSite = 0x8047AF38u;       // liveness-roots: value-only
constexpr u32 kOnFsNullSite = 0x8047AF84u;       // liveness-roots: value-only
constexpr u32 kFOpenFsSite = 0x8047AFD0u;        // liveness-roots: value-only
constexpr u32 kFOpenOnFsSite = 0x8047AFECu;      // liveness-roots: value-only
constexpr u32 kFromNameStrlenSite = 0x8047B0D0u; // liveness-roots: value-only
constexpr u32 kFromNameStrcmpSite = 0x8047B12Cu; // liveness-roots: value-only
constexpr u32 kFromNameErrorSite = 0x8047B19Cu;  // liveness-roots: value-only
constexpr u32 kCloseDisableSite = 0x8047B3F8u;   // liveness-roots: value-only
constexpr u32 kCloseSlotSite = 0x8047B410u;      // liveness-roots: value-only
constexpr u32 kCloseEnableSite = 0x8047B414u;    // liveness-roots: value-only
constexpr u32 kWriteSlotSite = 0x8047B4A8u;      // liveness-roots: value-only
constexpr u32 kSeekBeginSite = 0x8047B548u;      // liveness-roots: value-only
constexpr u32 kSeekCurrentSite = 0x8047B520u;    // liveness-roots: value-only
constexpr u32 kSeekEndSite = 0x8047B534u;        // liveness-roots: value-only
constexpr u32 kGetsSeekSite = 0x8047B61Cu;       // liveness-roots: value-only
constexpr u32 kGetsMemmoveSite = 0x8047B658u;    // liveness-roots: value-only
constexpr u32 kEofSlotSite = 0x8047B6BCu;        // liveness-roots: value-only
constexpr u32 kExistStrlenSite = 0x8047B708u;    // liveness-roots: value-only
constexpr u32 kExistStrcmpSite = 0x8047B764u;    // liveness-roots: value-only
constexpr u32 kExistErrorSite = 0x8047B7D0u;     // liveness-roots: value-only
constexpr u32 kExistSlotSite = 0x8047B7F8u;      // liveness-roots: value-only
constexpr u32 kFileExistsOnFsSite = 0x8047A864u; // liveness-roots: value-only
constexpr u32 kFileExistsCloseSite = 0x8047A878u;// liveness-roots: value-only
constexpr u32 kGetStatusSyncSite = 0x8047C424u;  // liveness-roots: value-only
constexpr u32 kGcnExistsSite = 0x8047C44Cu;      // liveness-roots: value-only
constexpr u32 kRequestFilterSite = 0x80045094u;  // liveness-roots: value-only
constexpr u32 kRequestEnqueueSite = 0x800450A8u; // liveness-roots: value-only
constexpr u32 kEnqueueAllocSite = 0x80045544u;   // liveness-roots: value-only
constexpr u32 kTaskCloseSite = 0x80045850u;      // liveness-roots: value-only

void stop(Cpu& c, const std::string& why) {
    c.request_stop(StopReason::ExecutionFault, "io-callers: " + why);
}
std::string hex(u32 v) {
    char b[16];
    std::snprintf(b, sizeof(b), "0x%08X", v);
    return b;
}
s32 s(u32 v) noexcept { return static_cast<s32>(v); }

// stwu r1, -size(r1); mflr r0; stw r0, size + 4(r1).
u32 enter(Cpu& c, u32 size) {
    const u32 sp = c.gpr[1], frame = sp - size;
    c.mem_write32(frame, sp);
    c.gpr[0] = c.lr;
    c.mem_write32(sp + 4u, c.lr);
    c.gpr[1] = frame;
    return frame;
}
// lwz r0, size + 4(r1); mtlr r0; addi r1, r1, size.
void leave(Cpu& c, u32 size) {
    const u32 frame = c.gpr[1];
    c.gpr[0] = c.mem_read32(frame + size + 4u);
    c.lr = c.gpr[0];
    c.gpr[1] = frame + size;
}
// _savegpr_N / _restgpr_N (0x803A1EE0.. / 0x803A1F2C..) with r11 = the frame's top: rN at r11 - (32 - N) * 4.
void save_from(Cpu& c, u32 top, u32 first) {
    c.gpr[11] = top;
    for (u32 r = first; r <= 31u; ++r) c.mem_write32(top - (32u - r) * 4u, c.gpr[r]);
}
void restore_from(Cpu& c, u32 top, u32 first) {
    c.gpr[11] = top;
    for (u32 r = first; r <= 31u; ++r) c.gpr[r] = c.mem_read32(top - (32u - r) * 4u);
}

// A `bl` / `bctrl` that must return: the callee entered with LR = `site` and the registers as they are.
bool call(Cpu& c, u32 site, u32 function) {
    const u32 sp = c.gpr[1];
    recomp::call_indirect(c, function, site);
    if (c.exiting()) c.finish_transfers();
    if (c.exiting() || c.pc != site || c.gpr[1] != sp) {
        if (!c.stopped()) stop(c, "a guest call (" + hex(function) + " from " + hex(site) + ") did not return");
        return false;
    }
    return true;
}
// A call that may hand the CPU to another guest thread (the read slot's yields, the requester's callback). Returned:
// the callee is back at `site`; Left: it left to the dispatcher, which resumes it and later enters the continuation
// owner at `site`; Stopped.
enum class Flow { Returned, Left, Stopped };
Flow call_continuable(Cpu& c, u32 site, u32 function) {
    const u32 sp = c.gpr[1];
    recomp::call_indirect(c, function, site);
    if (c.exiting()) c.finish_transfers();
    if (c.stopped()) return Flow::Stopped;
    if (!c.exiting() && c.pc == site && c.gpr[1] == sp) return Flow::Returned;
    if (c.exiting()) return Flow::Left;
    stop(c, "a guest call (" + hex(function) + " from " + hex(site) + ") returned elsewhere");
    return Flow::Stopped;
}
// One of this file's own owners called as the original's `bl` (LR = `site`); its body restores r1 and LR.
template <class Body>
bool call_own(Cpu& c, u32 site, Body body) {
    const u32 sp = c.gpr[1];
    c.lr = site;
    if (!body(c)) return false;
    if (c.gpr[1] != sp || c.lr != site) {
        stop(c, "an inline owner call from " + hex(site) + " did not return");
        return false;
    }
    return true;
}

// The leaves computed in C++ (each writes nothing but its outputs, as its words show).
// strstr 0x803AD710: non-zero when `needle` occurs in `text` (an empty needle matches).
bool strstr_found(Cpu& c, u32 text, u32 needle) {
    if (needle == 0u) return true;  // beqlr with r3 = text (non-zero for every caller here)
    if (c.mem_read8(needle) == 0u) return true;
    for (u32 at = text;; ++at) {
        if (c.mem_read8(at) == 0u) return false;
        u32 k = 0u;
        for (;; ++k) {
            const u8 n = c.mem_read8(needle + k);
            if (n == 0u) return true;
            if (c.mem_read8(at + k) != n) break;
        }
    }
}
// strncpy 0x803ADB0C(to, from, n): n bytes, the source's NUL and zeros after it.
void strncpy_guest(Cpu& c, u32 to, u32 from, u32 n) {
    bool ended = false;
    for (u32 i = 0u; i < n; ++i) {
        u8 b = 0u;
        if (!ended) {
            b = c.mem_read8(from + i);
            ended = b == 0u;
        }
        c.mem_write8(to + i, b);
    }
}
// strcpy 0x803ADB50 (its word loop stores exactly the string and its NUL).
void strcpy_guest(Cpu& c, u32 to, u32 from) {
    for (u32 i = 0u;; ++i) {
        const u8 b = c.mem_read8(from + i);
        c.mem_write8(to + i, b);
        if (b == 0u) return;
    }
}

// The manager's error callback (+0x14; RtFSManagerOpen clears it and nothing sets it in this game): `mr r3, mgr;
// lwz r12, 0x14(r3); cmplwi; beq; li r3, code; bctrl`.
bool manager_error(Cpu& c, u32 site, u32 code) {
    c.gpr[3] = kManager;
    c.gpr[12] = c.mem_read32(kManager + mErrorCallback);
    if (c.gpr[12] == 0u) return true;
    c.gpr[3] = code;
    return call(c, site, c.gpr[12]);
}

// The device lookup RwFopen, GetFileSystemFromFileName and RwFexist each inline: for i < engine strlen(name), at the
// first ':' whose prefix (':' included, copied into the frame's buffer +8) equals a registered file system's device
// name (engine strcmp), that file system. Registers as the function allocates them.
struct Scan {
    u32 name, length, cursor, slot, index, fs;  // register numbers
    u32 strlen_site, strcmp_site;
};
// 1 found (r[fs] = it), 0 not, -1 stopped. Entered after the manager's count was found non-zero.
int device_scan(Cpu& c, u32 frame, const Scan& g) {
    u32* r = c.gpr;
    const u32 engine = c.mem_read32(r[13] + kEngineOffset);
    r[4] = engine;
    r[3] = r[g.name];
    r[12] = c.mem_read32(engine + eStrlen);
    if (!call(c, g.strlen_site, r[12])) return -1;
    r[g.length] = r[3];
    r[g.cursor] = r[g.name];
    r[g.slot] = frame + 8u;
    r[g.index] = 0u;
    for (; r[g.index] < r[g.length]; ++r[g.slot], ++r[g.index], ++r[g.cursor]) {
        r[0] = c.mem_read8(r[g.cursor]);
        if (r[0] != static_cast<u32>(':')) continue;
        r[4] = r[g.name];
        r[3] = frame + 8u;
        r[5] = r[g.index] + 1u;
        strncpy_guest(c, frame + 8u, r[g.name], r[5]);
        r[0] = 0u;
        c.mem_write8(r[g.slot] + 1u, 0u);
        for (r[g.fs] = c.mem_read32(kManager + mHead); r[g.fs] != 0u; r[g.fs] = c.mem_read32(r[g.fs])) {
            const u32 e = c.mem_read32(r[13] + kEngineOffset);
            r[5] = e;
            r[3] = frame + 8u;
            r[4] = c.mem_read32(r[g.fs] + sDevice);
            r[12] = c.mem_read32(e + eStrcmp);
            if (!call(c, g.strcmp_site, r[12])) return -1;
            if (r[3] == 0u) return 1;
        }
        r[g.fs] = 0u;
    }
    return 0;
}

}  // namespace

const Address* addresses(std::size_t& count) noexcept {
    count = sizeof(kAddresses) / sizeof(kAddresses[0]);
    return kAddresses;
}

// ---- the RtFS manager --------------------------------------------------------------------------------------------

// 0x8047AE1C _rtFSManagerFOpenOnFS(fs, name, access, cb, data): frame 0x30, r25..r31 at +0x14 (_savegpr_25).
bool serve_fopen_on_fs(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x30u);
    save_from(c, frame + 0x30u, 25u);
    r[25] = r[3];
    r[26] = r[4];
    r[27] = r[5];
    r[28] = r[6];
    r[29] = r[7];
    r[31] = 0u;
    if (r[25] == 0u) {
        if (!manager_error(c, kOnFsNullSite, 4u)) return false;
        r[3] = 0u;
    } else {
        if (!call(c, kOnFsDisableSite, kDisableInterrupts)) return false;
        for (r[30] = 0u; s(r[30]) < s(c.mem_read32(r[25] + sMaxFiles)); ++r[30]) {
            r[12] = c.mem_read32(r[25] + sGetObject);
            r[3] = r[25];
            r[4] = r[30];
            if (!call(c, kOnFsObjectSite, r[12])) return false;
            r[0] = c.mem_read32(r[3] + fStatus);
            if (r[0] == 1u) {
                r[0] = 5u;
                r[31] = r[3];
                c.mem_write32(r[3] + fStatus, 5u);
                break;
            }
        }
        if (!call(c, kOnFsEnableSite, kEnableInterrupts)) return false;
        if (r[31] == 0u) {
            r[31] = 8u;
            c.mem_write32(kManager + mError, 8u);  // via the manager getter 0x8047B014 (a leaf)
            if (!manager_error(c, kOnFsFullSite, 8u)) return false;
            r[3] = 0u;
        } else {
            if ((r[27] & 0x10u) != 0u || c.mem_read32(r[31] + fAsync) != 0u) {
                c.mem_write32(r[31] + fOp, 2u);
                c.mem_write32(r[31] + fOpCallback, r[28]);
                c.mem_write32(r[31] + fOpData, r[29]);
            }
            if (c.mem_read32(r[25] + sDefaultAsync) != 0u) {
                r[27] |= 0x10u;
                c.mem_write32(r[31] + fOp, 2u);
                c.mem_write32(r[31] + fOpCallback, r[28]);
                c.mem_write32(r[31] + fOpData, r[29]);
            }
            r[12] = c.mem_read32(r[25] + sOpen);
            r[3] = r[25];
            r[4] = r[31];
            r[5] = r[26];
            r[6] = r[27];
            if (!call(c, kOnFsOpenSite, r[12])) return false;
            if (r[3] != 1u) {
                c.mem_write32(r[31] + fStatus, 1u);
                r[31] = 0u;
            }
            if (r[31] != 0u) c.mem_write32(r[31] + fPriority, 2u);
            r[3] = r[31];
        }
    }
    restore_from(c, frame + 0x30u, 25u);
    leave(c, 0x30u);
    return true;
}

// 0x8047B094 RtFSManagerGetFileSystemFromFileName(name): frame 0x90, r26..r31 at +0x78 (_savegpr_26).
bool serve_fs_from_file_name(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x90u);
    save_from(c, frame + 0x90u, 26u);
    r[26] = r[3];
    bool error = c.mem_read32(kManager + mCount) == 0u;
    if (!error) {
        const int found = device_scan(c, frame, {26u, 30u, 31u, 28u, 27u, 29u, kFromNameStrlenSite, kFromNameStrcmpSite});
        if (found < 0) return false;
        if (found > 0) {
            r[3] = r[29];
        } else {
            r[3] = c.mem_read32(r[13] + kDefaultFsOffset);
            error = r[3] == 0u;
        }
    }
    if (error) {
        if (!manager_error(c, kFromNameErrorSite, 6u)) return false;
        r[3] = 0u;
    }
    restore_from(c, frame + 0x90u, 26u);
    leave(c, 0x90u);
    return true;
}

// 0x8047AFA0 RtFSManagerFOpen(name, access, cb, data): frame 0x20, r28..r31 at +0x10.
bool serve_fsmanager_fopen(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x20u);
    c.mem_write32(frame + 0x1Cu, r[31]);
    r[31] = r[6];
    c.mem_write32(frame + 0x18u, r[30]);
    r[30] = r[5];
    c.mem_write32(frame + 0x14u, r[29]);
    r[29] = r[4];
    c.mem_write32(frame + 0x10u, r[28]);
    r[28] = r[3];
    if (!call_own(c, kFOpenFsSite, serve_fs_from_file_name)) return false;
    if (r[3] != 0u) {
        r[4] = r[28];
        r[5] = r[29];
        r[6] = r[30];
        r[7] = r[31];
        if (!call_own(c, kFOpenOnFsSite, serve_fopen_on_fs)) return false;
    } else {
        r[3] = 0u;
    }
    r[0] = c.mem_read32(frame + 0x24u);
    r[31] = c.mem_read32(frame + 0x1Cu);
    r[30] = c.mem_read32(frame + 0x18u);
    r[29] = c.mem_read32(frame + 0x14u);
    r[28] = c.mem_read32(frame + 0x10u);
    c.lr = r[0];
    r[1] = frame + 0x20u;
    return true;
}

// 0x8047A840 _rtFSFileExists(fs, name): frame 0x10, r31 at +0xC.
bool serve_fs_file_exists(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x10u);
    r[5] = 1u;
    r[6] = 0u;
    r[7] = 0u;
    c.mem_write32(frame + 0xCu, r[31]);
    r[31] = r[3];
    if (!call_own(c, kFileExistsOnFsSite, serve_fopen_on_fs)) return false;
    if (r[3] != 0u) {
        r[12] = c.mem_read32(r[31] + sClose);
        if (!call(c, kFileExistsCloseSite, r[12])) return false;
        r[3] = 1u;
    } else {
        r[3] = 0u;
    }
    r[0] = c.mem_read32(frame + 0x14u);
    r[31] = c.mem_read32(frame + 0xCu);
    c.lr = r[0];
    r[1] = frame + 0x10u;
    return true;
}

// 0x8047A898 isEOF(file) (slot fs+0x44), a leaf: position == -1 -> 1; else !(position < length) (signed 64-bit).
bool serve_is_eof(Cpu& c) {
    u32* r = c.gpr;
    const u32 file = r[3];
    const u32 hi = c.mem_read32(file + fPositionHi), lo = c.mem_read32(file + fPositionLo);
    if (hi == 0xFFFFFFFFu && lo == 0xFFFFFFFFu) {
        r[3] = 1u;
        return true;
    }
    const s64 position = static_cast<s64>((static_cast<u64>(hi) << 32) | lo);
    const s64 length = static_cast<s64>((static_cast<u64>(c.mem_read32(file + fLengthHi)) << 32) |
                                        c.mem_read32(file + fLengthLo));
    r[3] = position < length ? 0u : 1u;
    return true;
}

// ---- the RwF* API ------------------------------------------------------------------------------------------------

// 0x8047B1C8 RwFopen(name, mode): frame 0x90, r25..r31 at +0x74 (_savegpr_25), the device-name buffer at +8.
bool serve_rwfopen(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x90u);
    save_from(c, frame + 0x90u, 25u);
    r[27] = r[4];
    r[30] = r[3];
    r[31] = 0u;
    r[25] = 0u;
    r[26] = 0u;
    const auto has = [&](u32 offset) { return strstr_found(c, r[27], r[13] + offset); };
    if (has(kModePlus)) r[25] = 1u;
    if (has(kModeB)) r[26] = 1u;
    if (has(kModeR)) {
        r[31] |= 1u;
        if (r[25] != 0u) r[31] |= 0xAu;
    }
    if (has(kModeW)) {
        r[31] |= 6u;
        if (r[25] != 0u) r[31] |= 1u;
    }
    if (has(kModeA)) {
        r[31] |= 0xAu;
        if (r[25] != 0u) r[31] |= 1u;
        if (r[26] != 0u) r[31] |= 4u;
    }
    bool error = c.mem_read32(kManager + mCount) == 0u;
    if (!error) {
        const int found = device_scan(c, frame, {30u, 28u, 29u, 26u, 27u, 25u, kFopenStrlenSite, kFopenStrcmpSite});
        if (found < 0) return false;
        if (found == 0) {
            r[25] = c.mem_read32(r[13] + kDefaultFsOffset);
            error = r[25] == 0u;
        }
    }
    if (error) {
        if (!manager_error(c, kFopenErrorSite, 6u)) return false;
        r[25] = 0u;
    }
    if (r[25] == 0u) {
        r[3] = 0u;
    } else {
        r[3] = r[25];
        r[4] = r[30];
        r[5] = r[31];
        r[6] = 0u;
        r[7] = 0u;
        if (!call_own(c, kFopenOnFsSite, serve_fopen_on_fs)) return false;
    }
    restore_from(c, frame + 0x90u, 25u);
    leave(c, 0x90u);
    return true;
}

// 0x8047B3D8 RwFclose(file): frame 0x10, r30 at +8, r31 at +0xC; status CLOSED and the close slot with interrupts off.
bool serve_rwfclose(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x10u);
    c.mem_write32(frame + 0xCu, r[31]);
    c.mem_write32(frame + 0x8u, r[30]);
    r[30] = r[3];
    r[31] = c.mem_read32(r[3] + fFileSystem);
    if (!call(c, kCloseDisableSite, kDisableInterrupts)) return false;
    r[0] = 1u;
    r[3] = r[30];
    c.mem_write32(r[30] + fStatus, 1u);
    r[12] = c.mem_read32(r[31] + sClose);
    if (!call(c, kCloseSlotSite, r[12])) return false;
    if (!call(c, kCloseEnableSite, kEnableInterrupts)) return false;
    r[0] = c.mem_read32(frame + 0x14u);
    r[3] = 0u;
    r[31] = c.mem_read32(frame + 0xCu);
    r[30] = c.mem_read32(frame + 0x8u);
    c.lr = r[0];
    r[1] = frame + 0x10u;
    return true;
}

// 0x8047B430 RwFread(buffer, size, count, file): frame 0x10, r31 (size) at +0xC; the read slot with size * count.
bool serve_rwfread(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x10u);
    c.mem_write32(frame + 0xCu, r[31]);
    r[31] = r[4];
    r[4] = r[3];
    r[3] = r[6];
    r[7] = c.mem_read32(r[6] + fFileSystem);
    r[5] = r[31] * r[5];
    r[12] = c.mem_read32(r[7] + sRead);
    switch (call_continuable(c, kRwFreadAfterRead, r[12])) {
        case Flow::Returned:
            return serve_rwfread_after_read(c);
        case Flow::Left:
            return true;
        case Flow::Stopped:
            return false;
    }
    return false;
}
// 0x8047B460: divwu r3, r3, r31 (0 for a size of 0, as the interpreter's divwu), the epilogue.
bool serve_rwfread_after_read(Cpu& c) {
    u32* r = c.gpr;
    r[3] = r[31] != 0u ? r[3] / r[31] : 0u;
    r[0] = c.mem_read32(r[1] + 0x14u);
    r[31] = c.mem_read32(r[1] + 0xCu);
    c.lr = r[0];
    r[1] += 0x10u;
    return true;
}

// 0x8047B478 RwFwrite(buffer, size, count, file): as RwFread through the write slot (RtGCNFS's: error 2, 0 written).
bool serve_rwfwrite(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x10u);
    c.mem_write32(frame + 0xCu, r[31]);
    r[31] = r[4];
    r[4] = r[3];
    r[3] = r[6];
    r[7] = c.mem_read32(r[6] + fFileSystem);
    r[5] = r[31] * r[5];
    r[12] = c.mem_read32(r[7] + sWrite);
    if (!call(c, kWriteSlotSite, r[12])) return false;
    r[3] = r[31] != 0u ? r[3] / r[31] : 0u;
    r[0] = c.mem_read32(frame + 0x14u);
    r[31] = c.mem_read32(frame + 0xCu);
    c.lr = r[0];
    r[1] = frame + 0x10u;
    return true;
}

// 0x8047B4C0 RwFseek(file, offset, origin): frame 0x10; origin 0/1/2 -> setPosition(file, offset, 1/2/3) -> 0, else -1.
bool serve_rwfseek(Cpu& c) {
    u32* r = c.gpr;
    enter(c, 0x10u);
    r[0] = c.mem_read32(r[3] + fAsync);
    r[7] = c.mem_read32(r[3] + fFileSystem);
    if (r[0] != 0u) {
        r[6] = 4u;
        r[0] = 3u;
        c.mem_write32(r[3] + fOp, 4u);
        c.mem_write32(r[3] + fStatus, 3u);
    }
    const s32 origin = s(r[5]);
    u32 method = 0u, site = 0u;
    if (origin == 1) {
        method = 2u;
        site = kSeekCurrentSite;
    } else if (origin == 2) {
        method = 3u;
        site = kSeekEndSite;
    } else if (origin == 0) {
        method = 1u;
        site = kSeekBeginSite;
    }
    if (method == 0u) {
        r[3] = 0xFFFFFFFFu;
    } else {
        r[12] = c.mem_read32(r[7] + sSetPosition);
        r[5] = method;
        if (!call(c, site, r[12])) return false;
        r[3] = 0u;
    }
    leave(c, 0x10u);
    return true;
}

// 0x8047B568 RwFgets(buffer, max, file): frame 0x20, r28..r31 at +0x10; read max - 1 bytes, cut after the first '\n'
// (seeking back over the rest), "\r\n" -> "\n".
bool serve_rwfgets(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x20u);
    c.mem_write32(frame + 0x1Cu, r[31]);
    r[31] = r[5];
    r[5] = r[4] - 1u;
    c.mem_write32(frame + 0x18u, r[30]);
    r[30] = 0u;
    c.mem_write32(frame + 0x14u, r[29]);
    r[29] = r[3];
    r[3] = r[31];
    c.mem_write32(frame + 0x10u, r[28]);
    r[4] = r[29];
    r[6] = c.mem_read32(r[31] + fFileSystem);
    r[12] = c.mem_read32(r[6] + sRead);
    switch (call_continuable(c, kRwFgetsAfterRead, r[12])) {
        case Flow::Returned:
            return serve_rwfgets_after_read(c);
        case Flow::Left:
            return true;
        case Flow::Stopped:
            return false;
    }
    return false;
}
// 0x8047B5AC: the read slot returned (r3 = the bytes read).
bool serve_rwfgets_after_read(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = r[1];
    r[28] = r[3];
    if (r[28] == 0u) {
        r[3] = 0u;
    } else {
        bool done = false;
        while (!done && s(r[28]) > s(r[30])) {
            r[4] = r[29] + r[30];
            r[0] = static_cast<u32>(static_cast<s32>(static_cast<s8>(c.mem_read8(r[4]))));
            if (r[0] == 0x0Au) {
                r[0] = 0u;
                ++r[30];
                c.mem_write8(r[29] + r[30], 0u);
                r[3] = r[31];
                r[30] = r[30] - r[28];
                r[0] = c.mem_read32(r[31] + fAsync);
                r[5] = c.mem_read32(r[31] + fFileSystem);
                if (r[0] != 0u) {
                    r[4] = 4u;
                    r[0] = 3u;
                    c.mem_write32(r[31] + fOp, 4u);
                    c.mem_write32(r[31] + fStatus, 3u);
                }
                r[12] = c.mem_read32(r[5] + sSetPosition);
                r[4] = r[30];
                r[5] = 2u;
                if (!call(c, kGetsSeekSite, r[12])) return false;
                r[3] = r[29];
                done = true;
            } else if (r[0] == 0x0Du) {
                r[0] = r[28] - 1u;
                if (s(r[30]) < s(r[0]) && c.mem_read8(r[4] + 1u) == 0x0Au) {
                    r[0] = 0x0Au;
                    r[5] = r[28] - r[30] - 1u;
                    r[3] = r[4];
                    r[4] = r[4] + 1u;
                    if (!call(c, kGetsMemmoveSite, kMemmove)) return false;
                    --r[28];
                } else {
                    ++r[30];
                }
            } else {
                ++r[30];
            }
        }
        if (!done) {
            r[0] = 0u;
            r[3] = r[29];
            c.mem_write8(r[29] + r[28], 0u);
        }
    }
    r[0] = c.mem_read32(frame + 0x24u);
    r[31] = c.mem_read32(frame + 0x1Cu);
    r[30] = c.mem_read32(frame + 0x18u);
    r[29] = c.mem_read32(frame + 0x14u);
    r[28] = c.mem_read32(frame + 0x10u);
    c.lr = r[0];
    r[1] = frame + 0x20u;
    return true;
}

// 0x8047B6A0 RwFeof(file): frame 0x10; the isEOF slot.
bool serve_rwfeof(Cpu& c) {
    u32* r = c.gpr;
    enter(c, 0x10u);
    r[4] = c.mem_read32(r[3] + fFileSystem);
    r[12] = c.mem_read32(r[4] + sIsEof);
    if (!call(c, kEofSlotSite, r[12])) return false;
    leave(c, 0x10u);
    return true;
}

// 0x8047B6CC RwFexist(name): frame 0x90, r26..r31 at +0x78; the device's file system, then its fExists slot.
bool serve_rwfexist(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x90u);
    save_from(c, frame + 0x90u, 26u);
    r[31] = r[3];
    bool error = c.mem_read32(kManager + mCount) == 0u;
    if (!error) {
        const int found = device_scan(c, frame, {31u, 29u, 30u, 27u, 28u, 26u, kExistStrlenSite, kExistStrcmpSite});
        if (found < 0) return false;
        if (found == 0) {
            r[26] = c.mem_read32(r[13] + kDefaultFsOffset);
            error = r[26] == 0u;
        }
    }
    if (error) {
        if (!manager_error(c, kExistErrorSite, 6u)) return false;
        r[26] = 0u;
    }
    if (r[26] == 0u) {
        r[3] = 0u;
    } else {
        r[12] = c.mem_read32(r[26] + sFileExists);
        r[3] = r[26];
        r[4] = r[31];
        if (!call(c, kExistSlotSite, r[12])) return false;
    }
    restore_from(c, frame + 0x90u, 26u);
    leave(c, 0x90u);
    return true;
}

// ---- RtGCNFS's remaining device functions --------------------------------------------------------------------------

// 0x8047C0A0 write(file, ...) (slot fs+0x34), a leaf: error FILESYSTEM, 0 written.
bool serve_gcn_write(Cpu& c) {
    c.gpr[0] = 2u;
    c.mem_write32(c.gpr[3] + fError, 2u);
    c.gpr[3] = 0u;
    return true;
}

// 0x8047C0B0 setPosition(file, offset, method) (slot fs+0x38), a leaf -> the position in r3:r4.
bool serve_gcn_set_position(Cpu& c) {
    u32* r = c.gpr;
    const u32 file = r[3], offset = r[4], method = r[5];
    r[7] = file;
    const auto position = [&] {
        return static_cast<s64>((static_cast<u64>(c.mem_read32(file + fPositionHi)) << 32) |
                                c.mem_read32(file + fPositionLo));
    };
    const auto set_position = [&](s64 v) {
        c.mem_write32(file + fPositionLo, static_cast<u32>(static_cast<u64>(v)));
        c.mem_write32(file + fPositionHi, static_cast<u32>(static_cast<u64>(v) >> 32));
    };
    const s64 delta = static_cast<s64>(s(offset));
    switch (s(method)) {
        case 1:
            set_position(delta);
            c.mem_write32(file + fCacheValid, 0u);
            c.mem_write32(file + fCacheOffset, 0u);
            break;
        case 2:
            set_position(position() + delta);
            if (c.mem_read32(file + fCacheValid) != 0u) {
                c.mem_write32(file + fCacheOffset, c.mem_read32(file + fCacheOffset) + offset);
                const s32 at = s(c.mem_read32(file + fCacheOffset));
                if (!(at < s(c.mem_read32(file + fCacheSize)) && at >= 0)) {
                    c.mem_write32(file + fCacheValid, 0u);
                    c.mem_write32(file + fCacheOffset, 0u);
                }
            }
            break;
        case 3: {
            const s64 length = static_cast<s64>((static_cast<u64>(c.mem_read32(file + fLengthHi)) << 32) |
                                                c.mem_read32(file + fLengthLo));
            set_position(length + delta);
            c.mem_write32(file + fCacheValid, 0u);
            c.mem_write32(file + fCacheOffset, 0u);
            break;
        }
        default:
            break;
    }
    r[0] = c.mem_read32(file + fAsync) == 0u ? 2u : 3u;
    c.mem_write32(file + fStatus, r[0]);
    r[3] = c.mem_read32(file + fPositionHi);
    r[4] = c.mem_read32(file + fPositionLo);
    return true;
}

// 0x8047C3FC getStatus(file) (slot fs+0x48): frame 0x10, r31 at +0xC; sync unless CLOSED, then the status.
bool serve_gcn_get_status(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x10u);
    c.mem_write32(frame + 0xCu, r[31]);
    r[31] = r[3];
    r[0] = c.mem_read32(r[3] + fStatus);
    if (r[0] != 1u) {
        r[4] = 0u;
        if (!call(c, kGetStatusSyncSite, kGcnSync)) return false;
    }
    r[0] = c.mem_read32(frame + 0x14u);
    r[3] = c.mem_read32(r[31] + fStatus);
    r[31] = c.mem_read32(frame + 0xCu);
    c.lr = r[0];
    r[1] = frame + 0x10u;
    return true;
}

// 0x8047C43C fExists(fs, name) (slot fs+0x4C): frame 0x10; _rtFSFileExists.
bool serve_gcn_file_exists(Cpu& c) {
    enter(c, 0x10u);
    if (!call_own(c, kGcnExistsSite, serve_fs_file_exists)) return false;
    leave(c, 0x10u);
    return true;
}

// ---- TBGRead's admission and queue, and the completion Task ---------------------------------------------------------

// 0x80045520 enqueue(request, list): frame 0x20, r29..r31 at +0x14 (stmw); a 0x60-byte node from RwMalloc(0x60, 2)
// appended to the list, the request's six words copied, the path copied into the node (+0x1C) and named by +4.
bool serve_bg_enqueue(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x20u);
    for (u32 k = 29u; k <= 31u; ++k) c.mem_write32(frame + 0x14u + (k - 29u) * 4u, r[k]);
    r[29] = r[3];
    r[30] = r[4];
    r[3] = 0x60u;
    r[4] = 2u;
    if (!call(c, kEnqueueAllocSite, kRwMalloc)) return false;
    r[31] = r[3];
    if (r[31] == 0u) {
        // The original stores into the node before testing it (README erratum 3): with a null node it would write
        // low memory and link 0 into the list. RwMalloc never fails here; a failure is a stop, not a silent write.
        stop(c, "TBGRead's enqueue: RwMalloc(0x60) returned 0");
        return false;
    }
    c.mem_write32(r[31] + 0x5Cu, r[30]);
    r[4] = 0u;
    r[0] = r[30] << 2;
    r[3] = kReadLists;
    c.mem_write32(r[31], 0u);
    r[4] = c.mem_read32(r[3] + r[0]);
    if (r[4] != 0u) {
        while ((r[0] = c.mem_read32(r[4])) != 0u) r[4] = r[0];
        c.mem_write32(r[4], r[31]);
    } else {
        c.mem_write32(r[3] + r[0], r[31]);
    }
    for (u32 i = 0u; i < 6u; ++i) {
        r[0] = c.mem_read32(r[29] + i * 4u);
        c.mem_write32(r[31] + 4u + i * 4u, r[0]);
    }
    r[3] = r[31] + 0x1Cu;
    r[4] = c.mem_read32(r[29]);
    strcpy_guest(c, r[3], r[4]);
    r[0] = r[31] + 0x1Cu;
    r[3] = 1u;
    c.mem_write32(r[31] + 4u, r[0]);
    c.mem_write32(r[31] + 0x5Cu, r[30]);
    for (u32 k = 29u; k <= 31u; ++k) r[k] = c.mem_read32(frame + 0x14u + (k - 29u) * 4u);
    leave(c, 0x20u);
    return true;
}

// 0x8004506C request(manager, request, list): frame 0x10, r30/r31 at +8 (stmw); the filter (manager +4: the exists gate)
// on the request's path; a name it refuses is dropped with no callback and no state change (r3 = 0).
bool serve_bg_request(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x10u);
    c.mem_write32(frame + 0x8u, r[30]);
    c.mem_write32(frame + 0xCu, r[31]);
    r[30] = r[4];
    r[31] = r[5];
    r[12] = c.mem_read32(r[3] + 4u);
    r[3] = c.mem_read32(r[4]);
    if (!call(c, kRequestFilterSite, r[12])) return false;
    r[0] = r[3] & 0xFFu;
    if (r[0] != 0u) {
        r[3] = r[30];
        r[4] = r[31];
        if (!call_own(c, kRequestEnqueueSite, serve_bg_enqueue)) return false;
    } else {
        r[3] = 0u;
    }
    r[30] = c.mem_read32(frame + 0x8u);
    r[31] = c.mem_read32(frame + 0xCu);
    leave(c, 0x10u);
    return true;
}

// 0x8004580C TFileControlAsycManager::update(task): frame 0x10, r31 at +0xC. Once (flag 0x8000): RwFclose of the file
// (+0x40), the requester's callback (+0x38) with the request (+0x28), +0x40 cleared, done flag 1.
bool serve_file_task_update(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = enter(c, 0x10u);
    c.mem_write32(frame + 0xCu, r[31]);
    r[31] = r[3];
    r[0] = c.mem_read16(r[3] + 4u) & 0x8000u;
    if (r[0] != 0u) {
        if (c.mem_read32(r[31] + 0x44u) != 0u) {
            r[0] = 0u;
            c.mem_write32(r[31] + 0x44u, 0u);
        }
        r[3] = c.mem_read32(r[31] + 0x40u);
        if (r[3] != 0u) {
            if (!call_own(c, kTaskCloseSite, serve_rwfclose)) return false;
            r[12] = c.mem_read32(r[31] + 0x38u);
            if (r[12] != 0u) {
                r[3] = r[31] + 0x28u;
                switch (call_continuable(c, kFileTaskAfterCallback, r[12])) {
                    case Flow::Returned:
                        break;
                    case Flow::Left:
                        return true;
                    case Flow::Stopped:
                        return false;
                }
            }
            return serve_file_task_after_callback(c);
        }
        r[0] = c.mem_read16(r[31] + 4u) | 1u;
        c.mem_write16(r[31] + 4u, static_cast<u16>(r[0]));
    }
    r[0] = c.mem_read32(frame + 0x14u);
    r[31] = c.mem_read32(frame + 0xCu);
    c.lr = r[0];
    r[1] = frame + 0x10u;
    return true;
}
// 0x80045868: +0x40 cleared, done flag 1, the epilogue.
bool serve_file_task_after_callback(Cpu& c) {
    u32* r = c.gpr;
    const u32 frame = r[1];
    r[0] = 0u;
    c.mem_write32(r[31] + 0x40u, 0u);
    r[0] = c.mem_read16(r[31] + 4u) | 1u;
    c.mem_write16(r[31] + 4u, static_cast<u16>(r[0]));
    r[0] = c.mem_read32(frame + 0x14u);
    r[31] = c.mem_read32(frame + 0xCu);
    c.lr = r[0];
    r[1] = frame + 0x10u;
    return true;
}

// ---- the installer ---------------------------------------------------------------------------------------------------

IoCallers::~IoCallers() = default;

void IoCallers::install() {
    using Serve = bool (*)(Cpu&);
    const struct {
        u32 address;
        Serve serve;
    } owners[] = {
        {kBgRequest, serve_bg_request},
        {kBgEnqueue, serve_bg_enqueue},
        {kFileTaskUpdate, serve_file_task_update},
        {kFileTaskAfterCallback, serve_file_task_after_callback},
        {kFsFileExists, serve_fs_file_exists},
        {kIsEof, serve_is_eof},
        {kFOpenOnFs, serve_fopen_on_fs},
        {kFsManagerFOpen, serve_fsmanager_fopen},
        {kFsFromFileName, serve_fs_from_file_name},
        {kRwFopen, serve_rwfopen},
        {kRwFclose, serve_rwfclose},
        {kRwFread, serve_rwfread},
        {kRwFreadAfterRead, serve_rwfread_after_read},
        {kRwFwrite, serve_rwfwrite},
        {kRwFseek, serve_rwfseek},
        {kRwFgets, serve_rwfgets},
        {kRwFgetsAfterRead, serve_rwfgets_after_read},
        {kRwFeof, serve_rwfeof},
        {kRwFexist, serve_rwfexist},
        {kGcnWrite, serve_gcn_write},
        {kGcnSetPosition, serve_gcn_set_position},
        {kGcnGetStatus, serve_gcn_get_status},
        {kGcnFileExists, serve_gcn_file_exists},
    };
    std::size_t count = 0;
    const Address* names = addresses(count);
    for (const auto& o : owners) {
        const char* name = "?";
        for (std::size_t i = 0; i < count; ++i)
            if (names[i].address == o.address) name = names[i].name;
        const Serve serve = o.serve;
        cpu_.install_hle(o.address, [serve](Cpu& c) {
            serve(c);
            return true;  // an owner never declines
        }, std::string("io-callers: ") + name);
    }

    // Real I/O and its publication rule (README section 3).
    port_ = io::make_device_port(assets_, 2u);
    rtgcnfs_.set_open_observer([this](u32 entry, u32 file) {
        io::ReadPort& port = *port_;
        if (auto it = pending_.find(file); it != pending_.end()) port.cancel(it->second);
        pending_[file] = port.submit(assets_.asset_of(entry), io::Priority::Open);
        ++stats_.opens_queued;
    });
    rtgcnfs_.set_transfer_gate([this](u32 file) {
        auto it = pending_.find(file);
        if (it == pending_.end()) return;
        ++stats_.first_copies;
        // The publication point: the first copy out of the file, at the original's point. The host read is complete
        // (Ready) or still finishing beside the copy (InFlight, raised to the front); the copy never waits for it and
        // guest state is the same either way (README section 3).
        if (port_->settle(it->second) == io::ReadPort::Settled::Ready) ++stats_.waited_ready;
        pending_.erase(it);
    });
    rtgcnfs_.set_close_observer([this](u32 file) {
        auto it = pending_.find(file);
        if (it == pending_.end()) return;
        ++stats_.closed_unread;
        port_->cancel(it->second);
        pending_.erase(it);
    });
}

IoCallers::Stats IoCallers::stats() const {
    Stats s = stats_;
    if (port_ != nullptr) s.port = port_->stats();
    return s;
}

}  // namespace gekko::io_callers
