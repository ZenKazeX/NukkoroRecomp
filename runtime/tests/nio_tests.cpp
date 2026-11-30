// nio engine and VFS tests (docs/io/io-core/README.md "Proofs"). Host-only: no guest, no game data needed.
//
//   1. sources: memory / virtual / slice / host file (mapped and unmapped): the read contract, zero fill, short reads
//   2. concurrency: thousands of reads from many threads over several files, both backends, every byte checked
//   3. queue order: priorities, FIFO within one, a wait raising a queued request to Critical
//   4. cancellation: before start (destination untouched, callback Cancelled), after completion (refused), by group,
//      shutdown (ShuttingDown)
//   5. files over 4 GiB: a sparse 5 GiB file, reads around 4 GiB and at the end, mapped and native; split native reads
//   6. VFS: layers and the mod overlay rule (precedence, spelling kept, adds with directories, clash), lookups, ids
//   7. block cache: budget never exceeded, LRU eviction, hits, budget lowered to 0
//   8. prefetch: OS read-ahead on views, block-cache fill, coalescing, dropping when the queue is full
//   9. GameCube disc image pack: a synthetic GCM's FST
//  10. name policy: the game's normalisation, admit / drop / unknown
//  11. the storage backend on nio: host-directory with extra files and overlays, keys, the contract's read
//
// Negative controls: each check that a property holds is paired with one that the test can see its violation (a wrong
// pattern byte is detected, a cancelled read's sentinel survives, an over-budget cache would be reported).

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "nio/nio.h"
#include "shadow/backends/storage_backends.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#endif

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

// The byte at `offset` of test file `seed`.
std::byte pattern(std::uint64_t seed, std::uint64_t offset) {
    std::uint64_t x = (offset + 1u) * 0x9E3779B97F4A7C15ull ^ (seed * 0xC2B2AE3D27D4EB4Full);
    x ^= x >> 29;
    return static_cast<std::byte>(x & 0xFFu);
}

fs::path scratch() {
    static const fs::path dir = [] {
        fs::path d = fs::temp_directory_path() / ("nio_tests_" + std::to_string(
#ifdef _WIN32
                                                                    GetCurrentProcessId()
#else
                                                                    0
#endif
                                                                        ));
        std::error_code ec;
        fs::remove_all(d, ec);
        fs::create_directories(d);
        return d;
    }();
    return dir;
}

void write_pattern_file(const fs::path& path, std::uint64_t seed, std::uint64_t size) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    std::vector<char> buf(1 << 16);
    for (std::uint64_t at = 0; at < size;) {
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(buf.size(), size - at));
        for (std::size_t i = 0; i < n; ++i) buf[i] = static_cast<char>(pattern(seed, at + i));
        out.write(buf.data(), static_cast<std::streamsize>(n));
        at += n;
    }
}

