// nio::Engine (include/nio/engine.h): the request queue (priorities, FIFO within one, cancellation, boost on wait), the
// worker pool, the IOCP backend (Windows) and the portable thread backend, the block cache and the telemetry.

#include "nio/engine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nio {

std::string_view to_string(Backend b) noexcept {
    switch (b) {
        case Backend::Auto: return "auto";
        case Backend::Iocp: return "iocp";
        case Backend::Threads: return "threads";
        case Backend::IoUring: return "io_uring";
    }
    return "unknown";
}

namespace detail {

namespace {
std::uint64_t ns_between(Clock::time_point a, Clock::time_point b) noexcept {
    return b > a ? static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count()) : 0u;
}
void atomic_max(std::atomic<std::uint64_t>& target, std::uint64_t value) noexcept {
    std::uint64_t seen = target.load(std::memory_order_relaxed);
    while (value > seen && !target.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
    }
}
void name_thread(const std::string& name) noexcept {
#ifdef _WIN32
    using SetDescription = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    static const SetDescription set = []() -> SetDescription {
        const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
        return kernel ? reinterpret_cast<SetDescription>(
                            reinterpret_cast<void*>(GetProcAddress(kernel, "SetThreadDescription")))
                      : nullptr;
    }();
    if (set == nullptr) return;
    std::wstring wide(name.begin(), name.end());
    set(GetCurrentThread(), wide.c_str());
#else
    (void)name;
#endif
}
}  // namespace

enum Phase : int { kQueued = 0, kRunning = 1, kDone = 2 };
enum class Kind : std::uint8_t { Read, Prefetch, Job };

class Core;

struct RequestState {
    std::uint64_t id = 0;
    Kind kind = Kind::Read;
    ReadRequest request;
    std::function<void()> job;
    std::atomic<int> phase{kQueued};
    std::atomic<std::uint8_t> priority{static_cast<std::uint8_t>(Priority::Normal)};
    Clock::time_point submitted{}, started{};
    std::weak_ptr<Core> core;
    // completion
    std::mutex mutex;
    std::condition_variable done_cv;
    bool done = false;
    Completion completion;
    // a native (overlapped) read in pieces
    std::atomic<std::uint64_t> pieces_left{0};
    std::atomic<std::uint64_t> native_got{0};
    std::atomic<bool> native_failed{false};
    std::byte* dest = nullptr;           // request.dest or the engine buffer
    std::uint64_t available = 0;         // bytes the source can give for this request
    std::shared_ptr<std::vector<std::byte>> buffer;
    std::uint64_t prefetch_key = 0;      // coalescing key of a queued prefetch (0: none)
    bool counted_prefetch = false;       // claimed from the Prefetch queue (Config::max_prefetch_running)
};

// ---- block cache ------------------------------------------------------------------------------------------------------

class BlockCache {
public:
    BlockCache(std::uint64_t budget, std::uint64_t block) : budget_(budget), block_(block) {}
    std::uint64_t block() const noexcept { return block_; }
    std::uint64_t budget() const noexcept { return budget_.load(std::memory_order_relaxed); }

    using Block = std::shared_ptr<const std::vector<std::byte>>;
    Block find(std::uint64_t uid, std::uint64_t index) {
        std::lock_guard<std::mutex> hold(mutex_);
        const auto it = map_.find(Key{uid, index});
        if (it == map_.end()) return nullptr;
        lru_.splice(lru_.begin(), lru_, it->second);
        return it->second->bytes;
    }
    void insert(std::uint64_t uid, std::uint64_t index, Block bytes, std::atomic<std::uint64_t>& evictions) {
        std::lock_guard<std::mutex> hold(mutex_);
        const std::uint64_t size = bytes ? bytes->size() : 0u;
        if (size == 0u || size > budget_.load(std::memory_order_relaxed)) return;
        const Key key{uid, index};
        if (map_.find(key) != map_.end()) return;
        lru_.push_front(Item{key, std::move(bytes)});
        map_[key] = lru_.begin();
        resident_ += size;
        trim(budget_.load(std::memory_order_relaxed), evictions);
    }
    void set_budget(std::uint64_t budget, std::atomic<std::uint64_t>& evictions) {
        std::lock_guard<std::mutex> hold(mutex_);
        budget_.store(budget, std::memory_order_relaxed);
        trim(budget, evictions);
    }
    void clear() {
        std::lock_guard<std::mutex> hold(mutex_);
        lru_.clear();
        map_.clear();
        resident_ = 0;
    }
    std::uint64_t resident() const {
        std::lock_guard<std::mutex> hold(mutex_);
        return resident_;
    }

private:
    struct Key {
        std::uint64_t uid, index;
        bool operator==(const Key& o) const noexcept { return uid == o.uid && index == o.index; }
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const noexcept {
            return std::hash<std::uint64_t>{}(k.uid * 0x9E3779B97F4A7C15ull ^ k.index);
        }
    };
    struct Item {
        Key key;
        Block bytes;
    };
    void trim(std::uint64_t budget, std::atomic<std::uint64_t>& evictions) {
        while (resident_ > budget && !lru_.empty()) {
            const Item& last = lru_.back();
            resident_ -= last.bytes->size();
            map_.erase(last.key);
            lru_.pop_back();
            evictions.fetch_add(1, std::memory_order_relaxed);
        }
    }
    mutable std::mutex mutex_;
    std::atomic<std::uint64_t> budget_;
    std::uint64_t block_;
    std::uint64_t resident_ = 0;
    std::list<Item> lru_;
    std::unordered_map<Key, std::list<Item>::iterator, KeyHash> map_;
};

