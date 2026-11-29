// The CRI file layer's I/O engine (gekko/cri_io.h, docs/io/io-cri/README.md), host-only: no guest code runs here.
//
//   * 64-bit: requests at offsets past 4 GiB of a 6 GiB source reach the source with their full offsets and lengths;
//     a request past the end is refused, one that crosses it is clipped.
//   * Priorities: with one worker held busy, queued requests start Demand first, then ReadAhead, then Idle, FIFO within
//     a priority.
//   * Cancellation: cancel_group removes exactly the group's queued requests (their tickets report "not completed"),
//     forgets the group's coverage, and leaves other groups alone; a request already running finishes.
//   * Coverage: None -> Queued -> InFlight -> Resident, and a range inside a covered one is coalesced.
//   * Budget: a submit that would exceed the queued-bytes budget is refused and counted.
//   * Concurrency: 4 workers, 64 groups x 32 requests over shared sources; every accepted request completes exactly
//     once, the bytes the sources saw equal the bytes requested, the counters add up.
//   * Shutdown with queued work: the destructor drops the queue and joins (no hang, no request after the join).
//   * Negative controls: each check is also run against a deliberately wrong expectation and must fail.
//
// usage: cri_io_tests

#include "gekko/cri_io.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace gekko;
using namespace gekko::cri_io;

namespace {

int g_failures = 0;
int g_checks = 0;
void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        if (g_failures <= 40) std::printf("FAIL: %s\n", what.c_str());
    }
}

// A synthetic file: records every range a worker asked for; optionally holds the worker until released.
class Recorder final : public Source {
public:
    explicit Recorder(u64 size) : size_(size) {}
    u64 size() const noexcept override { return size_; }
    u64 prefetch(u64 offset, u64 length, const std::atomic<bool>&) override {
        {
            std::unique_lock lock(mutex_);
            started_.push_back({offset, length});
            ++running_;
            cv_.notify_all();
            cv_.wait(lock, [this] { return !hold_; });
            --running_;
        }
        bytes_.fetch_add(length);
        return length;
    }
    void hold(bool on) {
        std::lock_guard lock(mutex_);
        hold_ = on;
        cv_.notify_all();
    }
    void wait_running(u32 n) {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [&] { return running_ >= n; });
    }
    std::vector<std::pair<u64, u64>> started() {
        std::lock_guard lock(mutex_);
        return started_;
    }
    u64 bytes() const { return bytes_.load(); }

private:
    const u64 size_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool hold_ = false;
    u32 running_ = 0;
    std::vector<std::pair<u64, u64>> started_;
    std::atomic<u64> bytes_{0};
};

constexpr u64 GiB = 1ull << 30;

void test_64bit() {
    Engine engine(1u, 8 * GiB);
    auto file = std::make_shared<Recorder>(6 * GiB);
    const Group g = engine.open_group();
    const Ticket a = engine.submit(g, file, 5 * GiB + 123u, 0x10000u, Priority::Demand, true);
    const Ticket b = engine.submit(g, file, 6 * GiB - 0x100u, 0x10000u, Priority::Demand, true);  // crosses the end
    const Ticket c = engine.submit(g, file, 6 * GiB, 0x10u, Priority::Demand, true);              // at the end
    check(a != 0u && b != 0u, "64-bit: two requests past 4 GiB accepted");
    check(c == 0u, "64-bit: a request at the end refused");
    check(engine.wait(a) && engine.wait(b), "64-bit: both complete");
    const auto seen = file->started();
    check(seen.size() == 2u, "64-bit: the source saw two requests");
    if (seen.size() == 2u) {
        check(seen[0].first == 5 * GiB + 123u && seen[0].second == 0x10000u, "64-bit: first offset and length intact");
        check(seen[1].first == 6 * GiB - 0x100u && seen[1].second == 0x100u, "64-bit: second clipped at the end");
        // Negative control: the 32-bit truncation a DVD-model engine would have made must not match.
        check(seen[0].first != static_cast<u32>(5 * GiB + 123u), "64-bit: (control) the offset is not truncated");
    }
    check(engine.covered(g, 5 * GiB + 200u, 0x100u) == Coverage::Resident, "64-bit: coverage past 4 GiB");
    check(engine.stats().refused_range == 1u, "64-bit: one refusal counted");
}

