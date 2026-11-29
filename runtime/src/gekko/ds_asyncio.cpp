// The game's asynchronous file I/O, rewritten natively (piece "asyncio"). Contract: include/gekko/ds_asyncio.h,
// docs/distance-streaming/asyncio/README.md.

#include "gekko/ds_asyncio.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "gekko/asset_mount.h"
#include "gekko/asset_providers.h"
#include "gekko/cpu.h"

namespace gekko::ds_asyncio {

namespace {

constexpr u32 kExists = 0x801E2A28u;   // the installed exists filter (filter +4 since 0x801E26A8)
constexpr u32 kFrame = 0xA0u;          // stwu r1, -0xA0(r1)
constexpr u32 kBuffer = 0x8u;          // addi r4, r1, 8
constexpr u32 kSave = 0x90u;           // stmw r28, 0x90(r1)
constexpr u32 kNameLimit = 0x10000u;   // a guest name longer than this is not a name (the owner then declines)

// Default on (since the DVD removal); "0" turns a switch off - the A/B control and the escape hatch.
bool switch_on(const char* name) {
    const char* v = std::getenv(name);
    return v == nullptr || !(v[0] == '0' && v[1] == '\0');
}

// The copy loop's byte transform (0x801E2A48..0x801E2A90): signed compares, so bytes >= 0x80 pass unchanged.
constexpr u8 transform(u8 b) noexcept {
    const s32 c = static_cast<s8>(b);
    if (c >= 'a' && c <= 'z') return static_cast<u8>(b - 0x20u);
    if (c == '\\') return static_cast<u8>('/');
    return b;
}

std::mutex g_shared_mutex;
std::shared_ptr<const NameListGate> g_shared;

}  // namespace

// ---- NameListGate -----------------------------------------------------------------------------------------------------

NameListGate::NameListGate(std::vector<std::string> names) : names_(std::move(names)) {
    // 0x801E2B88: memset 0xFF; backwards over the table, a first byte 'A'..'Z' (signed) stores i; [26] = count; holes
    // take the next letter's start, from 25 down to 0.
    index_.fill(-1);
    const s32 count = static_cast<s32>(names_.size());
    for (s32 i = count - 1; i >= 0; --i) {
        const std::string& n = names_[static_cast<std::size_t>(i)];
        const s32 c = n.empty() ? 0 : static_cast<s8>(n[0]);
        if (c >= 'A' && c <= 'Z') index_[static_cast<std::size_t>(c - 'A')] = i;
    }
    index_[26] = count;
    for (s32 j = 25; j >= 0; --j)
        if (index_[static_cast<std::size_t>(j)] < 0) index_[static_cast<std::size_t>(j)] = index_[static_cast<std::size_t>(j) + 1u];
    for (u32 i = 0; i < names_.size(); ++i) positions_[names_[i]].push_back(i);
}

std::optional<NameListGate> NameListGate::from_guest(Cpu& c) {
    const u32 count = c.mem_read32(kCount);
    if (count == 0u || count > 0x10000u) return std::nullopt;
    std::vector<std::string> names;
    names.reserve(count);
    for (u32 i = 0; i < count; ++i) {
        const u32 at = c.mem_read32(kTable + i * 4u);
        if (at < 0x80000000u || at >= 0x81800000u) return std::nullopt;
        std::string s;
        for (u32 k = 0;; ++k) {
            if (k >= kNameLimit) return std::nullopt;
            const u8 b = c.mem_read8(at + k);
            if (b == 0u) break;
            s.push_back(static_cast<char>(b));
        }
        names.push_back(std::move(s));
    }
    return NameListGate(std::move(names));
}

NameListGate::Normalized NameListGate::normalize(std::string_view path) {
    Normalized out;
    out.terminated = false;
    for (u32 k = 0; k < kCopyLimit; ++k) {
        const u8 b = k < path.size() ? static_cast<u8>(path[k]) : 0u;  // string_view: its end stands for the NUL
        const u8 t = transform(b);
        if (t == 0u) {
            out.terminated = true;
            return out;
        }
        out.text.push_back(static_cast<char>(t));
    }
    return out;
}

NameListGate::Answer NameListGate::exists(std::string_view path) const {
    const Normalized n = normalize(path);
    const s32 c = n.text.empty() ? 0 : static_cast<s8>(n.text[0]);
    s32 start = 0, end = 0;
    if (c < 'A') {
        start = 0;
        end = index_[1];
    } else if (c <= 'Z') {
        start = index_[static_cast<std::size_t>(c - 'A')];
        end = index_[static_cast<std::size_t>(c - 'A') + 1u];
    } else {
        return Answer::Unknown;  // the original reads words after its 27-word index
    }
    if (start == -1) return Answer::No;
    if (!n.terminated) {
        // strcmp(name, buffer) with 0x80 non-NUL buffer bytes: a shorter name differs at its NUL; a name of 0x80 bytes or
        // more would compare stack bytes past the buffer.
        for (s32 i = start; i < end; ++i)
            if (names_[static_cast<std::size_t>(i)].size() >= kCopyLimit) return Answer::Unknown;
        return Answer::No;
    }
    const auto it = positions_.find(n.text);
    if (it == positions_.end()) return Answer::No;
    for (const u32 i : it->second)
        if (static_cast<s32>(i) >= start && static_cast<s32>(i) < end) return Answer::Yes;
    return Answer::No;
}

bool NameListGate::contains(std::string_view path) const {
    const Normalized n = normalize(path);
    return n.terminated && positions_.count(n.text) != 0u;
}

std::shared_ptr<const NameListGate> NameListGate::shared() {
    std::lock_guard lock(g_shared_mutex);
    return g_shared;
}

void NameListGate::publish(std::shared_ptr<const NameListGate> gate) {
    std::lock_guard lock(g_shared_mutex);
    if (g_shared == nullptr) g_shared = std::move(gate);
}

// ---- the owner of 0x801E2A28 ----------------------------------------------------------------------------------------

bool serve_exists(Cpu& c) {
    const u32 path = c.gpr[3], caller = c.gpr[1], link = c.lr;
    // The bucket first (from the first byte only), so a decline writes nothing.
    const s32 first = static_cast<s8>(transform(c.mem_read8(path)));
    s32 start = 0, end = 0;
    if (first < 'A') {
        start = 0;
        end = static_cast<s32>(c.mem_read32(NameListGate::kIndex + 4u));  // lwz r29, 4(r3)
    } else {
        const u32 at = NameListGate::kIndex + static_cast<u32>(first - 'A') * 4u;  // -0x104 / -0x100 from base + c*4
        start = static_cast<s32>(c.mem_read32(at));
        end = static_cast<s32>(c.mem_read32(at + 4u));
    }
    const s32 count = static_cast<s32>(c.mem_read32(NameListGate::kCount));
    const bool scans = start != -1 && start < end;
    if (scans && (start < 0 || end > count)) return false;  // the original would read past the pointer table

    // stwu r1, -0xA0(r1); stw r0 (LR), 0xA4(r1); stmw r28, 0x90(r1).
    const u32 frame = caller - kFrame;
    c.mem_write32(frame, caller);
    c.mem_write32(caller + 4u, link);
    for (u32 r = 28u; r <= 31u; ++r) c.mem_write32(frame + kSave + (r - 28u) * 4u, c.gpr[r]);
    // The copy loop: each byte stored, then tested for the NUL (at most 0x80).
    const u32 buffer = frame + kBuffer;
    u32 length = 0u;
    bool terminated = false;
    for (; length < NameListGate::kCopyLimit; ++length) {
        const u8 b = transform(c.mem_read8(path + length));
        c.mem_write8(buffer + length, b);
        if (b == 0u) {
            terminated = true;
            break;
        }
    }
    u32 result = 0u;
    if (scans) {
        // strcmp(table[i], buffer) == 0 for the first i (strcmp 0x803AD96C is a leaf: no stack writes). Without a NUL in
        // the buffer the comparison continues into the stack words after it, exactly as the original's does.
        for (s32 i = start; i < end && result == 0u; ++i) {
            const u32 name = c.mem_read32(NameListGate::kTable + static_cast<u32>(i) * 4u);
            for (u32 k = 0;; ++k) {
                const u8 a = c.mem_read8(name + k), b = c.mem_read8(buffer + k);
                if (a != b) break;
                if (a == 0u) {
                    result = 1u;
                    break;
                }
            }
        }
    }
    (void)terminated;
    // Epilogue: lmw r28 (the caller's values, unchanged), lwz r0, 0xA4(r1); mtlr r0; addi r1, r1, 0xA0; blr.
    c.gpr[0] = link;
    c.gpr[3] = result;
    c.gpr[1] = caller;
    c.lr = link;
    return true;
}

// ---- Prefetcher -----------------------------------------------------------------------------------------------------

Prefetcher::~Prefetcher() {
    if (worker_.joinable()) {
        worker_.request_stop();
        wake_.notify_all();
        worker_.join();
    }
}

void Prefetcher::start() {
    if (worker_.joinable()) return;
    worker_ = std::jthread([this](std::stop_token stop) { work(stop); });
}

void Prefetcher::submit(assets::AssetId id) {
    if (!id.valid()) return;
    {
        std::lock_guard lock(mutex_);
        ++stats_.submitted;
        if (std::find(queue_.begin(), queue_.end(), id) != queue_.end()) {
            ++stats_.coalesced;
            return;
        }
        queue_.push_back(id);
    }
    wake_.notify_one();
}

void Prefetcher::drain_for_test() {
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [this] { return queue_.empty() && !busy_; });
}

