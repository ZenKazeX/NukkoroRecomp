// nio sources (include/nio/source.h): host files (positional reads, lazy open, read-only mappings), memory, virtual and
// slice sources, and the OS page hints.

#include "nio/source.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nio {

namespace {
std::atomic<std::uint64_t> g_next_uid{1};

std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}
}  // namespace

Source::Source() noexcept : uid_(g_next_uid.fetch_add(1, std::memory_order_relaxed)) {}

std::string_view to_string(Status s) noexcept {
    switch (s) {
        case Status::Ok: return "ok";
        case Status::Pending: return "pending";
        case Status::NotFound: return "not-found";
        case Status::OutOfRange: return "out-of-range";
        case Status::IoError: return "io-error";
        case Status::Cancelled: return "cancelled";
        case Status::Refused: return "refused";
        case Status::ShuttingDown: return "shutting-down";
    }
    return "unknown";
}

std::string_view to_string(Layer l) noexcept {
    switch (l) {
        case Layer::Base: return "base";
        case Layer::Extra: return "extra";
        case Layer::Pack: return "pack";
        case Layer::Mod: return "mod";
        case Layer::Memory: return "memory";
    }
    return "unknown";
}

// ---- OS page hints --------------------------------------------------------------------------------------------------

void advise_willneed(const void* data, std::uint64_t size) noexcept {
    if (data == nullptr || size == 0u) return;
#ifdef _WIN32
    using PrefetchFn = BOOL(WINAPI*)(HANDLE, ULONG_PTR, PWIN32_MEMORY_RANGE_ENTRY, ULONG);
    static const PrefetchFn prefetch = []() -> PrefetchFn {
        const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
        if (kernel == nullptr) return nullptr;
        return reinterpret_cast<PrefetchFn>(reinterpret_cast<void*>(GetProcAddress(kernel, "PrefetchVirtualMemory")));
    }();
    if (prefetch == nullptr) return;
    WIN32_MEMORY_RANGE_ENTRY range{};
    range.VirtualAddress = const_cast<void*>(data);
    range.NumberOfBytes = static_cast<SIZE_T>(size);
    prefetch(GetCurrentProcess(), 1, &range, 0);
#else
    const std::uintptr_t page = static_cast<std::uintptr_t>(::sysconf(_SC_PAGESIZE));
    const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(data);
    const std::uintptr_t start = at & ~(page - 1u);
    ::madvise(reinterpret_cast<void*>(start), static_cast<std::size_t>(size + (at - start)), MADV_WILLNEED);
#endif
}

void release_resident(const void* data, std::uint64_t size) noexcept {
    if (data == nullptr || size == 0u) return;
#ifdef _WIN32
    // VirtualUnlock on pages that are not locked removes them from the working set (and reports
    // ERROR_NOT_LOCKED, which is the expected answer here).
    VirtualUnlock(const_cast<void*>(data), static_cast<SIZE_T>(size));
#endif
}

std::uint64_t touch_pages(const void* data, std::uint64_t size) noexcept {
    if (data == nullptr || size == 0u) return 0;
    constexpr std::uint64_t kPage = 4096;
    const volatile std::uint8_t* p = static_cast<const volatile std::uint8_t*>(data);
    std::uint8_t sink = 0;
    std::uint64_t pages = 0;
    for (std::uint64_t at = 0; at < size; at += kPage, ++pages) sink ^= p[at];
    sink ^= p[size - 1u];
    static std::atomic<std::uint8_t> keep{0};
    keep.fetch_xor(sink, std::memory_order_relaxed);
    return pages;
}

// ---- MappedFile -----------------------------------------------------------------------------------------------------

std::shared_ptr<const MappedFile> MappedFile::open(const std::filesystem::path& path, std::string* error) {
    std::shared_ptr<MappedFile> m(new MappedFile());
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) *error = "cannot open " + utf8(path);
        return nullptr;
    }
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length)) {
        CloseHandle(file);
        if (error) *error = "cannot read the size of " + utf8(path);
        return nullptr;
    }
    if (length.QuadPart > 0) {
        const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        const void* base = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) : nullptr;
        // The view keeps its own reference to the mapping, which keeps the file: both handles can go now
        // (one kernel object per mapped file instead of three, ES-M5).
        if (mapping) CloseHandle(mapping);
        if (base == nullptr) {
            CloseHandle(file);
            if (error) *error = "cannot map " + utf8(path);
            return nullptr;
        }
        m->data_ = static_cast<const std::byte*>(base);
        m->size_ = static_cast<std::uint64_t>(length.QuadPart);
    }
    CloseHandle(file);
