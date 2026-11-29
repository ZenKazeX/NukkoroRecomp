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
#include <mutex>
#include <unordered_map>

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
    ~NioPort() override {
        std::lock_guard lock(mutex_);
        for (auto& [t, ticket] : tickets_) ticket.cancel();
        tickets_.clear();
    }

    Ticket submit(assets::AssetId id, Priority priority) override {
        if (!id.valid()) return 0u;
        nio::SourcePtr source = nio_assets::source(assets_, id);
        if (source == nullptr) return 0u;
        std::lock_guard lock(mutex_);
        const Ticket t = ++next_;
        auto stats = &stats_;
        auto mutex = &mutex_;
        nio::Ticket ticket = engine_.post(
            priority == Priority::Publication ? nio::Priority::High : nio::Priority::Normal,
            [source = std::move(source), stats, mutex] {
                const u64 started = now_ns();
                const std::span<const std::byte> view = source->view();
                u64 pages = 0u;
                if (!view.empty()) {
                    nio::advise_willneed(view.data(), view.size());
                    pages = nio::touch_pages(view.data(), view.size());
                }
                std::lock_guard l(*mutex);
                ++stats->completed;
                stats->bytes += view.size();
                stats->pages += pages;
                stats->worker_ns += now_ns() - started;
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
        if (t.ready()) {
            std::lock_guard lock(mutex_);
            ++stats_.settled_ready;
            return Settled::Ready;
        }
        if (t.cancel()) {  // not started: the copy reads the bytes itself
            std::lock_guard lock(mutex_);
            ++stats_.settled_dropped;
            ++stats_.cancelled;
            return Settled::Dropped;
        }
        const u64 started = now_ns();
        t.wait();
        count_wait(now_ns() - started, false);
        std::lock_guard lock(mutex_);
        ++stats_.settled_waited;
        return Settled::Waited;
    }

    bool ready(Ticket ticket) const override {
        std::lock_guard lock(mutex_);
        auto it = tickets_.find(ticket);
        return it == tickets_.end() || it->second.ready();
    }

    void cancel(Ticket ticket) override {
        nio::Ticket t = take(ticket);
        if (!t.valid()) return;
        t.cancel();
        std::lock_guard lock(mutex_);
        ++stats_.cancelled;
    }

    void drain_for_test() override { engine_.drain(); }

    Stats stats() const override {
        std::lock_guard lock(mutex_);
        return stats_;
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
    Ticket next_ = 0u;
    Stats stats_;
};

}  // namespace

std::unique_ptr<ReadPort> make_device_port(assets::AssetSystem& assets, unsigned /*workers: the engine's own*/) {
    return std::make_unique<NioPort>(assets);
}

}  // namespace gekko::io
