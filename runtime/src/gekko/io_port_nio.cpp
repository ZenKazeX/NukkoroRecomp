// io-callers' I/O port on the nio engine (rewrite/io-core, docs/io/NIO_API.md 1.0). Contract: include/gekko/io_port.h.
//
// This is the "one-file switch" of the brief: CMakeLists.txt compiles THIS file instead of io_port.cpp as soon as the
// nio engine is in the tree (runtime/src/nio/engine.cpp exists - after the coordinator merges rewrite/io-core). Until
// then it is checked against rewrite/io-core's headers only (a syntax build with that tree's include directory; see
// docs/io/io-callers/README.md section 6), never vendored, so the merge has nothing to reconcile here.
//
// A request is a host job on the process engine (gekko::nio_assets::engine(), Engine::post) that makes the asset's
// bytes resident exactly as device_read will copy them: nio_assets::source(id) (declared size, replacements, read
// patch), its mapped view advised (advise_willneed) and touched. The engine's priorities, cancellation and telemetry
// apply; settle() is the publication point's choice (ready / wait on a running job / cancel a queued one).

#include "gekko/io_port.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "gekko/asset_mount.h"
#include "gekko/nio_assets.h"
#include "nio/engine.h"
#include "nio/source.h"

namespace gekko::io {

namespace {

u64 now_ns() {
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
}

class NioPort final : public ReadPort {
public:
    explicit NioPort(assets::AssetSystem& assets) : assets_(assets), engine_(nio_assets::engine()) {}
    // No job outlives the port. Ticket::cancel() does not stop a job that is already running, and a job reads the
    // asset system through its source (AssetSource holds AssetSystem&) and writes the job counters. So:
    //  - the counters are shared with the jobs (counters_; ds-integration 17543ce: a running job locked a destroyed
    //    mutex and io_callers_tests hung in 6 of 10 runs);
    //  - a job that settle() or cancel() leaves running is kept in detached_ (fix-misc: before, nothing held it, so it
    //    could still read the asset system after the port and its owner were gone);
    //  - the destructor calls nio's teardown primitive Ticket::cancel_or_wait() (API 1.4) on every ticket it holds:
    //    queued jobs are cancelled, running ones are waited for, and on return the engine has released each job's
    //    captures (its source and counters).
    // The engine itself is the process engine (nio::Engine::shared(), destroyed at exit after every port); if it has
    // already shut down, every request is complete and cancel_or_wait returns at once.
    ~NioPort() override {
        std::unordered_map<Ticket, nio::Ticket> tickets;
        std::vector<nio::Ticket> detached;
        {
            std::lock_guard lock(mutex_);
            tickets.swap(tickets_);
            detached.swap(detached_);
        }
        for (auto& [t, ticket] : tickets) (void)ticket.cancel_or_wait();
        for (auto& ticket : detached) (void)ticket.cancel_or_wait();
    }

    Ticket submit(assets::AssetId id, Priority priority) override {
        if (!id.valid()) return 0u;
        nio::SourcePtr source = nio_assets::source(assets_, id);
        if (source == nullptr) return 0u;
        std::lock_guard lock(mutex_);
        const Ticket t = ++next_;
        nio::Ticket ticket = engine_.post(
            priority == Priority::Publication ? nio::Priority::High : nio::Priority::Normal,
            [source = std::move(source), counters = counters_] {
                const u64 started = now_ns();
                const std::span<const std::byte> view = source->view();
                u64 pages = 0u;
                if (!view.empty()) {
                    nio::advise_willneed(view.data(), view.size());
                    pages = nio::touch_pages(view.data(), view.size());
                }
                std::lock_guard l(counters->mutex);
                ++counters->completed;
                counters->bytes += view.size();
                counters->pages += pages;
                counters->worker_ns += now_ns() - started;
            });
        tickets_.emplace(t, std::move(ticket));
        ++stats_.submitted;
        return t;
    }

    bool wait(Ticket ticket) override {
        nio::Ticket t = take(ticket);
        if (!t.valid()) return true;
        const u64 started = now_ns();
        const bool queued = !t.ready();
        const nio::Completion c = t.wait();  // raises a queued job to Critical
        count_wait(now_ns() - started, queued);
        return c.status == nio::Status::Ok;
    }

    Settled settle(Ticket ticket) override {
        nio::Ticket t = take(ticket);
        if (!t.valid()) return Settled::Ready;  // unknown / consumed / 0: nothing to settle (not counted)
        std::lock_guard lock(mutex_);
        if (t.ready()) {
            ++stats_.settled_ready;
            return Settled::Ready;
        }
        t.raise(nio::Priority::Critical);  // the copy is happening now; the job finishes beside it, nobody waits
        ++stats_.settled_in_flight;
        detach_locked(std::move(t));       // ...but the destructor does
        return Settled::InFlight;
    }

    bool ready(Ticket ticket) const override {
        std::lock_guard lock(mutex_);
        auto it = tickets_.find(ticket);
        return it == tickets_.end() || it->second.ready();
    }

    void cancel(Ticket ticket) override {
        nio::Ticket t = take(ticket);
        if (!t.valid()) return;
        const bool stopped = t.cancel();
        std::lock_guard lock(mutex_);
        ++stats_.cancelled;
        if (!stopped) detach_locked(std::move(t));  // already running (or done): the destructor waits for it
    }

    void drain_for_test() override { engine_.drain(); }

    Stats stats() const override {
        Stats s;
        {
            std::lock_guard lock(mutex_);
            s = stats_;
        }
        std::lock_guard lock(counters_->mutex);
        s.completed = counters_->completed;
        s.bytes = counters_->bytes;
        s.pages = counters_->pages;
        s.worker_ns = counters_->worker_ns;
        return s;
    }

private:
    nio::Ticket take(Ticket ticket) {
        std::lock_guard lock(mutex_);
        auto it = tickets_.find(ticket);
        if (it == tickets_.end()) return {};
        nio::Ticket t = std::move(it->second);
        tickets_.erase(it);
        return t;
    }
    // Keeps a ticket the caller gave up on while its job may still run; completed ones are dropped as new ones come
    // (the list stays as short as the jobs actually in flight).
    void detach_locked(nio::Ticket&& ticket) {
        std::erase_if(detached_, [](const nio::Ticket& d) { return d.ready(); });
        if (!ticket.ready()) detached_.push_back(std::move(ticket));
    }
    void count_wait(u64 ns, bool queued) {
        std::lock_guard lock(mutex_);
        ++stats_.waits;
        if (queued) ++stats_.waits_blocked;
        stats_.wait_ns += ns;
        stats_.wait_ns_max = std::max(stats_.wait_ns_max, ns);
    }

    assets::AssetSystem& assets_;
    nio::Engine& engine_;
    mutable std::mutex mutex_;
    std::unordered_map<Ticket, nio::Ticket> tickets_;
    std::vector<nio::Ticket> detached_;  // settled / cancelled while running: no longer the caller's, still waited for
    Ticket next_ = 0u;
    Stats stats_;  // submitted / settled / cancelled / waits (under mutex_); the job counters live in counters_
    // What the jobs write (shared with them, so a job that finishes after the port is gone writes live memory).
    struct Counters {
        std::mutex mutex;
        u64 completed = 0, bytes = 0, pages = 0, worker_ns = 0;
    };
    std::shared_ptr<Counters> counters_ = std::make_shared<Counters>();
};

}  // namespace

std::unique_ptr<ReadPort> make_device_port(assets::AssetSystem& assets, unsigned /*workers: the engine's own*/) {
    return std::make_unique<NioPort>(assets);
}

}  // namespace gekko::io