// ---- counters ---------------------------------------------------------------------------------------------------------

struct Counters {
    std::atomic<std::uint64_t> submitted{0}, completed{0}, cancelled{0}, failed{0}, shut_down{0};
    std::atomic<std::uint64_t> sync_reads{0}, sync_inline{0}, bytes{0};
    std::atomic<std::uint64_t> view_copies{0}, native_reads{0}, source_reads{0}, jobs{0};
    std::atomic<std::uint64_t> cache_hits{0}, cache_misses{0}, cache_evictions{0};
    std::atomic<std::uint64_t> prefetches{0}, prefetch_bytes{0}, prefetch_dropped{0}, prefetch_coalesced{0};
    std::atomic<std::uint64_t> boosts{0}, queue_depth_max{0}, inflight_native_max{0};
    std::atomic<std::uint64_t> wait_ns{0}, service_ns{0}, service_ns_max{0}, queued_ns_max{0};
};

// ---- the engine core ----------------------------------------------------------------------------------------------------

#ifdef _WIN32
// One overlapped piece of a native read.
struct NativeOp {
    OVERLAPPED overlapped{};
    std::shared_ptr<RequestState> state;
    std::uint64_t dest_offset = 0;  // into state->dest
    std::uint32_t length = 0;
};
constexpr ULONG_PTR kKeyWake = 1;  // a queued request (or a job) is waiting
constexpr ULONG_PTR kKeyIo = 2;    // an overlapped read completed
constexpr ULONG_PTR kKeyExit = 3;  // a worker leaves
#endif

class Core : public std::enable_shared_from_this<Core> {
public:
    explicit Core(const Engine::Config& config) : config_(config), cache_(config.cache_budget, block_size(config)) {}

    static std::uint64_t block_size(const Engine::Config& c) {
        std::uint64_t b = std::max<std::uint64_t>(c.cache_block, 4096u);
        std::uint64_t p = 4096u;
        while (p < b) p <<= 1;
        return p;
    }

    void start() {
        Backend wanted = config_.backend;
#ifdef _WIN32
        if (wanted == Backend::Auto) wanted = Backend::Iocp;
        if (wanted == Backend::Iocp) {
            port_ = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
            backend_ = port_ != nullptr ? Backend::Iocp : Backend::Threads;
        } else {
            backend_ = Backend::Threads;
        }
#else
        backend_ = Backend::Threads;  // io_uring is reserved: the portable backend runs
        (void)wanted;
#endif
        unsigned n = config_.workers;
        if (n == 0u) {
            const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
            n = std::min(4u, std::max(2u, hw / 4u));
        }
        worker_count_ = n;
    }

    // The workers start with the first queued request, not with the engine: a process whose start-up only reads
    // inline (the game's boot) creates no thread until it queues work.
    void ensure_workers() {
        std::call_once(workers_once_, [this] {
            workers_.reserve(worker_count_);
            for (unsigned i = 0; i < worker_count_; ++i) {
                workers_.emplace_back([this, i] {
                    name_thread(config_.name + " io " + std::to_string(i));
                    worker();
                });
            }
        });
    }

    ~Core() { shutdown(); }

    const Engine::Config& config() const noexcept { return config_; }
    Backend backend() const noexcept { return backend_; }
    unsigned workers() const noexcept { return worker_count_; }

    // ---- submission ----

    std::shared_ptr<RequestState> make_state(Kind kind, Priority priority) {
        auto state = std::make_shared<RequestState>();
        state->id = next_id_.fetch_add(1, std::memory_order_relaxed);
        state->kind = kind;
        state->priority.store(static_cast<std::uint8_t>(priority), std::memory_order_relaxed);
        state->submitted = Clock::now();
        state->core = weak_from_this();
        return state;
    }

