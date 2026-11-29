#pragma once

// The landscape group, native: TBlockManage, the land manager and the loaders run in the task tree's order
// (r2-04 1.1-1.2, 1.5(f)). Group 10 "Landscape" holds TBlockManage first, then the loaders in creation order; a
// loader created during TBlockManage's Stream runs in the SAME pass (the walker reads `next` after each exec); a
// loader that sets its kill flag is deleted the next time the walker reaches it (next pass), never while the tree
// is paused; neither TBlockManage nor the loaders carry flag 0x100, so nothing here runs while paused (the member
// jobs of the archives piece keep running and calling back).
//
// The rest of the frame is not here: the caller runs group 10 at its place in the walk (after groups 0..9, before
// 11..18, Scene-direct tasks, PostSystem and Render) and the readiness readers read ready() where they run.

#include <memory>
#include <vector>

#include "landstream/block_manage.h"
#include "landstream/land_loader.h"
#include "landstream/land_manager.h"

namespace landstream {

struct StreamerErrata {
    BlockManageErrata block_manage;
    LandManagerErrata land;
};

class Streamer {
public:
    Streamer(ArchiveApi& archives, ContentApi& content, StreamerErrata errata = {});
    ~Streamer();

    // Stage build 0x80178594 -> 0x800460C0 (this area's part).
    void stage_init() { land_.stage_init(); }
    // The dat.one member callback 0x80177964 for a "BDT" member: new TBlockManage (its ctor's Reset unloads the land
    // manager), SetBDT, texCM loaded synchronously. A second BDT replaces the first in the registry (no stage has
    // two). Returns the TBlockManage (registry[0]).
    BlockManage& create_block_manage(std::shared_ptr<const Bdt> bdt);
    // Stage teardown (the Scene subtree deleted): TBlockManage (its dtor's Reset unloads all) and every loader.
    // Loaders are deleted in list order, as the walker deletes a killed subtree.
    void teardown();

    // One pass of group 10. paused = the tree pause byte 0x805EF27C.
    void run_group(bool paused, const BlockManage::PlayerPosition& player0);

    BlockManage* block_manage() noexcept { return tbm_.get(); }  // registry 0x8051DFA8[0]
    const BlockManage* block_manage() const noexcept { return tbm_.get(); }
    LandManager& land() noexcept { return land_; }
    const LandManager& land() const noexcept { return land_; }
    const std::vector<std::shared_ptr<LandLoader>>& loaders() const noexcept { return loaders_; }

private:
    ArchiveApi& archives_;
    StreamerErrata errata_;
    LandManager land_;
    std::unique_ptr<BlockManage> tbm_;
    std::vector<std::shared_ptr<LandLoader>> loaders_;  // group 10 after TBlockManage, creation order
};

}  // namespace landstream
