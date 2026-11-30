#pragma once

// The providers: the only code in the asset runtime that knows where bytes
// physically live. Everything above them speaks AssetId.
//
// There are two, and the shape of each is dictated by what it can do without
// copying:
//
//   FileProvider     a host file, mapped. Serves in place, so a "load" is a
//                    page fault and nothing else. No read-ahead, no residency
//                    budget, no warm-up - the OS page cache is the cache, and
//                    it is shared, evictable and already warm on the second run.
//
//   MemoryProvider   bytes the runtime itself owns: a game file replaced by
//                    native content (asset_mount.h AssetSystem::replace).
//                    Served in place.
//
// Sofdec streams need no provider of their own: a .sfd is a host file and the
// stream pump reads ranges of it, which is exactly FileProvider::read. The
// ring buffer, the low-water hysteresis and the frame pacing live with the
// consumer, where the recovered behaviour puts them - not in storage.

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "gekko/asset_runtime.h"
#include "gekko/types.h"
#include "nio/source.h"

namespace gekko::assets {

// A read-only mapping of a whole host file. The pages are the operating
// system's page-cache pages: no second copy exists, and nothing is committed
// to this process that the OS cannot evict.
class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile();
    MappedFile(MappedFile&&) noexcept;
    MappedFile& operator=(MappedFile&&) noexcept;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    bool open(const std::filesystem::path& path);
    void close() noexcept;

    const u8* data() const noexcept { return base_; }
    u64 size() const noexcept { return size_; }
    bool valid() const noexcept { return base_ != nullptr; }

    // Ask the OS to bring this mapping's pages in, without copying and without
    // committing anything private. Asynchronous and advisory: it returns
    // immediately and the pages arrive on the system's own time.
    //
    // This is what replaces the 1,294 MiB bulk preload. Deleting that load
    // removed a second resident copy of the page cache, but it also removed
    // the thing that was hiding cold-start latency: with a cold page cache the
    // FIRST touch of a file is now a major fault taken inline on the game
    // thread, inside the guest's own read. Warming is the honest fix -- it
    // keeps the bytes in the OS cache, where they are shared and evictable,
    // instead of copying them somewhere they are neither.
    void prefault() const noexcept;

private:
    // nio::MappedFile since the I/O rewrite (docs/io/io-core/README.md): one mapping implementation in the port.
    std::shared_ptr<const nio::MappedFile> file_;
    const u8* base_ = nullptr;
    u64 size_ = 0;
};

// Host files, mapped lazily. `key` is an index into the path table, so an
// asset that is never touched costs one string and nothing else.
//
// Opening is the one host cost a read can pay besides the copy: a cold
// CreateFileW + CreateFileMappingW took 14-71 % of each measured cold
// stage-load stall on the game thread (findings-20261019-ES, ES_REPORT 2).
// preopen() moves that cost to a background thread at mount. It changes
// nothing a read returns or when: reads stay synchronous (the file API's
// contract), a file is opened exactly once by whichever thread gets there
// first (the other waits for that one open), and a failed open stays failed.
class FileProvider final : public AssetProvider {
public:
    FileProvider() = default;
    ~FileProvider() override;
    FileProvider(const FileProvider&) = delete;
    FileProvider& operator=(const FileProvider&) = delete;

    const char* name() const noexcept override { return "file"; }

    // Returns the key to store in the registry record.
    u64 add(std::filesystem::path path);

    // Opens and maps every file added so far on one background thread (below
    // normal priority), in key order. Once per provider; files added later
    // open on first use as before. GEKKO_ASSET_PREOPEN=0 turns it off: a
    // diagnostic control for the before/after load-stall measurement (host
    // file-open timing only - nothing the game can see changes).
    void preopen();

    ByteSpan map(u64 key, u64 size) override;
    bool read(u64 key, u64 offset, u64 length, u8* dest, u64& got) override;

    struct Stats {
        u64 known = 0;
        u64 mapped = 0;
        u64 mapped_bytes = 0;
        u64 failures = 0;
        u64 preopened = 0;  // of `mapped` + `failures`: opened by the background thread
    };
    Stats stats() const noexcept;

private:
    struct Slot {
        std::filesystem::path path;
        MappedFile file;
        std::once_flag opened;  // one open per file, by whichever thread comes first
    };
    Slot* mapped_slot(u64 key);
    void open_slot(Slot& slot, bool background);

