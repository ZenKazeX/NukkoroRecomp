#pragma once

// nio::Engine: the asynchronous read engine (docs/io/NIO_API.md "Engine").
//
//   submit(ReadRequest) -> Ticket      queued by priority (FIFO within one), run by a worker pool
//   Ticket::wait / ready / cancel       completion, polling, cancellation of a request that has not started
//   read(ReadRequest)                   synchronous: served inline when the bytes are in memory (a mapped view, memory
//                                       bytes, a cache hit), else submitted at Critical and waited for
//   prefetch(source, offset, length)    a hint: bring the range in (OS read-ahead of a mapped view, or the block cache)
//   post(priority, job)                 a host job on the I/O workers (background opens, decode-ahead)
//
// Backends (Config::backend):
//   Iocp      Windows: one I/O completion port; overlapped ReadFile for host-file sources without a view; the workers
//             wait on the port, so a completion and a queued job wake the same threads
//   Threads   portable (Android, Linux, macOS, and Windows when asked): workers blocking in pread / Source::read
//   IoUring   reserved: falls back to Threads (Engine::backend() says which one runs)
//
// Determinism: the engine decides WHEN host I/O happens, never what the guest sees or when it sees it. A caller that
// must publish at a fixed game point waits on the ticket at that point (Ticket::wait boosts a queued request to
// Critical); the bytes are complete when wait returns.
//
// Thread use: every member is callable from any thread at once. No member assumes a single caller thread; there is no
// hidden per-thread state. Engine::shared() is the process engine every game reader uses (one engine serves the game);
// tests and tools may create their own.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "nio/source.h"
#include "nio/types.h"

namespace nio {

namespace detail {
struct RequestState;
class EngineImpl;
}  // namespace detail

enum class CachePolicy : std::uint8_t {
    Default = 0,  // a source with a view is copied from it (the OS page cache is the cache); otherwise reads of up to
                  // Config::cache_max_request bytes go through the block cache, larger ones read directly
    Bypass,       // never touches the block cache (read directly; a view is still used)
    Fill,         // through the block cache whatever the size (and keep the blocks)
};

// What a completed request reports (Ticket::wait, the completion callback).
struct Completion {
    Status status = Status::Pending;
    std::uint64_t bytes = 0;       // bytes taken from the source (zero fill past its end not counted)
    std::uint64_t length = 0;      // the request's length (dest holds this many bytes when status is Ok and zero_fill)
    std::uint64_t id = 0;          // the request's number (Ticket::id)
    std::uint64_t queued_ns = 0;   // submit -> start
    std::uint64_t service_ns = 0;  // start -> completion
    // The engine's buffer when the request had no destination (length bytes, zero-filled past the end). Null otherwise.
    std::shared_ptr<std::vector<std::byte>> buffer;
};

using Callback = std::function<void(const Completion&)>;

struct ReadRequest {
    SourcePtr source;               // required; kept alive until the request completes
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::byte* dest = nullptr;      // caller-owned, must stay valid until completion; null: the engine allocates
                                    // (Completion::buffer)
    Priority priority = Priority::Normal;
    bool zero_fill = true;          // bytes past the source's end read as zero and the read is Ok (the game's
                                    // contract); false: a short read is Ok with bytes < length, a start past the end
                                    // is OutOfRange
    CachePolicy cache = CachePolicy::Default;
    std::uint64_t group = 0;        // Engine::cancel_group key; 0 = none
    // Runs on the engine thread that completed the request, after the bytes are in dest and before any waiter wakes.
    // Also runs for Cancelled / ShuttingDown. Must not block on another request of the same engine.
    Callback on_complete;
};

// A handle on one submitted request. Copyable (shared state); an empty Ticket is invalid.
class Ticket {
public:
    Ticket() = default;
    bool valid() const noexcept { return state_ != nullptr; }
    std::uint64_t id() const noexcept;
    bool ready() const noexcept;                     // completed (any status)
    Status status() const noexcept;                  // Pending until completed
    // Blocks until the request completes and returns its completion. A request still queued is raised to Critical
    // first. Waiting on an invalid ticket returns status Refused. Once a request is complete (wait returned, ready()
    // true) the engine has released what it held for it: the source, the callback, a posted job and that job's
    // captures (API 1.4; before, they were dropped just after the waiters woke).
    Completion wait() const;
    // As wait() with a time limit; nothing when it has not completed by then (no boost to Critical).
    std::optional<Completion> wait_for(std::chrono::nanoseconds timeout) const;
    // Cancels a request that has not started: it completes Cancelled at once (callback included) and its destination
    // is never touched; true then. A request already running (or done) is not interrupted: false.
    bool cancel() const;
    // The teardown primitive (API 1.4): cancels the request if it has not started (it completes Cancelled, callback
    // included, as cancel()), otherwise waits for it to complete (no boost). On return the request is complete and
    // nothing of it runs or is held by the engine any more, so whatever the request, its callback or its job refers
    // to may be destroyed. An owner that hands work to the engine calls this for every ticket it still holds before
    // it goes away (cancel() alone leaves a running request running). Invalid ticket: status Refused.
    Completion cancel_or_wait() const;
    // Raises a still-queued request's priority (never lowers it).
    void raise(Priority priority) const;

private:
    friend class detail::EngineImpl;
    explicit Ticket(std::shared_ptr<detail::RequestState> state) noexcept : state_(std::move(state)) {}
    std::shared_ptr<detail::RequestState> state_;
};

enum class Backend : std::uint8_t { Auto = 0, Iocp, Threads, IoUring };
std::string_view to_string(Backend b) noexcept;

class Engine {
public:
    struct Config {
        Backend backend = Backend::Auto;
        unsigned workers = 0;                       // 0: min(4, max(2, hardware threads / 4))
        std::uint64_t cache_budget = 64ull << 20;   // block cache bytes (0: no block cache)
        std::uint64_t cache_block = 256ull << 10;   // block size (a power of two, >= 4 KiB)
        std::uint64_t cache_max_request = 1ull << 20;  // CachePolicy::Default: larger reads bypass the cache
        std::uint64_t max_chunk = 64ull << 20;      // one native read's limit (larger requests are split)
        unsigned max_inflight_native = 64;          // overlapped reads in flight at once
        std::size_t max_prefetch_queue = 4096;      // queued Prefetch requests beyond this are dropped (counted)
        unsigned max_prefetch_running = 1;          // Prefetch-priority work running at once (0: no limit); page-ins
                                                    // contend with the game thread for the memory manager
        bool inline_view_reads = true;              // read(): copy from a view on the caller's thread
        std::string name = "nio";                   // thread names: "<name> io <n>"
    };

