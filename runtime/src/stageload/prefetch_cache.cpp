// Host-side prefetch cache (prefetch_cache.h).

#include "stageload/prefetch_cache.h"

#include <algorithm>

namespace stageload {

PrefetchCache::PrefetchCache(Options options, Reader reader) : options_(options), reader_(std::move(reader)) {
    const unsigned n = std::max(1u, options_.workers);
    for (unsigned i = 0; i < n; ++i) threads_.emplace_back([this] { worker(); });
}

PrefetchCache::~PrefetchCache() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        queue_.clear();
    }
    work_.notify_all();
    for (std::thread& t : threads_) t.join();
}

void PrefetchCache::touch_locked(const std::string& path, Entry& e) {
    if (e.lru != lru_.end()) lru_.erase(e.lru);
    lru_.push_front(path);
    e.lru = lru_.begin();
}

void PrefetchCache::insert_locked(const std::string& path, SharedBytes bytes) {
    Entry& e = entries_[path];
    e.loading = false;
    if (!bytes) {
        e.absent = true;
        ++stats_.absent;
        return;
    }
    stats_.bytes += bytes->size();
    stats_.peak_bytes = std::max(stats_.peak_bytes, stats_.bytes);
    e.bytes = std::move(bytes);
    e.absent = false;
    touch_locked(path, e);
    evict_locked();
}

void PrefetchCache::evict_locked() {
    if (options_.budget_bytes == 0u) return;
    // least recently used first; pinned files are never evicted
    for (auto it = lru_.end(); stats_.bytes > options_.budget_bytes && it != lru_.begin();) {
        --it;
        Entry& e = entries_.at(*it);
        if (e.stage_pin || e.session_pin || !e.bytes) continue;
        stats_.bytes -= e.bytes->size();
        e.bytes.reset();
        ++stats_.evictions;
        const std::string key = *it;
        it = lru_.erase(it);
        entries_.erase(key);
    }
}

void PrefetchCache::request(const std::string& path, bool front) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto [it, fresh] = entries_.try_emplace(path);
        if (fresh) it->second.lru = lru_.end();
        Entry& e = it->second;
        if (e.bytes || e.loading || e.absent) return;
        e.loading = true;
        if (front) queue_.push_front(path);
        else queue_.push_back(path);
        stats_.queued = queue_.size();
    }
    work_.notify_one();
}

void PrefetchCache::prefetch(const LoaderPlan& plan) {
    for (const PlanItem& item : plan.items) {
        request(item.path);
        std::lock_guard<std::mutex> lock(mutex_);
        entries_[item.path].stage_pin = true;
    }
}

void PrefetchCache::pin(const std::string& path) {
    request(path);
    std::lock_guard<std::mutex> lock(mutex_);
    entries_[path].session_pin = true;
}

SharedBytes PrefetchCache::lookup(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(path);
    if (it == entries_.end() || !it->second.bytes) return nullptr;
    ++stats_.hits;
    touch_locked(path, it->second);
    return it->second.bytes;
}

SharedBytes PrefetchCache::read(const std::string& path) {
    {
        std::unique_lock<std::mutex> lock(mutex_);
        auto it = entries_.find(path);
        if (it != entries_.end() && it->second.loading) {
            // queued or in flight: move it to the front and wait for it
            if (const auto q = std::find(queue_.begin(), queue_.end(), path); q != queue_.end()) {
                queue_.erase(q);
                queue_.push_front(path);
                work_.notify_one();
            }
            done_.wait(lock, [&] {
                const auto e = entries_.find(path);
                return e == entries_.end() || !e->second.loading;
            });
            it = entries_.find(path);
        }
        if (it != entries_.end() && it->second.bytes) {
            ++stats_.hits;
            touch_locked(path, it->second);
            return it->second.bytes;
        }
        if (it != entries_.end() && it->second.absent) {
            ++stats_.hits;
            return nullptr;
        }
        ++stats_.misses;
    }
    auto bytes = std::make_shared<Bytes>();
    const bool ok = reader_(path, *bytes);
    std::lock_guard<std::mutex> lock(mutex_);
    auto [it, fresh] = entries_.try_emplace(path);
    if (fresh) it->second.lru = lru_.end();
    insert_locked(path, ok ? SharedBytes(std::move(bytes)) : nullptr);
    const auto e = entries_.find(path);
    return e == entries_.end() ? nullptr : e->second.bytes;
}

void PrefetchCache::end_stage() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const std::string& path : queue_) {
        if (auto it = entries_.find(path); it != entries_.end() && !it->second.bytes) entries_.erase(it);
    }
    queue_.clear();
    stats_.queued = 0;
    for (auto& [path, e] : entries_) e.stage_pin = false;
    evict_locked();
    done_.notify_all();
}

void PrefetchCache::drain() {
    std::unique_lock<std::mutex> lock(mutex_);
    done_.wait(lock, [&] { return queue_.empty() && in_flight_ == 0u; });
}

PrefetchCache::Stats PrefetchCache::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

void PrefetchCache::worker() {
    for (;;) {
        std::string path;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            work_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            path = std::move(queue_.front());
            queue_.pop_front();
            stats_.queued = queue_.size();
            ++in_flight_;
        }
        auto bytes = std::make_shared<Bytes>();
        const bool ok = reader_(path, *bytes);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            --in_flight_;
            if (const auto it = entries_.find(path); it != entries_.end() && it->second.loading) {
                insert_locked(path, ok ? SharedBytes(std::move(bytes)) : nullptr);
                ++stats_.prefetched;
            }
        }
        done_.notify_all();
    }
}

}  // namespace stageload
