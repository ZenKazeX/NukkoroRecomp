// nio::Vfs (include/nio/vfs.h): layered tree, lookups, the mod overlay rule, packs and the GameCube disc image pack;
// and the name policies (include/nio/name_policy.h).

#include "nio/vfs.h"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <system_error>
#include <unordered_map>
#include <utility>

#include "nio/name_policy.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nio {

namespace {

std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

char lower(char c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool same_name(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}

// Splits a path into components ('\' == '/', empty components and "." dropped).
std::vector<std::string> split(std::string_view path) {
    std::vector<std::string> parts;
    std::string cur;
    for (const char ch : path) {
        if (ch == '/' || ch == '\\') {
            if (!cur.empty() && cur != ".") parts.push_back(std::move(cur));
            cur.clear();
        } else {
            cur.push_back(ch);
        }
    }
    if (!cur.empty() && cur != ".") parts.push_back(std::move(cur));
    return parts;
}

}  // namespace

struct Vfs::Impl {
    Node root;
    std::vector<Entry> entries;
    std::unordered_map<std::string, FileId> files;       // folded path -> id (after seal; kept current while building)
    std::unordered_map<std::string, bool> directories;   // folded path of every directory
    std::unordered_map<std::string, std::size_t> child_index;  // folded path -> index in its parent's children
    bool sealed = false;
    Stats stats;

    Impl() { root.directory = true; }

    // Finds or creates the node of `parts` under the root. `file`: the last part is a file. Error on a clash.
    Node* walk(const std::vector<std::string>& parts, bool file, bool create, std::string* error, std::string& path,
               bool& created) {
        Node* node = &root;
        path.clear();
        created = false;
        std::string folded;  // the folded path so far: the key of child_index
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const bool last = i + 1 == parts.size();
            const bool want_dir = !(last && file);
            if (!folded.empty()) folded.push_back('/');
            for (const char c : parts[i]) folded.push_back(lower(c));
            const auto found = child_index.find(folded);
            auto it = found == child_index.end() ? node->children.end()
                                                 : node->children.begin() + static_cast<std::ptrdiff_t>(found->second);
            if (it == node->children.end()) {
                if (!create) return nullptr;
                Node made;
                made.name = parts[i];
                made.directory = want_dir;
                child_index.emplace(folded, node->children.size());
                node->children.push_back(std::move(made));
                it = node->children.end() - 1;
                if (last) created = true;
                if (want_dir) {
                    directories[folded] = true;
                    ++stats.directories;
                }
            } else if (it->directory != want_dir) {
                if (error) {
                    *error = "a file and a directory disagree at " + (path.empty() ? parts[i] : path + "/" + parts[i]);
                }
                return nullptr;
            }
            path = path.empty() ? it->name : path + "/" + it->name;
            node = &*it;
        }
        return node;
    }

    bool place(std::string_view game_path, SourcePtr source, Layer layer, std::string* error) {
        if (sealed) {
            if (error) *error = "the VFS is sealed";
            return false;
        }
        if (!source) {
            if (error) *error = "no source for " + std::string(game_path);
            return false;
        }
        ensure_index();
        const std::vector<std::string> parts = split(game_path);
        if (parts.empty()) {
            if (error) *error = "an empty path";
            return false;
        }
        for (const std::string& p : parts)
            if (p == "..") {
                if (error) *error = "'..' in " + std::string(game_path);
                return false;
            }
        std::string path;
        bool created = false;
        Node* node = walk(parts, true, true, error, path, created);
        if (node == nullptr) return false;
        const std::uint64_t size = source->size();
        node->size = size;
        if (created) {
            Entry e;
            e.id = FileId{static_cast<std::uint32_t>(entries.size())};
            e.path = path;
            e.size = size;
            e.layer = layer;
            e.source = std::move(source);
            node->file = e.id;
            files[fold(path)] = e.id;
            entries.push_back(std::move(e));
            stats.bytes += size;
        } else {
            Entry& e = entries[node->file.value];
            stats.bytes -= e.size;
            stats.bytes += size;
            e.size = size;
            e.layer = layer;
            e.source = std::move(source);
            ++stats.replaced;
        }
        return true;
    }

