#pragma once

// CRI's "DVD" file device (gcCi, the cvFs device ADXF, Sofdec and the ADX stream server read through), native over
// the asset namespace. docs/DISC_SYSTEM_MAP.md, "Cut 3".
//
// The device is the interface table at 0x80569FC8, which gcCi_GetInterface 0x803CEA9C returns to cvFs; every entry
// is reached through that table. Its state is the game's own, in guest memory, and stays there with the same
// layout, so every field the CRI layers above can see, and every savestate, is unchanged:
//
//   0x805C1BB8  +0x00 the last command-block status   +0x04 (byte) the device state the last change left
//               +0x08 the cancel-in-progress word     +0x0C / +0x10 the error callback's object / function
//   0x805C1BCC  40 handles of 0x64 bytes:
//               +0x00 used   +0x02 state (0 idle, 1 done, 2 reading, 3 error)   +0x08 buffer
//               +0x0C the handle's last status   +0x10 sector length (0x800)   +0x14 file length (<= 0x7FFFFFFF)
//               +0x18 sectors   +0x1C position (sectors)   +0x20 bytes transferred   +0x24 sectors requested
//               +0x58 the file's asset token   +0x5C the file's length (the file identity reads use)
//   0x805C2B70  the path prefix (256 bytes; only GetInterface writes it, with zeros)
//
// The original kept a DVDFileInfo inside each handle (+0x28..+0x63) and drove the DVD SDK: DVDOpen per open and
// per size query, DVDReadAsyncPrio / DVDReadPrio per request, DVDGetCommandBlockStatus polled by the per-frame
// server, DVDCancel plus a 2-second OSGetTime spin per stop or close, and cache maintenance around every
// transfer. Here a request copies the bytes from the asset at once (as the native DVD read already did), the
// handle reads "reading" until the next server pass, exactly as before, and then completes with the original's
// bookkeeping (transfer count, position, the zero fill past the end of the file). Only +0x58 / +0x5C of the old
// DVDFileInfo are written; the SDK's other fields are gone.
//
// Refused (the machine stops, naming it) rather than reproduced: a read the host cannot deliver (the original
// marked the handle in error and, on a later stop or close, spun two seconds and reported a timeout), and a path
// that would overrun the original's 0x104-byte path buffer.

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>

#include "gekko/cri_io.h"
#include "gekko/types.h"

namespace gekko {

class Cpu;
class NativeFileApi;
namespace assets {
class AssetSystem;
class ResourceManager;
}

class NativeCriFileDevice final {
public:
    NativeCriFileDevice(Cpu& cpu, const assets::AssetSystem& assets, NativeFileApi& files) noexcept
        : cpu_(cpu), assets_(assets), files_(files) {}

    // Installs the owners. After the file API, before the guest boots.
    void install();

    // The I/O engine (gekko/cri_io.h; docs/io/io-cri/README.md). With one, every opened file gets a host-side stream:
    // its first window is made resident at the open, and each read request makes the next window resident ahead of the
    // next request, on the engine's workers. Nothing the guest sees changes: the bytes still enter guest memory inside
    // ReqRd through NativeFileApi::device_read (the deterministic hand-off), and the device's state and timing are the
    // same; the engine only makes that copy a RAM copy instead of page faults. Without one (null) the device reads as
    // before. Set before the guest boots.
    void set_engine(cri_io::Engine* engine, assets::ResourceManager* resources) noexcept {
        engine_ = engine;
        resources_ = resources;
    }
    static constexpr u64 kWindow = 256u * 1024u;  // the read-ahead window per stream

    struct Stats {
        u64 opens = 0;
        u64 open_misses = 0;
        u64 requests = 0;      // reads issued
        u64 completions = 0;   // reads the server completed
        u64 bytes = 0;
        u64 stops = 0;
        u64 errors = 0;        // error-callback reports
        // The engine's view of each hand-off (reads with an engine only): was the range already resident, being made
        // resident, still queued, or not asked for (the copy then faulted the pages in itself).
        u64 handoff_resident = 0, handoff_in_flight = 0, handoff_queued = 0, handoff_cold = 0;
        // Host time of the hand-off copies (device_read inside ReqRd), engine or not: what the read costs the CRI pass.
        u64 handoff_ns = 0, handoff_ns_max = 0;
        u64 streams = 0;            // host streams opened (one per successful Open)
        u64 prefetch_requests = 0;  // engine requests made (first windows + read-ahead)
        u64 prefetch_cancelled = 0; // queued requests dropped by a Close
        // ADXF: AFS entries made resident when ADXT_StartAfs names them (voice lines), and the hand-offs that found
        // their range resident through the archive's entry prefetch.
        u64 afs_starts = 0, afs_prefetches = 0, afs_unresolved = 0;
        // The voice TOC wait (Voice_LoadArchive's ADXF_GetPtStat loop, return address 0x801D84C8): calls, and the game
        // time from the first to the last (time-base ticks). Few calls per retrace = the loop waits, it does not spin.
        u64 toc_polls = 0, toc_first_tb = 0, toc_last_tb = 0;
    };
    const Stats& stats() const noexcept { return stats_; }

    // Every guest address the generator must route to an owner here (extract/native-owners.txt).
    struct Address {
        u32 address;
        const char* name;
        bool continuation;
    };
    static const Address* addresses(std::size_t& count) noexcept;

    // ADXF's AFS partition table (pointers at 0x805B4804, one per partition id; the voice archive's partition 0 lives in
    // the buffer 0x805824F0): what adxf_GetFnameRangeEx 0x803C6348 answers for (partition, file), read-only. False where
    // the original returns -3 (partition id outside [0, 0x100), no partition, file outside [0, count)); its error report
    // is not made here. Units: 0x800-byte sectors; `name` is the partition's file name as strncpy(.., 0x100) copies it.
    struct AfsRange {
        std::string name;
        u32 dir = 0, sector = 0, sectors = 0;
    };
    static bool afs_range(Cpu& c, u32 partition, u32 file, AfsRange& out);
    static constexpr u32 kAfsPartitions = 0x805B4804u;

private:
    // The host side of one guest handle (index = (handle - pool) / 0x64): not guest state, not saved.
    struct Stream {
        cri_io::Group group = 0;
        std::shared_ptr<cri_io::Source> source;
        u64 ahead = 0;  // the end of the furthest window asked for
        u32 entry = 0;  // the namespace entry (to find the archive's entry prefetches)
    };
    void stream_open(u32 index, u32 entry);
    void stream_read(u32 index, u64 offset, u64 length);
    void stream_close(u32 index);
    void afs_start(Cpu& c, u32 partition, u32 file);
    // One engine group per archive file whose entries were prefetched (not tied to a handle: never cancelled).
    struct Archive {
        cri_io::Group group = 0;
        std::shared_ptr<cri_io::Source> source;
    };
    std::unordered_map<u32, Archive> archives_;

    Cpu& cpu_;
    const assets::AssetSystem& assets_;
    NativeFileApi& files_;
    cri_io::Engine* engine_ = nullptr;
    assets::ResourceManager* resources_ = nullptr;
    std::array<Stream, 40> streams_{};
    Stats stats_;
};

}  // namespace gekko
