#pragma once

// nio sources: one file's bytes, wherever they live (docs/io/NIO_API.md "Sources").
//
//   host file     a file of the host file system: positional reads (overlapped on Windows, pread elsewhere) and, when
//                 opened with map = true, a read-only memory-mapped view of the whole file
//   memory        bytes the caller hands over (shared, immutable)
//   virtual       bytes produced by a callback at every read (nothing held)
//   slice         a range of another source (a member of a packed archive, a file inside a disc image)
//
// Every source is immutable after construction (size included) and safe to read from any number of threads at once.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "nio/types.h"

namespace nio {

class Source {
public:
    virtual ~Source() = default;

    // The size in bytes (64-bit). Fixed for the source's lifetime.
    virtual std::uint64_t size() const noexcept = 0;

    // The whole file in place when the source has it in memory (a mapped view, memory bytes), else empty. A non-empty
    // view stays valid for the source's lifetime. Never blocks on I/O (a mapping is created at most once; its pages
    // arrive on first touch, or ahead of it through advise_willneed / Engine::prefetch).
    virtual std::span<const std::byte> view() noexcept { return {}; }

    // A blocking positional read: copies min(dest.size(), size() - offset) bytes from `offset` into dest and sets
    // `got` to that count. Never zero-fills (the engine does, per request). offset >= size() reads nothing and
    // returns Ok with got = 0. Thread-safe.
    virtual Status read(std::uint64_t offset, std::span<std::byte> dest, std::uint64_t& got) = 0;

    // The host file behind this source when the engine may read it with native asynchronous I/O (Windows: a HANDLE
    // opened for overlapped I/O, `native_offset` added to every offset), else null. Sources that are not plain host
    // files return null and are read with read() on a worker.
    struct Native {
        void* handle = nullptr;
        std::uint64_t base = 0;  // the source's byte 0 in the host file
    };
    virtual Native native() noexcept { return {}; }

    // For telemetry and errors: a host path, "memory", "virtual:<name>", "slice of <...>".
    virtual std::string describe() const = 0;

    // A process-unique number (cache keys).
    std::uint64_t uid() const noexcept { return uid_; }

protected:
    Source() noexcept;

private:
    std::uint64_t uid_;
};

using SourcePtr = std::shared_ptr<Source>;

// ---- host files -------------------------------------------------------------------------------------------------------

struct OpenOptions {
    bool map = true;              // expose a mapped view (mapping created lazily, once, on the first view())
    bool sequential_hint = false; // FILE_FLAG_SEQUENTIAL_SCAN / POSIX_FADV_SEQUENTIAL
};

// Opens a host file read-only. Null with `status` NotFound / IoError (and `error` text when given) on failure. The
// size is taken at open; a file that changes size later is the host's problem, never a read past the size taken.
SourcePtr open_host_file(const std::filesystem::path& path, const OpenOptions& options = {}, Status* status = nullptr,
                         std::string* error = nullptr);

// A host file whose open is deferred to its first use (view / read / native), by whichever thread comes first; the
// others wait for that one open. `size` is the size the caller enumerated; a failed open stays failed (every read
// IoError). This is what a VFS over a directory tree holds: an untouched file costs a path and nothing else.
SourcePtr lazy_host_file(std::filesystem::path path, std::uint64_t size, const OpenOptions& options = {});
// Forces a lazy (or plain) host source's open now; true when it is usable. For background pre-opening.
bool ensure_open(Source& source) noexcept;
// Reads a host source's file-system metadata without opening it (a cold first open then finds it cached); nothing for
// other sources or an already opened one. API 1.3.
void warm_metadata(Source& source) noexcept;

// ---- in-memory and computed sources -----------------------------------------------------------------------------------

SourcePtr memory_source(std::shared_ptr<const std::vector<std::byte>> bytes, std::string name = "memory");
SourcePtr memory_source(std::vector<std::byte> bytes, std::string name = "memory");

using ReadFn = std::function<Status(std::uint64_t offset, std::span<std::byte> dest, std::uint64_t& got)>;
// A source whose bytes `read` produces at every call (it must honour the Source::read contract and be thread-safe).
SourcePtr virtual_source(std::uint64_t size, ReadFn read, std::string name = "virtual");

// [offset, offset + size) of `base` (clamped to base's size). Keeps `base` alive. A view of a slice is the base's view
// narrowed; native I/O goes to the base's handle at base + offset.
SourcePtr slice_source(SourcePtr base, std::uint64_t offset, std::uint64_t size, std::string name = {});

// ---- memory-mapped files (absorbs gekko::assets::MappedFile and the archives piece's shadow::assets::MappedFile) ----

// A read-only mapping of a whole host file (Win32 file mapping / POSIX mmap). Empty files map to a valid, empty view.
class MappedFile {
public:
    static std::shared_ptr<const MappedFile> open(const std::filesystem::path& path, std::string* error = nullptr);
    ~MappedFile();
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    std::span<const std::byte> bytes() const noexcept { return {data_, size_}; }
    const std::uint8_t* data() const noexcept { return reinterpret_cast<const std::uint8_t*>(data_); }
    std::uint64_t size() const noexcept { return size_; }

private:
    MappedFile() = default;
    const std::byte* data_ = nullptr;
    std::uint64_t size_ = 0;
    void* file_ = nullptr;     // Windows HANDLE
    void* mapping_ = nullptr;  // Windows HANDLE
    int fd_ = -1;              // POSIX
    friend class HostFileAccess;
};

// Asks the OS to read [data, data + size) of a mapped view ahead, asynchronously (PrefetchVirtualMemory /
// MADV_WILLNEED). Returns at once; advisory only.
void advise_willneed(const void* data, std::uint64_t size) noexcept;
// Drops [data, data + size) of a mapped view from this process's working set (the pages stay in the system cache).
// Windows: VirtualUnlock; elsewhere MADV_DONTNEED is NOT used (it would discard file pages of a private mapping on
// some systems); nothing.
void release_resident(const void* data, std::uint64_t size) noexcept;
// Touches one byte per page of [data, data + size) so the pages are resident in this process (returns the page count).
std::uint64_t touch_pages(const void* data, std::uint64_t size) noexcept;

}  // namespace nio
