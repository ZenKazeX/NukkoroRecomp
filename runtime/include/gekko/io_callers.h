#pragma once

// io-callers: the game-side file users rewritten natively (docs/io/io-callers/README.md, INVENTORY.md). Brief:
// H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\IO_REWRITE_BRIEF.md.
//
// Owned here (C++ owners of the guest functions, each proven against the ORIGINAL instructions in the reference
// interpreter by io_callers_tests, with negative controls):
//
//   the RenderWare file API as the game uses it (RtFS manager + RwF* over RtGCNFS):
//     RwFopen 0x8047B1C8, RtFSManagerFOpen 0x8047AFA0, _rtFSManagerFOpenOnFS 0x8047AE1C,
//     RtFSManagerGetFileSystemFromFileName 0x8047B094, RwFclose 0x8047B3D8, RwFread 0x8047B430 (+ entry 0x8047B460),
//     RwFwrite 0x8047B478, RwFseek 0x8047B4C0, RwFgets 0x8047B568 (+ entry 0x8047B5AC), RwFeof 0x8047B6A0,
//     RwFexist 0x8047B6CC, _rtFSFileExists 0x8047A840, isEOF 0x8047A898,
//     RtGCNFS write 0x8047C0A0 / setPosition 0x8047C0B0 / getStatus 0x8047C3FC / fExists 0x8047C43C
//     (RtGCNFS open / read / close / sync / abort: native_rtgcnfs.h)
//   TBGRead's admission and queue: the request 0x8004506C, the enqueue 0x80045520, and the completion Task's update
//     0x8004580C (+ entry 0x80045868 after the requester's callback)
//     (the reader itself - TBGReadManager::update 0x800453E0 and the publication at the reaper - is the W2 owner of
//     native_expand_jobs.h; the exists gate 0x801E2A28 is ds_asyncio::serve_exists, installed unconditionally here)
//
// Frames: every owner writes its original's stack frame (back chain, the saved LR in the caller's frame, the saved
// registers, the locals - RwFopen's 0x80-byte device-name buffer) and makes its guest calls from that frame with the
// original's return site as LR and the original's non-volatile registers, because the game copies stack leftovers
// into heap records. Leaf callees that write nothing but their outputs (strstr, strncpy, strcpy, the RtFS manager
// getter) are computed in C++; everything else is called (OSDisableInterrupts / OSEnableInterrupts, the engine's
// strlen / strcmp slots, the file system's slots, RwMalloc, the requester's callback).
//
// Calls that can hand the CPU to another guest thread (the file system's read slot - RtGCNFS's read yields - and the
// requester's callback) are made with a CONTINUATION ENTRY as their return site: when the callee returns at once the
// owner finishes inline; when it left to the dispatcher (a real yield), the owner returns and the entry finishes the
// function when the callee comes back - exactly where the original resumes.
//
// Real I/O: every RtGCNFS open queues the file's host read on the I/O port (gekko/io_port.h); the first copy out of
// that file waits for it (the publication rule, README section 3). TBGRead's copy is at the reaper of the pass after
// the open, so its host I/O has a pass of lead; a sync load copies right after its open.

#include <cstddef>
#include <memory>
#include <unordered_map>

#include "gekko/io_port.h"
#include "gekko/types.h"

namespace gekko {

class Cpu;
class NativeRtGcnFs;
namespace assets {
class AssetSystem;
}

namespace io_callers {

// Every guest address the generator must route to an owner here (extract/native-owners.txt, the io-callers block).
struct Address {
    u32 address;
    const char* name;
    bool continuation;
};
const Address* addresses(std::size_t& count) noexcept;

// The owners. Each `serve_*` runs the original's work on `c` entered as the original is (r1 = the caller's stack, LR
// = its return site, arguments in r3..), leaves r3 (r4) / r1 / LR / the non-volatile registers as the original's
// epilogue does, and returns false when the run was stopped. Free functions so the oracle test can run them alone.
bool serve_rwfopen(Cpu& c);
bool serve_fsmanager_fopen(Cpu& c);
bool serve_fopen_on_fs(Cpu& c);
bool serve_fs_from_file_name(Cpu& c);
bool serve_rwfclose(Cpu& c);
bool serve_rwfread(Cpu& c);           // may leave at the read slot's yield: then the entry 0x8047B460 finishes it
bool serve_rwfread_after_read(Cpu& c);
bool serve_rwfwrite(Cpu& c);
bool serve_rwfseek(Cpu& c);
bool serve_rwfgets(Cpu& c);           // may leave at the read slot's yield: then the entry 0x8047B5AC finishes it
bool serve_rwfgets_after_read(Cpu& c);
bool serve_rwfeof(Cpu& c);
bool serve_rwfexist(Cpu& c);
bool serve_fs_file_exists(Cpu& c);
bool serve_is_eof(Cpu& c);
bool serve_gcn_write(Cpu& c);
bool serve_gcn_set_position(Cpu& c);
bool serve_gcn_get_status(Cpu& c);
bool serve_gcn_file_exists(Cpu& c);
bool serve_bg_request(Cpu& c);
bool serve_bg_enqueue(Cpu& c);
bool serve_file_task_update(Cpu& c);  // may leave in the requester's callback: then the entry 0x80045868 finishes it
bool serve_file_task_after_callback(Cpu& c);

// The installer and the real-I/O publication rule.
class IoCallers {
public:
    IoCallers(Cpu& cpu, assets::AssetSystem& assets, NativeRtGcnFs& rtgcnfs) noexcept
        : cpu_(cpu), assets_(assets), rtgcnfs_(rtgcnfs) {}
    ~IoCallers();
    // Installs every owner of addresses() and the RtGCNFS observers (open: queue the host read; first transfer: wait
    // for it; close: drop it). After NativeRtGcnFs::install, before the guest boots. Unconditional: the original path
    // is not kept behind a switch.
    void install();

    struct Stats {
        u64 opens_queued = 0;    // host reads queued at an RtGCNFS open
        u64 first_copies = 0;    // first transfers out of a file that had a queued read
        u64 waited_ready = 0;    // ... whose read was complete already (no block)
        u64 closed_unread = 0;   // files closed before any copy (the request dropped)
        io::ReadPort::Stats port;
    };
    Stats stats() const;
    io::ReadPort* port() noexcept { return port_.get(); }

private:
    Cpu& cpu_;
    assets::AssetSystem& assets_;
    NativeRtGcnFs& rtgcnfs_;
    std::unique_ptr<io::ReadPort> port_;
    std::unordered_map<u32, io::Ticket> pending_;  // RtFile record -> its host read (game thread only)
    Stats stats_;
};

}  // namespace io_callers
}  // namespace gekko