#else
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (error) *error = "cannot open " + utf8(path);
        return nullptr;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        if (error) *error = "cannot read the size of " + utf8(path);
        return nullptr;
    }
    if (st.st_size > 0) {
        void* base = ::mmap(nullptr, static_cast<std::size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
        if (base == MAP_FAILED) {
            ::close(fd);
            if (error) *error = "cannot map " + utf8(path);
            return nullptr;
        }
        m->data_ = static_cast<const std::byte*>(base);
        m->size_ = static_cast<std::uint64_t>(st.st_size);
    }
    ::close(fd);
#endif
    return m;
}

MappedFile::~MappedFile() {
    if (data_ == nullptr) return;
#ifdef _WIN32
    UnmapViewOfFile(data_);
#else
    ::munmap(const_cast<std::byte*>(data_), static_cast<std::size_t>(size_));
#endif
}

// ---- host files -----------------------------------------------------------------------------------------------------

// A host file: a handle for positional (and, on Windows, overlapped) reads, and/or a mapped view. Opened at most once
// (lazily for lazy_host_file); a failed open stays failed.
class HostFileSource final : public Source {
public:
    HostFileSource(std::filesystem::path path, std::uint64_t size, OpenOptions options, bool size_known)
        : path_(std::move(path)), size_(size), options_(options), size_known_(size_known) {}
    ~HostFileSource() override { close_handle(); }

    std::uint64_t size() const noexcept override { return size_; }

    std::span<const std::byte> view() noexcept override {
        if (!options_.map || !open_once()) return {};
        if (mapped_ == nullptr) return {};
        return {mapped_->bytes().data(), static_cast<std::size_t>(std::min(size_, mapped_->size()))};
    }

    Status read(std::uint64_t offset, std::span<std::byte> dest, std::uint64_t& got) override {
        got = 0;
        if (!open_once()) return Status::IoError;
        if (offset >= size_ || dest.empty()) return Status::Ok;
        const std::uint64_t want = std::min<std::uint64_t>(dest.size(), size_ - offset);
        if (mapped_ != nullptr) {
            const std::uint64_t have = mapped_->size() > offset ? std::min(want, mapped_->size() - offset) : 0u;
            if (have) std::memcpy(dest.data(), mapped_->bytes().data() + offset, static_cast<std::size_t>(have));
            got = have;
            return Status::Ok;
        }
        return positional_read(offset, dest.first(static_cast<std::size_t>(want)), got);
    }

    Native native() noexcept override {
        if (!open_once() || mapped_ != nullptr) return {};
        return {handle_, 0};
    }

    std::string describe() const override { return utf8(path_); }

    bool ensure() noexcept { return open_once(); }

    // Reads the file's metadata (its file-system record) without opening it for data or mapping it: a cold first open
    // later finds the record cached. Nothing when the source is already open.
    void warm_metadata() noexcept {
        if (opened_.load(std::memory_order_acquire)) return;
#ifdef _WIN32
        WIN32_FILE_ATTRIBUTE_DATA data{};
        (void)GetFileAttributesExW(path_.c_str(), GetFileExInfoStandard, &data);
#else
        struct stat st {};
        (void)::stat(path_.c_str(), &st);
#endif
    }

    bool open_now(std::string* error) {
        const bool ok = open_once();
        if (!ok && error) *error = error_;
        return ok;
    }

private:
    bool open_once() noexcept {
        std::call_once(once_, [this] {
            try {
                open_ok_ = do_open();
            } catch (...) {
                open_ok_ = false;
            }
            opened_.store(true, std::memory_order_release);
        });
        return open_ok_;
    }

