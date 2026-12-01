// Far World fog: erratum E5's fog evaluation and the haze planes (contract: include/far_world/haze.h).

#include "far_world/haze.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace far_world {

void FogErratum::step(const FogEntry* entries, const std::uint8_t* active, bool first_ready) noexcept {
    ++steps_;
    // Sums seeded with the current values, in entry order, as TFogSet's (0x8016A9D8..0x8016AA4C), in float.
    float end_sum = 0.0f;
    float lane_sum[3] = {0.0f, 0.0f, 0.0f};
    float void_sum = 0.0f;  // V10a: the active fog-on entries that are void zones
    unsigned n = 0, m = 0;
    if (first_ready || !has_end_) {
        end_ = kFogFirstFar;  // the first ready frame starts the planes at 30000 (0x8016A9C4..0x8016A9D4)
        has_end_ = true;
    }
    for (unsigned i = 0; i < kFogEntries; ++i) {
        if (active[i] == 0u)
            continue;
        const FogEntry& e = entries[i];
        ++n;
        end_sum += e.end;
        if (e.on == 1u) {
            ++m;
            lane_sum[0] += static_cast<float>(e.r);
            lane_sum[1] += static_cast<float>(e.g);
            lane_sum[2] += static_cast<float>(e.b);
            void_sum += void_[i] != 0u ? 1.0f : 0.0f;
        }
    }
    if (n != 0u) {
        const float d = static_cast<float>(n + 1u);
        end_ = std::fma(kFogRetain, end_, kFogAdmit * ((end_ + end_sum) / d));
    }
    if (m != 0u) {
        if (first_ready || !has_colour_) {
            // A stage's first ready frame (or its first frame with fog on) starts at the target: no fade from black
            // or from another stage's colour.
            for (int k = 0; k < 3; ++k)
                lane_[k] = lane_sum[k] / static_cast<float>(m);
            has_colour_ = true;
        } else {
            const float d = static_cast<float>(m + 1u);
            for (int k = 0; k < 3; ++k)
                lane_[k] = std::fma(kFogRetain, lane_[k], kFogAdmit * ((lane_[k] + lane_sum[k]) / d));
        }
        // V10a: the void weight, the same rule as the lanes (starting at its target when they do, or on the first run
        // with the flags).
        if (has_void_) {
            if (first_ready || !has_w_) {
                w_ = void_sum / static_cast<float>(m);
                has_w_ = true;
            } else {
                const float d = static_cast<float>(m + 1u);
                w_ = std::fma(kFogRetain, w_, kFogAdmit * ((w_ + void_sum) / d));
            }
        }
    }
}

void FogErratum::set_void_zones(const std::uint8_t* flags) noexcept {
    for (unsigned i = 0; i < kFogEntries; ++i)
        void_[i] = flags != nullptr && flags[i] != 0u ? 1u : 0u;
    has_void_ = flags != nullptr;
    has_w_ = false;  // the next run starts at its target
    w_ = 0.0f;
}

FogPlanes haze_planes(float fog_start, float fog_end, float horizon, float start_share_max) noexcept {
    float share = 0.0f;
    if (fog_start > 0.0f && fog_end > fog_start && std::isfinite(fog_end))
        share = std::min(fog_start / fog_end, start_share_max);
    if (!(horizon > 0.0f) || !std::isfinite(horizon))
        return FogPlanes{fog_start, fog_end};
    return FogPlanes{share * horizon, horizon};
}

namespace {
HazePolicy g_policy;

float clamp_cap(float v) noexcept {
    return std::isfinite(v) ? std::clamp(v, 0.0f, kHazeCapLimit) : kHazeCap;
}
float env_float(const char* name, float fallback) noexcept {
    const char* v = std::getenv(name);
    if (v == nullptr || v[0] == 0)
        return fallback;
    char* end = nullptr;
    const float f = std::strtof(v, &end);
    return end != v && std::isfinite(f) ? f : fallback;
}
}  // namespace

HazePolicy haze_policy() noexcept { return g_policy; }

void set_haze_policy(const HazePolicy& policy) noexcept {
    g_policy.cap = clamp_cap(policy.cap);
    g_policy.black_cap = clamp_cap(policy.black_cap);
    g_policy.black_level = std::isfinite(policy.black_level) ? std::clamp(policy.black_level, 0.0f, 255.0f) : 1.0f;
    g_policy.start_share_max = std::isfinite(policy.start_share_max)
                                   ? std::clamp(policy.start_share_max, 0.0f, kHazeStartShareMax)
                                   : kHazeStartShareMax;
}

HazePolicy haze_policy_from_environment() noexcept {
    HazePolicy p;
    p.cap = env_float("SHADOW_FAR_HAZE_CAP", p.cap);
    p.black_cap = env_float("SHADOW_FAR_HAZE_BLACK_CAP", p.cap);
    p.start_share_max = env_float("SHADOW_FAR_HAZE_START_MAX", p.start_share_max);
    return p;
}

float haze_cap_for(const HazePolicy& policy, float red, float green, float blue) noexcept {
    const bool black = red <= policy.black_level && green <= policy.black_level && blue <= policy.black_level;
    return black ? policy.black_cap : policy.cap;
}

}  // namespace far_world