    // The lookup maps (folded path -> file, directory, index in the parent) are built on first need: a lookup, or a
    // replacement during the build. A mount that only enumerates (the game's storage) never pays for them.
    std::once_flag index_once;
    bool indexed = false;
    void ensure_index() {
        std::call_once(index_once, [this] {
            index_node(root, std::string(), std::string());
            indexed = true;
        });
    }
    // Also gives each entry its full path (scan_fast leaves it empty: the boot path never asks for it).
    void index_node(const Node& node, const std::string& folded_prefix, const std::string& prefix) {
        for (std::size_t i = 0; i < node.children.size(); ++i) {
            const Node& c = node.children[i];
            std::string folded = folded_prefix;
            if (!folded.empty()) folded.push_back('/');
            for (const char ch : c.name) folded.push_back(lower(ch));
            std::string path = prefix.empty() ? c.name : prefix + "/" + c.name;
            child_index.emplace(folded, i);
            if (c.directory) {
                directories[folded] = true;
                index_node(c, folded, path);
            } else {
                files[folded] = c.file;
                Entry& e = entries[c.file.value];
                if (e.path.empty()) e.path = std::move(path);
            }
        }
    }

    // A directory tree scanned straight into a NEW node: no path splitting, no lookups, one Node and one Entry per
    // file (the boot path of the game's storage).
    bool scan_fast(const std::filesystem::path& dir, Node& node, const std::string& prefix, Layer layer,
                   const OpenOptions& options, unsigned depth, std::string* error) {
        if (depth > 64u) {
            if (error) *error = "directory nesting deeper than 64: " + utf8(dir);
            return false;
        }
        std::error_code ec;
        for (const auto& item : std::filesystem::directory_iterator(dir, ec)) {
            std::string name = utf8(item.path().filename());
            if (item.is_directory(ec)) {
                const std::string path = prefix.empty() ? name : prefix + "/" + name;
                Node made;
                made.name = std::move(name);
                made.directory = true;
                node.children.push_back(std::move(made));
                ++stats.directories;
                if (!scan_fast(item.path(), node.children.back(), path, layer, options, depth + 1u, error)) return false;
            } else if (item.is_regular_file(ec)) {
                const std::uint64_t size = item.file_size(ec);
                if (ec) {
                    if (error) *error = "cannot read the size of " + utf8(item.path());
                    return false;
                }
                Entry e;
                e.id = FileId{static_cast<std::uint32_t>(entries.size())};
                e.size = size;
                e.layer = layer;
                e.source = lazy_host_file(item.path(), size, options);
                Node made;
                made.name = std::move(name);
                made.file = e.id;
                made.size = size;
                node.children.push_back(std::move(made));
                entries.push_back(std::move(e));
                stats.bytes += size;
            }
        }
        if (ec) {
            if (error) *error = "cannot list " + utf8(dir) + ": " + ec.message();
            return false;
        }
        return true;
    }

    bool scan(const std::filesystem::path& dir, const std::string& prefix, Layer layer, const OpenOptions& options,
              unsigned depth, std::string* error) {
        if (depth > 64u) {
            if (error) *error = "directory nesting deeper than 64: " + utf8(dir);
            return false;
        }
        std::error_code ec;
        for (const auto& item : std::filesystem::directory_iterator(dir, ec)) {
            const std::string name = utf8(item.path().filename());
            const std::string path = prefix.empty() ? name : prefix + "/" + name;
            if (item.is_directory(ec)) {
                std::string full;
                bool created = false;
                if (walk(split(path), false, true, error, full, created) == nullptr) return false;
                if (!scan(item.path(), path, layer, options, depth + 1u, error)) return false;
            } else if (item.is_regular_file(ec)) {
                const std::uint64_t size = item.file_size(ec);
                if (ec) {
                    if (error) *error = "cannot read the size of " + utf8(item.path());
                    return false;
                }
                if (!place(path, lazy_host_file(item.path(), size, options), layer, error)) return false;
            }
        }
        if (ec) {
            if (error) *error = "cannot list " + utf8(dir) + ": " + ec.message();
            return false;
        }
        return true;
    }
};

