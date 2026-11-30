#pragma once

// nio::Vfs: the virtual file system (docs/io/NIO_API.md "VFS").
//
// Layers, lowest first; a higher layer's file replaces a lower one's at the same path:
//   Base     the extracted disc tree (add_directory), or a packed disc image standing in for it (add_pack)
//   Extra    host files at the root, only where nothing of that name exists (add_extra_file; never replaces)
//   Pack     packed archives (add_pack with Layer::Pack): their files replace or add
//   Mod      the mod loader's overlay (add_overlay): a path that exists (matched without regard to case) is served from
//            the mod's file and KEEPS the existing spelling; a path that does not exist is added with its missing
//            directories; a file / directory disagreement is an error. Later overlays win over earlier ones.
//   Memory   bytes the runtime produces (add_source with Layer::Memory): replaces or adds
//
// Lifetime: build on one thread (the add_* calls), then seal(). After seal() the VFS is immutable and every query is
// safe from any thread without locks. Ids are dense in creation order and survive replacement (a replaced file keeps
// its FileId; its entry gets the new source, size and layer).
//
// Names: paths are '/'-separated (a '\' is taken as '/'; leading '/' and "./" are ignored); lookups fold ASCII case.
// The VFS stores each name with the spelling of the layer that created it.
//
// Name policy: a VFS answers "is there such a file". Which names the GAME may request is a separate policy
// (nio/name_policy.h) - the game's 3,614-name list is data handed to a policy, not a property of the tree.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "nio/engine.h"
#include "nio/source.h"
#include "nio/types.h"

namespace nio {

// A packed archive: a flat list of (path, source) (e.g. a GameCube disc image's FST, open_gcm_pack).
class Pack {
public:
    virtual ~Pack() = default;
    struct Member {
        std::string path;  // '/'-separated, relative to the VFS root
        SourcePtr source;
    };
    virtual const std::vector<Member>& members() const noexcept = 0;
    virtual std::string describe() const = 0;
};
using PackPtr = std::shared_ptr<const Pack>;

// A GameCube disc image (GCM) as a pack: its FST's files as slices of the mapped image (boot.bin 0x424 / 0x428).
PackPtr open_gcm_pack(const std::filesystem::path& image, std::string* error = nullptr);

class Vfs {
public:
    struct Entry {
        FileId id;
        std::string path;        // full path with the creating layer's spelling, '/'-separated, no leading '/'
        std::uint64_t size = 0;
        Layer layer = Layer::Base;
        SourcePtr source;
    };
    struct Node {
        std::string name;        // empty for the root
        bool directory = false;
        FileId file;             // files only
        std::uint64_t size = 0;  // files: the serving entry's size (API 1.2)
        std::vector<Node> children;  // directories only, in creation order
    };

    Vfs();
    ~Vfs();
    Vfs(Vfs&&) noexcept;
    Vfs& operator=(Vfs&&) noexcept;
    Vfs(const Vfs&) = delete;
    Vfs& operator=(const Vfs&) = delete;

    // ---- build (before seal) -----------------------------------------------------------------------------------------
    // Scans `root` recursively (files and directories; links followed as the host does). Files open lazily
    // (lazy_host_file). False with `error` on an unreadable directory or nesting deeper than 64.
    bool add_directory(const std::filesystem::path& root, Layer layer = Layer::Base, std::string* error = nullptr,
                       const OpenOptions& options = {});
    // A host file at the root under `name` (default: its own file name) only where the root has no entry of that name.
    // False when it was not added (present already, or not a readable regular file).
    bool add_extra_file(const std::filesystem::path& host, std::string name = {});
    // The mod loader's rule for one file (see above). False with `error` on a bad path or a file/directory clash.
    bool add_overlay(std::string_view game_path, const std::filesystem::path& host, std::string* error = nullptr);
    // A pack's members, each replacing or adding at its path, as `layer` (Base for a disc image mounted as the tree).
    bool add_pack(const PackPtr& pack, Layer layer = Layer::Pack, std::string* error = nullptr);
    // Any source at `game_path` (replaces or adds), as `layer`.
    bool add_source(std::string_view game_path, SourcePtr source, Layer layer = Layer::Memory,
                    std::string* error = nullptr);
    // Ends the build. Queries before seal() are allowed on the building thread only.
    void seal();
    bool sealed() const noexcept;

    // ---- queries (any thread after seal) -----------------------------------------------------------------------------
    FileId find(std::string_view path) const noexcept;  // invalid when absent or a directory
    bool is_directory(std::string_view path) const noexcept;
    const Entry* entry(FileId id) const noexcept;       // null for an invalid id
    SourcePtr source(FileId id) const noexcept;
    std::size_t file_count() const noexcept;
    const Node& root() const noexcept;
    // Every file, in id order.
    std::span<const Entry> entries() const noexcept;

    // Opens every host file of the VFS in the background on `engine`'s workers at Priority::Low, in id order (moves
    // CreateFile / mmap setup off the first read). Returns the ticket of the last job (wait on it to know all opened).
    Ticket preopen(Engine& engine) const;
    // The light variant (API 1.3): reads every host file's metadata in the background (no open for data, no mapping),
    // at the lowest CPU priority, so cold first opens are cheap without contending with the process's start-up.
    Ticket warm_metadata(Engine& engine) const;

    // The path normalisation lookups use: '\' -> '/', leading '/' and "./" removed, "//" collapsed, ASCII lower case.
    static std::string fold(std::string_view path);

    struct Stats {
        std::uint64_t files = 0, directories = 0, bytes = 0;
        std::uint64_t base = 0, extra = 0, pack = 0, mod = 0, memory = 0;  // files per serving layer
        std::uint64_t replaced = 0;                                        // files a higher layer replaced
    };
    Stats stats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace nio