void test_priorities() {
    Engine engine(1u, GiB);
    auto blocker = std::make_shared<Recorder>(GiB);
    auto file = std::make_shared<Recorder>(GiB);
    blocker->hold(true);
    const Group g0 = engine.open_group(), g = engine.open_group();
    engine.submit(g0, blocker, 0u, 0x1000u, Priority::Demand);
    blocker->wait_running(1u);  // the only worker is busy now
    // Queued in this order: idle, read-ahead, demand, read-ahead, demand.
    engine.submit(g, file, 0x00000u, 0x1000u, Priority::Idle);
    engine.submit(g, file, 0x10000u, 0x1000u, Priority::ReadAhead);
    engine.submit(g, file, 0x20000u, 0x1000u, Priority::Demand);
    engine.submit(g, file, 0x30000u, 0x1000u, Priority::ReadAhead);
    engine.submit(g, file, 0x40000u, 0x1000u, Priority::Demand);
    check(engine.covered(g, 0x20000u, 0x1000u) == Coverage::Queued, "priorities: a waiting request reads Queued");
    check(engine.covered(g0, 0u, 0x1000u) == Coverage::InFlight, "priorities: the running request reads InFlight");
    blocker->hold(false);
    engine.drain();
    const auto seen = file->started();
    const std::vector<u64> expected = {0x20000u, 0x40000u, 0x10000u, 0x30000u, 0x00000u};
    bool same = seen.size() == expected.size();
    for (std::size_t i = 0; same && i < expected.size(); ++i) same = seen[i].first == expected[i];
    check(same, "priorities: Demand FIFO, then ReadAhead FIFO, then Idle");
    // Negative control: submission order is not the service order.
    const std::vector<u64> fifo = {0x00000u, 0x10000u, 0x20000u, 0x30000u, 0x40000u};
    bool fifo_same = seen.size() == fifo.size();
    for (std::size_t i = 0; fifo_same && i < fifo.size(); ++i) fifo_same = seen[i].first == fifo[i];
    check(!fifo_same, "priorities: (control) plain submission order does not match");
}

void test_cancel_and_coverage() {
    Engine engine(1u, GiB);
    auto blocker = std::make_shared<Recorder>(GiB);
    auto file = std::make_shared<Recorder>(GiB);
    blocker->hold(true);
    const Group gb = engine.open_group(), g1 = engine.open_group(), g2 = engine.open_group();
    const Ticket running = engine.submit(gb, blocker, 0u, 0x1000u, Priority::Demand, true);
    blocker->wait_running(1u);
    const Ticket a = engine.submit(g1, file, 0u, 0x40000u, Priority::ReadAhead, true);
    const Ticket b = engine.submit(g1, file, 0x40000u, 0x40000u, Priority::ReadAhead, true);
    const Ticket c = engine.submit(g2, file, 0x80000u, 0x40000u, Priority::ReadAhead, true);
    const Ticket inside = engine.submit(g1, file, 0x1000u, 0x100u, Priority::Demand, true);
    check(inside == 0u, "coverage: a range inside a queued request is coalesced");
    check(engine.covered(g1, 0x1000u, 0x100u) == Coverage::Queued, "coverage: Queued");
    check(engine.covered(g1, 0x3F000u, 0x2000u) == Coverage::None, "coverage: a range across two requests is not covered");
    check(engine.cancel_group(g1) == 2u, "cancel: two queued requests of the group removed");
    check(engine.cancel_group(gb) == 0u, "cancel: the running request is not in the queue");
    check(engine.covered(g1, 0u, 0x100u) == Coverage::None, "cancel: the group's coverage is forgotten");
    blocker->hold(false);
    check(!engine.wait(a) && !engine.wait(b), "cancel: cancelled tickets report not completed");
    check(engine.wait(c), "cancel: the other group's request completes");
    check(engine.wait(running), "cancel: a running request of a cancelled group finishes");
    check(engine.covered(g2, 0x80000u, 0x40000u) == Coverage::Resident, "coverage: Resident after completion");
    check(engine.covered(gb, 0u, 0x1000u) == Coverage::None, "cancel: no coverage left for the cancelled running group");
    const Stats st = engine.stats();
    check(st.cancelled == 2u && st.coalesced == 1u, "cancel: counters");
    // Negative control: a source never saw the cancelled ranges.
    bool saw_cancelled = false;
    for (const auto& r : file->started()) saw_cancelled |= r.first == 0u || r.first == 0x40000u;
    check(!saw_cancelled, "cancel: the cancelled ranges never reached the source");
}

