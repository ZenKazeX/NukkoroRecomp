#pragma once

// Which landscape collision worlds the four collision facades walk (RE 03 6, r2-03 1.1). The facades' algorithms
// (RW intersection walks, result lists) are not this piece's; only the block selection is, in its two forms:
//
//  - live (SweepSphere 0x80021934, OverlapSphere 0x80021CA4): b = 0..167 ascending, IsInMask(b, mode 0) && slot &&
//    slot COLI != 0 - the slots are read at query time, so a COLI that arrived in group 0 of this pass is seen by
//    queries in groups 6-9 of the same pass;
//  - listed (RayNearest 0x80021E24, RayAll 0x80021FE4): the resident list +0x828 as the last Stream built it, each
//    entry's slot read at query time, && slot COLI != 0.
//
// Both reach TBlockManage through the registry handle 0x80572544[0]; no TBlockManage = nothing. The extended set of
// Far World is NOT in either form (feature off: bit for bit; feature on: far_collision_blocks in extended_set.h).

#include <cstdint>
#include <vector>

#include "landstream/block_manage.h"
#include "landstream/land_manager.h"

namespace landstream {

struct CollisionWorld {
    std::int32_t block = 0;
    WorldHandle world = 0;
};

std::vector<CollisionWorld> collision_worlds_live(const BlockManage* tbm, const LandManager& land);
std::vector<CollisionWorld> collision_worlds_listed(const BlockManage* tbm, const LandManager& land);

}  // namespace landstream
