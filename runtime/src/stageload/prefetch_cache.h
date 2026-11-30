#pragma once

// Host-side prefetch cache for stage loads (docs/distance-streaming/stageload/README.md, "Prefetch").
//
// Modern mechanics, not observable by the game: while the guest runs its original stage-load flow (every read in its
// own order and pass, every allocation on its own heap), host worker threads read the files the loader plan names
// ahead of the guest into host memory. A guest-side file layer (the asyncio piece's sync / background reader, or the
// Far World world cache's Sources::read) asks `lookup` / `read` first; a hit hands over the same bytes the disc
// holds, a miss falls back to the file system. Contract (why it cannot change guest-visible order):
//   - the cache never issues, reorders, drops or completes a GUEST request: it has no access to guest memory, the task
//     tree or the read queue, and the guest's pass counts do not depend on read time (RE 06 2.4: the 30-pass pause
//     and the readiness gates count passes, not milliseconds; the guest waits on completions it posts itself);
//   - bytes are the files' bytes (read through the same Reader the fallback uses), so a hit and a miss are
//     indistinguishable to the caller;
//   - memory is host memory under a budget (default 512 MiB), LRU-evicted, with the boot-resident files and the
//     current stage pinned; nothing is allocated on the guest heap.
//
// Thread use: every public function may be called from any thread.

#include "stageload/stage_manifest.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace stageload {

using Bytes = std::vector<std::uint8_t>;
using SharedBytes = std::shared_ptr<const Bytes>;

class PrefetchCache {
public:
    /// Reads one file's bytes (path relative to the disc's files root); false when it does not exist.
    using Reader = std::function<bool(const std::string& path, Bytes& out)>;

    struct Options {
        std::size_t budget_bytes = std::size_t{512} << 20;  // 0 = unbounded
        unsigned workers = 2;
    };

    struct Stats {
        std::uint64_t hits = 0, misses = 0, prefetched = 0, absent = 0, evictions = 0;
        std::size_t bytes = 0, peak_bytes = 0, queued = 0;
    };

    PrefetchCache(Options options, Reader reader);
    ~PrefetchCache();
    PrefetchCache(const PrefetchCache&) = delete;
    PrefetchCache& operator=(const PrefetchCache&) = delete;

    /// Queues every file of the plan in plan order (already cached or queued files are skipped). The plan's files are
    /// pinned until the next begin_stage / end_stage.
    void prefetch(const LoaderPlan& plan);
    /// Queues one file (front = before everything queued).
    void request(const std::string& path, bool front = false);
    /// Pins a file for the whole session (the boot-resident archives).
    void pin(const std::string& path);

    /// Non-blocking: the bytes when cached, else nullptr.
    SharedBytes lookup(const std::string& path);
    /// The bytes: cached, or waited for when queued / in flight, or read through the Reader now (and cached).
    /// nullptr when the file does not exist. The miss path is the plain file read the caller would have made.
    SharedBytes read(const std::string& path);

    /// The stage ends (StageManager teardown): drops the queue and unpins the stage's files (they stay cached until
    /// evicted, so a restart of the same stage hits).
    void end_stage();
    /// Blocks until the queue is empty and no read is in flight (tests, tools).
    void drain();

    Stats stats() const;

private:
    struct Entry {
        SharedBytes bytes;      // null while loading or absent
        bool loading = false;
        bool absent = false;
        bool stage_pin = false, session_pin = false;
        std::list<std::string>::iterator lru;
    };

    void worker();
    void insert_locked(const std::string& path, SharedBytes bytes);
    void evict_locked();
    void touch_locked(const std::string& path, Entry& e);

    Options options_;
    Reader reader_;
    mutable std::mutex mutex_;
    std::condition_variable work_, done_;
    std::deque<std::string> queue_;
    std::unordered_map<std::string, Entry> entries_;
    std::list<std::string> lru_;  // front = most recently used
    unsigned in_flight_ = 0;
    bool stopping_ = false;
    Stats stats_;
    std::vector<std::thread> threads_;
};

}  // namespace stageload