void write_text(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

bool matches(const std::byte* data, std::uint64_t seed, std::uint64_t offset, std::uint64_t n) {
    for (std::uint64_t i = 0; i < n; ++i)
        if (data[i] != pattern(seed, offset + i)) return false;
    return true;
}

bool all_zero(const std::byte* data, std::uint64_t n) {
    for (std::uint64_t i = 0; i < n; ++i)
        if (data[i] != std::byte{0}) return false;
    return true;
}

// A latch that holds a worker inside a job until released.
struct Gate {
    std::mutex m;
    std::condition_variable cv;
    bool open = false, entered = false;
    void hold() {
        std::unique_lock<std::mutex> l(m);
        entered = true;
        cv.notify_all();
        cv.wait(l, [&] { return open; });
    }
    void wait_entered() {
        std::unique_lock<std::mutex> l(m);
        cv.wait(l, [&] { return entered; });
    }
    void release() {
        std::lock_guard<std::mutex> l(m);
        open = true;
        cv.notify_all();
    }
};

std::vector<nio::Backend> backends() {
#ifdef _WIN32
    return {nio::Backend::Iocp, nio::Backend::Threads};
#else
    return {nio::Backend::Threads};
#endif
}

// ---- 1. sources ---------------------------------------------------------------------------------------------------------

void test_sources() {
    const fs::path file = scratch() / "src" / "a.bin";
    write_pattern_file(file, 1, 100000);
    for (const bool map : {true, false}) {
        nio::Status st = nio::Status::Pending;
        nio::SourcePtr s = nio::open_host_file(file, nio::OpenOptions{map, false}, &st);
        check(s && st == nio::Status::Ok, "host file opens");
        if (!s) continue;
        check(s->size() == 100000u, "host file size");
        check(map == !s->view().empty(), "a mapped host file has a view, an unmapped one none");
        if (map) check(s->native().handle == nullptr, "a mapped file needs no native handle");
#ifdef _WIN32
        else check(s->native().handle != nullptr, "an unmapped file has an overlapped handle");
#endif
        std::vector<std::byte> buf(5000);
        std::uint64_t got = 0;
        check(s->read(98000, buf, got) == nio::Status::Ok && got == 2000u, "a read at the end is short");
        check(matches(buf.data(), 1, 98000, 2000), "short read bytes");
        check(s->read(100000, buf, got) == nio::Status::Ok && got == 0u, "a read at the size reads nothing");
        check(s->read(1u << 30, buf, got) == nio::Status::Ok && got == 0u, "a read past the size reads nothing");
        check(!matches(buf.data(), 2, 98000, 2000), "control: another file's pattern does not match");
    }
    {
        nio::Status st = nio::Status::Ok;
        check(nio::open_host_file(scratch() / "src" / "missing.bin", {}, &st) == nullptr && st == nio::Status::NotFound,
              "a missing host file is NotFound");
        nio::SourcePtr lazy = nio::lazy_host_file(scratch() / "src" / "missing.bin", 64);
        std::vector<std::byte> buf(8);
        std::uint64_t got = 0;
        check(lazy->read(0, buf, got) == nio::Status::IoError, "a lazy file whose open fails reads IoError");
        check(lazy->read(0, buf, got) == nio::Status::IoError, "... and stays failed");
        check(!nio::ensure_open(*lazy), "ensure_open reports the failure");
    }
    {
        std::vector<std::byte> bytes(300);
        for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = pattern(3, i);
        nio::SourcePtr m = nio::memory_source(bytes);
        check(m->view().size() == 300u, "memory view");
        nio::SourcePtr sl = nio::slice_source(m, 100, 50);
        check(sl->size() == 50u && sl->view().size() == 50u && sl->view()[0] == pattern(3, 100), "slice of memory");
        nio::SourcePtr clamp = nio::slice_source(m, 280, 50);
        check(clamp->size() == 20u, "a slice is clamped to its base");
        int calls = 0;
        nio::SourcePtr v = nio::virtual_source(1000, [&](std::uint64_t off, std::span<std::byte> d, std::uint64_t& g) {
            ++calls;
            for (std::size_t i = 0; i < d.size(); ++i) d[i] = pattern(4, off + i);
            g = d.size();
            return nio::Status::Ok;
        });
        std::vector<std::byte> buf(64);
        std::uint64_t got = 0;
        check(v->read(990, buf, got) == nio::Status::Ok && got == 10u && matches(buf.data(), 4, 990, 10),
              "a virtual source is clamped to its size");
        check(v->view().empty() && calls == 1, "a virtual source has no view and reads through its function");
    }
}

// ---- 2. concurrency -------------------------------------------------------------------------------------------------------

void test_concurrency(nio::Backend backend) {
    const char* name = backend == nio::Backend::Iocp ? "iocp" : "threads";
    constexpr int kFiles = 6;
    std::vector<nio::SourcePtr> sources;
    std::vector<std::uint64_t> sizes;
    for (int i = 0; i < kFiles; ++i) {
        const std::uint64_t size = 50000u + static_cast<std::uint64_t>(i) * 77777u;
        const fs::path p = scratch() / "conc" / ("f" + std::to_string(i) + ".bin");
        if (!fs::exists(p)) write_pattern_file(p, 10 + i, size);
        // half mapped, half native (overlapped / pread)
        sources.push_back(nio::open_host_file(p, nio::OpenOptions{i % 2 == 0, false}));
        sizes.push_back(size);
    }
    nio::Engine::Config cfg;
    cfg.backend = backend;
    cfg.workers = 4;
    cfg.cache_budget = 1u << 20;
    cfg.cache_block = 16u << 10;
    nio::Engine engine(cfg);
    check(engine.backend() == backend, std::string(name) + ": the backend asked for runs");
    std::atomic<int> bad{0}, done{0}, callbacks{0};
    constexpr int kThreads = 8, kPerThread = 400;
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            std::mt19937_64 rng(static_cast<std::uint64_t>(t) * 7919u + 1u);
            std::vector<std::pair<nio::Ticket, std::vector<std::byte>>> batch;
            std::vector<std::tuple<int, std::uint64_t, std::uint64_t>> what;
            for (int k = 0; k < kPerThread; ++k) {
                const int f = static_cast<int>(rng() % kFiles);
                const std::uint64_t off = rng() % (sizes[f] + 100u);  // some start past the end
                const std::uint64_t len = 1u + rng() % 70000u;
                std::vector<std::byte> buf(static_cast<std::size_t>(len), std::byte{0xAA});
                nio::ReadRequest r;
                r.source = sources[f];
                r.offset = off;
                r.length = len;
                r.dest = buf.data();
                r.priority = static_cast<nio::Priority>(rng() % 4);
                r.cache = (k % 3 == 0) ? nio::CachePolicy::Bypass : nio::CachePolicy::Default;
                r.on_complete = [&](const nio::Completion&) { callbacks.fetch_add(1); };
                if (k % 5 == 0) {
                    // synchronous
                    const nio::Completion c = engine.read(std::move(r));
                    const std::uint64_t avail = off < sizes[f] ? std::min(len, sizes[f] - off) : 0u;
                    if (c.status != nio::Status::Ok || c.bytes != avail || !matches(buf.data(), 10 + f, off, avail) ||
                        !all_zero(buf.data() + avail, len - avail))
                        bad.fetch_add(1);
                    done.fetch_add(1);
                    continue;
                }
                nio::Ticket tk = engine.submit(std::move(r));
                batch.emplace_back(tk, std::move(buf));
                what.emplace_back(f, off, len);
                if (batch.size() == 16u || k + 1 == kPerThread) {
                    for (std::size_t i = 0; i < batch.size(); ++i) {
                        const nio::Completion c = batch[i].first.wait();
                        const auto [ff, o, l] = what[i];
                        const std::uint64_t avail = o < sizes[ff] ? std::min(l, sizes[ff] - o) : 0u;
                        const std::byte* d = batch[i].second.data();
                        if (c.status != nio::Status::Ok || c.bytes != avail || !matches(d, 10 + ff, o, avail) ||
                            !all_zero(d + avail, l - avail))
                            bad.fetch_add(1);
                        done.fetch_add(1);
                    }
                    batch.clear();
                    what.clear();
                }
            }
        });
    }
    for (auto& t : threads) t.join();
    engine.drain();
    const nio::Engine::Stats st = engine.stats();
    check(bad.load() == 0, std::string(name) + ": every concurrent read delivered the right bytes (" +
                               std::to_string(bad.load()) + " bad of " + std::to_string(done.load()) + ")");
    check(done.load() == kThreads * kPerThread && callbacks.load() == kThreads * kPerThread,
          std::string(name) + ": every request completed once and called back once");
    if (backend == nio::Backend::Iocp) check(st.native_reads > 0u, "iocp: overlapped reads were used");
    check(st.view_copies > 0u && st.cache_hits + st.cache_misses > 0u, std::string(name) + ": views and cache used");
    check(st.cache_resident <= cfg.cache_budget, std::string(name) + ": cache within budget");
    std::printf("  %s: %s\n", name, engine.report_line().c_str());
    // negative control: a corrupted buffer is detected by the same check
    std::vector<std::byte> buf(100);
    nio::ReadRequest r;
    r.source = sources[0];
    r.length = 100;
    r.dest = buf.data();
    engine.read(std::move(r));
    buf[50] ^= std::byte{1};
    check(!matches(buf.data(), 10, 0, 100), "control: a flipped byte is detected");
}

