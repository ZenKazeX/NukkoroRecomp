#pragma once

// Far World FW-T1: texture-pattern (flip-book) animation of the cached land (docs/far-world/REGION_VIS.md section 4c;
// record distance-streaming-re\r4-02-stage-specific-visibility README E3 / 3.3, 04 section 4.9 and 8).
//
// The original animates land by swapping a material's texture (VERIFIED, decompiles):
//   * the stage's ADB members are byte-swapped and listed by 0x8004FEE0 in the manager 0x80571C00 (a list of
//     {next, ADB*} nodes in load order); an ADB is {+0 period, +4 texture name to replace, +0x24 frame base name,
//     +0x48 key count, +0x4C keys {start frame, frame number}};
//   * when a land layer world loads (RG1 callback 0x80046438 -> 0x8004FBD0), 0x8004FC8C walks the world's materials in
//     order (RpWorldForAllMaterials) and, for each material with a texture, every ADB in list order: when the texture's
//     name equals the ADB's +4 name (strcmp, case-sensitive) and fewer than 31 pairs are listed, the pair is listed;
//   * TTextureChange::Init 0x8004F284 makes one entry per pair whose +4 name is found in the current dictionary, with
//     the frame textures "%s.%d" (base, frame number) per key; Exec 0x8004F3C4 advances the set's clock by 60 dt and
//     ApplyEntry 0x8004F1C4 sets frames[k] when the key index k = FrameAt 0x8004F0FC is >= 0 and differs from the
//     entry's current one (0 after Init: key 0 is not applied before another key has been).
// The world cache's material is a name fixed at load; the guest's own sector draws read the material's texture word
// every draw. FW-T1 draws a cached submesh whose world material is such a pair with the frame the guest's rule
// selects now (the clock is the guest's: see far_world.cpp), so far animated land moves like near land.
//
// Pure functions of the data: no guest memory here (the driver reads the guest's ADB list and clock).

#include <cstdint>
#include <string>
#include <vector>

namespace far_world {

inline constexpr unsigned kPatternPairsPerWorld = 31u;  // 0x8004FC8C: iRam805ef288 < 0x1f

// One ADB as the game holds it after 0x8004FEE0 (native byte order).
struct PatternAdb {
    std::string name;  // +0x04: the texture name a material must carry
    std::string base;  // +0x24: the frame textures' base name
    std::int32_t period = 0;  // +0x00, frames
    std::vector<std::int32_t> starts;  // keys (+0x4C): start frame ...
    std::vector<std::int32_t> frames;  // ... and frame number ("base.N")
};

// 0x8004FC8C over one world: `textures` holds each world material's texture name in material order (empty: the
// material has no texture). Returns, per material, the index into `adbs` of its last listed pair (later entries are
// applied after earlier ones in ApplyEntry's loop), or -1 when it has none; at most kPatternPairsPerWorld pairs over the
// whole world, in the original's order.
std::vector<int> match_world_patterns(const std::vector<std::string>& textures, const std::vector<PatternAdb>& adbs);

// 0x8004F0FC with the original's float operations: the local time t - period x (int)(t / period) (fdivs, fctiwz,
// wrapping mullw, the integer converted back to single), then the number of leading keys whose start <= local, minus 1
// (-1: before the first key). A period of 0: the quotient is infinite (NaN at 0), fctiwz saturates, the product with
// the period 0 is 0, so local = t (no wrap).
std::int32_t pattern_key(const PatternAdb& adb, float clock);

// The frame the entry shows at `clock` (the set's clock or the cutscene clock), for a clock that ran from 0: -1 for "the
// material's own texture" until a key other than key 0 has been applied (the entry's current frame starts at 0, so
// ApplyEntry never applies key 0 first): with fewer than two keys, or while the clock is below key 1's start; from then
// on the key index, and before the first key of a later cycle the last key the previous cycle reached. INFERRED from
// Init / ApplyEntry (the entry's state is not read).
std::int32_t pattern_shown_key(const PatternAdb& adb, float clock);

// "base.N" of key k (the name Init looks up with "%s.%d").
std::string pattern_frame_name(const PatternAdb& adb, std::int32_t key);

}  // namespace far_world
