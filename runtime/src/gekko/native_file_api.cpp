// The game's native file system (the DVD SDK is removed). Contract: include/gekko/native_file_api.h,
// docs/distance-streaming/asyncio/README.md ("DVD SDK removal").

#include "gekko/native_file_api.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

#include "gekko/asset_trace.h"
#include "gekko/cpu.h"
#include "gekko/guest_memory.h"
#include "gekko/native_assets.h"
#include "gekko/profiling.h"
#include "gekko/recomp.h"

namespace gekko {

namespace {

// ---- the entry points the generator routes here (extract/native-owners.txt)
//
// Each is the start of the SDK function the game, RenderWare, CRI, the OS or
// a data word still names; nothing below them survives in the image.
constexpr u32 kGetDriveConfig = 0x80371768u;   // __OSGetDIConfig (EXI's devkit test)
constexpr u32 kOpen = 0x8037AAA0u;             // DVDOpen
constexpr u32 kClose = 0x8037AB68u;            // DVDClose
constexpr u32 kReadAsync = 0x8037AF04u;        // DVDReadAsyncPrio
constexpr u32 kReadSync = 0x8037AFF4u;         // DVDReadPrio
constexpr u32 kTransferred = 0x8037B294u;      // DVDGetTransferredSize
constexpr u32 kNoOpCallback = 0x8037B300u;     // the SDK's default no-op callback (a data word names it)
constexpr u32 kInit = 0x8037B304u;             // DVDInit
constexpr u32 kReadAbs = 0x8037CF40u;          // DVDReadAbsAsyncPrio
constexpr u32 kReadDiskId = 0x8037D0ECu;       // DVDReadDiskID
constexpr u32 kCancelStream = 0x8037D1C0u;     // DVDCancelStreamAsync (console reboot only)
constexpr u32 kInquiry = 0x8037D27Cu;          // DVDInquiryAsync
constexpr u32 kBlockStatus = 0x8037D390u;      // DVDGetCommandBlockStatus
constexpr u32 kDriveStatus = 0x8037D3DCu;      // DVDGetDriveStatus
constexpr u32 kAutoInvalidation = 0x8037D488u; // DVDSetAutoInvalidation
constexpr u32 kResume = 0x8037D498u;           // DVDResume
constexpr u32 kCancelAsync = 0x8037D4E8u;      // DVDCancelAsync
constexpr u32 kCancel = 0x8037D764u;           // DVDCancel
constexpr u32 kDiskId = 0x8037D834u;           // DVDGetCurrentDiskID
constexpr u32 kCheckDisk = 0x8037D83Cu;        // DVDCheckDisk
constexpr u32 kPrepareReset = 0x8037D934u;     // __DVDPrepareResetAsync (console reboot only)
constexpr u32 kTestAlarm = 0x8037DA50u;        // __DVDTestAlarm
constexpr u32 kAutoFatal = 0x8037DF9Cu;        // DVDSetAutoFatalMessaging

constexpr u32 kCallbackReturn = 0x8037CF44u;  // the SDK callbacks' return entry (inside DVDReadAbsAsyncPrio's row)

const NativeFileApi::Address kAddresses[] = {
    {kGetDriveConfig, "__OSGetDIConfig", false},
    {kOpen, "DVDOpen", false},
    {kClose, "DVDClose", false},
    {kReadAsync, "DVDReadAsyncPrio", false},
    {kReadSync, "DVDReadPrio", false},
    {kTransferred, "DVDGetTransferredSize", false},
    {kNoOpCallback, "DVD default no-op callback", false},
    {kInit, "DVDInit", false},
    {kReadAbs, "DVDReadAbsAsyncPrio", false},
    {kReadDiskId, "DVDReadDiskID", false},
    {kCancelStream, "DVDCancelStreamAsync", false},
    {kInquiry, "DVDInquiryAsync", false},
    {kBlockStatus, "DVDGetCommandBlockStatus", false},
    {kDriveStatus, "DVDGetDriveStatus", false},
    {kAutoInvalidation, "DVDSetAutoInvalidation", false},
    {kResume, "DVDResume", false},
    {kCancelAsync, "DVDCancelAsync", false},
    {kCancel, "DVDCancel", false},
    {kDiskId, "DVDGetCurrentDiskID", false},
    {kCheckDisk, "DVDCheckDisk", false},
    {kPrepareReset, "__DVDPrepareResetAsync", false},
    {kTestAlarm, "__DVDTestAlarm", false},
    {kAutoFatal, "DVDSetAutoFatalMessaging", false},
    {kCallbackReturn, "file API callback return", true},
};

// A guest span that is one contiguous run of the game's mapped memory (a
// zero-length span still needs its first byte mapped).
bool ram_span(GuestMemory& memory, u32 address, u32 size) {
    if (address == 0u) return false;
    return memory.mapped(GcAddr(address), size == 0u ? 1u : size);
}

}  // namespace

const NativeFileApi::Address* NativeFileApi::addresses(std::size_t& count) noexcept {
    count = sizeof(kAddresses) / sizeof(kAddresses[0]);
    return kAddresses;
}

void NativeFileApi::count_read_time(u64 ns) noexcept {
    stats_.read_ns += ns;
    if (ns > stats_.read_ns_max) stats_.read_ns_max = ns;
}

bool NativeFileApi::copy_asset(u32 token, u32 address, u32 length, std::string& resolved, u64& relative) {
    // A zero-length read delivers nothing and succeeds: the SDK's own bounds check admits it (offset <= length,
    // end < length + 32) and the drive completes it. (Until 2026-10-29 it reached GuestMemory::write_in_place,
    // which resolves no span of size 0, and completed FATAL - a defect no recorded tape had reached.)
    if (length == 0u) {
        resolved.clear();
        relative = 0u;
        return true;
    }
    bool ok = false;
    assets::AssetSystem::Located located;
    switch (assets_.locate(token, length, located)) {
        case assets::AssetSystem::ReadStatus::Ok: {
            u64 got = 0u;
            memory_.write_in_place(address, length, [&](u8* destination) {
                ok = assets_.copy(located, destination, got);
            });
            break;
        }
        case assets::AssetSystem::ReadStatus::Unmapped:
            ++stats_.reads_unmapped;
            break;
        case assets::AssetSystem::ReadStatus::OutOfRange:
            ++stats_.reads_out_of_range;
            break;
        case assets::AssetSystem::ReadStatus::Failed:
            break;
    }
    resolved = assets_.last_path();
    relative = assets_.last_offset();
    if (ok && read_observer_) read_observer_(located.id, resolved, relative, address, length);
    return ok;
}

bool NativeFileApi::device_read(Cpu& c, u32 token, u32 address, u32 length) {
    GEKKO_PROFILE_ZONE("file/device-read");
    const auto started = std::chrono::steady_clock::now();
    ++stats_.reads;
    if (!ram_span(memory_, address, length)) {
        ++stats_.reads_refused;
        return false;
    }
    std::string resolved;
    u64 relative = 0;
    const bool ok = copy_asset(token, address, length, resolved, relative);
    if (!ok) {
        ++stats_.reads_failed;
    } else {
        stats_.read_bytes += length;
    }
    if (AssetTracer* tracer = AssetTracer::active()) {
        tracer->file_read(c.pc & ~3u, c.lr & ~3u, AssetTracer::call_chain_of(&c), token, length, address,
                          resolved, relative, ok ? memory_.peek_pointer(address, length) : nullptr, ok);
    }
    if (NativeAssetManager* manager = NativeAssetManager::active(); ok && length != 0u && manager != nullptr) {
        manager->notify_file(resolved);
    }
    count_read_time(static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - started)
                                         .count()));
    return ok;
}

