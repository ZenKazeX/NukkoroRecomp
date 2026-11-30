#pragma once

// The CRI file layer's I/O engine seam (docs/io/io-cri/README.md).
//
// Two backends behind one API, chosen at compile time:
//   * on nio (rewrite/io-core's engine, runtime/include/nio/, docs/io/NIO_API.md 1.0): when the tree has nio
//     (`__has_include("nio/engine.h")`), every request is a job on a nio::Engine - the process engine
//     nio::Engine::shared() for the game (one engine serves every reader), or a private one with an explicit worker
//     count (tests). Priorities map to nio's (Demand -> High, ReadAhead -> Normal, Idle -> Low), cancellation to
//     nio::Engine::cancel_group (group keys in a range of their own);
//   * its own worker pool otherwise (this branch before the merge with rewrite/io-core): the same queue semantics.
// The gcCi device (native_cri_file_device.cpp) talks to `cri_io::Engine` and `cri_io::Source` only.
//
// What the engine does for CRI, and why it cannot change what the game sees
//   * Host I/O runs on worker threads: a request makes a byte range of a file RESIDENT (for a memory-mapped file: the OS is
//     asked to read the range at once - PrefetchVirtualMemory / MADV_WILLNEED - and one byte per page is touched, so the
//     pages are in the process's working set). Workers read host memory only; they never touch guest memory or game state.
//   * The HAND-OFF is deterministic and stays where it was: the bytes enter guest memory in the gcCi read request
//     (gcCiReqRd, on the CRI server's pass), through NativeFileApi::device_read, exactly as before. The engine only decides
//     how long that copy takes on the host (RAM speed when the range was made resident ahead, a page fault per 4 KiB when
//     it was not). It never blocks the hand-off and never decides a publication point: the device's status timing (the
//     handle reads "reading" until the next server pass, then completes) is the guest code's and the device's, unchanged.
//   * So the rule is: publish at the original point; the data is always ready there, because the copy itself produces it
//     if the prefetch has not.
//
// Threads: every member may be called from any thread; the game calls submit / cancel / covered from the CRI server pass.
// Sources must be safe to prefetch concurrently with the game thread's own reads of the same file (mapped views are).

#include <atomic>
#include <cstdint>
#include <memory>

#include "gekko/types.h"

namespace gekko::cri_io {

// A file as the engine sees it: a 64-bit size and a way to make a range resident. Implementations: the asset system's
// files (native_cri_file_device.cpp), synthetic files in the tests.
class Source {
public:
    virtual ~Source() = default;
    virtual u64 size() const noexcept = 0;
    // Worker thread. Makes [offset, offset + length) resident (or reads it into the source's own cache). Returns the bytes
    // made resident; 0 when nothing could be done (never an error the game sees: the hand-off reads the file itself).
    // `stop` is set when the engine shuts down; a long request should look at it.
    virtual u64 prefetch(u64 offset, u64 length, const std::atomic<bool>& stop) = 0;
};

// Lower value = served first. Within one priority: first in, first out.
enum class Priority : u8 {
    Demand = 0,     // a range a hand-off is about to need (the first window of an opened stream, an AFS entry)
    ReadAhead = 1,  // the next window of a sequential stream
    Idle = 2,       // anything speculative
};
constexpr u32 kPriorities = 3u;

using Ticket = u64;   // 0 = refused / coalesced (no request was made)
using Group = u64;    // a stream: requests of one group can be cancelled together

enum class Coverage : u8 {
    None = 0,   // no request of the group covers the range
    Queued,     // a request covering it waits for a worker
    InFlight,   // a worker is on it
    Resident,   // a request covering it completed
};

struct Stats {
    u64 submitted = 0;        // requests accepted
    u64 coalesced = 0;        // submits already covered by a request of the same group (no new request)
    u64 refused_budget = 0;   // submits dropped because the queued bytes would exceed the budget
    u64 refused_range = 0;    // submits outside the source (offset past the end, or an empty range)
    u64 cancelled = 0;        // queued requests removed by cancel_group / shutdown
    u64 completed = 0;        // requests a worker finished
    u64 bytes_requested = 0;  // bytes of accepted requests
    u64 bytes_resident = 0;   // bytes the sources reported resident
    u64 worker_ns = 0;        // worker time inside Source::prefetch
    u64 peak_queued_bytes = 0;
    u64 queue_ns_max = 0;     // the longest submit-to-start wait
};

struct State;  // cri_io.cpp: the queue / coverage / counters, shared with the running jobs

class Engine {
public:
    // A private engine with `workers` threads (at least 1; on nio: a private nio::Engine with that many workers) and a
    // budget of queued + running bytes.
    explicit Engine(unsigned workers = 2u, u64 budget = 64ull << 20);
    // The game's engine: on nio the process engine nio::Engine::shared() (no threads of its own); otherwise 2 workers.
    static std::unique_ptr<Engine> for_game(u64 budget = 64ull << 20);
    ~Engine();  // queued requests are dropped (counted as cancelled); running ones finish; then it returns
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // A new group id (never 0).
    Group open_group() noexcept { return next_group_.fetch_add(1u, std::memory_order_relaxed); }

    // Asks for [offset, offset + length) of `source` (clipped to its size). Returns the ticket, or 0 when no request was
    // made (coalesced, over budget, empty). Never waits. Only a `waitable` request can be waited for (the engine keeps its
    // outcome until wait() takes it); the game's requests are not.
    Ticket submit(Group group, std::shared_ptr<Source> source, u64 offset, u64 length, Priority priority,
                  bool waitable = false);

    // Removes every queued request of `group`; a request a worker runs finishes (it only made pages resident) and its
    // coverage is forgotten. Returns the number removed from the queue.
    u32 cancel_group(Group group);

    // What the engine knows about [offset, offset + length) of `group` (the best state of any request covering all of it).
    Coverage covered(Group group, u64 offset, u64 length) const;

    // Waits until `ticket` completed or was cancelled; true when it completed. For tests and for callers that need the
    // data resident before they go on (the gcCi device never waits).
    bool wait(Ticket ticket);
    // Waits until nothing is queued or running (tests).
    void drain();

    Stats stats() const;
    unsigned workers() const noexcept;
    u64 budget() const noexcept;
    // "nio" (jobs on a nio::Engine) or "own" (this engine's worker pool).
    static const char* backend() noexcept;

private:
    struct Shared {};
    Engine(Shared, u64 budget);
    std::shared_ptr<State> state_;
    std::atomic<Group> next_group_{1};
};

}  // namespace gekko::cri_io