    bool do_open() {
        if (options_.map) {
            mapped_ = MappedFile::open(path_, &error_);
            if (mapped_ == nullptr) return false;
            if (!size_known_) size_ = mapped_->size();
            return true;
        }
#ifdef _WIN32
        DWORD flags = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED;
        if (options_.sequential_hint) flags |= FILE_FLAG_SEQUENTIAL_SCAN;
        const HANDLE h = CreateFileW(path_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, OPEN_EXISTING, flags, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            error_ = "cannot open " + utf8(path_);
            return false;
        }
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(h, &length)) {
            CloseHandle(h);
            error_ = "cannot read the size of " + utf8(path_);
            return false;
        }
        handle_ = h;
        if (!size_known_) size_ = static_cast<std::uint64_t>(length.QuadPart);
#else
        const int fd = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            error_ = "cannot open " + utf8(path_);
            return false;
        }
        struct stat st {};
        if (::fstat(fd, &st) != 0) {
            ::close(fd);
            error_ = "cannot read the size of " + utf8(path_);
            return false;
        }
#if defined(POSIX_FADV_SEQUENTIAL)
        if (options_.sequential_hint) ::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
        fd_ = fd;
        if (!size_known_) size_ = static_cast<std::uint64_t>(st.st_size);
#endif
        return true;
    }

    Status positional_read(std::uint64_t offset, std::span<std::byte> dest, std::uint64_t& got) noexcept {
        got = 0;
        while (got < dest.size()) {
            const std::uint64_t remaining = dest.size() - got;
#ifdef _WIN32
            const DWORD chunk = static_cast<DWORD>(std::min<std::uint64_t>(remaining, 1ull << 30));
            OVERLAPPED ov{};
            const std::uint64_t at = offset + got;
            ov.Offset = static_cast<DWORD>(at);
            ov.OffsetHigh = static_cast<DWORD>(at >> 32);
            // The low bit of hEvent keeps this synchronous read's completion off a completion port the handle may be
            // associated with (the IOCP backend's).
            const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (event == nullptr) return Status::IoError;
            ov.hEvent = reinterpret_cast<HANDLE>(reinterpret_cast<std::uintptr_t>(event) | 1u);
            DWORD n = 0;
            BOOL ok = ReadFile(handle_, dest.data() + got, chunk, nullptr, &ov);
            if (!ok && GetLastError() == ERROR_IO_PENDING) ok = TRUE;
            if (ok) ok = GetOverlappedResult(handle_, &ov, &n, TRUE);
            const DWORD err = ok ? 0 : GetLastError();
            CloseHandle(event);
            if (!ok) {
                if (err == ERROR_HANDLE_EOF) return Status::Ok;
                return Status::IoError;
            }
#else
            const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, 1ull << 30));
            const ssize_t n = ::pread(fd_, dest.data() + got, chunk, static_cast<off_t>(offset + got));
            if (n < 0) {
                if (errno == EINTR) continue;
                return Status::IoError;
            }
#endif
            if (n == 0) return Status::Ok;  // the host file is shorter than its declared size
            got += static_cast<std::uint64_t>(n);
        }
        return Status::Ok;
    }

    void close_handle() noexcept {
#ifdef _WIN32
        if (handle_ != nullptr) CloseHandle(handle_);
#else
        if (fd_ >= 0) ::close(fd_);
#endif
        handle_ = nullptr;
        fd_ = -1;
    }

    std::filesystem::path path_;
    std::uint64_t size_;
    OpenOptions options_;
    bool size_known_;
    std::once_flag once_;
    bool open_ok_ = false;
    std::atomic<bool> opened_{false};
    std::string error_;
    std::shared_ptr<const MappedFile> mapped_;
    void* handle_ = nullptr;
    int fd_ = -1;
};

SourcePtr open_host_file(const std::filesystem::path& path, const OpenOptions& options, Status* status,
                         std::string* error) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        if (status) *status = Status::NotFound;
        if (error) *error = "not a file: " + utf8(path);
        return nullptr;
    }
    auto source = std::make_shared<HostFileSource>(path, 0u, options, false);
    std::string message;
    if (!source->open_now(&message)) {
        if (status) *status = Status::IoError;
        if (error) *error = message;
        return nullptr;
    }
    if (status) *status = Status::Ok;
    return source;
}

SourcePtr lazy_host_file(std::filesystem::path path, std::uint64_t size, const OpenOptions& options) {
    return std::make_shared<HostFileSource>(std::move(path), size, options, true);
}

bool ensure_open(Source& source) noexcept {
    if (auto* host = dynamic_cast<HostFileSource*>(&source)) return host->ensure();
    return true;
}

void warm_metadata(Source& source) noexcept {
    if (auto* host = dynamic_cast<HostFileSource*>(&source)) host->warm_metadata();
}

// ---- memory / virtual / slice ---------------------------------------------------------------------------------------