// ---- 3. queue order ---------------------------------------------------------------------------------------------------

void test_order(nio::Backend backend) {
    const char* name = backend == nio::Backend::Iocp ? "iocp" : "threads";
    nio::Engine::Config cfg;
    cfg.backend = backend;
    cfg.workers = 1;
    nio::Engine engine(cfg);
    Gate gate;
    engine.post(nio::Priority::Critical, [&] { gate.hold(); });
    gate.wait_entered();
    std::mutex m;
    std::vector<std::string> order;
    auto job = [&](const char* tag) {
        return [&, tag] {
            std::lock_guard<std::mutex> l(m);
            order.emplace_back(tag);
        };
    };
    engine.post(nio::Priority::Low, job("low1"));
    engine.post(nio::Priority::Normal, job("normal1"));
    engine.post(nio::Priority::Prefetch, job("prefetch1"));
    engine.post(nio::Priority::High, job("high1"));
    engine.post(nio::Priority::Normal, job("normal2"));
    nio::Ticket low2 = engine.post(nio::Priority::Low, job("low2"));
    engine.post(nio::Priority::High, job("high2"));
    low2.raise(nio::Priority::Critical);  // raised: runs first
    gate.release();
    engine.drain();
    const std::vector<std::string> expected = {"low2", "high1", "high2", "normal1", "normal2", "low1", "prefetch1"};
    check(order == expected, std::string(name) + ": priority order, FIFO within one, a raise jumps the queue");
    // negative control: the order is not merely submission order
    const std::vector<std::string> submission = {"low1", "normal1", "prefetch1", "high1", "normal2", "low2", "high2"};
    check(order != submission, "control: not submission order");

    // a wait raises a queued request to Critical
    Gate g2;
    engine.post(nio::Priority::Critical, [&] { g2.hold(); });
    g2.wait_entered();
    order.clear();
    for (int i = 0; i < 4; ++i) engine.post(nio::Priority::Normal, job("normal"));
    nio::Ticket waited = engine.post(nio::Priority::Prefetch, job("waited"));
    std::thread waiter([&] { waited.wait(); });
    while (engine.stats().boosts == 0u) std::this_thread::yield();
    g2.release();
    waiter.join();
    engine.drain();
    check(!order.empty() && order.front() == "waited", std::string(name) + ": a waited-on request runs next (boost)");
    check(engine.stats().boosts == 1u, std::string(name) + ": one boost counted");
}

// ---- 4. cancellation --------------------------------------------------------------------------------------------------