Vfs::Vfs() : impl_(std::make_unique<Impl>()) {}
Vfs::~Vfs() = default;
Vfs::Vfs(Vfs&&) noexcept = default;
Vfs& Vfs::operator=(Vfs&&) noexcept = default;

std::string Vfs::fold(std::string_view path) {
    std::string out;
    out.reserve(path.size());
    for (const std::string& p : split(path)) {
        if (!out.empty()) out.push_back('/');
        for (const char c : p) out.push_back(lower(c));
    }
    return out;
}

bool Vfs::add_directory(const std::filesystem::path& root, Layer layer, std::string* error, const OpenOptions& options) {
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) {
        if (error) *error = "not a directory: " + utf8(root);
        return false;
    }
    // the first tree of an empty VFS (the game's case) is scanned straight into it; a tree over existing entries
    // goes through the replacement rule file by file
    if (impl_->root.children.empty() && impl_->entries.empty())
        return impl_->scan_fast(root, impl_->root, std::string(), layer, options, 0u, error);
    return impl_->scan(root, std::string(), layer, options, 0u, error);
}

bool Vfs::add_extra_file(const std::filesystem::path& host, std::string name) {
    if (impl_->sealed) return false;
    if (name.empty()) name = utf8(host.filename());
    if (name.empty() || name.find('/') != std::string::npos || name.find('\\') != std::string::npos) return false;
    const bool present = std::any_of(impl_->root.children.begin(), impl_->root.children.end(),
                                     [&](const Node& c) { return same_name(c.name, name); });
    if (present) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(host, ec)) return false;
    const std::uint64_t size = std::filesystem::file_size(host, ec);
    if (ec) return false;
    // a new root file: appended directly (no lookup index needed on the boot path)
    Impl& m = *impl_;
    Entry e;
    e.id = FileId{static_cast<std::uint32_t>(m.entries.size())};
    e.path = name;
    e.size = size;
    e.layer = Layer::Extra;
    e.source = lazy_host_file(host, size);
    Node made;
    made.name = name;
    made.file = e.id;
    made.size = size;
    if (m.indexed) {
        m.child_index.emplace(fold(name), m.root.children.size());
        m.files[fold(name)] = e.id;
    }
    m.root.children.push_back(std::move(made));
    m.entries.push_back(std::move(e));
    m.stats.bytes += size;
    return true;
}

bool Vfs::add_overlay(std::string_view game_path, const std::filesystem::path& host, std::string* error) {
    std::error_code ec;
    const std::uint64_t size = std::filesystem::file_size(host, ec);
    if (ec) {
        if (error) *error = "cannot read the size of the mod file " + utf8(host);
        return false;
    }
    return impl_->place(game_path, lazy_host_file(host, size), Layer::Mod, error);
}

bool Vfs::add_pack(const PackPtr& pack, Layer layer, std::string* error) {
    if (!pack) {
        if (error) *error = "no pack";
        return false;
    }
    for (const Pack::Member& m : pack->members())
        if (!impl_->place(m.path, m.source, layer, error)) return false;
    return true;
}

bool Vfs::add_source(std::string_view game_path, SourcePtr source, Layer layer, std::string* error) {
    return impl_->place(game_path, std::move(source), layer, error);
}