    void enqueue(const std::shared_ptr<RequestState>& state) {
        ensure_workers();
        counters_.submitted.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> hold(queue_mutex_);
            if (stopping_) {
                // completes below, outside the lock
            } else {
                queues_[state->priority.load(std::memory_order_relaxed)].push_back(state);
                ++queued_;
                atomic_max(counters_.queue_depth_max, queued_);
                wake_one_locked();
                return;
            }
        }
        if (state->phase.exchange(kDone) == kQueued) finish(state, Status::ShuttingDown, 0, false);
    }

    void wake_one_locked() {
#ifdef _WIN32
        if (backend_ == Backend::Iocp) {
            PostQueuedCompletionStatus(port_, 0, kKeyWake, nullptr);
            return;
        }
#endif
        queue_cv_.notify_one();
    }

    // Pops the next claimable request (highest priority, FIFO), or null.
    bool prefetch_blocked_locked() const noexcept {
        return config_.max_prefetch_running != 0u && prefetch_running_ >= config_.max_prefetch_running;
    }
    // Something a worker could claim now (dead entries may make this a false positive; pop_locked removes them).
    bool claimable_locked() const noexcept {
        for (int p = 0; p < kPriorityCount; ++p) {
            if (queues_[p].empty()) continue;
            if (p == static_cast<int>(Priority::Prefetch) && prefetch_blocked_locked()) continue;
            return true;
        }
        return false;
    }

    std::shared_ptr<RequestState> pop_locked() {
        for (int p = 0; p < kPriorityCount; ++p) {
            auto& q = queues_[p];
            const bool prefetch_queue = p == static_cast<int>(Priority::Prefetch);
            if (prefetch_queue && prefetch_blocked_locked()) continue;  // hints run a few at a time
            while (!q.empty()) {
                std::shared_ptr<RequestState> s = std::move(q.front());
                q.pop_front();
                int expected = kQueued;
                if (s->phase.compare_exchange_strong(expected, kRunning)) {
                    --queued_;
                    ++running_;
                    if (s->prefetch_key != 0u) prefetch_keys_.erase(s->prefetch_key);
                    if (prefetch_queue) {
                        s->counted_prefetch = true;
                        ++prefetch_running_;
                    }
                    return s;
                }
                // cancelled, or a duplicate left behind by a raise: skip
            }
        }
        return nullptr;
    }

    // ---- cancellation / raise ----

    bool cancel(const std::shared_ptr<RequestState>& state) {
        int expected = kQueued;
        if (!state->phase.compare_exchange_strong(expected, kDone)) return false;
        {
            std::lock_guard<std::mutex> hold(queue_mutex_);
            --queued_;
            if (state->prefetch_key != 0u) prefetch_keys_.erase(state->prefetch_key);
        }
        counters_.cancelled.fetch_add(1, std::memory_order_relaxed);
        finish(state, Status::Cancelled, 0, false);
        return true;
    }

    void raise(const std::shared_ptr<RequestState>& state, Priority to, bool count_boost) {
        const auto p = static_cast<std::uint8_t>(to);
        std::uint8_t seen = state->priority.load(std::memory_order_relaxed);
        if (seen <= p) return;
        std::lock_guard<std::mutex> hold(queue_mutex_);
        if (state->phase.load() != kQueued) return;
        seen = state->priority.load(std::memory_order_relaxed);
        if (seen <= p) return;
        state->priority.store(p, std::memory_order_relaxed);
        // a second queue entry at the new priority; whichever entry is popped first claims the request
        queues_[p].push_back(state);
        if (count_boost) counters_.boosts.fetch_add(1, std::memory_order_relaxed);
        wake_one_locked();
    }

    std::size_t cancel_group(std::uint64_t group) {
        if (group == 0u) return 0;
        std::vector<std::shared_ptr<RequestState>> hits;
        {
            std::lock_guard<std::mutex> hold(queue_mutex_);
            std::unordered_set<RequestState*> seen;
            for (auto& q : queues_)
                for (auto& s : q)
                    if (s->request.group == group && seen.insert(s.get()).second) hits.push_back(s);
        }
        std::size_t n = 0;
        for (auto& s : hits)
            if (cancel(s)) ++n;
        return n;
    }

    // ---- prefetch coalescing ----

    bool admit_prefetch(const std::shared_ptr<RequestState>& state, std::uint64_t key) {
        std::lock_guard<std::mutex> hold(queue_mutex_);
        if (prefetch_keys_.count(key) != 0u) {
            counters_.prefetch_coalesced.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (queues_[static_cast<int>(Priority::Prefetch)].size() >= config_.max_prefetch_queue) {
            counters_.prefetch_dropped.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        prefetch_keys_.insert(key);
        state->prefetch_key = key;
        return true;
    }

    // ---- execution ----

    // Validates a read and sets dest / available. False: completed (refused / out of range) already.
    bool prepare_read(const std::shared_ptr<RequestState>& s) {
        ReadRequest& r = s->request;
        if (!r.source) return finish_now(s, Status::Refused);
        if (r.length != 0u && r.offset > std::numeric_limits<std::uint64_t>::max() - r.length)
            return finish_now(s, Status::OutOfRange);
        const std::uint64_t size = r.source->size();
        // without zero fill a read must start inside the source (an empty read at the very end is fine)
        if (!r.zero_fill && (r.offset > size || (r.offset == size && r.length != 0u)))
            return finish_now(s, Status::OutOfRange);
        s->available = r.offset < size ? std::min(r.length, size - r.offset) : 0u;
        if (r.dest != nullptr) {
            s->dest = r.dest;
        } else if (r.length != 0u) {
            const std::uint64_t n = r.zero_fill ? r.length : s->available;
            s->buffer = std::make_shared<std::vector<std::byte>>(static_cast<std::size_t>(n));
            s->dest = s->buffer->data();
        }
        return true;
    }

    bool finish_now(const std::shared_ptr<RequestState>& s, Status status) {
        finish(s, status, 0, false);
        return false;
    }

    // Reads through the block cache. Returns the status; got = bytes copied.
    Status cached_read(Source& src, std::uint64_t offset, std::uint64_t length, std::byte* dest, std::uint64_t& got) {
        got = 0;
        const std::uint64_t bs = cache_.block();
        std::uint64_t at = offset;
        const std::uint64_t end = offset + length;
        while (at < end) {
            const std::uint64_t index = at / bs;
            BlockCache::Block block = cache_.find(src.uid(), index);
            if (block) {
                counters_.cache_hits.fetch_add(1, std::memory_order_relaxed);
            } else {
                counters_.cache_misses.fetch_add(1, std::memory_order_relaxed);
                auto fresh = std::make_shared<std::vector<std::byte>>(static_cast<std::size_t>(bs));
                std::uint64_t n = 0;
                const Status st = src.read(index * bs, std::span<std::byte>(fresh->data(), fresh->size()), n);
                counters_.source_reads.fetch_add(1, std::memory_order_relaxed);
                if (st != Status::Ok) return st;
                fresh->resize(static_cast<std::size_t>(n));
                block = fresh;
                cache_.insert(src.uid(), index, block, counters_.cache_evictions);
            }
            const std::uint64_t in_block = at - index * bs;
            if (in_block >= block->size()) break;  // the source ended
            const std::uint64_t take = std::min<std::uint64_t>(end - at, block->size() - in_block);
            if (dest) std::memcpy(dest + (at - offset), block->data() + in_block, static_cast<std::size_t>(take));
            got += take;
            at += take;
            if (block->size() < bs) break;
        }
        return Status::Ok;
    }

    bool use_cache(const ReadRequest& r, std::uint64_t available) const {
        if (cache_.budget() == 0u || r.cache == CachePolicy::Bypass) return false;
        if (r.cache == CachePolicy::Fill) return true;
        return available <= config_.cache_max_request;
    }

    // Runs a read whose bytes are in memory or must be read with Source::read (blocking); `inline_call` on the caller's
    // thread. Returns false when a native asynchronous read was started instead (only from a worker).
    bool run_read(const std::shared_ptr<RequestState>& s, bool allow_native) {
        ReadRequest& r = s->request;
        Source& src = *r.source;
        std::uint64_t got = 0;
        Status status = Status::Ok;
        if (s->available != 0u) {
            const std::span<const std::byte> view = src.view();
            if (!view.empty() && view.size() >= r.offset + s->available) {
                std::memcpy(s->dest, view.data() + r.offset, static_cast<std::size_t>(s->available));
                got = s->available;
                counters_.view_copies.fetch_add(1, std::memory_order_relaxed);
            } else if (use_cache(r, s->available)) {
                status = cached_read(src, r.offset, s->available, s->dest, got);
            } else {
#ifdef _WIN32
                if (allow_native && backend_ == Backend::Iocp && start_native(s)) return false;
#else
                (void)allow_native;
#endif
                status = src.read(r.offset, std::span<std::byte>(s->dest, static_cast<std::size_t>(s->available)), got);
                counters_.source_reads.fetch_add(1, std::memory_order_relaxed);
            }
        }
        finish(s, status, got, true);
        return true;
    }

    void run_prefetch(const std::shared_ptr<RequestState>& s) {
        ReadRequest& r = s->request;
        Source& src = *r.source;
        const std::uint64_t size = src.size();
        const std::uint64_t offset = std::min(r.offset, size);
        const std::uint64_t length = r.length == 0u ? size - offset : std::min(r.length, size - offset);
        if (length != 0u) {
            const std::span<const std::byte> view = src.view();
            if (!view.empty() && view.size() >= offset + length) {
                advise_willneed(view.data() + offset, length);
                touch_pages(view.data() + offset, length);
            } else if (cache_.budget() != 0u) {
                // fill the block cache, at most the budget's worth
                std::uint64_t got = 0;
                (void)cached_read(src, offset, std::min(length, cache_.budget()), nullptr, got);
            }
            counters_.prefetches.fetch_add(1, std::memory_order_relaxed);
            counters_.prefetch_bytes.fetch_add(length, std::memory_order_relaxed);
        }
        finish(s, Status::Ok, 0, false);
    }

    void run_job(const std::shared_ptr<RequestState>& s) {
        Status status = Status::Ok;
        try {
            if (s->job) s->job();
        } catch (...) {
            status = Status::IoError;
        }
        counters_.jobs.fetch_add(1, std::memory_order_relaxed);
        finish(s, status, 0, false);
    }

    void execute(const std::shared_ptr<RequestState>& s) {
        s->started = Clock::now();
        atomic_max(counters_.queued_ns_max, ns_between(s->submitted, s->started));
        switch (s->kind) {
            case Kind::Read:
                if (prepare_read(s)) run_read(s, true);
                break;
            case Kind::Prefetch: run_prefetch(s); break;
            case Kind::Job: run_job(s); break;
        }
    }

    // Completes a request: zero fill, counters, callback, waiters. `count_bytes`: got came from the source.
    void finish(const std::shared_ptr<RequestState>& s, Status status, std::uint64_t got, bool count_bytes) {
        const Clock::time_point now = Clock::now();
        Completion c;
        c.status = status;
        c.bytes = got;
        c.length = s->request.length;
        c.id = s->id;
        if (s->started != Clock::time_point{}) {
            c.queued_ns = ns_between(s->submitted, s->started);
            c.service_ns = ns_between(s->started, now);
        }
        if (s->kind == Kind::Read && status == Status::Ok && s->dest != nullptr) {
            if (s->request.zero_fill) {
                if (got < s->request.length)
                    std::memset(s->dest + got, 0, static_cast<std::size_t>(s->request.length - got));
            } else if (s->buffer && got < s->buffer->size()) {
                s->buffer->resize(static_cast<std::size_t>(got));
            }
        }
        if (status == Status::Ok && s->kind == Kind::Read && count_bytes)
            counters_.bytes.fetch_add(got, std::memory_order_relaxed);
        if (status == Status::IoError || status == Status::Refused || status == Status::OutOfRange)
            counters_.failed.fetch_add(1, std::memory_order_relaxed);
        if (status == Status::ShuttingDown) counters_.shut_down.fetch_add(1, std::memory_order_relaxed);
        counters_.completed.fetch_add(1, std::memory_order_relaxed);
        counters_.service_ns.fetch_add(c.service_ns, std::memory_order_relaxed);
        atomic_max(counters_.service_ns_max, c.service_ns);
        c.buffer = s->buffer;
        if (s->request.on_complete) {
            try {
                s->request.on_complete(c);
            } catch (...) {
            }
        }
        // Drop what the request held (the source, the callback, a job and its captures) BEFORE it is seen complete:
        // a waiter, ready() and cancel_or_wait() may then destroy whatever those refer to (API 1.4). Released here
        // on this thread, outside every lock.
        s->request.source.reset();
        s->request.on_complete = nullptr;
        s->job = nullptr;
        {
            std::lock_guard<std::mutex> hold(s->mutex);
            s->completion = std::move(c);
            s->done = true;
            s->phase.store(kDone);
        }
        s->done_cv.notify_all();
    }

    void after_run(const std::shared_ptr<RequestState>& s) {
        std::lock_guard<std::mutex> hold(queue_mutex_);
        --running_;
        if (s->counted_prefetch) {
            --prefetch_running_;
            if (!queues_[static_cast<int>(Priority::Prefetch)].empty()) wake_one_locked();
        }
        if (queued_ == 0 && running_ == 0 && inflight_ == 0) idle_cv_.notify_all();
    }

    // ---- workers ----

    void worker() {
#ifdef _WIN32
        if (backend_ == Backend::Iocp) {
            iocp_worker();
            return;
        }
#endif
        for (;;) {
            std::shared_ptr<RequestState> s;
            {
                std::unique_lock<std::mutex> hold(queue_mutex_);
                queue_cv_.wait(hold, [&] { return stopping_ || claimable_locked(); });
                s = pop_locked();
                if (!s) {
                    if (stopping_) return;
                    continue;
                }
            }
            execute(s);
            after_run(s);
        }
    }

#ifdef _WIN32
    void iocp_worker() {
        for (;;) {
            DWORD n = 0;
            ULONG_PTR key = 0;
            OVERLAPPED* ov = nullptr;
            const BOOL ok = GetQueuedCompletionStatus(port_, &n, &key, &ov, INFINITE);
            if (ov != nullptr && key == kKeyIo) {
                complete_native(reinterpret_cast<NativeOp*>(ov), ok ? n : 0u, ok ? 0u : GetLastError());
                continue;
            }
            if (!ok) continue;
            if (key == kKeyExit) return;
            if (key == kKeyWake) {
                std::shared_ptr<RequestState> s;
                {
                    std::lock_guard<std::mutex> hold(queue_mutex_);
                    s = pop_locked();
                }
                if (s) {
                    execute(s);
                    after_run(s);
                }
            }
        }
    }

    // Associates a host handle with the port once. False when it cannot be (another engine's port owns it).
    bool associate(void* handle) {
        std::lock_guard<std::mutex> hold(assoc_mutex_);
        const auto it = associated_.find(handle);
        if (it != associated_.end()) return it->second;
        const bool ok = CreateIoCompletionPort(static_cast<HANDLE>(handle), port_, kKeyIo, 0) == port_;
        associated_[handle] = ok;
        return ok;
    }

    bool start_native(const std::shared_ptr<RequestState>& s) {
        const Source::Native native = s->request.source->native();
        if (native.handle == nullptr) return false;
        if (inflight_.load() >= config_.max_inflight_native) return false;
        if (!associate(native.handle)) return false;
        const std::uint64_t chunk = std::clamp<std::uint64_t>(config_.max_chunk, 4096u, 0xFFFF0000ull);
        const std::uint64_t pieces = (s->available + chunk - 1u) / chunk;
        s->pieces_left.store(pieces);
        {
            std::lock_guard<std::mutex> hold(queue_mutex_);
            inflight_ += 1;
            atomic_max(counters_.inflight_native_max, inflight_);
        }
        counters_.native_reads.fetch_add(1, std::memory_order_relaxed);
        for (std::uint64_t i = 0; i < pieces; ++i) {
            auto* op = new NativeOp();
            op->state = s;
            op->dest_offset = i * chunk;
            op->length = static_cast<std::uint32_t>(std::min(chunk, s->available - i * chunk));
            const std::uint64_t at = native.base + s->request.offset + op->dest_offset;
            op->overlapped.Offset = static_cast<DWORD>(at);
            op->overlapped.OffsetHigh = static_cast<DWORD>(at >> 32);
            const BOOL ok = ReadFile(static_cast<HANDLE>(native.handle), s->dest + op->dest_offset, op->length,
                                     nullptr, &op->overlapped);
            if (!ok) {
                const DWORD err = GetLastError();
                if (err != ERROR_IO_PENDING) {
                    // no completion packet will come for this piece
                    complete_native(op, 0u, err == ERROR_HANDLE_EOF ? 0u : err);
                }
            }
        }
        return true;
    }

    void complete_native(NativeOp* op, std::uint32_t n, std::uint32_t error) {
        std::shared_ptr<RequestState> s = std::move(op->state);
        if (error != 0u && error != ERROR_HANDLE_EOF) s->native_failed.store(true);
        if (n < op->length)  // a short piece: zero the rest so the delivered bytes have no hole
            std::memset(s->dest + op->dest_offset + n, 0, op->length - n);
        s->native_got.fetch_add(n);
        delete op;
        if (s->pieces_left.fetch_sub(1) != 1u) return;
        finish(s, s->native_failed.load() ? Status::IoError : Status::Ok, s->native_got.load(), true);
        std::lock_guard<std::mutex> hold(queue_mutex_);
        inflight_ -= 1;
        if (queued_ == 0 && running_ == 0 && inflight_ == 0) idle_cv_.notify_all();
    }
#endif

    // ---- synchronous reads ----

    // The hot path of every game read (device_read -> storage -> here): a source with a view, a caller-owned
    // destination, no callback. One copy on the caller's thread, the counters, no request object. False: take the
    // general path.
    bool fast_read(const ReadRequest& r, Completion& out) {
        if (!config_.inline_view_reads || !r.source || r.dest == nullptr || r.on_complete) return false;
        if (r.length != 0u && r.offset > std::numeric_limits<std::uint64_t>::max() - r.length) return false;
        const std::span<const std::byte> view = r.source->view();
        if (view.empty()) return false;
        const std::uint64_t size = r.source->size();
        if (!r.zero_fill && (r.offset > size || (r.offset == size && r.length != 0u))) return false;
        const std::uint64_t available = r.offset < size ? std::min(r.length, size - r.offset) : 0u;
        if (view.size() < r.offset + available) return false;
        if (available) std::memcpy(r.dest, view.data() + r.offset, static_cast<std::size_t>(available));
        if (r.zero_fill && available < r.length)
            std::memset(r.dest + available, 0, static_cast<std::size_t>(r.length - available));
        out = Completion{};
        out.status = Status::Ok;
        out.bytes = available;
        out.length = r.length;
        out.id = next_id_.fetch_add(1, std::memory_order_relaxed);
        counters_.submitted.fetch_add(1, std::memory_order_relaxed);
        counters_.sync_reads.fetch_add(1, std::memory_order_relaxed);
        counters_.sync_inline.fetch_add(1, std::memory_order_relaxed);
        counters_.view_copies.fetch_add(1, std::memory_order_relaxed);
        counters_.completed.fetch_add(1, std::memory_order_relaxed);
        counters_.bytes.fetch_add(available, std::memory_order_relaxed);
        return true;
    }

    Completion read_sync(const std::shared_ptr<RequestState>& s) {
        counters_.sync_reads.fetch_add(1, std::memory_order_relaxed);
        counters_.submitted.fetch_add(1, std::memory_order_relaxed);
        const ReadRequest& r = s->request;
        bool go_inline = config_.inline_view_reads || backend_ != Backend::Iocp;
        if (r.source && backend_ == Backend::Iocp && r.length != 0u) {
            // a host file without a view is better served by the port (and counted as a native read)
            const std::span<const std::byte> view = r.source->view();
            if (view.empty() && !use_cache(r, r.length) && r.source->native().handle != nullptr) go_inline = false;
        }
        if (go_inline) {
            int expected = kQueued;
            s->phase.compare_exchange_strong(expected, kRunning);
            s->started = Clock::now();
            if (prepare_read(s)) run_read(s, false);
            counters_.sync_inline.fetch_add(1, std::memory_order_relaxed);
            std::lock_guard<std::mutex> hold(s->mutex);
            return s->completion;
        }
        counters_.submitted.fetch_sub(1, std::memory_order_relaxed);  // enqueue counts it
        enqueue(s);
        return wait(s, true);
    }

    Completion wait(const std::shared_ptr<RequestState>& s, bool boost) {
        if (boost && s->phase.load() == kQueued) raise(s, Priority::Critical, true);
        const Clock::time_point t0 = Clock::now();
        std::unique_lock<std::mutex> hold(s->mutex);
        s->done_cv.wait(hold, [&] { return s->done; });
        counters_.wait_ns.fetch_add(ns_between(t0, Clock::now()), std::memory_order_relaxed);
        return s->completion;
    }

    void drain() {
        std::unique_lock<std::mutex> hold(queue_mutex_);
        idle_cv_.wait(hold, [&] { return queued_ == 0 && running_ == 0 && inflight_ == 0; });
    }

    void shutdown() {
        std::call_once(workers_once_, [] {});  // no worker may start after this
        std::vector<std::shared_ptr<RequestState>> abandoned;
        {
            std::lock_guard<std::mutex> hold(queue_mutex_);
            if (stopping_) return;
            stopping_ = true;
            for (auto& q : queues_) {
                for (auto& s : q) {
                    int expected = kQueued;
                    if (s->phase.compare_exchange_strong(expected, kDone)) {
                        --queued_;
                        abandoned.push_back(s);
                    }
                }
                q.clear();
            }
            prefetch_keys_.clear();
        }
        for (auto& s : abandoned) finish(s, Status::ShuttingDown, 0, false);
        {
            // running requests (and native reads in flight) finish first
            std::unique_lock<std::mutex> hold(queue_mutex_);
            idle_cv_.wait(hold, [&] { return running_ == 0 && inflight_ == 0; });
        }
#ifdef _WIN32
        if (backend_ == Backend::Iocp)
            for (std::size_t i = 0; i < workers_.size(); ++i) PostQueuedCompletionStatus(port_, 0, kKeyExit, nullptr);
#endif
        queue_cv_.notify_all();
        for (auto& t : workers_)
            if (t.joinable()) t.join();
        workers_.clear();
#ifdef _WIN32
        if (port_ != nullptr) CloseHandle(port_);
        port_ = nullptr;
#endif
    }

    Engine::Stats stats() const {
        Engine::Stats st;
        const auto L = [](const std::atomic<std::uint64_t>& a) { return a.load(std::memory_order_relaxed); };
        st.submitted = L(counters_.submitted);
        st.completed = L(counters_.completed);
        st.cancelled = L(counters_.cancelled);
        st.failed = L(counters_.failed);
        st.shut_down = L(counters_.shut_down);
        st.sync_reads = L(counters_.sync_reads);
        st.sync_inline = L(counters_.sync_inline);
        st.bytes = L(counters_.bytes);
        st.view_copies = L(counters_.view_copies);
        st.native_reads = L(counters_.native_reads);
        st.source_reads = L(counters_.source_reads);
        st.jobs = L(counters_.jobs);
        st.cache_hits = L(counters_.cache_hits);
        st.cache_misses = L(counters_.cache_misses);
        st.cache_evictions = L(counters_.cache_evictions);
        st.cache_resident = cache_.resident();
        st.cache_budget = cache_.budget();
        st.prefetches = L(counters_.prefetches);
        st.prefetch_bytes = L(counters_.prefetch_bytes);
        st.prefetch_dropped = L(counters_.prefetch_dropped);
        st.prefetch_coalesced = L(counters_.prefetch_coalesced);
        st.boosts = L(counters_.boosts);
        st.queue_depth_max = L(counters_.queue_depth_max);
        st.inflight_native_max = L(counters_.inflight_native_max);
        st.wait_ns = L(counters_.wait_ns);
        st.service_ns = L(counters_.service_ns);
        st.service_ns_max = L(counters_.service_ns_max);
        st.queued_ns_max = L(counters_.queued_ns_max);
        {
            std::lock_guard<std::mutex> hold(queue_mutex_);
            st.queue_depth = queued_;
        }
        return st;
    }

    BlockCache& cache() noexcept { return cache_; }
    Counters& counters() noexcept { return counters_; }

private:
    Engine::Config config_;
    Backend backend_ = Backend::Threads;
    BlockCache cache_;
    Counters counters_;
    std::atomic<std::uint64_t> next_id_{1};
    mutable std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::condition_variable idle_cv_;
    std::array<std::deque<std::shared_ptr<RequestState>>, kPriorityCount> queues_;
    std::unordered_set<std::uint64_t> prefetch_keys_;
    std::uint64_t queued_ = 0;
    std::uint64_t running_ = 0;
    unsigned prefetch_running_ = 0;
    std::atomic<std::uint64_t> inflight_{0};
    bool stopping_ = false;
    std::vector<std::thread> workers_;
    unsigned worker_count_ = 0;
    std::once_flag workers_once_;
#ifdef _WIN32
    HANDLE port_ = nullptr;
    std::mutex assoc_mutex_;
    std::unordered_map<void*, bool> associated_;
#endif
};

class EngineImpl {
public:
    explicit EngineImpl(const Engine::Config& config) : core(std::make_shared<Core>(config)) { core->start(); }
    static Ticket ticket(std::shared_ptr<RequestState> s) { return Ticket(std::move(s)); }
    static const std::shared_ptr<RequestState>& state(const Ticket& t) { return t.state_; }
    std::shared_ptr<Core> core;
};

}  // namespace detail