namespace {

class MemorySource final : public Source {
public:
    MemorySource(std::shared_ptr<const std::vector<std::byte>> bytes, std::string name)
        : bytes_(std::move(bytes)), name_(std::move(name)) {}
    std::uint64_t size() const noexcept override { return bytes_ ? bytes_->size() : 0u; }
    std::span<const std::byte> view() noexcept override {
        return bytes_ ? std::span<const std::byte>(bytes_->data(), bytes_->size()) : std::span<const std::byte>{};
    }
    Status read(std::uint64_t offset, std::span<std::byte> dest, std::uint64_t& got) override {
        got = 0;
        const std::uint64_t size = this->size();
        if (offset >= size) return Status::Ok;
        got = std::min<std::uint64_t>(dest.size(), size - offset);
        if (got) std::memcpy(dest.data(), bytes_->data() + offset, static_cast<std::size_t>(got));
        return Status::Ok;
    }
    std::string describe() const override { return name_; }

private:
    std::shared_ptr<const std::vector<std::byte>> bytes_;
    std::string name_;
};

class VirtualSource final : public Source {
public:
    VirtualSource(std::uint64_t size, ReadFn read, std::string name)
        : size_(size), read_(std::move(read)), name_("virtual:" + std::move(name)) {}
    std::uint64_t size() const noexcept override { return size_; }
    Status read(std::uint64_t offset, std::span<std::byte> dest, std::uint64_t& got) override {
        got = 0;
        if (offset >= size_ || dest.empty()) return Status::Ok;
        const std::uint64_t want = std::min<std::uint64_t>(dest.size(), size_ - offset);
        if (!read_) return Status::IoError;
        const Status s = read_(offset, dest.first(static_cast<std::size_t>(want)), got);
        got = std::min(got, want);
        return s;
    }
    std::string describe() const override { return name_; }

private:
    std::uint64_t size_;
    ReadFn read_;
    std::string name_;
};

class SliceSource final : public Source {
public:
    SliceSource(SourcePtr base, std::uint64_t offset, std::uint64_t size, std::string name)
        : base_(std::move(base)), offset_(offset), name_(std::move(name)) {
        const std::uint64_t total = base_ ? base_->size() : 0u;
        offset_ = std::min(offset_, total);
        size_ = std::min(size, total - offset_);
        if (name_.empty()) name_ = "slice of " + (base_ ? base_->describe() : std::string("nothing"));
    }
    std::uint64_t size() const noexcept override { return size_; }
    std::span<const std::byte> view() noexcept override {
        const std::span<const std::byte> whole = base_ ? base_->view() : std::span<const std::byte>{};
        if (whole.empty() || whole.size() < offset_ + size_) return {};
        return whole.subspan(static_cast<std::size_t>(offset_), static_cast<std::size_t>(size_));
    }
    Status read(std::uint64_t offset, std::span<std::byte> dest, std::uint64_t& got) override {
        got = 0;
        if (offset >= size_ || dest.empty()) return Status::Ok;
        const std::uint64_t want = std::min<std::uint64_t>(dest.size(), size_ - offset);
        return base_->read(offset_ + offset, dest.first(static_cast<std::size_t>(want)), got);
    }
    Native native() noexcept override {
        if (!base_) return {};
        Native n = base_->native();
        if (n.handle != nullptr) n.base += offset_;
        return n;
    }
    std::string describe() const override { return name_; }

private:
    SourcePtr base_;
    std::uint64_t offset_;
    std::uint64_t size_ = 0;
    std::string name_;
};

}  // namespace

SourcePtr memory_source(std::shared_ptr<const std::vector<std::byte>> bytes, std::string name) {
    return std::make_shared<MemorySource>(std::move(bytes), std::move(name));
}
SourcePtr memory_source(std::vector<std::byte> bytes, std::string name) {
    return memory_source(std::make_shared<const std::vector<std::byte>>(std::move(bytes)), std::move(name));
}
SourcePtr virtual_source(std::uint64_t size, ReadFn read, std::string name) {
    return std::make_shared<VirtualSource>(size, std::move(read), std::move(name));
}
SourcePtr slice_source(SourcePtr base, std::uint64_t offset, std::uint64_t size, std::string name) {
    return std::make_shared<SliceSource>(std::move(base), offset, size, std::move(name));
}

}  // namespace nio