void NativeFileApi::install() {
    // The DVD SDK is removed (docs/distance-streaming/asyncio/README.md, "DVD SDK removal"). Its 23 entry points and the
    // callback-return entry stay in extract/native-owners.txt only so that the generator emits a thunk instead of the
    // SDK's body; each thunk is a refusing owner. No translated code in the image calls one (the census), so entering
    // one is a defect: the run stops and names the entry and its caller. No drive, queue, FST, command block, DVDFileInfo
    // or callback is modelled. Every former caller reads through device_read() (RtGCNFS, CRI's file device, the
    // directory scan, TBGRead, the sync loads).
    Cpu& cpu = cpu_;
    std::size_t count = 0;
    const Address* entries = addresses(count);
    for (std::size_t i = 0; i < count; ++i) {
        const Address entry = entries[i];
        cpu.install_hle(
            entry.address,
            [this, entry](Cpu& c) {
                ++stats_.removed_entries;
                char where[96];
                std::snprintf(where, sizeof(where), " entered from LR 0x%08X: the DVD SDK is removed", c.lr);
                c.request_stop(StopReason::ExecutionFault, std::string("file API ") + entry.name + where);
                return true;
            },
            std::string("DVD SDK removed: ") + entry.name);
    }
}

}  // namespace gekko
