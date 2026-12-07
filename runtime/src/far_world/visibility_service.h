#pragma once

// Far World Visibility Service: skeleton and the region query (r15 Visibility Layer, PLAN.md 4.4; W1 builds the
// region query, W2 / W3 add instances, functor objects, intentional hides and occlusion; docs/visibility-layer/
// W1_NOTES.md).
//
// The service makes the host's draw decisions for what the host adds to the picture. It is host-only and API-neutral:
// it reads plain values the renderer's driver hands it (the original's land state, read from guest memory by the
// driver) and the Stage Scene's data; it never touches guest memory, and what it decides is emitted by the driver into
// the API-neutral FramePacket, so every backend (DX12 today, DX11 in W5) draws the same.
//
// W1 content: ONE region query for every subject - a land block's layer, a land submesh, a point (far-class entities
// today; object instances of W2 / W3 later) - holding every region rule of docs/far-world/REGION_VIS.md in one place:
//   V1 / V2  foreign triangles (exclusive regions)            subject LandSubmesh
//   V3       BlockChange force-outs                           subject LandLayer, Point
//   V4       region backdrops (backdrop_class.h)              subject LandLayer (also off the eye regions)
//   V5       co-located areas                                 subject LandLayer, Point
//   V6       region light (placeless glare, light-only blocks) subject LandSubmesh
//   V7       never nearer than the original                   land_near() (per layer: which near clusters)
//   V8b/V8c  separate spaces, passage blocks                  subject LandLayer
//   V10a     black-void zones (the classifier is the scene's) land_void() (the weight is the fog erratum's)
// The rules' code is the one REGION_VIS.md describes, moved here unchanged from the driver (its behaviour, including the
// order of the decisions and the diagnostics' "show" mode, is the same; REGION_VIS_RESULTS.md is its validation).
// The host frustum to the stage horizon (RC5) is far_render.h's classify_sphere, applied by the driver before the
// region query; the guest's own frustum computations are never changed.
//
// Thread use: game thread (the driver's land passes and the far-class entity layer's range test).

#include <bitset>
#include <cstdint>
#include <vector>

#include "far_world/region_vis.h"
#include "far_world/spaces.h"
#include "far_world/stage_scene.h"

namespace far_world {

// The original's land state of this pass, as the driver read it (values only).
struct EyeInput {
    BlockSet current_mask;   // TBlockManage's CURRENT mask buffer (the eye)
    BlockSet forced_out;     // BlockChange's override 2 for the build of that mask (V3)
    bool has_point = false;  // BuildMask's point: +0x3C when set, else player 0's position (V7, V8b)
    float point[3] = {0.0f, 0.0f, 0.0f};
};

// A region verdict: Shown, or the rule that withholds the subject.
enum class RegionRule : std::uint8_t {
    Shown = 0,
    Backdrop,     // V4: a region backdrop layer whose block is not in the current mask
    ForcedOut,    // V3: BlockChange forces the block out of the mask
    Colocated,    // V5: the block is co-located with an eye region
    OtherSpace,   // V8b: the block is in a space separated from the eye's
    Passage,      // V8c: a passage block outside its own boxes
    Foreign,      // V1 / V2: the submesh's triangles lie in an eye region they are never shown with
    Placeless,    // V6: glare in no region (or a light-only block) outside its own region
    Boxed,        // point: inside region boxes, none of whose blocks is shown from the eye
};
const char* region_rule_name(RegionRule rule) noexcept;
// Whether the diagnostics' "show" mode (SHADOW_FAR_WORLD_REGION=show) draws what this rule withholds (in magenta):
// the region rules proper (V1 / V2, V5, V6, V8); never V3 / V4, which the original itself applies by the mask.
inline bool region_rule_showable(RegionRule rule) noexcept {
    return rule == RegionRule::Colocated || rule == RegionRule::OtherSpace || rule == RegionRule::Passage ||
           rule == RegionRule::Foreign || rule == RegionRule::Placeless;
}

struct RegionSubject {
    enum class Kind : std::uint8_t { LandLayer, LandSubmesh, Point };
    Kind kind = Kind::Point;
    const BlockInfo* block = nullptr;        // LandLayer, LandSubmesh
    int layer = -1;                          // LandLayer
    const ResidentLayer* resident = nullptr; // LandSubmesh
    const DrawMaterial* material = nullptr;  // LandSubmesh
    const float* point = nullptr;            // Point
};

struct VisibilityConfig {
    bool region = true;      // V1-V3, V5-V8 (SHADOW_FAR_WORLD_REGION=0 turns them off; V4 stays: it is the original's)
    bool near_rule = true;   // V7 (SHADOW_FAR_WORLD_V7=0)
    bool space_rule = true;  // V8 (SHADOW_FAR_WORLD_V8=0)
};

// V10a: an unfogged additive layer is scaled by 1 - weight beyond `start` (the guest's far plane); weight 0: untouched.
struct VoidScale {
    float weight = 0.0f;
    float start = 0.0f;
};

class VisibilityService {
public:
    void configure(const VisibilityConfig& config) noexcept { config_ = config; }
    const VisibilityConfig& config() const noexcept { return config_; }