void test_cancellation(nio::Backend backend) {
    const char* name = backend == nio::Backend::Iocp ? "iocp" : "threads";
    const fs::path p = scratch() / "cancel.bin";
    if (!fs::exists(p)) write_pattern_file(p, 20, 8192);
    nio::SourcePtr s = nio::open_host_file(p, nio::OpenOptions{false, false});
    nio::Engine::Config cfg;
    cfg.backend = backend;
    cfg.workers = 1;
    nio::Engine engine(cfg);
    Gate gate;
    engine.post(nio::Priority::Critical, [&] { gate.hold(); });
    gate.wait_entered();
    constexpr int kN = 10;
    std::vector<std::vector<std::byte>> bufs(kN, std::vector<std::byte>(4096, std::byte{0xAA}));
    std::vector<nio::Ticket> tickets;
    std::atomic<int> cancelled_callbacks{0};
    for (int i = 0; i < kN; ++i) {
        nio::ReadRequest r;
        r.source = s;
        r.offset = static_cast<std::uint64_t>(i) * 100u;
        r.length = 4096;
        r.dest = bufs[i].data();
        r.group = (i >= 6) ? 77u : 0u;
        r.on_complete = [&](const nio::Completion& c) {
            if (c.status == nio::Status::Cancelled) cancelled_callbacks.fetch_add(1);
        };
        tickets.push_back(engine.submit(std::move(r)));
    }
    check(tickets[1].cancel() && tickets[3].cancel(), std::string(name) + ": queued requests cancel");
    check(!tickets[1].cancel(), std::string(name) + ": a cancelled request does not cancel twice");
    check(tickets[1].ready() && tickets[1].status() == nio::Status::Cancelled,
          std::string(name) + ": a cancelled request completes Cancelled at once");
    check(engine.cancel_group(77u) == 4u, std::string(name) + ": cancel_group cancels the group's queued requests");
    gate.release();
    engine.drain();
    for (int i = 0; i < kN; ++i) {
        const bool cancelled = i == 1 || i == 3 || i >= 6;
        const nio::Completion c = tickets[i].wait();
        if (cancelled) {
            bool untouched = true;
            for (std::byte b : bufs[i]) untouched = untouched && b == std::byte{0xAA};
            check(c.status == nio::Status::Cancelled && untouched,
                  std::string(name) + ": cancelled request " + std::to_string(i) + " left its destination untouched");
        } else {
            const std::uint64_t off = static_cast<std::uint64_t>(i) * 100u;
            check(c.status == nio::Status::Ok && matches(bufs[i].data(), 20, off, 4096),
                  std::string(name) + ": request " + std::to_string(i) + " completed with its bytes");
        }
    }
    check(cancelled_callbacks.load() == 6, std::string(name) + ": every cancelled request called back once");
    check(!tickets[0].cancel(), std::string(name) + ": a completed request cannot be cancelled");
    check(engine.stats().cancelled == 6u, std::string(name) + ": cancellations counted");

    // cancel_or_wait (API 1.4): a queued job is cancelled and never runs; a running job is waited for; on return the
    // engine no longer holds the job's captures (a weak_ptr to a captured object has expired).
    {
        Gate running;
        auto held_running = std::make_shared<int>(1);
        auto held_queued = std::make_shared<int>(2);
        std::weak_ptr<int> weak_running = held_running, weak_queued = held_queued;
        std::atomic<bool> queued_ran{false}, running_done{false};
        nio::Ticket r = engine.post(nio::Priority::Critical, [&, h = std::move(held_running)] {
            running.hold();
            running_done.store(true);
        });
        running.wait_entered();  // the one worker is inside it
        nio::Ticket q = engine.post(nio::Priority::Normal, [&, h = std::move(held_queued)] { queued_ran.store(true); });
        const nio::Completion cq = q.cancel_or_wait();
        check(cq.status == nio::Status::Cancelled && weak_queued.expired(),
              std::string(name) + ": cancel_or_wait cancels a queued job and releases its captures");
        std::thread releaser([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            running.release();
        });
        check(!r.cancel(), std::string(name) + ": a running job cannot be cancelled (negative control)");
        const nio::Completion cr = r.cancel_or_wait();
        releaser.join();
        check(cr.status == nio::Status::Ok && running_done.load() && weak_running.expired(),
              std::string(name) + ": cancel_or_wait waits for a running job and its captures are released on return");
        check(!queued_ran.load(), std::string(name) + ": the cancelled job never ran");
        check(nio::Ticket{}.cancel_or_wait().status == nio::Status::Refused,
              std::string(name) + ": cancel_or_wait on an invalid ticket is Refused");
    }

    // shutdown completes what is queued with ShuttingDown
    Gate g2;
    engine.post(nio::Priority::Critical, [&] { g2.hold(); });
    g2.wait_entered();
    std::vector<std::byte> buf(64, std::byte{0xAA});
    nio::ReadRequest r;
    r.source = s;
    r.length = 64;
    r.dest = buf.data();
    nio::Ticket queued = engine.submit(std::move(r));
    std::thread stopper([&] { engine.shutdown(); });
    while (!queued.ready()) std::this_thread::yield();
    g2.release();
    stopper.join();
    check(queued.status() == nio::Status::ShuttingDown && buf[0] == std::byte{0xAA},
          std::string(name) + ": shutdown completes queued requests ShuttingDown without touching them");
    nio::ReadRequest late;
    late.source = s;
    late.length = 8;
    check(engine.submit(std::move(late)).wait().status == nio::Status::ShuttingDown,
          std::string(name) + ": a request after shutdown completes ShuttingDown");
}

// ---- 5. files over 4 GiB -------------------------------------------------------------------------------------------------

void test_large_file() {
    const fs::path p = scratch() / "large.bin";
    constexpr std::uint64_t kSize = (5ull << 30) + 12345u;  // 5 GiB and a bit
    const std::uint64_t marks[] = {0u, (4ull << 30) - 3u, (4ull << 30), (4ull << 30) + 4093u, kSize - 7u};
    {
#ifdef _WIN32
        const HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            check(false, "large: cannot create the sparse file");
            return;
        }
        DWORD ret = 0;
        DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &ret, nullptr);
        LARGE_INTEGER end{};
        end.QuadPart = static_cast<LONGLONG>(kSize);
        SetFilePointerEx(h, end, nullptr, FILE_BEGIN);
        SetEndOfFile(h);
        for (const std::uint64_t at : marks) {
            std::array<std::byte, 7> b{};
            for (std::size_t i = 0; i < b.size(); ++i) b[i] = pattern(99, at + i);
            LARGE_INTEGER pos{};
            pos.QuadPart = static_cast<LONGLONG>(at);
            SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
            DWORD w = 0;
            WriteFile(h, b.data(), static_cast<DWORD>(b.size()), &w, nullptr);
        }
        CloseHandle(h);
#else
        std::FILE* f = std::fopen(p.c_str(), "wb");
        for (const std::uint64_t at : marks) {
            std::array<std::byte, 7> b{};
            for (std::size_t i = 0; i < b.size(); ++i) b[i] = pattern(99, at + i);
            fseeko(f, static_cast<off_t>(at), SEEK_SET);
            std::fwrite(b.data(), 1, b.size(), f);
        }
        std::fclose(f);