    std::vector<std::unique_ptr<Slot>> slots_;
    mutable std::mutex mutex_;  // slots_ and stats_; never held across an open
    Stats stats_{};
    std::thread preopener_;
    std::atomic<bool> stop_{false};
};

// Asks the OS to read [base, base + size) of a mapped view ahead, asynchronously (PrefetchVirtualMemory / MADV_WILLNEED);
// returns at once and never fails a load. MappedFile::prefault is this over the whole mapping; the asyncio prefetcher
// (gekko/ds_asyncio.h) calls it on a host thread for every file the game opens.
void prefault_range(const void* base, u64 size) noexcept;

// cs2/ram: drops the resident pages of [base, base + size) of a mapped host file from the process's working set (they stay
// in the system file cache; a later read faults them back softly). For ranges read once at the mount. Windows: VirtualUnlock
// on pages that are not locked removes them from the working set; elsewhere nothing.
void release_view_pages(const void* base, u64 size) noexcept;


// Whole files held in memory. Added before the mount and never changed after,
// so reads need no lock.
class MemoryProvider final : public AssetProvider {
public:
    const char* name() const noexcept override { return "memory"; }

    // Returns the key to store in the registry record.
    u64 add(std::vector<u8> bytes);
    // A file produced at every read by `reader` (AssetSystem::replace_virtual): nothing held, never mapped (map()
    // returns no span, so every access reads).
    using VirtualReader = std::function<bool(u64 offset, u64 length, u8* dest, u64& got)>;
    u64 add_virtual(u64 size, VirtualReader reader, std::string name = {});

    // cs2/ram: a file that is `base`'s file `base_key` (exactly `size` bytes long) with `patches` laid over it - what a
    // replacement that changes a few ranges of an original needs, instead of a private copy of the whole file. No
    // patches at all = the original served unchanged. Reads reconstruct exactly the bytes a full copy would hold;
    // map() returns no span (the bytes exist only as base + patches), so a whole-file acquire materialises.
    struct Patch {
        u64 offset = 0;
        std::vector<u8> bytes;
    };
    u64 add_delta(AssetProvider* base, u64 base_key, u64 size, std::vector<Patch> patches);

    // Accounting: bytes this provider holds privately, and how many files are held as deltas.
    struct Held {
        u64 files = 0, file_bytes = 0, deltas = 0, delta_bytes = 0, delta_logical_bytes = 0;
    };
    Held held() const noexcept;
    // Every held content as (label, size, FNV-1a 64 of the bytes as
    // reads return them): a diagnostic that proves two builds serve the same bytes. A virtual file is not listed.
    void digests(const std::function<void(const std::string& label, u64 size, u64 fnv)>& sink);

    ByteSpan map(u64 key, u64 size) override;
    bool read(u64 key, u64 offset, u64 length, u8* dest, u64& got) override;

private:
    // Not bit 63: the mount stores keys as s64 and treats a negative one as "not replaced" (AssetSystem::mount's
    // replacement_of_entry).
    static constexpr u64 kVirtualBit = 1ull << 61;
    static constexpr u64 kDeltaBit = 1ull << 60;
    struct Virtual {
        u64 size;
        VirtualReader reader;
        std::string name;
    };
    struct Delta {
        AssetProvider* base = nullptr;
        u64 base_key = 0;
        u64 size = 0;
        std::vector<Patch> patches;  // sorted by offset, disjoint
        u64 seq = 0;                 // creation number (shared with the plain files)
    };
    const std::vector<u8>* file_of(u64 key) const;  // a plain key's bytes; null for a delta, a virtual or a bad key
    bool read_delta(const Delta& delta, u64 offset, u64 length, u8* dest, u64& got);
    std::vector<std::vector<u8>> files_;
    std::vector<u64> file_seq_;  // creation number of each plain file
    std::vector<Delta> deltas_;
    u64 next_seq_ = 0;
    std::vector<Virtual> virtuals_;
};

}  // namespace gekko::assets
