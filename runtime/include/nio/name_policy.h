#pragma once

// Name admission as a policy (docs/io/NIO_API.md "Name policy").
//
// The game drops a background read whose name is not in its baked list of 3,614 disc names (0x801E2A28; a mod that
// adds a file must not change which requests run). That list is a POLICY handed to the reader, not a disc model and not
// the VFS: the VFS says which files exist, the policy says which names the game may ask for.
//
//   VfsNamePolicy    admits what the VFS has (tools, tests, readers without a game rule)
//   NameListPolicy   admits exactly the names of a list after the game's normalisation (ASCII a-z upper-cased, '\' ->
//                    '/'), with the game's 0x80-byte copy limit: a name of 0x80 bytes or more is Unknown (the original
//                    then compares stack bytes; no disc name comes close). Built from the DOL's table by the gekko side
//                    (gekko/ds_asyncio.h NameListGate is the frame-exact guest owner; this is its host-side policy).

#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "nio/types.h"

namespace nio {

class Vfs;

enum class Admission : std::uint8_t { Drop = 0, Admit = 1, Unknown = 2 };

class NamePolicy {
public:
    virtual ~NamePolicy() = default;
    virtual Admission admit(std::string_view path) const noexcept = 0;
};

class VfsNamePolicy final : public NamePolicy {
public:
    explicit VfsNamePolicy(std::shared_ptr<const Vfs> vfs) noexcept : vfs_(std::move(vfs)) {}
    Admission admit(std::string_view path) const noexcept override;

private:
    std::shared_ptr<const Vfs> vfs_;
};

class NameListPolicy final : public NamePolicy {
public:
    static constexpr std::size_t kCopyLimit = 0x80;
    explicit NameListPolicy(std::vector<std::string> names);
    Admission admit(std::string_view path) const noexcept override;
    // The game's normalisation of a requested name (a-z upper-cased, '\' -> '/', cut at the first NUL).
    static std::string normalize(std::string_view path);
    std::size_t size() const noexcept { return names_.size(); }
    const std::vector<std::string>& names() const noexcept { return names_; }

private:
    std::vector<std::string> names_;
    std::unordered_set<std::string> set_;
};

}  // namespace nio