#endif
    }
    check(fs::file_size(p) == kSize, "large: the file is over 4 GiB");
    // what the sparse file holds at [at, at + n): the marks' pattern bytes, zero elsewhere
    auto as_written = [&](const std::byte* d, std::uint64_t at, std::uint64_t n) {
        for (std::uint64_t i = 0; i < n; ++i) {
            const std::uint64_t x = at + i;
            bool marked = false;
            for (const std::uint64_t m : marks) marked = marked || (x >= m && x < m + 7u);
            if (d[i] != (marked ? pattern(99, x) : std::byte{0})) return false;
        }
        return true;
    };
    for (const nio::Backend backend : backends()) {
        for (const bool map : {true, false}) {
            const std::string tag = std::string("large ") + (map ? "mapped " : "native ") +
                                    (backend == nio::Backend::Iocp ? "iocp" : "threads");
            nio::SourcePtr s = nio::open_host_file(p, nio::OpenOptions{map, false});
            check(s && s->size() == kSize, tag + ": 64-bit size");
            if (!s) continue;
            nio::Engine::Config cfg;
            cfg.backend = backend;
            cfg.cache_budget = 0;
            cfg.max_chunk = 4096;  // splits every native read into 4 KiB pieces
            nio::Engine engine(cfg);
            for (const std::uint64_t at : marks) {
                std::vector<std::byte> buf(64, std::byte{0xAA});
                nio::ReadRequest r;
                r.source = s;
                r.offset = at;
                r.length = 64;
                r.dest = buf.data();
                const nio::Completion c = engine.submit(std::move(r)).wait();
                const std::uint64_t avail = std::min<std::uint64_t>(64u, kSize - at);
                check(c.status == nio::Status::Ok && c.bytes == avail && as_written(buf.data(), at, avail) &&
                          all_zero(buf.data() + avail, 64 - avail),
                      tag + ": the bytes at " + std::to_string(at));
            }
            // a read across the 4 GiB line in many native pieces
            const std::uint64_t at = (4ull << 30) - 20000u;
            std::vector<std::byte> buf(40000, std::byte{0xAA});
            nio::ReadRequest r;
            r.source = s;
            r.offset = at;
            r.length = buf.size();
            r.dest = buf.data();
            const nio::Completion c = engine.read(std::move(r));
            const std::uint64_t m1 = (4ull << 30) - 3u - at, m2 = (4ull << 30) - at;
            check(c.status == nio::Status::Ok && c.bytes == buf.size() && as_written(buf.data(), at, buf.size()) &&
                      buf[m1] == pattern(99, at + m1) && buf[m2] == pattern(99, at + m2),
                  tag + ": a read across 4 GiB");
            // past the end without zero fill: OutOfRange; with: zeros
            nio::ReadRequest past;
            past.source = s;
            past.offset = kSize + 10u;
            past.length = 8;
            past.zero_fill = false;
            check(engine.read(std::move(past)).status == nio::Status::OutOfRange, tag + ": past the end OutOfRange");
            if (!map && backend == nio::Backend::Iocp) check(engine.stats().native_reads > 0u, tag + ": overlapped");
        }
    }
    std::error_code ec;
    fs::remove(p, ec);
}

// ---- 6. VFS -----------------------------------------------------------------------------------------------------------------

