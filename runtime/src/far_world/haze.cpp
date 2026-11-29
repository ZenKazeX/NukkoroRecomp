// Far World fog: erratum E5's fog evaluation and the haze planes (contract: include/far_world/haze.h).

#include "far_world/haze.h"

#include <algorithm>
#include <cmath>

namespace far_world {

void FogErratum::step(const FogEntry* entries, const std::uint8_t* active, bool first_ready) noexcept {
    ++steps_;
    // Sums seeded with the current values, in entry order, as TFogSet's (0x8016A9D8..0x8016AA4C), in float.
    float end_sum = 0.0f;
    float lane_sum[3] = {0.0f, 0.0f, 0.0f};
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
    }
}

FogPlanes haze_planes(float fog_start, float fog_end, float horizon) noexcept {
    float share = 0.0f;
    if (fog_start > 0.0f && fog_end > fog_start && std::isfinite(fog_end))
        share = std::min(fog_start / fog_end, kHazeStartShareMax);
    if (!(horizon > 0.0f) || !std::isfinite(horizon))
        return FogPlanes{fog_start, fog_end};
    return FogPlanes{share * horizon, horizon};
}

}  // namespace far_world
