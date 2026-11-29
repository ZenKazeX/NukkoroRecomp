#pragma once

// The game's asynchronous file I/O, rewritten natively: piece "asyncio" of the distance + streaming rewrite
// (docs/distance-streaming/asyncio/README.md; RE record distance-streaming-re/08-async-io-cri-dvd and
// r2-04-frame-order-io). This header adds what the existing native file layer did not have:
//
//   NameListGate      the "exists" gate every background read passes (0x801E2A28 with the index 0x801E2B88 builds):
//                     the baked list of 3,614 disc names in main.dol, NOT the host file system. A pure C++ model
//                     (any thread, no guest memory) for native callers - the far-visibility "is this a disc file"
//                     query - and a guest owner of 0x801E2A28 that is the original function in C++, frame for frame.
//   BgReadSizes       the byte counts of TBGRead's read (0x800453E0's allocation, 0x80045150's reported size).
//   Prefetcher        modernized host I/O: every file the game opens through RtGCNFS is paged in on a host thread
//                     (PrefetchVirtualMemory / madvise, then one touch per page), so the copy the game thread makes
//                     later - a TBGRead publication at the next reaper, a whole-file sync load, ONE Open - finds its
//                     pages resident. Never observable: the guest's bytes, calls and timing are unchanged, and the
//                     game thread never waits for it.
//
// What stays where it is (already native, proven by their own CTests; docs/NATIVE_STREAMING_REPLACEMENT_PLAN.md):
// TBGReadManager::update 0x800453E0 and the read's publication at the reaper (native_expand_jobs.h, W2), the chunked
// read 0x80045150 and RtGCNFS's open / read / close (native_rtgcnfs.h), the whole-file sync load 0x800450C4 and the
// ONE layer (native_one.h), the DVD SDK entry points (native_file_api.h).

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "gekko/asset_runtime.h"
#include "gekko/types.h"
#include "nio/engine.h"

namespace gekko {

class Cpu;
namespace assets {
class AssetSystem;
}

namespace ds_asyncio {

// ---------------------------------------------------------------------------------------------------------------------
// The exists gate (0x801E2A28) and its first-letter index (0x801E2B88)
// ---------------------------------------------------------------------------------------------------------------------
//
// The original (PAL main.dol; VERIFIED from the instructions, docs/distance-streaming/asyncio/README.md 3):
//   index build 0x801E2B88 (once, guard byte r13+0x4565): memset(0x80584B60, 0xFF, 0x6C); for i = count-1 .. 0 over the
//     pointer table 0x8053F638 (count = the data word 0x805F7520 = 3,614): if the name's first byte (signed) is
//     'A'..'Z', index[c - 'A'] = i (so it ends as the FIRST such i); index[26] = count; then for j = 25 .. 0:
//     index[j] < 0 -> index[j] = index[j + 1] (an empty letter gets the next letter's start).
//   exists 0x801E2A28(path): copies at most 0x80 bytes of `path` into a stack buffer (frame 0xA0, buffer at +8),
//     a..z (signed compare) upper-cased, '\' -> '/', every other byte as it is, stopping after the NUL; c = the
//     buffer's first byte (signed);
//       c <  'A' : the range [0, index[1])          (NOT the whole table: the RE record's 08 README says so wrongly)
//       c >= 'A' : the range [index[c - 'A'], index[c - 'A' + 1])  (past 'Z' it reads words after the index)
//     start == -1 -> 0; else 1 for the first i in the range (signed compare) with strcmp(table[i], buffer) == 0, else 0.
//   A request whose name is not in the list is dropped by 0x8004506C without a callback.
class NameListGate {
public:
    static constexpr u32 kTable = 0x8053F638u;   // const char* [count]
    static constexpr u32 kCount = 0x805F7520u;   // the data word 3,614
    static constexpr u32 kIndex = 0x80584B60u;   // s32 [27], built at boot
    static constexpr u32 kCopyLimit = 0x80u;     // the copy loop's ctr