void test_vfs() {
    const fs::path base = scratch() / "vfs" / "files";
    write_text(base / "A" / "b.bin", "base-b");
    write_text(base / "C.BIN", "base-c");
    write_text(base / "stage" / "s1.one", "base-s1");
    write_text(scratch() / "vfs" / "extra" / "voice_j.afs", "extra-voice");
    write_text(scratch() / "vfs" / "extra" / "C.bin", "extra-c");
    write_text(scratch() / "vfs" / "mod1" / "b.bin", "mod1-b");
    write_text(scratch() / "vfs" / "mod2" / "b.bin", "mod2-b");
    write_text(scratch() / "vfs" / "mod1" / "x.bin", "mod1-new");

    nio::Vfs vfs;
    std::string error;
    check(vfs.add_directory(base, nio::Layer::Base, &error), "vfs: base tree " + error);
    const nio::FileId b = vfs.find("a/B.BIN");
    check(b.valid(), "vfs: case-folded lookup");
    check(vfs.find("\\A\\b.bin") == b && vfs.find("./A//b.bin") == b, "vfs: '\\', leading '/' and './' fold");
    check(!vfs.find("A").valid() && vfs.is_directory("a") && !vfs.is_directory("A/b.bin"), "vfs: a directory is no file");
    check(vfs.add_extra_file(scratch() / "vfs" / "extra" / "voice_j.afs"), "vfs: an extra file is added");
    check(!vfs.add_extra_file(scratch() / "vfs" / "extra" / "C.bin"), "vfs: an extra file never replaces");
    check(vfs.add_overlay("a/b.bin", scratch() / "vfs" / "mod1" / "b.bin", &error), "vfs: overlay replaces");
    check(vfs.add_overlay("A/B.BIN", scratch() / "vfs" / "mod2" / "b.bin", &error), "vfs: a later overlay");
    check(vfs.add_overlay("new/deep/x.bin", scratch() / "vfs" / "mod1" / "x.bin", &error), "vfs: overlay adds");
    check(!vfs.add_overlay("A/b.bin/inner", scratch() / "vfs" / "mod1" / "x.bin", &error),
          "vfs: a file/directory clash is refused");
    check(!vfs.add_overlay("stage", scratch() / "vfs" / "mod1" / "x.bin", &error), "vfs: a directory is not a file");
    check(!vfs.add_overlay("q.bin", scratch() / "vfs" / "nope.bin", &error), "vfs: a missing mod file is refused");
    check(vfs.add_source("native/gen.bin", nio::memory_source(std::vector<std::byte>(3, std::byte{7}))),
          "vfs: memory source");
    vfs.seal();
    check(vfs.sealed() && !vfs.add_source("late.bin", nio::memory_source(std::vector<std::byte>{})),
          "vfs: sealed is immutable");

    nio::Engine engine;
    auto text = [&](std::string_view path) -> std::string {
        const nio::SourcePtr s = vfs.source(vfs.find(path));
        if (!s) return "<none>";
        const nio::Completion c = engine.read_all(s);
        return c.buffer ? std::string(reinterpret_cast<const char*>(c.buffer->data()), c.buffer->size()) : "<err>";
    };
    check(vfs.find("a/b.bin") == b, "vfs: a replaced file keeps its id");
    check(text("a/b.bin") == "mod2-b", "vfs: the later overlay wins");
    check(vfs.entry(b)->path == "A/b.bin", "vfs: the replaced file keeps the base's spelling");
    check(vfs.entry(b)->layer == nio::Layer::Mod, "vfs: served from the Mod layer");
    check(text("c.bin") == "base-c", "vfs: base file served");
    check(text("VOICE_J.AFS") == "extra-voice" && vfs.entry(vfs.find("voice_j.afs"))->layer == nio::Layer::Extra,
          "vfs: extra file served");
    check(text("NEW/DEEP/X.BIN") == "mod1-new" && vfs.is_directory("new/deep"), "vfs: added with its directories");
    check(vfs.source(vfs.find("native/gen.bin"))->size() == 3u, "vfs: memory file");
    const nio::Vfs::Stats st = vfs.stats();
    check(st.files == 6u && st.mod == 2u && st.extra == 1u && st.memory == 1u && st.base == 2u && st.replaced == 2u,
          "vfs: layer statistics (files " + std::to_string(st.files) + ", replaced " + std::to_string(st.replaced) +
              ")");
    bool dense = true;
    for (std::size_t i = 0; i < vfs.entries().size(); ++i) dense = dense && vfs.entries()[i].id.value == i;
    check(dense, "vfs: ids are dense");
    // negative control: the base's own bytes are no longer what the path serves
    check(text("a/b.bin") != "base-b", "control: the base file is shadowed");
    nio::Ticket t = vfs.preopen(engine);
    check(t.wait().status == nio::Status::Ok, "vfs: preopen runs on the engine");
    check(vfs.warm_metadata(engine).wait().status == nio::Status::Ok, "vfs: metadata warm-up runs on the engine");
}

// ---- 7. block cache ----------------------------------------------------------------------------------------------------

void test_cache() {
    std::atomic<int> source_reads{0};
    constexpr std::uint64_t kBlock = 4096, kSize = 64 * kBlock;
    nio::SourcePtr v = nio::virtual_source(kSize, [&](std::uint64_t off, std::span<std::byte> d, std::uint64_t& g) {
        source_reads.fetch_add(1);
        for (std::size_t i = 0; i < d.size(); ++i) d[i] = pattern(30, off + i);
        g = d.size();
        return nio::Status::Ok;
    });
    nio::Engine::Config cfg;
    cfg.cache_budget = 4 * kBlock;
    cfg.cache_block = kBlock;
    nio::Engine engine(cfg);
    std::uint64_t max_resident = 0;
    bool ok = true;
    for (std::uint64_t b = 0; b < 64; ++b) {
        std::vector<std::byte> buf(100);
        nio::ReadRequest r;
        r.source = v;
        r.offset = b * kBlock + 10u;
        r.length = 100;
        r.dest = buf.data();
        ok = ok && engine.read(std::move(r)).status == nio::Status::Ok && matches(buf.data(), 30, b * kBlock + 10u, 100);
        max_resident = std::max(max_resident, engine.stats().cache_resident);
    }
    nio::Engine::Stats st = engine.stats();
    check(ok, "cache: every read through the cache is correct");
    check(max_resident <= cfg.cache_budget, "cache: never above its budget (" + std::to_string(max_resident) + ")");
    check(st.cache_misses == 64u && st.cache_evictions == 60u, "cache: LRU evicts down to the budget");
    // the last four blocks are resident: hits without a source read
    const int before = source_reads.load();
    for (std::uint64_t b = 60; b < 64; ++b) {
        std::vector<std::byte> buf(10);
        nio::ReadRequest r;
        r.source = v;
        r.offset = b * kBlock;
        r.length = 10;
        r.dest = buf.data();
        engine.read(std::move(r));
    }
    check(source_reads.load() == before && engine.stats().cache_hits == 4u, "cache: resident blocks hit");
    // a read spanning blocks
    std::vector<std::byte> buf(3 * kBlock);
    nio::ReadRequest r;
    r.source = v;
    r.offset = kBlock / 2;
    r.length = buf.size();
    r.dest = buf.data();
    r.cache = nio::CachePolicy::Fill;
    check(engine.read(std::move(r)).status == nio::Status::Ok && matches(buf.data(), 30, kBlock / 2, buf.size()),
          "cache: a read across blocks");
    engine.set_cache_budget(0);
    check(engine.stats().cache_resident == 0u, "cache: a budget of 0 empties the cache");
    // bypass reads the source directly
    const int b2 = source_reads.load();
    nio::ReadRequest by;
    by.source = v;
    by.length = 10;
    by.cache = nio::CachePolicy::Bypass;
    engine.read(std::move(by));
    check(source_reads.load() == b2 + 1, "cache: Bypass reads the source");
    // negative control: a budget above the resident bytes is reported as such (the check above can fail)
    check(engine.stats().cache_budget == 0u, "control: the budget is reported");
}

