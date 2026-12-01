// Far World FW-T1: texture-pattern animation of the cached land (contract: patterns.h).

#include "far_world/patterns.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace far_world {

namespace {

// fctiwz (landdisp/guest_port.h): round toward zero; NaN and below range 0x80000000, above range 0x7FFFFFFF.
std::int32_t fctiwz(double v) {
    if (std::isnan(v))
        return std::numeric_limits<std::int32_t>::min();
    if (v >= 2147483648.0)
        return std::numeric_limits<std::int32_t>::max();
    if (v <= -2147483649.0)
        return std::numeric_limits<std::int32_t>::min();
    return static_cast<std::int32_t>(std::trunc(v));
}
// The originals' int -> float conversion: the exact integer rounded once to single.
float int_to_float(std::int32_t v) { return static_cast<float>(static_cast<double>(v)); }

}  // namespace

std::vector<int> match_world_patterns(const std::vector<std::string>& textures, const std::vector<PatternAdb>& adbs) {
    std::vector<int> out(textures.size(), -1);
    unsigned pairs = 0;
    for (std::size_t m = 0; m < textures.size(); ++m) {
        if (textures[m].empty())
            continue;  // 0x8004FC8C: a material without a texture lists nothing
        for (std::size_t a = 0; a < adbs.size(); ++a) {
            if (textures[m] != adbs[a].name || pairs >= kPatternPairsPerWorld)
                continue;
            ++pairs;
            out[m] = static_cast<int>(a);
        }
    }
    return out;
}

std::int32_t pattern_key(const PatternAdb& adb, float clock) {
    // landdisp::flipbook_local_time / flipbook_key (land_material.h), the same operations.
    const float period = int_to_float(adb.period);
    const std::int32_t whole = fctiwz(static_cast<double>(clock / period));
    const float local =
        clock - int_to_float(static_cast<std::int32_t>(static_cast<std::uint32_t>(adb.period) * static_cast<std::uint32_t>(whole)));
    std::int32_t k = 0;
    const std::size_t count = std::min(adb.starts.size(), adb.frames.size());
    for (; k < static_cast<std::int32_t>(count); ++k)
        if (local < int_to_float(adb.starts[static_cast<std::size_t>(k)]))
            break;
    return k - 1;
}

std::int32_t pattern_shown_key(const PatternAdb& adb, float clock) {
    const auto count = static_cast<std::int32_t>(std::min(adb.starts.size(), adb.frames.size()));
    // Key 1 never reached: nothing applied yet (key 0 equals the entry's initial current frame).
    if (count < 2 || !(clock >= int_to_float(adb.starts[1])))
        return -1;
    const std::int32_t k = pattern_key(adb, clock);
    if (k >= 0)
        return k;
    // Before the first key of a later cycle: the last key whose start the previous cycle's local time reached.
    std::int32_t last = -1;
    for (std::int32_t i = 0; i < count; ++i)
        if (adb.period <= 0 || int_to_float(adb.starts[static_cast<std::size_t>(i)]) < int_to_float(adb.period))
            last = i;
    return last;
}

std::string pattern_frame_name(const PatternAdb& adb, std::int32_t key) {
    if (key < 0 || static_cast<std::size_t>(key) >= adb.frames.size())
        return {};
    return adb.base + "." + std::to_string(adb.frames[static_cast<std::size_t>(key)]);
}

}  // namespace far_world