void Vfs::seal() {
    if (impl_->sealed) return;
    impl_->sealed = true;
    Stats& st = impl_->stats;
    st.files = impl_->entries.size();
    st.base = st.extra = st.pack = st.mod = st.memory = 0;
    for (const Entry& e : impl_->entries) {
        switch (e.layer) {
            case Layer::Base: ++st.base; break;
            case Layer::Extra: ++st.extra; break;
            case Layer::Pack: ++st.pack; break;
            case Layer::Mod: ++st.mod; break;
            case Layer::Memory: ++st.memory; break;
        }
    }
}

bool Vfs::sealed() const noexcept { return impl_->sealed; }

FileId Vfs::find(std::string_view path) const noexcept {
    try {
        impl_->ensure_index();
        const auto it = impl_->files.find(fold(path));
        return it == impl_->files.end() ? FileId{} : it->second;
    } catch (...) {
        return FileId{};
    }
}

bool Vfs::is_directory(std::string_view path) const noexcept {
    try {
        impl_->ensure_index();
        const std::string f = fold(path);
        return f.empty() || impl_->directories.count(f) != 0u;
    } catch (...) {
        return false;
    }
}

const Vfs::Entry* Vfs::entry(FileId id) const noexcept {
    impl_->ensure_index();  // fills the entries' paths
    return id.valid() && id.value < impl_->entries.size() ? &impl_->entries[id.value] : nullptr;
}

SourcePtr Vfs::source(FileId id) const noexcept {
    // no index needed: the boot path's reads come here
    return id.valid() && id.value < impl_->entries.size() ? impl_->entries[id.value].source : nullptr;
}

std::size_t Vfs::file_count() const noexcept { return impl_->entries.size(); }
const Vfs::Node& Vfs::root() const noexcept { return impl_->root; }
std::span<const Vfs::Entry> Vfs::entries() const noexcept {
    impl_->ensure_index();
    return impl_->entries;
}

Vfs::Stats Vfs::stats() const noexcept {
    Stats st = impl_->stats;
    st.files = impl_->entries.size();
    return st;
}

Ticket Vfs::warm_metadata(Engine& engine) const {
    std::vector<SourcePtr> sources;
    sources.reserve(impl_->entries.size());
    for (const Entry& e : impl_->entries) sources.push_back(e.source);
    return engine.post(Priority::Low, [sources = std::move(sources)] {
#ifdef _WIN32
        const HANDLE self = GetCurrentThread();
        const int was = GetThreadPriority(self);
        SetThreadPriority(self, THREAD_PRIORITY_LOWEST);
#endif
        for (const SourcePtr& s : sources)
            if (s) nio::warm_metadata(*s);
#ifdef _WIN32
        SetThreadPriority(self, was);
#endif
    });
}

Ticket Vfs::preopen(Engine& engine) const {
    // one job opens every file in id order (a job per file would flood the queue with 3,600 entries)
    std::vector<SourcePtr> sources;
    sources.reserve(impl_->entries.size());
    for (const Entry& e : impl_->entries) sources.push_back(e.source);
    return engine.post(Priority::Low, [sources = std::move(sources)] {
#ifdef _WIN32
        // below the game's threads for the CPU while it opens (as the pre-open thread before nio); the I/O priority stays
        // normal, so a read waiting for this open of the same file never waits behind background-priority I/O
        const HANDLE self = GetCurrentThread();
        const int was = GetThreadPriority(self);
        SetThreadPriority(self, THREAD_PRIORITY_LOWEST);
#endif
        for (const SourcePtr& s : sources)
            if (s) (void)ensure_open(*s);
#ifdef _WIN32
        SetThreadPriority(self, was);
#endif
    });
}

// ---- the GameCube disc image as a pack ------------------------------------------------------------------------------