    NameListGate() = default;
    // The list in table order. Builds the index exactly as 0x801E2B88 does.
    explicit NameListGate(std::vector<std::string> names);
    // The table as guest memory holds it (count word, pointer table, strings); nothing when it is not readable.
    static std::optional<NameListGate> from_guest(Cpu& c);

    // 0x801E2A28's buffer: the bytes it copies (upper-cased a-z, '\' -> '/'), `terminated` when a NUL was copied
    // within 0x80 bytes (the original then leaves the rest of the buffer as the stack held it).
    struct Normalized {
        std::string text;         // the copied bytes before the NUL (all 0x80 when not terminated)
        bool terminated = true;
    };
    static Normalized normalize(std::string_view path);

    // The answer 0x801E2A28 gives, or Unknown where the original depends on memory outside the list: a first byte past
    // 'Z' (it reads words after its index) or a name of 0x80 bytes or more (it compares stack bytes past its buffer).
    // No disc name is either.
    enum class Answer : u8 { No = 0, Yes = 1, Unknown = 2 };
    Answer exists(std::string_view path) const;
    // Whether `path`, normalised, is one of the list's names: the far-visibility query (a far reader must stay within
    // what the game itself could request). Equal to exists() == Yes for every path whose answer is known.
    bool contains(std::string_view path) const;

    s32 index_word(u32 k) const noexcept { return k < index_.size() ? index_[k] : -1; }
    std::size_t size() const noexcept { return names_.size(); }
    const std::string& name(std::size_t i) const { return names_[i]; }