    // A new stage identity: no region gate until the first pass of it.
    void reset() noexcept;
    // Once per pass over the land layers (frame or viewport): the eye from the original's land state, the scene's
    // blocks (their V8b space codes are filled in here once the space map is ready) and the stage's space map (null:
    // none / V8 off).
    void begin_pass(const EyeInput& eye, StageScene* scene, const SpaceMap* spaces);
    // A pass with no TBlockManage: no current mask (the rest of the eye state is kept).
    void begin_pass_without_stage() noexcept;
    // BlockChange's overrides as the landstream owner's mask build consumes them (group 10, before the frame's draw):
    // the point query follows them at once, the land query from the next pass on (as begin_pass hands the same set).
    void set_forced_out(const BlockSet& forced_out) noexcept { eye_.forced_out = forced_out; }
    bool gate_ready() const noexcept { return gate_ready_; }

    // ---- the region query --------------------------------------------------------------------------------------------
    RegionRule region(const RegionSubject& s) const noexcept {
        switch (s.kind) {
        case RegionSubject::Kind::LandLayer: return land_layer(*s.block, s.layer);
        case RegionSubject::Kind::LandSubmesh: return land_submesh(*s.resident, *s.material, *s.block);
        case RegionSubject::Kind::Point: return point(s.point);
        }
        return RegionRule::Shown;
    }
    // A scene block's layer that the guest does not draw itself (V4, V3, V5, V8b, V8c, in that order).
    RegionRule land_layer(const BlockInfo& b, int layer) const noexcept {
        const auto id = static_cast<std::size_t>(b.id);
        // V4: a region backdrop (backdrop_class.h: decided from the block's geometry, not its layer tag) only while
        // its block is in the current mask; a local _N_ / _D_ detail is real scenery.
        if (b.layer_class[static_cast<std::size_t>(layer)] == LayerClass::Backdrop && !eye_.current_mask.test(id))
            return RegionRule::Backdrop;
        if (!config_.region)
            return RegionRule::Shown;
        // V3: a block BlockChange forces out of the mask the guest draws by is out for the host too.
        if (eye_.forced_out.test(id))
            return RegionRule::ForcedOut;
        if (eye_.current_mask.test(id))
            return RegionRule::Shown;  // a block of the current mask (drawn by the host while the guest loads it): whole
        // V5: a block co-located with the eye region does not exist from here.
        if (colocated_.test(id))
            return RegionRule::Colocated;
        // V8b: a block of a space separated from the eye's does not exist from here (the original never has the two
        // spaces in one mask); V8c: a passage block only from its own boxes.
        if (space_withhold_ != 0u && space_hides(b.space_code, space_withhold_))
            return RegionRule::OtherSpace;
        if (passage_.test(id))
            return RegionRule::Passage;
        return RegionRule::Shown;
    }
    // Whether the submesh rules (V1 / V2, V6, V7) apply to a block: the rules are on and the block is outside the
    // current mask (a block of the current mask is shown whole, as the original shows it).
    bool submesh_rules(const BlockInfo& b) const noexcept {
        return config_.region && !eye_.current_mask.test(static_cast<std::size_t>(b.id));
    }
    // A submesh of a block for which submesh_rules() holds (V1 / V2, then V6).
    RegionRule land_submesh(const ResidentLayer& rl, const DrawMaterial& dm, const BlockInfo& b) const noexcept {
        if (dm.region_group != 0u && dm.region_group < rl.region_groups.size() &&
            region_hides(rl.region_groups[dm.region_group], eye_regions_))
            return RegionRule::Foreign;
        if (dm.placeless || b.light_only)
            return RegionRule::Placeless;
        return RegionRule::Shown;
    }
    // V7: the near clusters of a layer (of a block for which submesh_rules() holds) that the eye's point withholds;
    // fills `cluster_hidden` (per cluster) and is true when any is withheld.
    bool land_near(const NearLayer& nl, std::vector<std::uint8_t>* cluster_hidden) const;
    // A point (far-class entity range R3, gekko/far_world_hook.h point_land_shown; W2 / W3 object instances): the land
    // there is drawn from the current eye region - it lies in no region box, or in the box of a block that is in the
    // current mask or neither forced out nor co-located. Before the stage's first pass, or with the rules off: Shown.
    RegionRule point(const float p[3]) const noexcept;

    // V10a (the classifier is the Stage Scene's, the weight the fog erratum's; set at each layer draw).
    void set_void(float weight, float guest_far) noexcept {
        void_weight_ = weight;
        void_far_ = guest_far;
    }
    VoidScale land_void(bool fogged, bool additive) const noexcept {
        if (fogged || !additive || void_weight_ <= 0.0f || void_far_ <= 0.0f)
            return {};
        return {void_weight_ < 1.0f ? void_weight_ : 1.0f, void_far_};
    }

    // The eye state of this pass (telemetry, diagnostics).
    const BlockSet& current_mask() const noexcept { return eye_.current_mask; }
    const BlockSet& eye_regions() const noexcept { return eye_regions_; }
    const BlockSet& colocated() const noexcept { return colocated_; }
    const BlockSet& forced_out() const noexcept { return eye_.forced_out; }
    bool has_point() const noexcept { return eye_.has_point; }
    const float* eye_point() const noexcept { return eye_.point; }

private:
    VisibilityConfig config_;
    const StageScene* scene_ = nullptr;
    bool gate_ready_ = false;
    EyeInput eye_;
    BlockSet eye_regions_;     // the current mask without its backdrop-only blocks (V1)
    BlockSet colocated_;       // blocks co-located with an eye region (V5)
    std::uint32_t space_withhold_ = 0;  // V8b: the space bits the eye's point withholds
    BlockSet passage_;         // V8c
    float void_weight_ = 0.0f, void_far_ = 0.0f;
};

}  // namespace far_world
