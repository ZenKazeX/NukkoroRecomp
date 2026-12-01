#pragma once

// Far World fog (docs/far-world/ARCHITECTURE.md 2.5, docs/far-world/WC_NOTES.md; evidence
// distance-streaming-re\05-fog\README.md section 12 and fog-colour-intel\NOTES.md).
//
// Erratum E5 (renderer only; the guest's FOGCOLOR word, its easing, near / far / fog start, land +0x1809 and the
// clear colour bytes stay bit for bit): the stage fog task TFogSet (exec 0x8016A904) has three GameCube-port defects
// the renderer undoes by evaluating the active .fog entries itself, once per TFogSet run that passes its gates (twice
// per frame in split screen, as the guest):
//   D1 the colour word is packed for a little-endian reader, so GX gets (file G, file R, 0): E5 takes the entries'
//      bytes in their authored order (R = +0x26, G = +0x25, B = +0x24);
//   D2 the colour lanes are truncated (fctiwz) every frame, so a rising lane stalls ~50 (m + 1) / m below its target
//      and carries over between stages: E5 eases float lanes with the same 0.98 / 0.02 rule, which reach the average
//      of the active fog-on entries; a stage's first ready frame (or its first frame with fog on) starts at the target;
//   D3 entry +0x20, the authored fog END, is loaded but never read (GX fog ends at the far plane): E5 eases it like
//      the far plane (over the same n entries, 30000 at the first ready frame) and uses it as the fog end.
//
// Far World haze (on with --far-world): the fog becomes a thin atmospheric haze in each stage's E5 colour. Its planes
// are recomputed from the host render distance (the horizon, far_render.h): it ends at the horizon and starts at the
// authored start's share of the authored fog range, stretched to the horizon; its density is capped at kHazeCap (it
// never reaches 1, black-fog stages included). Where and whether a draw is fogged stays the guest's decision
// (FOGENABLE, the land's +0x1809, the layer flags): localized fog stays localized. Additive draws (destination factor
// One) fog toward black - scaling what they add - instead of adding the fog colour (the lamp "alpha squares",
// fog-colour-intel round 8).

#include <cstdint>

namespace far_world {

inline constexpr float kHazeCap = 0.35f;
inline constexpr unsigned kFogEntries = 24;          // .fog: 24 entries of 0x28 bytes
inline constexpr float kFogFirstFar = 30000.0f;      // TFogSet's first ready frame: far (and E5's end) = 30000
inline constexpr float kFogRetain = 0.98f;           // 0x805F5C50
inline constexpr float kFogAdmit = 0.02f;            // 0x805F5C54
inline constexpr float kHazeStartShareMax = 0.9f;    // the haze never starts later than 90 % of the horizon

// One .fog entry as the guest holds it after its loader (0x8016A4EC: words swapped, +0x20 < 1 defaulted to far).
struct FogEntry {
    std::uint32_t mask[4] = {0, 0, 0, 0};
    float near_plane = 0.0f, far_plane = 0.0f;
    std::uint32_t on = 0;  // exactly 1 counts as fog on
    float start = 0.0f, end = 0.0f;
    std::uint8_t b = 0, g = 0, r = 0;  // +0x24, +0x25, +0x26: the file's B, G, R
};

// E5's evaluation of the stage fog (one per TFogSet; the driver keeps one).
class FogErratum {
public:
    void reset() noexcept { *this = FogErratum{}; }
    // One TFogSet run past its gates: `active` the 24 flags 0x8016A788 computed for this run, `first_ready` the task's
    // first-ready flag (+0x2C) as the run found it.
    void step(const FogEntry* entries, const std::uint8_t* active, bool first_ready) noexcept;

    bool has_colour() const noexcept { return has_colour_; }
    bool has_end() const noexcept { return has_end_; }
    float red() const noexcept { return lane_[0]; }    // 0..255
    float green() const noexcept { return lane_[1]; }
    float blue() const noexcept { return lane_[2]; }
    float end() const noexcept { return end_; }
    std::uint64_t steps() const noexcept { return steps_; }

    // Far World V10a (docs/far-world/REGION_VIS.md 4e): the void flags of the stage's 24 entries (the classifier,
    // far_world/void_zones.h; static per stage) and the void weight w, eased exactly like the colour lanes over the m
    // active fog-on entries: w' = 0.98 w + 0.02 (w + sum void[e]) / (m + 1); the first ready frame (or the first with fog
    // on, or the first run after the flags arrive) starts at the target sum / m; unchanged while m == 0; frozen with
    // the task (one step per run that passes its gates). Without flags w stays 0.
    void set_void_zones(const std::uint8_t* flags) noexcept;
    bool has_void_zones() const noexcept { return has_void_; }
    bool void_zone(unsigned entry) const noexcept { return entry < kFogEntries && void_[entry] != 0u; }
    float void_weight() const noexcept { return w_; }

private:
    bool has_void_ = false, has_w_ = false;
    std::uint8_t void_[kFogEntries] = {};
    float w_ = 0.0f;
    bool has_colour_ = false, has_end_ = false;
    float lane_[3] = {0.0f, 0.0f, 0.0f};  // R, G, B
    float end_ = kFogFirstFar;
    std::uint64_t steps_ = 0;
};

struct FogPlanes {
    float start = 0.0f, end = 1.0f;
};
// The haze's planes: [share * horizon, horizon], share = fog_start / fog_end (the authored start's share of the
// authored range, clamped to [0, start_share_max]; 0 when the range is empty).
FogPlanes haze_planes(float fog_start, float fog_end, float horizon, float start_share_max = kHazeStartShareMax) noexcept;

// The haze policy hooks (ds-fog, 2026-11-29; distance-streaming-re\05-fog README 12 "Far-visibility haze policy"):
// what the haze looks like, apart from where it applies (that stays the guest's FOGENABLE). The defaults are W-C's
// first values, so a run without overrides draws exactly what W-C drew. Per-stage look decisions (the black-fog
// stages of chapters 5-6, 0700, 0800, 0802) go through `black_cap`; nothing here reaches guest state.
struct HazePolicy {
    float cap = kHazeCap;                          // fog share at the horizon; kept below 1 (nothing concealed)
    float black_cap = kHazeCap;                    // the cap when the stage's fog colour is black
    float black_level = 1.0f;                      // a colour whose lanes (0..255) are all at or below this is black
    float start_share_max = kHazeStartShareMax;    // the haze never starts later than this share of the horizon
};
inline constexpr float kHazeCapLimit = 0.95f;      // any cap is clamped to [0, kHazeCapLimit]
// The policy the driver uses; set before the game runs (set_far_world reads it). Values are clamped.
HazePolicy haze_policy() noexcept;
void set_haze_policy(const HazePolicy& policy) noexcept;
// SHADOW_FAR_HAZE_CAP / SHADOW_FAR_HAZE_BLACK_CAP / SHADOW_FAR_HAZE_START_MAX override the defaults (unset: W-C's).
HazePolicy haze_policy_from_environment() noexcept;
// The cap for a fog colour (lanes 0..255).
float haze_cap_for(const HazePolicy& policy, float red, float green, float blue) noexcept;

}  // namespace far_world