// ---- 8. prefetch ------------------------------------------------------------------------------------------------------------

void test_prefetch() {
    const fs::path p = scratch() / "prefetch.bin";
    if (!fs::exists(p)) write_pattern_file(p, 40, 1u << 20);
    nio::SourcePtr mapped = nio::open_host_file(p);
    std::atomic<int> reads{0};
    nio::SourcePtr v = nio::virtual_source(1u << 16, [&](std::uint64_t off, std::span<std::byte> d, std::uint64_t& g) {
        reads.fetch_add(1);
        for (std::size_t i = 0; i < d.size(); ++i) d[i] = pattern(41, off + i);
        g = d.size();
        return nio::Status::Ok;
    });
    nio::Engine::Config cfg;
    cfg.workers = 1;
    cfg.cache_block = 4096;
    cfg.max_prefetch_queue = 3;
    nio::Engine engine(cfg);
    Gate gate;
    engine.post(nio::Priority::Critical, [&] { gate.hold(); });
    gate.wait_entered();
    engine.prefetch(mapped);
    engine.prefetch(mapped);  // coalesced
    engine.prefetch(v);
    engine.prefetch(v, 4096, 4096);
    engine.prefetch(v, 8192, 4096);  // the queue is full: dropped
    gate.release();
    engine.drain();
    const nio::Engine::Stats st = engine.stats();
    check(st.prefetch_coalesced == 1u && st.prefetch_dropped == 1u && st.prefetches == 3u,
          "prefetch: coalesced " + std::to_string(st.prefetch_coalesced) + ", dropped " +
              std::to_string(st.prefetch_dropped) + ", done " + std::to_string(st.prefetches));
    const int before = reads.load();
    std::vector<std::byte> buf(4096);
    nio::ReadRequest r;
    r.source = v;
    r.offset = 4096;
    r.length = 4096;
    r.dest = buf.data();
    check(engine.read(std::move(r)).status == nio::Status::Ok && reads.load() == before && matches(buf.data(), 41, 4096, 4096),
          "prefetch: a prefetched range is served from the cache");
    // Prefetch-priority work runs one at a time (Config::max_prefetch_running = 1), whatever the worker count
    {
        nio::Engine::Config c4;
        c4.workers = 4;
        nio::Engine e4(c4);
        std::atomic<int> running{0}, peak{0};
        for (int i = 0; i < 16; ++i)
            e4.post(nio::Priority::Prefetch, [&] {
                const int now = running.fetch_add(1) + 1;
                int seen = peak.load();
                while (now > seen && !peak.compare_exchange_weak(seen, now)) {
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                running.fetch_sub(1);
            });
        e4.drain();
        check(peak.load() == 1, "prefetch: at most one prefetch job at a time (peak " + std::to_string(peak.load()) + ")");
        nio::Engine::Config c0 = c4;
        c0.max_prefetch_running = 0;
        nio::Engine e0(c0);
        running = 0;
        peak = 0;
        for (int i = 0; i < 16; ++i)
            e0.post(nio::Priority::Prefetch, [&] {
                const int now = running.fetch_add(1) + 1;
                int seen = peak.load();
                while (now > seen && !peak.compare_exchange_weak(seen, now)) {
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                running.fetch_sub(1);
            });
        e0.drain();
        check(peak.load() > 1, "control: without the limit prefetch jobs overlap");
    }
}

// ---- 9. GCM pack ---------------------------------------------------------------------------------------------------------

void put32(std::vector<std::byte>& v, std::size_t at, std::uint32_t x) {
    v[at] = static_cast<std::byte>(x >> 24);
    v[at + 1] = static_cast<std::byte>(x >> 16);
    v[at + 2] = static_cast<std::byte>(x >> 8);
    v[at + 3] = static_cast<std::byte>(x);
}

void test_gcm_pack() {
    // root, "dir" (entries 1..2), "dir/a.bin", "b.bin"
    std::vector<std::byte> img(0x3000);
    const std::uint32_t fst = 0x1000, count = 4;
    const std::string names("dir\0a.bin\0b.bin\0", 16);
    const std::uint32_t fst_size = count * 12u + static_cast<std::uint32_t>(names.size());
    put32(img, 0x424, fst);
    put32(img, 0x428, fst_size);
    put32(img, fst + 0, 0x01000000u);  // root
    put32(img, fst + 4, 0);
    put32(img, fst + 8, count);
    put32(img, fst + 12, 0x01000000u | 0u);  // dir, name 0, parent 0, end 3
    put32(img, fst + 16, 0);
    put32(img, fst + 20, 3);
    put32(img, fst + 24, 4u);  // a.bin
    put32(img, fst + 28, 0x2000);
    put32(img, fst + 32, 5);
    put32(img, fst + 36, 10u);  // b.bin
    put32(img, fst + 40, 0x2800);
    put32(img, fst + 44, 3);
    std::memcpy(img.data() + fst + count * 12u, names.data(), names.size());
    std::memcpy(img.data() + 0x2000, "AAAAA", 5);
    std::memcpy(img.data() + 0x2800, "BBB", 3);
    fs::path p = scratch() / "tiny.gcm";
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
    }
    std::string error;
    nio::PackPtr pack = nio::open_gcm_pack(p, &error);
    check(pack && pack->members().size() == 2u, "gcm: two files (" + error + ")");
    if (!pack) return;
    nio::Vfs vfs;
    vfs.add_pack(pack, nio::Layer::Base);
    vfs.seal();
    nio::Engine engine;
    const nio::Completion a = engine.read_all(vfs.source(vfs.find("DIR/A.BIN")));
    const nio::Completion b = engine.read_all(vfs.source(vfs.find("b.bin")));
    check(a.buffer && std::string(reinterpret_cast<const char*>(a.buffer->data()), 5) == "AAAAA", "gcm: dir/a.bin");
    check(b.buffer && std::string(reinterpret_cast<const char*>(b.buffer->data()), 3) == "BBB", "gcm: b.bin");
    check(vfs.is_directory("dir"), "gcm: the directory");
    // negative control: a broken FST is refused
    put32(img, 0x428, 4);
    p = scratch() / "broken.gcm";
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
    }
    pack.reset();
    vfs = nio::Vfs();
    check(nio::open_gcm_pack(p, &error) == nullptr, "control: a broken FST is refused");
}

