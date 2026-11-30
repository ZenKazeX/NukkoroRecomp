#include "landstream/streamer.h"

namespace landstream {

Streamer::Streamer(ArchiveApi& archives, ContentApi& content, StreamerErrata errata)
    : archives_(archives), errata_(errata), land_(content, errata.land) {
    land_.set_spawn_loader([this](const Bdt& bdt, std::int32_t block, SlotIndex slot) {
        loaders_.push_back(LandLoader::make(land_, archives_, bdt, block, slot));
    });
    land_.set_abandon_loader([this](SlotIndex slot) {
        for (auto& loader : loaders_)
            if (loader->slot() == slot && !loader->killed()) loader->abandon();
    });
}

Streamer::~Streamer() { teardown(); }

BlockManage& Streamer::create_block_manage(std::shared_ptr<const Bdt> bdt) {
    // 0x80177A84: TBlockManage(this, group 10, 0, 0, 0): Init(name 0) -> Reset -> land UnloadAll.
    // A second BDT member overwrites the registry entry while the old task stays in the tree and keeps running; no
    // shipped dat.one has two (RE 03 3.3). Natively the old object is replaced (NOT DONE: the original's two live
    // TBlockManage tasks).
    tbm_ = std::make_unique<BlockManage>(errata_.block_manage);
    land_.unload_all();
    // 0x80177A94 SetBDT: the in-place swap is parse_bdt's; then texCM, synchronously (0x8003AC58).
    const Bdt* raw = bdt.get();
    tbm_->set_bdt(std::move(bdt));
    if (raw) land_.load_texcm(archives_, texcm_path(*raw).c_str(), nullptr);
    return *tbm_;
}

void Streamer::teardown() {
    if (tbm_) {
        tbm_->reset(land_);  // dtor 0x8003ACD8 -> Reset
        tbm_.reset();
    }
    loaders_.clear();  // each dtor destroys its archives and leaves the busy registry, in list order
}

void Streamer::run_group(bool paused, const BlockManage::PlayerPosition& player0) {
    if (paused) return;  // no exec and no deletion while the pause byte is set
    if (tbm_) tbm_->exec(land_, player0);
    // Loaders appended by this pass's Stream run in this pass; a loader killed in an earlier visit is deleted now.
    for (std::size_t i = 0; i < loaders_.size();) {
        if (loaders_[i]->killed()) {
            loaders_.erase(loaders_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        loaders_[i]->exec();
        ++i;
    }
}

}  // namespace landstream
