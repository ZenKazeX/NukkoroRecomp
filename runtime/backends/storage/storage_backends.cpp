// Storage backends (storage_backends.h), on nio since the I/O rewrite (docs/io/io-core/README.md): each backend is a
// nio::Vfs (the extracted tree with the extra files and the mods' overlay, or a GameCube disc image as a pack) read
// through the process engine nio::Engine::shared(). Keys are the VFS's FileIds.
#include "shadow/backends/storage_backends.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <system_error>

#include "gekko/asset_mount.h"
#include "nio/engine.h"
#include "nio/vfs.h"

namespace shadow::backends {
namespace {

std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

using runtime::v1::BackendInfo;
using runtime::v1::Status;
using runtime::v1::StorageNode;

// The contract's name rule (shadow/runtime/v1/runtime.h): printable ASCII, no '/' or '\\', not "." or "..".
// A name outside it is refused, never transcoded.
bool name_ok(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (const char ch : name) {
        const auto b = static_cast<unsigned char>(ch);
        if (b < 0x20u || b > 0x7Eu || b == '/' || b == '\\') return false;
    }
    return true;
}

// The VFS tree as the contract's StorageNode tree (key = FileId), refusing names outside the rule.
Status to_storage(const nio::Vfs& vfs, const nio::Vfs::Node& node, StorageNode& out, std::string& message,
                  const std::string& where) {
    out.name = node.name;
    out.directory = node.directory;
    if (!node.directory) {
        out.size = node.size;
        out.key = node.file.value;
        return Status::Ok;
    }
    out.children.reserve(node.children.size());
    for (const nio::Vfs::Node& c : node.children) {
        if (!name_ok(c.name)) {
            message = "a name outside the contract's name rule (printable ASCII): " + (where.empty() ? c.name : where + "/" + c.name);
            return Status::InvalidArgument;
        }
        StorageNode& child = out.children.emplace_back();
        if (c.directory) {
            if (const Status s = to_storage(vfs, c, child, message, where.empty() ? c.name : where + "/" + c.name);
                s != Status::Ok)
                return s;
        } else if (const Status s = to_storage(vfs, c, child, message, where); s != Status::Ok) {
            return s;
        }
    }
    return Status::Ok;
}

// A storage backend over a sealed nio VFS. Reads go through the engine: a mapped file is copied on the calling thread
// (Engine::read's inline path - the cost the mapped provider always had), anything else is read by the engine.
class NioStorage : public runtime::v1::Storage, public NioBacked {
public:
    std::uint32_t capabilities() const noexcept override {
        return runtime::v1::StorageEnumerate | runtime::v1::StorageRead | runtime::v1::StorageView;
    }

    Status read(std::uint64_t key, std::uint64_t offset, runtime::v1::Bytes dest, std::uint64_t& got) override {
        got = 0;
        if (key >= vfs_.file_count()) return Status::InvalidArgument;
        nio::ReadRequest r;
        r.source = vfs_.source(nio::FileId{static_cast<std::uint32_t>(key)});
        if (!r.source) return Status::InvalidArgument;
        r.offset = offset;
        r.length = dest.size;
        r.dest = dest.data;
        r.zero_fill = true;  // the contract's read: past the end zero
        const nio::Completion c = engine_->read(std::move(r));
        if (c.status != nio::Status::Ok) return Status::IoError;
        got = c.bytes;
        return Status::Ok;
    }

    runtime::v1::ConstBytes view(std::uint64_t key) override {
        if (key >= vfs_.file_count()) return {};
        const nio::SourcePtr source = vfs_.source(nio::FileId{static_cast<std::uint32_t>(key)});
        if (!source) return {};
        const std::span<const std::byte> v = source->view();
        return v.empty() ? runtime::v1::ConstBytes{} : runtime::v1::ConstBytes{v.data(), v.size()};
    }