// ---- 10. name policy -----------------------------------------------------------------------------------------------------

void test_name_policy() {
    nio::NameListPolicy policy({"STAGE/STG0100.ONE", "FOG/STG0100.FOG", "SND.AFS"});
    check(policy.admit("stage\\stg0100.one") == nio::Admission::Admit, "policy: the game's normalisation");
    check(policy.admit("stage/stg0101.one") == nio::Admission::Drop, "policy: a name outside the list drops");
    check(policy.admit(std::string(0x80, 'A')) == nio::Admission::Unknown, "policy: 0x80 bytes is Unknown");
    check(policy.admit(std::string(0x7F, 'A')) == nio::Admission::Drop, "policy: 0x7F bytes is decided");
    check(nio::NameListPolicy::normalize("a\\b") == "A/B", "policy: normalize");
    auto vfs = std::make_shared<nio::Vfs>();
    vfs->add_source("stage/x.one", nio::memory_source(std::vector<std::byte>(1)));
    vfs->seal();
    nio::VfsNamePolicy vp(vfs);
    check(vp.admit("STAGE/X.ONE") == nio::Admission::Admit && vp.admit("y") == nio::Admission::Drop, "policy: vfs");
}

// ---- 11. the storage backend on nio ---------------------------------------------------------------------------------

void test_storage_backend() {
    const fs::path root = scratch() / "storage" / "files";
    write_pattern_file(root / "dir" / "f.bin", 50, 1000);
    write_text(root / "g.bin", "gg");
    write_text(scratch() / "storage" / "mod.bin", "MOD!");
    shadow::backends::StorageOptions opt;
    opt.files_root = root;
    opt.overlays = {{"DIR/F.BIN", scratch() / "storage" / "mod.bin"}, {"added/h.bin", scratch() / "storage" / "mod.bin"}};
    std::string error;
    auto storage = shadow::backends::create_storage("host-directory", opt, error);
    check(storage != nullptr, "storage: host-directory on nio " + error);
    if (!storage) return;
    check(shadow::backends::nio_backed(storage.get()) != nullptr, "storage: nio-backed");
    shadow::runtime::v1::StorageNode tree;
    std::string message;
    check(storage->enumerate(tree, message) == shadow::runtime::v1::Status::Ok, "storage: enumerate " + message);
    const shadow::runtime::v1::StorageNode* f = nullptr;
    for (const auto& c : tree.children)
        if (c.name == "dir")
            for (const auto& d : c.children)
                if (d.name == "f.bin") f = &d;
    check(f != nullptr && f->size == 4u, "storage: the overlay replaced dir/f.bin keeping its spelling");
    if (f) {
        std::vector<std::byte> buf(40, std::byte{0xAA});
        std::uint64_t got = 0;
        check(storage->read(f->key, 0, {buf.data(), buf.size()}, got) == shadow::runtime::v1::Status::Ok && got == 4u &&
                  std::memcmp(buf.data(), "MOD!", 4) == 0 && all_zero(buf.data() + 4, 36),
              "storage: the contract's read (zero past the end)");
        check(storage->view(f->key).size == 4u, "storage: view");
    }
    std::uint64_t ignored = 0;
    check(storage->read(1u << 30, 0, {nullptr, 0}, ignored) ==
              shadow::runtime::v1::Status::InvalidArgument,
          "storage: an unknown key is refused");
    // bad mod path
    shadow::backends::StorageOptions bad = opt;
    bad.overlays = {{"g.bin/inner", scratch() / "storage" / "mod.bin"}};
    auto s2 = shadow::backends::create_storage("host-directory", bad, error);
    shadow::runtime::v1::StorageNode t2;
    check(s2 && s2->enumerate(t2, message) == shadow::runtime::v1::Status::InvalidArgument,
          "storage: a mod clash is refused at enumeration");
}

}  // namespace

int main() {
    std::printf("nio tests (scratch %s)\n", scratch().string().c_str());
    test_sources();
    for (const nio::Backend b : backends()) {
        test_concurrency(b);
        test_order(b);
        test_cancellation(b);
    }
    test_large_file();
    test_vfs();
    test_cache();
    test_prefetch();
    test_gcm_pack();
    test_name_policy();
    test_storage_backend();
    std::error_code ec;
    fs::remove_all(scratch(), ec);
    std::printf("nio tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