Prefetcher::Stats Prefetcher::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

void Prefetcher::work(std::stop_token stop) {
    constexpr u64 kPage = 0x1000u;
    for (;;) {
        assets::AssetId id{};
        {
            std::unique_lock lock(mutex_);
            busy_ = false;
            if (queue_.empty()) idle_.notify_all();
            if (!wake_.wait(lock, stop, [this] { return !queue_.empty(); })) return;
            id = queue_.front();
            queue_.pop_front();
            busy_ = true;
        }
        const auto started = std::chrono::steady_clock::now();
        u64 bytes = 0u, pages = 0u;
        bool ok = false;
        {
            const assets::AssetHandle handle = assets_.resources().acquire(id);
            if (handle.valid() && handle.bytes().data != nullptr) {
                const u8* data = handle.bytes().data;
                bytes = handle.bytes().size;
                assets::prefault_range(data, bytes);
                // One read per page brings each page into this process's working set (a soft fault here instead of on
                // the game thread); the volatile sum keeps the reads.
                volatile u8 sink = 0u;
                for (u64 at = 0; at < bytes && !stop.stop_requested(); at += kPage, ++pages) sink = sink + data[at];
                (void)sink;
                ok = true;
            }
        }
        const u64 ns = static_cast<u64>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
        std::lock_guard lock(mutex_);
        if (ok) {
            ++stats_.prefetched;
            stats_.bytes += bytes;
            stats_.pages += pages;
        } else {
            ++stats_.failed;
        }
        stats_.worker_ns += ns;
    }
}