// ---- Ticket ---------------------------------------------------------------------------------------------------------

std::uint64_t Ticket::id() const noexcept { return state_ ? state_->id : 0u; }

bool Ticket::ready() const noexcept {
    if (!state_ || state_->phase.load() != detail::kDone) return false;
    std::lock_guard<std::mutex> hold(state_->mutex);
    return state_->done;
}

Status Ticket::status() const noexcept {
    if (!state_) return Status::Refused;
    std::lock_guard<std::mutex> hold(state_->mutex);
    return state_->done ? state_->completion.status : Status::Pending;
}

Completion Ticket::wait() const {
    if (!state_) {
        Completion c;
        c.status = Status::Refused;
        return c;
    }
    if (auto core = state_->core.lock()) return core->wait(state_, true);
    std::unique_lock<std::mutex> hold(state_->mutex);
    state_->done_cv.wait(hold, [&] { return state_->done; });
    return state_->completion;
}

std::optional<Completion> Ticket::wait_for(std::chrono::nanoseconds timeout) const {
    if (!state_) return std::nullopt;
    std::unique_lock<std::mutex> hold(state_->mutex);
    if (!state_->done_cv.wait_for(hold, timeout, [&] { return state_->done; })) return std::nullopt;
    return state_->completion;
}

bool Ticket::cancel() const {
    if (!state_) return false;
    if (auto core = state_->core.lock()) return core->cancel(state_);
    return false;
}

