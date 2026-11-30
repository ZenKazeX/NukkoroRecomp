// io-callers' I/O port over today's asset system. Contract: include/gekko/io_port.h, docs/io/io-callers/README.md.
// The one file to change when the nio engine (rewrite/io-core) lands: ReadPort over nio.

#include "gekko/io_port.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stop_token>
#include <thread>
#include <unordered_map>
#include <vector>

#include "gekko/asset_mount.h"
#include "gekko/asset_providers.h"

namespace gekko::io {

namespace {

u64 now_ns() {
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
}

class DevicePort final : public ReadPort {
public:
    DevicePort(assets::AssetSystem& assets, unsigned workers) : assets_(assets) {
        workers = std::max(1u, workers);
        for (unsigned i = 0; i < workers; ++i)
            workers_.emplace_back([this](std::stop_token stop) { work(stop); });
    }
    ~DevicePort() override {
        for (auto& w : workers_) w.request_stop();
        wake_.notify_all();
        workers_.clear();  // joins
    }

    Ticket submit(assets::AssetId id, Priority priority) override {
        if (!id.valid()) return 0u;
        std::lock_guard lock(mutex_);
        const Ticket t = ++next_;
        requests_.emplace(t, Request{id, priority, State::Queued, false});
        queues_[static_cast<std::size_t>(priority)].push_back(t);
        ++stats_.submitted;
        stats_.max_queued = std::max<u64>(stats_.max_queued, queues_[0].size() + queues_[1].size());
        wake_.notify_one();
        return t;
    }

    bool wait(Ticket ticket) override {
        if (ticket == 0u) return true;
        std::unique_lock lock(mutex_);
        auto it = requests_.find(ticket);
        if (it == requests_.end()) return true;
        ++stats_.waits;
        const u64 started = now_ns();
        bool ok = true;
        if (it->second.state == State::Queued) {
            // Still queued: run it here (a wait never sits behind other requests).
            ++stats_.waits_stolen;
            auto& q = queues_[static_cast<std::size_t>(it->second.priority)];
            q.erase(std::find(q.begin(), q.end(), ticket));
            it->second.state = State::Running;
            const assets::AssetId id = it->second.id;
            lock.unlock();
            u64 bytes = 0u, pages = 0u;
            ok = make_resident(id, bytes, pages, std::stop_token{});
            lock.lock();
            finish(ticket, ok, bytes, pages, 0u);
        } else {
            if (it->second.state == State::Running) ++stats_.waits_blocked;
            done_.wait(lock, [&] {
                auto r = requests_.find(ticket);
                return r == requests_.end() || r->second.state == State::Done;
            });
            auto r = requests_.find(ticket);
            ok = r == requests_.end() || r->second.ok;
        }
        requests_.erase(ticket);  // a wait consumes the ticket
        const u64 ns = now_ns() - started;
        stats_.wait_ns += ns;
        stats_.wait_ns_max = std::max(stats_.wait_ns_max, ns);
        return ok;
    }

    Settled settle(Ticket ticket) override {
        std::lock_guard lock(mutex_);
        auto it = requests_.find(ticket);
        if (it == requests_.end()) return Settled::Ready;
        if (it->second.state == State::Done) {
            ++stats_.settled_ready;
            requests_.erase(it);
            return Settled::Ready;
        }
        if (it->second.state == State::Queued && it->second.priority != Priority::Publication) {
            auto& q = queues_[static_cast<std::size_t>(it->second.priority)];
            q.erase(std::find(q.begin(), q.end(), ticket));
            it->second.priority = Priority::Publication;
            queues_[0].push_front(ticket);  // to the front: the copy is happening now
            wake_.notify_one();
        } else if (it->second.state == State::Queued) {
            auto& q = queues_[0];
            q.erase(std::find(q.begin(), q.end(), ticket));
            q.push_front(ticket);
        }
        it->second.forget = true;  // finishes in the background; nobody waits for it
        ++stats_.settled_in_flight;
        return Settled::InFlight;
    }

