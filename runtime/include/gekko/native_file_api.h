#pragma once

// The game's native file system. The Nintendo DVD SDK is REMOVED (docs/distance-streaming/asyncio/README.md,
// "DVD SDK removal", 2026-11-29): no DVD SDK function executes, translated or emulated - no drive, no command queue,
// no FST, no DVDFileInfo / command block, no DI interrupt, no disc-error state.
//
//     former DVD callers, each through a native owner at its own boundary:
//       RenderWare RtGCNFS (open / read / close / sync / abort)   native_rtgcnfs.h
//       CRI's cvFs device gcCi (Open / ReqRd / ExecServer / ...)  native_cri_file_device.h
//       the game's directory scan 0x80044ED4                       native_directory_scan.h
//       TBGRead's chunked read 0x80045150, its manager 0x800453E0 native_rtgcnfs.h, native_expand_jobs.h
//       the whole-file sync load 0x800450C4, ONE Open             native_one.h (through RtGCNFS)
//        |  device_read(token, address, length)    the one read
//     NativeFileApi
//        |  path -> entry           AssetNamespace (immutable, indexed, 64-bit sizes; files/ plus mod overrides)
//        |  entry -> guest token    AssetAddressSpace: the 32-bit HANDLE the guest keeps in its own records (RtFile
//        |                          +0x70, gcCi handles); host-side it decodes to (asset, 64-bit offset)
//        |  token -> bytes          one copy from a mapped host file (or a replacement) into guest memory, through
//        |                          the storage backend: a nio::Vfs read by nio::Engine::shared() (nio/engine.h)
//     nio (docs/io/NIO_API.md): IOCP / thread-pool engine, mapped files, block cache, prefetch, the VFS's layers (disc
//     tree, extra files, mods, packs); asynchronous reads of game files for native callers: gekko/nio_assets.h
//
// The DVD SDK's 23 entry points and its callback-return entry stay listed in extract/native-owners.txt only so the
// generator emits thunks instead of the SDK's bodies; install() makes each thunk a refusing owner. The emulation that
// used to stand behind them survives only as a test oracle fixture (install_dvd_oracle_fixture, test executables).
//
// Contract of device_read (what the game observes): the bytes; past the file's end zero (the callers round lengths
// up to 32); completion when the call returns. A token that names no file, or a read leaving its file, is a counted
// failure, never another file's bytes.

#include <cstddef>
#include <string>
#include <vector>

#include "gekko/asset_mount.h"
#include "gekko/types.h"

namespace gekko {

class GuestMemory;
class Cpu;

class NativeFileApi {
public:
    NativeFileApi(Cpu& cpu, GuestMemory& memory, assets::AssetSystem& assets) noexcept
        : cpu_(cpu), memory_(memory), assets_(assets) {}

    // Production: the DVD SDK is removed. Installs each of the SDK's entry points (addresses()) as a REFUSING owner:
    // entering one stops the run with its name and caller (no translated code calls one - the census in
    // docs/distance-streaming/asyncio/README.md). Must run before the guest boots.
    void install();
    // TEST-ONLY (runtime/tests/support/dvd_oracle_fixture.cpp, linked into the reference tests, never into the game):
    // the DVD SDK's contract emulated over this file system, so ORIGINAL guest code that called the SDK (RtGCNFS, gcCi,
    // the directory scan, TBGRead's read loop) can run as the oracle its native owners are proven against.
    void install_dvd_oracle_fixture();

    // Every address the generator must route here: owner rows first, then the
    // continuation entry inside a row (the source of extract/native-owners.txt).
    struct Address {
        u32 address;
        const char* name;
        bool continuation;
    };
    static const Address* addresses(std::size_t& count) noexcept;

    struct Stats {
        u64 opens = 0;
        u64 open_misses = 0;        // a path that names nothing (the SDK's warning)
        u64 open_directories = 0;   // DVDOpen of a directory (refused)
        u64 closes = 0;
        u64 cancels = 0;
        u64 reads = 0;              // every read entry point
        u64 read_bytes = 0;
        u64 reads_failed = 0;       // the host could not produce the bytes
        u64 reads_refused = 0;      // a malformed request (completes FATAL)
        u64 reads_unmapped = 0;     // a token that names no asset: MUST be zero
        u64 reads_out_of_range = 0; // a request leaving its asset: MUST be zero
        u64 identity_reads = 0;     // DVDReadDiskID / DVDInquiryAsync
        u64 callbacks = 0;          // guest callbacks the API made
        u64 status_queries = 0;     // DVDGetCommandBlockStatus / DVDGetDriveStatus
        u64 anomalies = 0;          // a block in a state the API never produces
        u64 read_ns = 0;            // host time inside the read path
        u64 read_ns_max = 0;
        u64 removed_entries = 0;    // a removed DVD SDK entry point entered (the run stops): MUST be zero
    };
    Stats stats() const noexcept { return stats_; }
    // The first few paths DVDOpen could not resolve, for the exit
    // report (the SDK printed each one as an OSReport warning).
    const std::vector<std::string>& missed_paths() const noexcept { return missed_; }

    // Where a read's bytes come from: an asset (by guest token), or the title
    // block the drive-identity entry points return.
    enum class Source : u8 { Asset = 0, Identity };

    // TEST-ONLY (the oracle fixture's): the DVD read path. Copies `length` bytes for `token` into guest memory
    // at `address`, writes the completion fields of `block` and, when
    // `callback` is non-zero, calls it back with (result, block) - leaving to
    // the dispatcher with the caller's frame on the guest stack; the
    // continuation then returns `return_value` to the caller. Without a
    // callback the entry point sets r3 itself.
    struct ReadOutcome {
        s32 result = -1;          // bytes delivered, or -1
        bool refused = false;     // a malformed request (completed FATAL)
        bool called_back = false; // a callback is in progress: r3 belongs to it
    };
    ReadOutcome read(Cpu& c, u32 block, u32 address, u32 length, u32 token, u32 callback,
                     u32 command, Source source, u32 return_value);

    // THE read of the game's native file system - every former DVD caller uses it (RtGCNFS's read, CRI's file
    // device, TBGRead's chunked read, the whole-file sync loads, ONE Open): `length` bytes of the file at `token`
    // (a guest-held handle: the file's base in the asset address space plus the offset) into guest memory at
    // `address`, past the file's end zero-filled. Host side: the token decodes to (asset, 64-bit offset) and the bytes
    // are one copy out of the mapped file (or a mod's replacement). False when the bytes could not be delivered
    // (counted).
    bool device_read(Cpu& c, u32 token, u32 address, u32 length);

    // Told of every delivered read on the reading thread, after the copy: the asset, its path, the file offset of
    // the first byte, the guest address and the length (gekko/prs_ahead.h). Unset: nobody.
    using ReadObserver =
        std::function<void(assets::AssetId id, const std::string& path, u64 offset, u32 address, u64 length)>;
    void set_read_observer(ReadObserver observer) { read_observer_ = std::move(observer); }

private:
    void count_read_time(u64 ns) noexcept;
    bool copy_asset(u32 token, u32 address, u32 length, std::string& resolved, u64& relative);

    Cpu& cpu_;
    GuestMemory& memory_;
    assets::AssetSystem& assets_;
    bool auto_fatal_messaging_ = false;  // DVDSetAutoFatalMessaging's flag (no fatal screen exists)
    bool auto_invalidation_ = true;      // DVDSetAutoInvalidation's flag (the SDK's default)
    Stats stats_;
    std::vector<std::string> missed_;
    ReadObserver read_observer_;
};

}  // namespace gekko