Completion Ticket::cancel_or_wait() const {
    if (!state_) {
        Completion c;
        c.status = Status::Refused;
        return c;
    }
    if (auto core = state_->core.lock()) {
        (void)core->cancel(state_);         // queued: completes Cancelled here; running or done: false
        return core->wait(state_, false);   // returns once finish() has released the request's holdings
    }
    // the engine is gone: its shutdown completed every request
    std::unique_lock<std::mutex> hold(state_->mutex);
    state_->done_cv.wait(hold, [&] { return state_->done; });
    return state_->completion;
}

void Ticket::raise(Priority priority) const {
    if (!state_) return;
    if (auto core = state_->core.lock()) core->raise(state_, priority, false);
}

// ---- Engine -----------------------------------------------------------------------------------------------------------

Engine::Engine() : Engine(Config{}) {}
Engine::Engine(const Config& config) : impl_(std::make_unique<detail::EngineImpl>(config)) {}
Engine::~Engine() { shutdown(); }

Engine& Engine::shared() {
    static Engine engine([] {
        Config c;
        if (const char* b = std::getenv("NIO_BACKEND")) {
            const std::string v = b;
            if (v == "threads") c.backend = Backend::Threads;
            else if (v == "iocp") c.backend = Backend::Iocp;
            else if (v == "io_uring") c.backend = Backend::IoUring;
        }
        if (const char* w = std::getenv("NIO_WORKERS")) c.workers = static_cast<unsigned>(std::strtoul(w, nullptr, 10));
        if (const char* m = std::getenv("NIO_CACHE_MB")) c.cache_budget = std::strtoull(m, nullptr, 10) << 20;
        c.name = "nio";
        return c;
    }());
    return engine;
}