    // Process-wide copy for native callers on any thread (Far World). Published once by the guest owner when it first
    // runs (or by a test); immutable afterwards. Null until then.
    static std::shared_ptr<const NameListGate> shared();
    static void publish(std::shared_ptr<const NameListGate> gate);

private:
    std::vector<std::string> names_;
    std::array<s32, 27> index_{};
    std::unordered_map<std::string, std::vector<u32>> positions_;
};

// ---------------------------------------------------------------------------------------------------------------------
// TBGRead's byte counts (VERIFIED: 0x800454A4..0x800454B8, 0x80045150)
// ---------------------------------------------------------------------------------------------------------------------
struct BgReadSizes {
    static constexpr u32 kChunk = 0x2000u;  // `li r7, 0x2000` at 0x800456C0
    // A request without a destination: the manager allocates roundup32(length) on the game thread and stores that
    // size in request word +8 (0x800454A4..0x800454B8).
    static constexpr u32 allocation(u32 length) noexcept { return (length + 0x1Fu) & ~0x1Fu; }
    // The read loop's result with every RwFread delivering its whole count (the RAM-resident namespace never reads
    // short): `length` bytes in chunks while more than a chunk remains (signed compare), the last chunk counted rounded
    // up to 32; chunk 0 reads the file in one RwFread and returns length x count.
    static constexpr u32 reported(u32 length, u32 chunk) noexcept {
        if (chunk == 0u) return length;
        u32 total = 0u;
        for (u32 remaining = length; remaining != 0u;) {
            if (static_cast<s32>(remaining) > static_cast<s32>(chunk)) {
                total += chunk;
                remaining -= chunk;
            } else {
                total += (remaining + 0x1Fu) & ~0x1Fu;
                remaining = 0u;
            }
        }
        return total;
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// Prefetcher: host page-in of opened files, off the game thread - on the nio engine since the I/O rewrite
// ---------------------------------------------------------------------------------------------------------------------
//
// Contract (not observable; docs/distance-streaming/asyncio/README.md 5, docs/io/io-core/README.md):
//   * submit() is the only game-thread cost: a short mutex and one queue push on the nio engine at Priority::Prefetch.
//     It never waits.
//   * The job (on a nio worker) acquires the asset (a mapped view or a replacement's bytes; the resource manager is
//     thread-safe), asks the OS to read the whole range ahead (nio::advise_willneed: PrefetchVirtualMemory /
//     MADV_WILLNEED) and touches one byte per page, so the pages are in this process's working set when the game
//     thread copies them. It reads host memory only, never guest memory or game state.
//   * Ordering and timing of everything the guest sees are unchanged: the reads still copy at the points they always
//     did (W2: the reaper of the next iteration; sync loads: inline). If the engine is behind, the copy takes the page
//     faults itself, as before - nothing waits.
//   * Shutdown: the destructor cancels what is still queued (it was only a hint) and waits for a running job.
class Prefetcher {
public:
    explicit Prefetcher(assets::AssetSystem& assets) noexcept;
    Prefetcher(assets::AssetSystem& assets, nio::Engine& engine) noexcept;
    ~Prefetcher();
    Prefetcher(const Prefetcher&) = delete;
    Prefetcher& operator=(const Prefetcher&) = delete;

    void start();
    bool running() const noexcept { return started_; }
    // Game thread. Queues `id` unless it is already queued.
    void submit(assets::AssetId id);
    // Tests: waits until nothing submitted is queued or running (never called by the game).
    void drain_for_test();

    struct Stats {
        u64 submitted = 0, coalesced = 0, prefetched = 0, failed = 0, bytes = 0, pages = 0;
        u64 worker_ns = 0;
    };
    Stats stats() const;

private:
    void page_in(assets::AssetId id);

    assets::AssetSystem& assets_;
    nio::Engine& engine_;
    std::uint64_t group_;  // this prefetcher's cancel group on the engine
    mutable std::mutex mutex_;
    std::condition_variable idle_;
    std::unordered_map<u32, bool> queued_;  // ids queued and not started
    u64 outstanding_ = 0;                   // posted and not finished
    bool started_ = false;
    Stats stats_;
};

// ---------------------------------------------------------------------------------------------------------------------
// The installer
// ---------------------------------------------------------------------------------------------------------------------
//
// Switches (read once at install; default ON since the DVD removal, "0" turns one off - the A/B control and an escape
// hatch):
//   SHADOW_DS_NAME_GATE   the C++ owner of 0x801E2A28; its first call publishes NameListGate::shared()
//   SHADOW_DS_PREFETCH    the host page-in of every RtGCNFS open
// With SHADOW_DS_NAME_GATE=0 nothing is hooked at 0x801E2A28 and NameListGate::shared() stays null (Far World then
// falls back to the mounted namespace).
class AsyncIo {
public:
    AsyncIo(Cpu& cpu, assets::AssetSystem& assets) noexcept : cpu_(cpu), assets_(assets) {}
    // Installs the hooks. Call after NativeRtGcnFs::install (the open observer is set by the caller).
    void install();
    // RtGCNFS's open observer: the namespace entry of every file opened successfully (game thread).
    void on_open(u32 entry);

    bool name_gate_owned() const noexcept { return own_name_gate_; }
    bool prefetching() const noexcept { return prefetcher_ != nullptr; }
    struct Stats {
        u64 gate_calls = 0, gate_yes = 0, gate_declined = 0;
        Prefetcher::Stats prefetch;
    };
    Stats stats() const;

private:
    Cpu& cpu_;
    assets::AssetSystem& assets_;
    bool own_name_gate_ = false;
    std::unique_ptr<Prefetcher> prefetcher_;
    Stats stats_;
};

// The owner of 0x801E2A28 as a free function, for the oracle test: runs the original's work on `c` (r3 = path, r1 =
// the caller's stack, LR = the return site), writes its frame and leaves r3, r1, LR and r28..r31 as the original's
// epilogue does. False (nothing written) when the original would read outside the name list - the caller then runs
// the original instructions.
bool serve_exists(Cpu& c);

}  // namespace ds_asyncio
}  // namespace gekko
