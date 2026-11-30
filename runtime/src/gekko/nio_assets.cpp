// The game's files on nio (include/gekko/nio_assets.h): guest tokens -> assets, assets -> nio sources with
// device_read's bytes, asynchronous reads and page-in hints on the process engine.

#include "gekko/nio_assets.h"

#include <algorithm>
#include <cstring>

#include "gekko/asset_mount.h"
#include "shadow/backends/storage_backends.h"

namespace gekko {
namespace assets {

namespace {

// An asset's bytes as AssetSystem::read copies them: exactly the record's size (the resource manager clamps and the
// provider serves a replacement or the storage file), then the read patch. No view when a read patch is installed (it
// may change any asset's bytes); otherwise the storage file's mapped view when it has one.
class AssetSource final : public nio::Source {
public:
    AssetSource(AssetSystem& system, AssetId id, u64 size, std::string path, nio::SourcePtr storage_file)
        : system_(system), id_(id), size_(size), path_(std::move(path)), storage_file_(std::move(storage_file)) {}

    std::uint64_t size() const noexcept override { return size_; }

    std::span<const std::byte> view() noexcept override {
        if (system_.read_patch() || !storage_file_) return {};
        const std::span<const std::byte> v = storage_file_->view();
        if (v.size() < size_) return {};
        return v.first(static_cast<std::size_t>(size_));
    }

    nio::Status read(std::uint64_t offset, std::span<std::byte> dest, std::uint64_t& got) override {
        got = 0;
        if (offset >= size_ || dest.empty()) return nio::Status::Ok;
        const u64 visible = std::min<u64>(dest.size(), size_ - offset);
        u8* out = reinterpret_cast<u8*>(dest.data());
        u64 n = 0;
        if (!system_.resources().read(id_, offset, visible, out, n)) return nio::Status::IoError;
        if (const AssetSystem::ReadPatch& patch = system_.read_patch()) patch(id_, offset, out, visible);
        got = visible;
        return nio::Status::Ok;
    }

    std::string describe() const override { return "asset:" + path_; }

private:
    AssetSystem& system_;
    AssetId id_;
    u64 size_;
    std::string path_;
    nio::SourcePtr storage_file_;
};

}  // namespace

std::shared_ptr<nio::Source> AssetSystem::nio_source(AssetId id) {
    const AssetRecord* record = registry_.get(id);
    if (record == nullptr || !mounted_) return nullptr;
    std::lock_guard<std::mutex> hold(nio_mutex_);
    if (nio_sources_.size() <= id.value) nio_sources_.resize(static_cast<std::size_t>(id.value) + 1u);
    std::shared_ptr<nio::Source>& slot = nio_sources_[id.value];
    if (!slot) {
        nio::SourcePtr storage_file;
        if (record->provider == ProviderKind::Storage) {
            if (const shadow::backends::NioBacked* nio = shadow::backends::nio_backed(storage_.get()))
                storage_file = nio->vfs().source(nio::FileId{static_cast<std::uint32_t>(record->key)});
        }
        slot = std::make_shared<AssetSource>(*this, id, record->size, record->path, std::move(storage_file));
    }
    return slot;
}

}  // namespace assets

namespace nio_assets {

nio::Engine& engine() noexcept { return nio::Engine::shared(); }

Resolve resolve(const assets::AssetSystem& assets, u32 token, u64 length, Target& out) noexcept {
    out = Target{};
    assets::AssetAddressSpace::Decoded decoded;
    switch (assets.space().decode(token, length, decoded)) {
        case assets::AssetAddressSpace::Status::Unmapped: return Resolve::Unmapped;
        case assets::AssetAddressSpace::Status::OutOfRange: return Resolve::OutOfRange;
        case assets::AssetAddressSpace::Status::Ok: break;
    }
    out.id = decoded.id;
    out.offset = decoded.offset;
    if (const assets::AssetRecord* record = assets.registry().get(decoded.id)) out.size = record->size;
    return Resolve::Ok;
}

nio::SourcePtr source(assets::AssetSystem& assets, assets::AssetId id) { return assets.nio_source(id); }

nio::SourcePtr source_of_entry(assets::AssetSystem& assets, u32 entry) {
    return assets.nio_source(assets.asset_of(entry));
}

nio::Ticket submit(assets::AssetSystem& assets, assets::AssetId id, u64 offset, u64 length, std::byte* dest,
                   nio::Priority priority, nio::Callback on_complete, u64 group) {
    nio::ReadRequest r;
    r.source = assets.nio_source(id);
    r.offset = offset;
    r.length = length;
    r.dest = dest;
    r.priority = priority;
    r.zero_fill = true;
    r.group = group;
    r.on_complete = std::move(on_complete);
    return engine().submit(std::move(r));
}

bool read(assets::AssetSystem& assets, assets::AssetId id, u64 offset, u64 length, std::byte* dest) {
    nio::ReadRequest r;
    r.source = assets.nio_source(id);
    if (!r.source) return false;
    r.offset = offset;
    r.length = length;
    r.dest = dest;
    r.zero_fill = true;
    return engine().read(std::move(r)).status == nio::Status::Ok;
}

void prefetch(assets::AssetSystem& assets, assets::AssetId id) {
    const assets::AssetRecord* record = assets.registry().get(id);
    if (record == nullptr) return;
    // a storage file: its host source (a mapped view gets OS read-ahead and a page touch on a worker)
    if (record->provider == assets::ProviderKind::Storage) {
        if (const shadow::backends::NioBacked* nio = shadow::backends::nio_backed(assets.storage())) {
            if (nio::SourcePtr s = nio->vfs().source(nio::FileId{static_cast<std::uint32_t>(record->key)})) {
                nio->engine().prefetch(s);
                return;
            }
        }
    }
    // anything else (a replacement in memory, a virtual file): through the asset source (the block cache)
    if (nio::SourcePtr s = assets.nio_source(id)) engine().prefetch(s);
}

const nio::Vfs* host_vfs(const assets::AssetSystem& assets) noexcept {
    const shadow::backends::NioBacked* nio = shadow::backends::nio_backed(assets.storage());
    return nio ? &nio->vfs() : nullptr;
}

}  // namespace nio_assets
}  // namespace gekko