Backend Engine::backend() const noexcept { return impl_->core->backend(); }
const Engine::Config& Engine::config() const noexcept { return impl_->core->config(); }
unsigned Engine::workers() const noexcept { return impl_->core->workers(); }

Ticket Engine::submit(ReadRequest request) {
    auto& core = *impl_->core;
    auto s = core.make_state(detail::Kind::Read, request.priority);
    s->request = std::move(request);
    core.enqueue(s);
    return detail::EngineImpl::ticket(std::move(s));
}

Completion Engine::read(ReadRequest request) {
    auto& core = *impl_->core;
    Completion fast;
    if (core.fast_read(request, fast)) return fast;
    auto s = core.make_state(detail::Kind::Read, Priority::Critical);
    s->request = std::move(request);
    s->request.priority = Priority::Critical;
    return core.read_sync(s);
}

Completion Engine::read_all(const SourcePtr& source, Priority priority) {
    ReadRequest r;
    r.source = source;
    r.length = source ? source->size() : 0u;
    r.priority = priority;
    if (priority == Priority::Critical) return read(std::move(r));
    return submit(std::move(r)).wait();
}

void Engine::prefetch(const SourcePtr& source, std::uint64_t offset, std::uint64_t length) {
    if (!source) return;
    auto& core = *impl_->core;
    auto s = core.make_state(detail::Kind::Prefetch, Priority::Prefetch);
    s->request.source = source;
    s->request.offset = offset;
    s->request.length = length;
    s->request.priority = Priority::Prefetch;
    const std::uint64_t key = (source->uid() * 0x9E3779B97F4A7C15ull) ^ (offset * 0xC2B2AE3D27D4EB4Full) ^ length;
    if (!core.admit_prefetch(s, key == 0u ? 1u : key)) return;
    core.enqueue(s);
}

