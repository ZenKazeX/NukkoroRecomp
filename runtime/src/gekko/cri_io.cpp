// The CRI file layer's I/O engine seam. Contract: include/gekko/cri_io.h.
//
// One bookkeeping core (State: requests, coverage per group, budget, counters) and two ways to run a request:
//   CRI_IO_ON_NIO   a job on a nio::Engine (rewrite/io-core) - selected when the tree has nio's headers;
//   otherwise       this file's own worker pool.
// The jobs hold the State by shared_ptr: a job nio dequeues after the Engine is gone finds `stopping` set and returns
// without touching its source.

#include "gekko/cri_io.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stop_token>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if __has_include("nio/engine.h")
#define CRI_IO_ON_NIO 1
#include "nio/engine.h"
#endif

namespace gekko::cri_io {

namespace {

u64 now_ns() noexcept {
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
}

constexpr std::size_t kRangesPerGroup = 64u;  // a long stream keeps only its most recent windows

}  // namespace

struct Request {
    Ticket ticket = 0;
    Group group = 0;
    std::shared_ptr<Source> source;
    u64 offset = 0, length = 0;
    Priority priority = Priority::Idle;
    u64 queued_at_ns = 0;
    bool waitable = false;
};

struct Range {
    Ticket ticket;
    u64 begin, end;
    Coverage state;
};

struct State {
    explicit State(u64 budget_bytes) : budget(budget_bytes == 0u ? 1u : budget_bytes) {}
    const u64 budget;
    mutable std::mutex mutex;
    std::condition_variable_any wake;  // own pool: work queued
    std::condition_variable_any done;  // a request completed or was cancelled
    std::deque<Request> queues[kPriorities];                // own pool: the queue
    std::unordered_map<Ticket, Request> pending;            // nio: submitted, not started
    std::unordered_map<Group, std::vector<Range>> ranges;   // per group: every live request's range and state
    std::unordered_map<Ticket, bool> finished;              // waitable ticket -> completed / cancelled, until waited
    std::unordered_set<Ticket> waitable;                    // waitable tickets not yet waited for
    u64 queued_bytes = 0;
    u32 in_flight = 0;
    Ticket next_ticket = 1;
    Stats stats;
    std::atomic<bool> stopping{false};
    unsigned workers = 0;

    bool idle() const {  // under mutex
        if (in_flight != 0u || !pending.empty()) return false;
        for (const auto& q : queues)
            if (!q.empty()) return false;
        return true;
    }

    // A request leaves the queue without running (cancel / shutdown). Under mutex.
    void drop(const Request& r) {
        queued_bytes -= r.length;
        ++stats.cancelled;
        if (r.waitable) finished[r.ticket] = false;
    }

    // A worker takes `r`: InFlight. Under mutex.
    void start(const Request& r) {
        ++in_flight;
        stats.queue_ns_max = std::max(stats.queue_ns_max, now_ns() - r.queued_at_ns);
        if (auto it = ranges.find(r.group); it != ranges.end())
            for (Range& range : it->second)
                if (range.ticket == r.ticket) range.state = Coverage::InFlight;
    }