    Engine();                         // Config{}
    explicit Engine(const Config& config);
    ~Engine();                        // shutdown(): queued requests complete ShuttingDown, running ones finish
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // The process engine every game reader uses (created on first use with Config{} and the environment's
    // NIO_BACKEND=iocp|threads, NIO_WORKERS=<n>, NIO_CACHE_MB=<n>; destroyed at exit).
    static Engine& shared();

    Backend backend() const noexcept;  // the backend actually running
    const Config& config() const noexcept;
    unsigned workers() const noexcept;

    Ticket submit(ReadRequest request);
    // Synchronous read. Served on the calling thread when the bytes are in memory (a view, memory bytes, a cache hit);
    // otherwise submitted at Critical and waited for. The callback, if any, runs before read returns.
    Completion read(ReadRequest request);
    // Convenience: the whole source (or [offset, offset + length)) into a new buffer.
    Completion read_all(const SourcePtr& source, Priority priority = Priority::Critical);

    // Hint: bring [offset, offset + length) of `source` in ahead of a read (length 0: to the end). A view gets
    // advise_willneed plus a page touch on a worker; a source without a view gets its blocks read into the block
    // cache. Never blocks the caller; dropped (counted) when the prefetch queue is full; coalesced with an identical
    // queued hint.
    void prefetch(const SourcePtr& source, std::uint64_t offset = 0, std::uint64_t length = 0);

    // A host job on the I/O workers at `priority` (background opens, decode-ahead). Cancellable like a read (the
    // returned ticket's Completion has bytes = 0, status Ok when the job ran).
    Ticket post(Priority priority, std::function<void()> job, std::uint64_t group = 0);

    // Cancels every queued request of `group` (returns how many). Running requests finish.
    std::size_t cancel_group(std::uint64_t group);
    // Blocks until nothing is queued or running (tests, shutdown, a load-time barrier).
    void drain();
    // Stops accepting work: queued requests complete ShuttingDown, running ones finish, workers join. Idempotent.
    void shutdown();

    // Block cache control (also Config::cache_budget). Lowering the budget evicts at once.
    void set_cache_budget(std::uint64_t bytes);
    void clear_cache();

    // Telemetry (atomic counters; a snapshot).
    struct Stats {
        std::uint64_t submitted = 0, completed = 0, cancelled = 0, failed = 0, shut_down = 0;
        std::uint64_t sync_reads = 0, sync_inline = 0;   // read(): of them served on the caller's thread
        std::uint64_t bytes = 0;                          // bytes delivered from sources
        std::uint64_t view_copies = 0, native_reads = 0, source_reads = 0, jobs = 0;
        std::uint64_t cache_hits = 0, cache_misses = 0, cache_evictions = 0;
        std::uint64_t cache_resident = 0, cache_budget = 0;  // bytes
        std::uint64_t prefetches = 0, prefetch_bytes = 0, prefetch_dropped = 0, prefetch_coalesced = 0;
        std::uint64_t boosts = 0;                         // queued requests raised to Critical by a wait
        std::uint64_t queue_depth = 0, queue_depth_max = 0, inflight_native_max = 0;
        std::uint64_t wait_ns = 0;                        // time callers spent blocked in Ticket::wait / read
        std::uint64_t service_ns = 0, service_ns_max = 0; // start -> completion
        std::uint64_t queued_ns_max = 0;                  // submit -> start
    };
    Stats stats() const noexcept;
    // One line for exit reports: "[nio] backend iocp workers 4 reads ... ".
    std::string report_line() const;

private:
    std::unique_ptr<detail::EngineImpl> impl_;
};

}  // namespace nio
