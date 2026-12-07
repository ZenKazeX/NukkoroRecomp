// Far World Visibility Service: skeleton and the region query (visibility_service.h; r15 PLAN.md 4.4).

#include "far_world/visibility_service.h"

#include <array>

namespace far_world {

const char* region_rule_name(RegionRule rule) noexcept {
    switch (rule) {
    case RegionRule::Shown: return "shown";
    case RegionRule::Backdrop: return "V4 backdrop";
    case RegionRule::ForcedOut: return "V3 forced out";
    case RegionRule::Colocated: return "V5 co-located";
    case RegionRule::OtherSpace: return "V8b other space";
    case RegionRule::Passage: return "V8c passage";
    case RegionRule::Foreign: return "V1/V2 foreign";
    case RegionRule::Placeless: return "V6 placeless";
    case RegionRule::Boxed: return "boxed";
    }
    return "?";
}

void VisibilityService::reset() noexcept {
    gate_ready_ = false;
    eye_ = EyeInput{};
    eye_regions_.reset();
    colocated_.reset();
    space_withhold_ = 0u;
    passage_.reset();
}

void VisibilityService::begin_pass_without_stage() noexcept {
    // As the driver's pass read did without a TBlockManage: the masks are empty, everything else is as last computed.
    gate_ready_ = true;
    eye_.current_mask.reset();
}

void VisibilityService::begin_pass(const EyeInput& eye, StageScene* scene, const SpaceMap* spaces) {
    gate_ready_ = true;
    scene_ = scene;
    eye_ = eye;
    // V8b (far_world/spaces.h): the space bits the mask point withholds, and each block's space code (from its
    // geometry's nearest own boxes, known since the scene was built).
    space_withhold_ = 0u;
    passage_.reset();
    if (scene != nullptr && scene->has_stage() && config_.space_rule && config_.region) {
        passage_ = spaces != nullptr ? spaces->passage : BlockSet{};
        if (spaces != nullptr && spaces->active) {
            if (eye_.has_point)
                space_withhold_ = eye_withholds(*spaces, eye_.point);
            for (BlockInfo& b : scene->blocks())
                if (!b.space_coded && b.own_used != 0u) {
                    b.space_code = block_space_code(*spaces, b.id, b.own_used);
                    b.space_coded = true;
                }
        }
    }
    // The eye's regions: the current mask without its backdrop-only blocks (a backdrop block's boxes say where its
    // skyline is shown from, not where land is: region_vis.h "eye regions").
    eye_regions_ = eye_.current_mask;
    if (scene != nullptr)
        for (const BlockInfo& b : scene->blocks())
            if (b.classified && b.backdrop_only && b.id >= 0 && b.id < kMaxBlocks)
                eye_regions_.reset(static_cast<std::size_t>(b.id));
    // V5: the blocks co-located with an eye region (region_vis.h colocated): B reaches into the eye region C, and C's
    // scene lies inside B's.
    colocated_.reset();
    if (scene != nullptr && config_.region && eye_regions_.any()) {
        std::array<const BlockInfo*, kMaxBlocks> by_id{};
        for (const BlockInfo& b : scene->blocks())
            if (b.id >= 0 && b.id < kMaxBlocks)
                by_id[static_cast<std::size_t>(b.id)] = &b;
        for (const BlockInfo& b : scene->blocks()) {
            if (!b.has_scene_bounds || b.id < 0 || b.id >= kMaxBlocks ||
                eye_.current_mask.test(static_cast<std::size_t>(b.id)))
                continue;
            const BlockSet candidates = b.scene_foreign & eye_regions_;
            if (candidates.none())
                continue;
            for (std::size_t c = 0; c < candidates.size(); ++c) {
                if (!candidates.test(c) || by_id[c] == nullptr || !by_id[c]->has_scene_bounds)
                    continue;
                if (::far_world::colocated(b.scene_bounds, b.scene_foreign, static_cast<int>(c), by_id[c]->scene_bounds)) {
                    colocated_.set(static_cast<std::size_t>(b.id));
                    break;
                }
            }
        }
    }
}

bool VisibilityService::land_near(const NearLayer& nl, std::vector<std::uint8_t>* cluster_hidden) const {
    if (!config_.near_rule || !eye_.has_point || !near_hides(nl.near_all, eye_.point))
        return false;
    return near_withheld(nl.clusters, nl.near_groups, nl.near_order, eye_.point, cluster_hidden);
}

RegionRule VisibilityService::point(const float p[3]) const noexcept {
    if (scene_ == nullptr || !gate_ready_ || !config_.region)
        return RegionRule::Shown;
    bool boxed = false;
    for (const BlockInfo& b : scene_->blocks()) {
        if (b.id < 0 || b.id >= kMaxBlocks || b.stage_wide || (b.classified && b.backdrop_only))
            continue;
        bool holds = false;
        for (const Box& box : b.boxes)
            if (point_in_box(box, p)) {
                holds = true;
                break;
            }
        if (!holds)
            continue;
        boxed = true;
        const auto id = static_cast<std::size_t>(b.id);
        if (eye_.current_mask.test(id) || (!eye_.forced_out.test(id) && !colocated_.test(id)))
            return RegionRule::Shown;
    }
    return boxed ? RegionRule::Boxed : RegionRule::Shown;
}

}  // namespace far_world
