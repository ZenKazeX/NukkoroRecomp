#pragma once

// nio: the port's I/O engine and virtual file system (docs/io/NIO_API.md). Basic types.
//
// nio knows nothing about the guest: no GameCube addresses, no tokens, no DVD model. Every size and offset is 64-bit.
// The game-side bridge (guest tokens, the asset namespace, mod replacements) is gekko/nio_assets.h.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string_view>

namespace nio {

// The API version: major changes only with an entry in docs/io/NIO_API.md "Changes".
inline constexpr int kApiMajor = 1;
inline constexpr int kApiMinor = 3;

enum class Status : std::uint8_t {
    Ok = 0,
    Pending,       // a ticket whose request has not completed
    NotFound,      // a path or id the VFS does not have
    OutOfRange,    // a read starting past the source's end with zero_fill off, or an offset + length overflow
    IoError,       // the host could not produce the bytes
    Cancelled,     // cancelled before it started: the destination was not touched
    Refused,       // a malformed request (no source, null destination with a length, ...)
    ShuttingDown,  // the engine was stopping: the request never ran
};
std::string_view to_string(Status s) noexcept;

// Queue order: lower runs first; FIFO within one priority. A blocking wait on a queued request raises it to Critical
// (Ticket::wait), so a request the caller now needs never waits behind prefetch work.
enum class Priority : std::uint8_t {
    Critical = 0,  // someone is blocked on it now (sync reads, a publication point)
    High = 1,      // needed this frame or the next (streaming, audio refills)
    Normal = 2,    // ordinary asynchronous loads
    Low = 3,       // background loads nobody waits for yet
    Prefetch = 4,  // hints only: may be dropped under pressure (Engine::Config::max_prefetch_queue)
};
inline constexpr int kPriorityCount = 5;

// A file of the VFS. Dense from 0 in the order the VFS created the entries; stable for the VFS's lifetime (a mod overlay
// that replaces a file keeps its id).
struct FileId {
    static constexpr std::uint32_t kInvalid = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t value = kInvalid;
    constexpr bool valid() const noexcept { return value != kInvalid; }
    friend constexpr bool operator==(FileId, FileId) noexcept = default;
};

// Which layer of the VFS serves a file (Vfs::Entry::layer).
enum class Layer : std::uint8_t {
    Base = 0,  // the extracted disc tree (or a packed image standing in for it)
    Extra,     // host files added at the root only where the base has no such name (e.g. other-language voices)
    Pack,      // a packed archive layered over the base
    Mod,       // a mod's file (the mod loader's overlay rules)
    Memory,    // bytes the runtime produces itself (native replacements, virtual files)
};
std::string_view to_string(Layer l) noexcept;

using Clock = std::chrono::steady_clock;

}  // namespace nio