// ---- AsyncIo ----------------------------------------------------------------------------------------------------------

void AsyncIo::install() {
    own_name_gate_ = switch_on("SHADOW_DS_NAME_GATE");
    if (switch_on("SHADOW_DS_PREFETCH")) {
        prefetcher_ = std::make_unique<Prefetcher>(assets_);
        prefetcher_->start();
    }
    // The exists filter, only with the switch: the C++ original, and its first call publishes the list for native callers.
    // Without it nothing is installed (the default build runs exactly as before this piece).
    if (!own_name_gate_) return;
    cpu_.install_hle(
        kExists,
        [this](Cpu& c) {
            if (NameListGate::shared() == nullptr) {
                if (std::optional<NameListGate> gate = NameListGate::from_guest(c))
                    NameListGate::publish(std::make_shared<const NameListGate>(std::move(*gate)));
            }
            ++stats_.gate_calls;
            if (!serve_exists(c)) {
                ++stats_.gate_declined;
                return false;
            }
            if (c.gpr[3] != 0u) ++stats_.gate_yes;
            return true;
        },
        "ds asyncio: the exists filter 0x801E2A28 (C++ original)");
}

void AsyncIo::on_open(u32 entry) {
    if (prefetcher_ == nullptr) return;
    prefetcher_->submit(assets_.asset_of(entry));
}

AsyncIo::Stats AsyncIo::stats() const {
    Stats s = stats_;
    if (prefetcher_ != nullptr) s.prefetch = prefetcher_->stats();
    return s;
}

}  // namespace gekko::ds_asyncio