    bool ready(Ticket ticket) const override {
        std::lock_guard lock(mutex_);
        auto it = requests_.find(ticket);
        return it == requests_.end() || it->second.state == State::Done || it->second.forget;  // settled: consumed
    }

    void cancel(Ticket ticket) override {
        if (ticket == 0u) return;
        std::lock_guard lock(mutex_);
        auto it = requests_.find(ticket);
        if (it == requests_.end()) return;
        ++stats_.cancelled;
        if (it->second.state == State::Queued) {
            auto& q = queues_[static_cast<std::size_t>(it->second.priority)];
            q.erase(std::find(q.begin(), q.end(), ticket));
            requests_.erase(it);
        } else if (it->second.state == State::Running) {
            it->second.forget = true;  // the worker drops it when it completes
        } else {
            requests_.erase(it);
        }
    }

    void drain_for_test() override {
        std::unique_lock lock(mutex_);
        done_.wait(lock, [&] { return queues_[0].empty() && queues_[1].empty() && running_ == 0u; });
    }

    Stats stats() const override {
        std::lock_guard lock(mutex_);
        return stats_;
    }

private:
    enum class State : u8 { Queued, Running, Done };
    struct Request {
        assets::AssetId id;
        Priority priority;
        State state;
        bool ok;
        bool forget = false;
    };

    // The real I/O: the asset's bytes resident in this process (large asynchronous reads by the OS, then one touch
    // per page so the game thread's copy takes no fault). Host memory only.
    bool make_resident(assets::AssetId id, u64& bytes, u64& pages, std::stop_token stop) {
        constexpr u64 kPage = 0x1000u;
        const assets::AssetHandle handle = assets_.resources().acquire(id);
        if (!handle.valid() || handle.bytes().data == nullptr) return handle.valid() && handle.bytes().size == 0u;
        const u8* data = handle.bytes().data;
        bytes = handle.bytes().size;
        assets::prefault_range(data, bytes);
        volatile u8 sink = 0u;
        for (u64 at = 0; at < bytes && !stop.stop_requested(); at += kPage, ++pages) sink = sink + data[at];
        (void)sink;
        return true;
    }

    // Under the lock.
    void finish(Ticket ticket, bool ok, u64 bytes, u64 pages, u64 ns) {
        auto it = requests_.find(ticket);
        if (ok) {
            ++stats_.completed;
            stats_.bytes += bytes;
            stats_.pages += pages;
        } else {
            ++stats_.failed;
        }
        stats_.worker_ns += ns;
        if (it != requests_.end()) {
            if (it->second.forget) {
                requests_.erase(it);
            } else {
                it->second.state = State::Done;
                it->second.ok = ok;
            }
        }
        done_.notify_all();
    }

    void work(std::stop_token stop) {
        for (;;) {
            Ticket t = 0u;
            assets::AssetId id{};
            {
                std::unique_lock lock(mutex_);
                if (!wake_.wait(lock, stop, [this] { return !queues_[0].empty() || !queues_[1].empty(); })) return;
                auto& q = !queues_[0].empty() ? queues_[0] : queues_[1];
                t = q.front();
                q.pop_front();
                auto it = requests_.find(t);
                it->second.state = State::Running;
                id = it->second.id;
                ++running_;
            }
            const u64 started = now_ns();
            u64 bytes = 0u, pages = 0u;
            const bool ok = make_resident(id, bytes, pages, stop);
            std::lock_guard lock(mutex_);
            --running_;
            finish(t, ok, bytes, pages, now_ns() - started);
        }
    }

    assets::AssetSystem& assets_;
    mutable std::mutex mutex_;
    std::condition_variable_any wake_;
    std::condition_variable done_;
    std::deque<Ticket> queues_[2];
    std::unordered_map<Ticket, Request> requests_;
    Ticket next_ = 0u;
    unsigned running_ = 0u;
    Stats stats_;
    std::vector<std::jthread> workers_;  // last: stopped and joined first
};

}  // namespace

std::unique_ptr<ReadPort> make_device_port(assets::AssetSystem& assets, unsigned workers) {
    return std::make_unique<DevicePort>(assets, workers);
}

}  // namespace gekko::io
