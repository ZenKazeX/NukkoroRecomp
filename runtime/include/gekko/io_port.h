#pragma once

// io-callers' I/O port: the one place the game-side file users (RtGCNFS, TBGRead, the whole-file sync loads) touch
// host I/O. docs/io/io-callers/README.md.
//
// The brief (distance-streaming-re/IO_REWRITE_BRIEF.md) gives the new engine to piece io-core (`runtime/include/nio/`,
// namespace nio). Until its header exists, this is the "tiny adapter of our own": the interface below is what the
// callers use, and `make_device_port` is its implementation over today's asset system (the mapped files every
// device_read copies from). The switch to nio is this one file pair: implement ReadPort over nio::Engine.
//
// What a request is: "make the whole file resident on the host" - the real I/O (disk -> page cache -> this process's
// working set). It runs on host worker threads, in priority order, and never touches guest memory or game state. The
// guest-visible copy stays where the game makes it (device_read, at the original point), and the publication rule
// (README section 3) says the game thread waits for a request's completion right before the first copy out of that
// file: guest state never depends on host timing.

#include <cstdint>
#include <memory>

#include "gekko/asset_runtime.h"
#include "gekko/types.h"

namespace gekko {
namespace assets {
class AssetSystem;
}

namespace io {

using Ticket = u64;  // 0: no request

enum class Priority : u8 {
    Publication = 0,  // a copy is due at a known pass (TBGRead: the next reaper) - served first
    Open = 1,         // any other open (a sync load copies right after it)
};

class ReadPort {
public:
    virtual ~ReadPort() = default;
    // Game thread. Queues the host read of the whole asset; never blocks. 0 when the asset is invalid.
    virtual Ticket submit(assets::AssetId id, Priority priority) = 0;
    // Game thread. Returns once the request is complete (a request still queued is run on the calling thread at once,
    // so a wait never sits behind other requests). Unknown / 0 / cancelled tickets return at once. True when the
    // bytes are resident (false: the host could not read them - the copy then takes the slow path and reports it).
    virtual bool wait(Ticket ticket) = 0;
    // The publication point (io-callers' transfer gate): never blocks. A request already complete -> Ready; one still
    // queued or running -> InFlight: it is raised to the front and left to finish beside the copy (the copy and the
    // worker bring the same pages in; the OS serves whichever touches a page first). Consumes the ticket. Guest state
    // is the same in both cases: the copy always comes from the same host file at the same point. (A blocking variant -
    // wait for a running request, drop a queued one - measured +0.7 % game-thread cycles on the Westopolis tape: the
    // game thread then faulted most pages itself. README section 3.)
    enum class Settled : u8 { Ready, InFlight };
    virtual Settled settle(Ticket ticket) = 0;
    // True when wait() would not block.
    virtual bool ready(Ticket ticket) const = 0;
    // Drops a request (a queued one is never run; a running one completes and is forgotten).
    virtual void cancel(Ticket ticket) = 0;
    // Tests only: blocks until nothing is queued or running.
    virtual void drain_for_test() = 0;

    struct Stats {
        u64 submitted = 0, completed = 0, failed = 0, cancelled = 0;
        u64 waits = 0;          // wait() calls with a live ticket
        u64 waits_blocked = 0;  // ... that found the request running and blocked
        u64 waits_stolen = 0;   // ... that found it still queued and ran it on the game thread
        u64 settled_ready = 0, settled_in_flight = 0;  // settle()
        u64 wait_ns = 0, wait_ns_max = 0;
        u64 bytes = 0, pages = 0, worker_ns = 0;
        u64 max_queued = 0;
    };
    virtual Stats stats() const = 0;
};

// The adapter over today's asset system: `workers` host threads (at least 1).
std::unique_ptr<ReadPort> make_device_port(assets::AssetSystem& assets, unsigned workers = 2);

}  // namespace io
}  // namespace gekko