Ticket Engine::post(Priority priority, std::function<void()> job, std::uint64_t group) {
    auto& core = *impl_->core;
    auto s = core.make_state(detail::Kind::Job, priority);
    s->job = std::move(job);
    s->request.priority = priority;
    s->request.group = group;
    core.enqueue(s);
    return detail::EngineImpl::ticket(std::move(s));
}

std::size_t Engine::cancel_group(std::uint64_t group) { return impl_->core->cancel_group(group); }
void Engine::drain() { impl_->core->drain(); }
void Engine::shutdown() {
    if (impl_) impl_->core->shutdown();
}

void Engine::set_cache_budget(std::uint64_t bytes) {
    impl_->core->cache().set_budget(bytes, impl_->core->counters().cache_evictions);
}
void Engine::clear_cache() { impl_->core->cache().clear(); }

Engine::Stats Engine::stats() const noexcept { return impl_->core->stats(); }

std::string Engine::report_line() const {
    const Stats s = stats();
    char line[640];
    std::snprintf(line, sizeof(line),
                  "[nio] backend %s workers %u requests %llu completed %llu sync %llu (inline %llu) bytes %llu "
                  "view %llu native %llu source %llu cache hit %llu miss %llu evict %llu resident %llu/%llu "
                  "prefetch %llu (%llu bytes, dropped %llu, coalesced %llu) jobs %llu cancelled %llu failed %llu "
                  "boosts %llu depth-max %llu wait-ms %.3f service-max-ms %.3f",
                  std::string(to_string(backend())).c_str(), workers(), static_cast<unsigned long long>(s.submitted),
                  static_cast<unsigned long long>(s.completed), static_cast<unsigned long long>(s.sync_reads),
                  static_cast<unsigned long long>(s.sync_inline), static_cast<unsigned long long>(s.bytes),
                  static_cast<unsigned long long>(s.view_copies), static_cast<unsigned long long>(s.native_reads),
                  static_cast<unsigned long long>(s.source_reads), static_cast<unsigned long long>(s.cache_hits),
                  static_cast<unsigned long long>(s.cache_misses), static_cast<unsigned long long>(s.cache_evictions),
                  static_cast<unsigned long long>(s.cache_resident), static_cast<unsigned long long>(s.cache_budget),
                  static_cast<unsigned long long>(s.prefetches), static_cast<unsigned long long>(s.prefetch_bytes),
                  static_cast<unsigned long long>(s.prefetch_dropped),
                  static_cast<unsigned long long>(s.prefetch_coalesced), static_cast<unsigned long long>(s.jobs),
                  static_cast<unsigned long long>(s.cancelled), static_cast<unsigned long long>(s.failed),
                  static_cast<unsigned long long>(s.boosts), static_cast<unsigned long long>(s.queue_depth_max),
                  static_cast<double>(s.wait_ns) / 1e6, static_cast<double>(s.service_ns_max) / 1e6);
    return line;
}

}  // namespace nio