    const nio::Vfs& vfs() const noexcept override { return vfs_; }
    nio::Engine& engine() const noexcept override { return *engine_; }

protected:
    // Seals the VFS, converts the tree (once) and starts the background opens.
    Status publish(StorageNode& root, std::string& message) {
        // The contract's tree is produced straight into the caller's node (one pass, the cost the copy of the cached tree
        // had before nio); the VFS keeps the only lasting tree.
        root = StorageNode{};
        if (const Status s = to_storage(vfs_, vfs_.root(), root, message, std::string()); s != Status::Ok) return s;
        root.name.clear();
        root.directory = true;
        if (!converted_) {
            vfs_.seal();
            converted_ = true;
            // Background opens of every file are OPT-IN (GEKKO_ASSET_PREOPEN=1; started by start_background_opens() when
            // the guest starts). Measured (docs/io/io-core/README.md 6): mapping ~3,600 files at once contends with the
            // process's start-up for the memory manager - at mount it cost the renderer's start-up 10..20 ms on a warm
            // boot, at guest start the stage load 50 ms - and a cold boot gained nothing from it. Files open on first
            // use instead (one CreateFile + mapping per file the game actually reads; the asyncio page-in follows).
            const char* setting = std::getenv("GEKKO_ASSET_PREOPEN");
            preopen_armed_.store(setting != nullptr && setting[0] == '1', std::memory_order_release);
            // What a cold boot does gain from: the files' metadata read ahead (no open for data, no mapping, lowest CPU
            // priority), from the mount on, while the renderer starts. GEKKO_ASSET_WARM=0 turns it off.
            const char* warm = std::getenv("GEKKO_ASSET_WARM");
            if (!preopen_armed_.load() && (warm == nullptr || warm[0] != '0')) (void)vfs_.warm_metadata(*engine_);
        }
        return Status::Ok;
    }

    nio::Vfs vfs_;
    nio::Engine* engine_ = &nio::Engine::shared();
    std::mutex enumerate_lock_;
    bool converted_ = false;
    mutable std::atomic<bool> preopen_armed_{false};

public:
    void start_background_opens() const noexcept override {
        if (preopen_armed_.load(std::memory_order_relaxed) && preopen_armed_.exchange(false)) {
            try {
                (void)vfs_.preopen(*engine_);
            } catch (...) {
            }
        }
    }
};

// ---- host-directory ----------------------------------------------------------------------------------------------

class HostDirectoryStorage final : public NioStorage {
public:
    HostDirectoryStorage(std::filesystem::path root, std::vector<std::filesystem::path> extra,
                         std::vector<std::pair<std::string, std::filesystem::path>> overlays)
        : root_(std::move(root)), extra_(std::move(extra)), overlays_(std::move(overlays)) {}

    BackendInfo info() const noexcept override {
        return {"host-directory", "the extracted disc tree on the host file system (nio: mapped files, IOCP engine)",
                runtime::v1::kContractMajor, runtime::v1::kContractMinor};
    }

    // The host tree is scanned once; later calls return the same tree (and the same keys).
    Status enumerate(StorageNode& root, std::string& message) override {
        std::lock_guard<std::mutex> hold(enumerate_lock_);
        gekko::assets::pf_load_stamp("enumerate_begin");  // GEKKO_PF_LOAD_STAMP=1 only (measurement)
        if (!converted_) {
            std::error_code ec;
            if (!std::filesystem::is_directory(root_, ec)) {
                message = "not a directory: " + utf8(root_);
                return Status::NotFound;
            }
            std::string error;
            if (!vfs_.add_directory(root_, nio::Layer::Base, &error)) {
                message = error;
                return Status::IoError;
            }
            // the extra files at the root, each under its own name when the tree has no entry of that name
            for (const std::filesystem::path& file : extra_)
                if (name_ok(utf8(file.filename()))) (void)vfs_.add_extra_file(file);
            // the mods' files: the mod loader's overlay rule (nio::Vfs::add_overlay), later ones win
            for (const auto& [game_path, host] : overlays_) {
                std::size_t start = 0;
                for (;;) {
                    const std::size_t slash = game_path.find('/', start);
                    const std::string part =
                        game_path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
                    if (!name_ok(part)) {
                        message = "a mod file's disc path is outside the contract's name rule: " + game_path;
                        return Status::InvalidArgument;
                    }
                    if (slash == std::string::npos) break;
                    start = slash + 1;
                }
                std::error_code size_ec;
                (void)std::filesystem::file_size(host, size_ec);
                if (size_ec) {
                    message = "cannot read the size of the mod file " + utf8(host);
                    return Status::IoError;
                }
                if (!vfs_.add_overlay(game_path, host, &error)) {
                    message = "a mod file and the disc disagree on whether " + game_path + " is a directory";
                    return Status::InvalidArgument;
                }
            }
        }
        const Status published = publish(root, message);
        gekko::assets::pf_load_stamp("enumerate_end");
        return published;
    }

private:
    std::filesystem::path root_;
    std::vector<std::filesystem::path> extra_;
    std::vector<std::pair<std::string, std::filesystem::path>> overlays_;
};

// ---- gamecube-disc -----------------------------------------------------------------------------------------------

class GameCubeDiscStorage final : public NioStorage {
public:
    explicit GameCubeDiscStorage(std::filesystem::path image) : image_(std::move(image)) {}