namespace {

std::uint32_t be32(const std::byte* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

class GcmPack final : public Pack {
public:
    const std::vector<Member>& members() const noexcept override { return members_; }
    std::string describe() const override { return name_; }
    std::vector<Member> members_;
    std::string name_;
};

}  // namespace

PackPtr open_gcm_pack(const std::filesystem::path& image, std::string* error) {
    Status status = Status::Ok;
    SourcePtr whole = open_host_file(image, OpenOptions{}, &status, error);
    if (!whole) return nullptr;
    const std::span<const std::byte> bytes = whole->view();
    const std::uint64_t size = whole->size();
    if (size < 0x440u || bytes.size() < size) {
        if (error) *error = "not a disc image: " + utf8(image);
        return nullptr;
    }
    const std::byte* base = bytes.data();
    const std::uint64_t fst = be32(base + 0x424), fst_size = be32(base + 0x428);
    if (fst + fst_size > size || fst_size < 12u) {
        if (error) *error = "the FST lies outside the image";
        return nullptr;
    }
    const std::byte* t = base + fst;
    const std::uint32_t count = be32(t + 8);
    if (static_cast<std::uint64_t>(count) * 12u > fst_size) {
        if (error) *error = "the FST's entry count exceeds its size";
        return nullptr;
    }
    const std::byte* names = t + static_cast<std::size_t>(count) * 12u;
    const std::byte* names_end = t + fst_size;
    auto pack = std::make_shared<GcmPack>();
    pack->name_ = "gcm:" + utf8(image);
    struct Open {
        std::string path;
        std::uint32_t end;
    };
    std::vector<Open> stack{{std::string(), count}};
    for (std::uint32_t i = 1; i < count; ++i) {
        while (stack.size() > 1u && i >= stack.back().end) stack.pop_back();
        const std::byte* e = t + static_cast<std::size_t>(i) * 12u;
        const std::uint32_t w0 = be32(e), w1 = be32(e + 4), w2 = be32(e + 8);
        const std::byte* name = names + (w0 & 0xFFFFFFu);
        const std::byte* end = name;
        while (end < names_end && *end != std::byte{0}) ++end;
        if (name >= names_end || end == names_end) {
            if (error) *error = "an FST name lies outside the table (entry " + std::to_string(i) + ")";
            return nullptr;
        }
        const std::string n(reinterpret_cast<const char*>(name), static_cast<std::size_t>(end - name));
        const std::string path = stack.back().path.empty() ? n : stack.back().path + "/" + n;
        if ((w0 >> 24) != 0u) {
            if (w2 <= i || w2 > count) {
                if (error) *error = "an FST directory ends outside the table (entry " + std::to_string(i) + ")";
                return nullptr;
            }
            stack.push_back({path, w2});
        } else {
            if (static_cast<std::uint64_t>(w1) + w2 > size) {
                if (error) *error = "an FST file lies outside the image (entry " + std::to_string(i) + ")";
                return nullptr;
            }
            pack->members_.push_back({path, slice_source(whole, w1, w2, path)});
        }
    }
    return pack;
}

// ---- name policies --------------------------------------------------------------------------------------------------

Admission VfsNamePolicy::admit(std::string_view path) const noexcept {
    if (!vfs_) return Admission::Drop;
    return vfs_->find(path).valid() ? Admission::Admit : Admission::Drop;
}

std::string NameListPolicy::normalize(std::string_view path) {
    std::string out;
    out.reserve(std::min(path.size(), kCopyLimit));
    for (const char c : path) {
        if (c == '\0') break;
        if (c >= 'a' && c <= 'z') out.push_back(static_cast<char>(c - 0x20));
        else if (c == '\\') out.push_back('/');
        else out.push_back(c);
    }
    return out;
}

NameListPolicy::NameListPolicy(std::vector<std::string> names) : names_(std::move(names)) {
    for (const std::string& n : names_) set_.insert(normalize(n));
}

Admission NameListPolicy::admit(std::string_view path) const noexcept {
    try {
        const std::string n = normalize(path);
        if (n.size() >= kCopyLimit) return Admission::Unknown;
        return set_.count(n) != 0u ? Admission::Admit : Admission::Drop;
    } catch (...) {
        return Admission::Unknown;
    }
}

}  // namespace nio