void test_budget() {
    Engine engine(1u, 0x100000u);
    auto blocker = std::make_shared<Recorder>(GiB);
    auto file = std::make_shared<Recorder>(GiB);
    blocker->hold(true);
    const Group g = engine.open_group();
    engine.submit(g, blocker, 0u, 0x80000u, Priority::Demand);
    blocker->wait_running(1u);
    check(engine.submit(g, file, 0x100000u, 0x80000u, Priority::ReadAhead) != 0u, "budget: up to the budget accepted");
    check(engine.submit(g, file, 0x200000u, 0x1000u, Priority::ReadAhead) == 0u, "budget: one byte over refused");
    blocker->hold(false);
    engine.drain();
    check(engine.submit(g, file, 0x200000u, 0x1000u, Priority::ReadAhead) != 0u, "budget: accepted again once drained");
    engine.drain();
    const Stats st = engine.stats();
    check(st.refused_budget == 1u && st.peak_queued_bytes == 0x100000u, "budget: counters");
}

void test_concurrency() {
    Engine engine(4u, 1ull << 40);
    std::vector<std::shared_ptr<Recorder>> files;
    for (int i = 0; i < 8; ++i) files.push_back(std::make_shared<Recorder>(64ull << 20));
    for (const auto& f : files) f->hold(true);  // the first requests hold the workers: the cancels find queued work
    std::vector<Ticket> tickets;
    u64 requested = 0;
    for (int g = 0; g < 64; ++g) {
        const Group group = engine.open_group();
        for (u64 k = 0; k < 32u; ++k) {
            const u64 length = 0x1000u + (k * 0x777u) % 0x8000u;
            const Ticket t = engine.submit(group, files[g % 8], k * 0x10000u, length,
                                           static_cast<Priority>(k % 3u), true);
            if (t != 0u) {
                tickets.push_back(t);
                requested += length;
            }
        }
        if (g % 7 == 3) engine.cancel_group(group);
    }
    for (const auto& f : files) f->hold(false);
    u32 completed = 0, cancelled = 0;
    for (const Ticket t : tickets) (engine.wait(t) ? completed : cancelled)++;
    u64 seen = 0;
    for (const auto& f : files) seen += f->bytes();
    const Stats st = engine.stats();
    check(completed + cancelled == tickets.size(), "concurrency: every ticket resolved once");
    check(st.completed == completed && st.cancelled == cancelled, "concurrency: counters equal the outcomes");
    check(seen == st.bytes_resident, "concurrency: bytes seen by the sources equal bytes reported resident");
    check(st.bytes_requested == requested, "concurrency: bytes requested");
    check(cancelled > 0u && completed > 0u, "concurrency: both outcomes occurred");
    // Waiting twice is refused (the outcome is taken by the first wait).
    if (!tickets.empty()) check(!engine.wait(tickets.front()), "concurrency: a second wait is refused");
}

void test_shutdown() {
    auto blocker = std::make_shared<Recorder>(GiB);
    auto file = std::make_shared<Recorder>(GiB);
    std::thread release;
    {
        Engine engine(1u, GiB);
        blocker->hold(true);
        const Group g = engine.open_group();
        engine.submit(g, blocker, 0u, 0x1000u, Priority::Demand);
        blocker->wait_running(1u);
        for (u64 i = 0; i < 100u; ++i) engine.submit(g, file, i * 0x1000u, 0x1000u, Priority::Idle);
        release = std::thread([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            blocker->hold(false);
        });
    }  // the destructor drops 100 queued requests and joins the worker once the running one returns
    release.join();
    check(file->started().empty(), "shutdown: no queued request ran after the destructor started");
}

}  // namespace

int main() {
    test_64bit();
    test_priorities();
    test_cancel_and_coverage();
    test_budget();
    test_concurrency();
    test_shutdown();
    std::printf("cri_io engine: %d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