    BackendInfo info() const noexcept override {
        return {"gamecube-disc", "a GameCube disc image (GCM): the console's medium, its FST and extents (nio pack)",
                runtime::v1::kContractMajor, runtime::v1::kContractMinor};
    }

    bool open(std::string& message) {
        pack_ = nio::open_gcm_pack(image_, &message);
        if (!pack_) {
            if (message.empty()) message = "not a disc image: " + utf8(image_);
            return false;
        }
        return true;
    }

    Status enumerate(StorageNode& root, std::string& message) override {
        std::lock_guard<std::mutex> hold(enumerate_lock_);
        if (!converted_) {
            std::string error;
            if (!vfs_.add_pack(pack_, nio::Layer::Base, &error)) {
                message = error;
                return Status::IoError;
            }
        }
        return publish(root, message);
    }

private:
    std::filesystem::path image_;
    nio::PackPtr pack_;
};

}  // namespace

const NioBacked* nio_backed(const runtime::v1::Storage* storage) noexcept {
    return dynamic_cast<const NioBacked*>(storage);
}

void start_background_opens(const runtime::v1::Storage* storage) noexcept {
    if (const NioBacked* nio = nio_backed(storage)) nio->start_background_opens();
}

std::vector<std::string_view> storage_backend_names() { return {"host-directory", "gamecube-disc"}; }

std::unique_ptr<runtime::v1::Storage> create_storage(std::string_view name, const StorageOptions& options,
                                                     std::string& error) {
    error.clear();
    std::unique_ptr<runtime::v1::Storage> made;
    if (name == "host-directory") {
        made = std::make_unique<HostDirectoryStorage>(options.files_root, options.extra_files, options.overlays);
    } else if (name == "gamecube-disc") {
        auto disc = std::make_unique<GameCubeDiscStorage>(options.disc_image);
        if (!disc->open(error)) return nullptr;
        made = std::move(disc);
    } else {
        error = "unknown storage backend '" + std::string(name) + "' (known: host-directory, gamecube-disc)";
        return nullptr;
    }
    const runtime::v1::Negotiation n =
        runtime::v1::negotiate(made->info(), made->capabilities(), runtime::v1::kStorageRequired,
                               runtime::v1::storage_capability_name);
    if (!n.accepted) {
        error = n.reason;
        return nullptr;
    }
    return made;
}

namespace {

gekko::assets::AssetNamespace::Node namespace_node(const StorageNode& n) {
    gekko::assets::AssetNamespace::Node out;
    out.name = n.name;
    out.directory = n.directory;
    out.size = n.size;
    out.children.reserve(n.children.size());
    for (const StorageNode& c : n.children) out.children.push_back(namespace_node(c));
    return out;
}

}  // namespace

bool namespace_from_host_directory(const std::filesystem::path& root, gekko::assets::AssetNamespace& out,
                                   std::string& error) {
    out = gekko::assets::AssetNamespace{};
    auto storage = create_storage("host-directory", StorageOptions{root, {}}, error);
    if (storage == nullptr) return false;
    StorageNode tree;
    std::string message;
    if (const Status s = storage->enumerate(tree, message); s != Status::Ok) {
        error = message.empty() ? runtime::v1::to_string(s) : message;
        return false;
    }
    gekko::assets::AssetNamespace::Node node = namespace_node(tree);
    node.name.clear();
    return gekko::assets::AssetNamespace::from_tree(node, out, error);
}

bool mount_host_directory(gekko::assets::AssetSystem& assets, const std::filesystem::path& files_root,
                          std::vector<gekko::u8> identity, std::string& error) {
    auto storage = create_storage("host-directory", StorageOptions{files_root, {}}, error);
    return storage != nullptr && assets.mount(std::move(storage), std::move(identity), error);
}

bool mount_host_directory(gekko::assets::AssetSystem& assets, const std::filesystem::path& files_root,
                          gekko::assets::AssetNamespace names, std::vector<gekko::u8> identity, std::string& error) {
    auto storage = create_storage("host-directory", StorageOptions{files_root, {}}, error);
    return storage != nullptr && assets.mount(std::move(storage), std::move(names), std::move(identity), error);
}

}  // namespace shadow::backends
