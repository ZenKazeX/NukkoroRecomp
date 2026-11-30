#include "landstream/collision_select.h"

namespace landstream {

std::vector<CollisionWorld> collision_worlds_live(const BlockManage* tbm, const LandManager& land) {
    std::vector<CollisionWorld> out;
    if (!tbm) return out;
    for (std::int32_t b = 0; b < kBlocks; ++b) {
        if (!tbm->is_in_mask(b, 0)) continue;
        const SlotIndex s = tbm->slot(b);
        if (s == kNoSlot) continue;
        const WorldHandle coli = land.slots()[static_cast<std::size_t>(s)].coli;
        if (coli != 0) out.push_back({b, coli});
    }
    return out;
}

std::vector<CollisionWorld> collision_worlds_listed(const BlockManage* tbm, const LandManager& land) {
    std::vector<CollisionWorld> out;
    if (!tbm) return out;
    for (const std::int16_t b : tbm->resident_list()) {
        const SlotIndex s = tbm->slot(b);
        if (s == kNoSlot) continue;
        const WorldHandle coli = land.slots()[static_cast<std::size_t>(s)].coli;
        if (coli != 0) out.push_back({b, coli});
    }
    return out;
}

}  // namespace landstream