    // Runs `r` on the calling worker and records the outcome.
    void run(const Request& r) {
        const std::atomic<bool>& stop = stopping;
        const u64 started = now_ns();
        const u64 resident = r.source->prefetch(r.offset, r.length, stop);
        const u64 spent = now_ns() - started;
        {
            std::lock_guard lock(mutex);
            --in_flight;
            queued_bytes -= r.length;
            ++stats.completed;
            stats.bytes_resident += resident;
            stats.worker_ns += spent;
            if (r.waitable) finished[r.ticket] = true;
            if (auto it = ranges.find(r.group); it != ranges.end()) {
                auto& v = it->second;
                for (Range& range : v)
                    if (range.ticket == r.ticket) range.state = Coverage::Resident;
                while (v.size() > kRangesPerGroup) {
                    const auto oldest =
                        std::find_if(v.begin(), v.end(), [](const Range& range) { return range.state == Coverage::Resident; });
                    if (oldest == v.end()) break;
                    v.erase(oldest);
                }
            }
        }
        done.notify_all();
    }
};

// ---- the two ways to run requests -------------------------------------------------------------------------------------

#if defined(CRI_IO_ON_NIO)

namespace {

// nio's cancel_group keys are process-wide; CRI's groups live in a range of their own.
constexpr u64 kNioGroupBase = 0xC41000000000000ull;
u64 nio_group(Group g) noexcept { return kNioGroupBase + g; }

nio::Priority nio_priority(Priority p) noexcept {
    switch (p) {
        case Priority::Demand: return nio::Priority::High;
        case Priority::ReadAhead: return nio::Priority::Normal;
        case Priority::Idle: break;
    }
    return nio::Priority::Low;
}

}  // namespace

struct Backend {
    std::unique_ptr<nio::Engine> own;  // a private engine (tests); null: the process engine
    nio::Engine& engine() { return own ? *own : nio::Engine::shared(); }
};

namespace {
std::mutex g_backends_mutex;
std::unordered_map<const State*, std::shared_ptr<Backend>> g_backends;
std::shared_ptr<Backend> backend_of(const State* s) {
    std::lock_guard lock(g_backends_mutex);
    const auto it = g_backends.find(s);
    return it != g_backends.end() ? it->second : nullptr;
}
}  // namespace

static void post(const std::shared_ptr<State>& state, Request r) {
    const std::shared_ptr<Backend> backend = backend_of(state.get());
    if (!backend) return;
    const Ticket ticket = r.ticket;
    const Group group = r.group;
    const nio::Priority priority = nio_priority(r.priority);
    {
        std::lock_guard lock(state->mutex);
        state->pending.emplace(ticket, std::move(r));
    }
    backend->engine().post(
        priority,
        [state, ticket] {
            Request request;
            {
                std::lock_guard lock(state->mutex);
                const auto it = state->pending.find(ticket);
                if (it == state->pending.end()) return;  // cancelled meanwhile
                request = std::move(it->second);
                state->pending.erase(it);
                if (state->stopping.load(std::memory_order_relaxed)) {
                    state->drop(request);
                    state->done.notify_all();
                    return;
                }
                state->start(request);
            }
            state->run(request);
        },
        nio_group(group));
}

Engine::Engine(unsigned workers, u64 budget) : state_(std::make_shared<State>(budget)) {
    nio::Engine::Config config;
    config.workers = workers == 0u ? 1u : workers;
    config.name = "cri io";
    auto backend = std::make_shared<Backend>();
    backend->own = std::make_unique<nio::Engine>(config);
    state_->workers = backend->own->workers();
    std::lock_guard lock(g_backends_mutex);
    g_backends[state_.get()] = std::move(backend);
}

Engine::Engine(Shared, u64 budget) : state_(std::make_shared<State>(budget)) {
    auto backend = std::make_shared<Backend>();
    state_->workers = nio::Engine::shared().workers();
    std::lock_guard lock(g_backends_mutex);
    g_backends[state_.get()] = std::move(backend);
}

std::unique_ptr<Engine> Engine::for_game(u64 budget) { return std::unique_ptr<Engine>(new Engine(Shared{}, budget)); }

Engine::~Engine() {
    std::vector<Group> groups;
    {
        std::lock_guard lock(state_->mutex);
        state_->stopping.store(true, std::memory_order_relaxed);
        for (auto& entry : state_->pending) {
            groups.push_back(entry.second.group);
            state_->drop(entry.second);
        }
        state_->pending.clear();
    }
    const std::shared_ptr<Backend> backend = backend_of(state_.get());
    if (backend)
        for (const Group g : groups) backend->engine().cancel_group(nio_group(g));
    {
        // Running jobs finish (they hold the State); nothing new starts (stopping).
        std::unique_lock lock(state_->mutex);
        state_->done.notify_all();
        state_->done.wait(lock, [this] { return state_->in_flight == 0u; });
    }
    {
        std::lock_guard lock(g_backends_mutex);
        g_backends.erase(state_.get());
    }
    // A private engine joins its workers here (its queue holds only CRI jobs, all of which see `stopping`).
}

u32 Engine::cancel_group(Group group) {
    u32 removed = 0;
    {
        std::lock_guard lock(state_->mutex);
        for (auto it = state_->pending.begin(); it != state_->pending.end();) {
            if (it->second.group != group) {
                ++it;
                continue;
            }
            state_->drop(it->second);
            ++removed;
            it = state_->pending.erase(it);
        }
        state_->ranges.erase(group);
    }
    if (const std::shared_ptr<Backend> backend = backend_of(state_.get())) backend->engine().cancel_group(nio_group(group));
    state_->done.notify_all();
    return removed;
}

const char* Engine::backend() noexcept { return "nio"; }

#else  // this file's own worker pool

namespace {

void work(const std::shared_ptr<State>& state, std::stop_token stop) {
    for (;;) {
        Request request;
        {
            std::unique_lock lock(state->mutex);
            if (!state->wake.wait(lock, stop, [&] {
                    for (const auto& q : state->queues)
                        if (!q.empty()) return true;
                    return false;
                }))
                return;
            bool popped = false;
            for (auto& queue : state->queues) {
                if (queue.empty()) continue;
                request = std::move(queue.front());
                queue.pop_front();
                popped = true;
                break;
            }
            if (!popped) continue;
            state->start(request);
        }
        state->run(request);
    }
}

}  // namespace

struct Backend {
    std::vector<std::jthread> threads;
};

namespace {
std::mutex g_backends_mutex;
std::unordered_map<const State*, std::shared_ptr<Backend>> g_backends;
}  // namespace

static void post(const std::shared_ptr<State>& state, Request r) {
    {
        std::lock_guard lock(state->mutex);
        state->queues[static_cast<u32>(r.priority)].push_back(std::move(r));
    }
    state->wake.notify_one();
}

Engine::Engine(unsigned workers, u64 budget) : state_(std::make_shared<State>(budget)) {
    if (workers == 0u) workers = 1u;
    auto backend = std::make_shared<Backend>();
    for (unsigned i = 0; i < workers; ++i)
        backend->threads.emplace_back([state = state_](std::stop_token stop) { work(state, stop); });
    state_->workers = workers;
    std::lock_guard lock(g_backends_mutex);
    g_backends[state_.get()] = std::move(backend);
}

Engine::Engine(Shared, u64 budget) : Engine(2u, budget) {}

std::unique_ptr<Engine> Engine::for_game(u64 budget) { return std::unique_ptr<Engine>(new Engine(Shared{}, budget)); }

Engine::~Engine() {
    {
        std::lock_guard lock(state_->mutex);
        state_->stopping.store(true, std::memory_order_relaxed);
        for (auto& queue : state_->queues) {
            for (const Request& r : queue) state_->drop(r);
            queue.clear();
        }
    }
    state_->done.notify_all();
    std::shared_ptr<Backend> backend;
    {
        std::lock_guard lock(g_backends_mutex);
        const auto it = g_backends.find(state_.get());
        if (it != g_backends.end()) {
            backend = std::move(it->second);
            g_backends.erase(it);
        }
    }
    if (backend) {
        for (auto& t : backend->threads) t.request_stop();
        state_->wake.notify_all();
        backend->threads.clear();  // joins (a running request finishes first)
    }
}

u32 Engine::cancel_group(Group group) {
    u32 removed = 0;
    {
        std::lock_guard lock(state_->mutex);
        for (auto& queue : state_->queues) {
            for (auto it = queue.begin(); it != queue.end();) {
                if (it->group != group) {
                    ++it;
                    continue;
                }
                state_->drop(*it);
                ++removed;
                it = queue.erase(it);
            }
        }
        state_->ranges.erase(group);  // a running request of the group completes without coverage
    }
    state_->done.notify_all();
    return removed;
}

const char* Engine::backend() noexcept { return "own"; }

#endif

// ---- the common API ---------------------------------------------------------------------------------------------------

Ticket Engine::submit(Group group, std::shared_ptr<Source> source, u64 offset, u64 length, Priority priority,
                      bool waitable) {
    if (!source) return 0;
    const u64 size = source->size();
    Request r;
    {
        std::lock_guard lock(state_->mutex);
        if (state_->stopping.load(std::memory_order_relaxed)) return 0;
        if (offset >= size || length == 0u) {
            ++state_->stats.refused_range;
            return 0;
        }
        if (length > size - offset) length = size - offset;
        const u64 end = offset + length;
        auto& ranges = state_->ranges[group];
        for (const Range& existing : ranges) {
            if (existing.begin <= offset && end <= existing.end) {
                ++state_->stats.coalesced;
                return 0;
            }
        }
        if (state_->queued_bytes + length > state_->budget) {
            ++state_->stats.refused_budget;
            if (ranges.empty()) state_->ranges.erase(group);
            return 0;
        }
        r.ticket = state_->next_ticket++;
        ranges.push_back({r.ticket, offset, end, Coverage::Queued});
        state_->queued_bytes += length;
        state_->stats.peak_queued_bytes = std::max(state_->stats.peak_queued_bytes, state_->queued_bytes);
        ++state_->stats.submitted;
        state_->stats.bytes_requested += length;
        if (waitable) state_->waitable.insert(r.ticket);
    }
    r.group = group;
    r.source = std::move(source);
    r.offset = offset;
    r.length = length;
    r.priority = priority;
    r.queued_at_ns = now_ns();
    r.waitable = waitable;
    const Ticket ticket = r.ticket;
    post(state_, std::move(r));
    return ticket;
}

Coverage Engine::covered(Group group, u64 offset, u64 length) const {
    std::lock_guard lock(state_->mutex);
    const auto it = state_->ranges.find(group);
    if (it == state_->ranges.end()) return Coverage::None;
    const u64 end = offset + length;
    Coverage best = Coverage::None;
    for (const Range& r : it->second)
        if (r.begin <= offset && end <= r.end && static_cast<u8>(r.state) > static_cast<u8>(best)) best = r.state;
    return best;
}

bool Engine::wait(Ticket ticket) {
    if (ticket == 0u) return false;
    std::unique_lock lock(state_->mutex);
    if (state_->waitable.count(ticket) == 0u) return false;  // not submitted as waitable, or already waited for
    state_->done.wait(lock, [&] { return state_->finished.count(ticket) != 0u; });
    state_->waitable.erase(ticket);
    const auto it = state_->finished.find(ticket);
    const bool ok = it->second;
    state_->finished.erase(it);
    return ok;
}

void Engine::drain() {
    std::unique_lock lock(state_->mutex);
    state_->done.wait(lock, [&] { return state_->idle(); });
}

Stats Engine::stats() const {
    std::lock_guard lock(state_->mutex);
    return state_->stats;
}

unsigned Engine::workers() const noexcept { return state_->workers; }
u64 Engine::budget() const noexcept { return state_->budget; }

}  // namespace gekko::cri_io
