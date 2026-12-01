#pragma once

// Far World entity range: world residency vs gameplay activation (docs/far-world/ENEMY_SPLIT.md, ARCHITECTURE.md 2.2,
// WB_NOTES.md).
//
// The split (user, 2026-11-30): what loads and renders far is the WORLD - stage geometry and collision (world_cache /
// world_collision / landstream, which never ask this module anything) and the non-enemy layout objects proven safe to
// live far. Enemies and everything that spawns, carries or triggers them keep the ORIGINAL game's spawn and activation:
// the original range, the original pass, the original order, no far life at all.
//
// With Far World on, a layout entry of an eligible class (far_class() below) is spawned as the REAL object - the game's
// own factory, constructor, task, model and collision, one object per entry - as soon as the camera is within its FAR
// range (props_scale x the authored range), and it leaves at the far range plus a margin. The original range test keeps
// running for each such object, every frame, in the layout manager's pass: the first frame it would have spawned the
// entry sets `orig_seen`. Until then its sound-effect requests are held (the original has no such object), its spawn
// fade-in starts at full alpha, and any random draw of its constructor comes from its own keyed stream. Its requests are
// held as well whenever the original's out-of-range test would have released it (alive behind the player: no player
// within 100 x range + 50; docs/distance-streaming/sound-fix/README.md, part 2).
//
// Eligible (from the evidence in ENEMY_SPLIT.md; every other class keeps its authored range, as in the original):
//  * (a) world content, render and collision only: ART WORK, ART WORK ZONE;
//  * (b) gadgets whose far life is gameplay-neutral: ART GADGET, ART GADGET ZONE, STICK, JUMP_BOARD, DASHPANEL,
//    SAVEPOINT - no target-list registration, no random draw and no resource request at construction, act only on
//    contact or when hit.
// Never extended: (c) enemies and every class coupled to them (enemy cores, BK_LARVA nests, SET GENERATOR, bosses,
// turrets and gunships, vehicles, alarm cameras, combat triggers ...), (d) local effect volumes (PARTICLE, sound and
// light volumes, collision triggers), and every class not proven neutral (SPRING and HINTRING register target-list
// entries at construction; RING, containers, ...).
//
// Off: install() installs nothing (or, with SHADOW_FAR_WORLD_TRACE, read-only observers that decline every call).

#include <string_view>

#include "gekko/types.h"

namespace gekko {
class Cpu;
class NativeObjectRange;
class NativeSetManager;
}  // namespace gekko

namespace gekko::far_world {

struct Config {
    float props_scale = 8.0f;     // far range of the eligible classes, in multiples of the authored range
    float leave_margin = 0.1f;    // leave at far range * (1 + margin) + 50 (the original's own margin)
};
void set_config(const Config& config) noexcept;
const Config& config() noexcept;

// The class categories of ENEMY_SPLIT.md, by the factory row's name (the layout factory table 0x8052C1A0).
enum class Category : u8 {
    Original = 0,   // not proven neutral: the authored range (also every name not listed)
    World,          // (a) render / collision only: loads far
    Gadget,         // (b) non-enemy gadget, gameplay-neutral far: loads far
    EnemyCoupled,   // (c) enemies and the objects coupled to them: the original rule, never far
    LocalVolume,    // (d) local effect / trigger volumes: their authored range
};
Category class_category(std::string_view name) noexcept;
// True for the classes Far World spawns at the far range: World and Gadget.
bool far_class(std::string_view name) noexcept;

// Installs the entity range (Far World on) or, off, only the read-only trace when SHADOW_FAR_WORLD_TRACE names a
// file. After NativeObjectRange::install and s1_core::install.
// `set`: the native layout manager when the game installed it (its pass reports orig_seen through
// setobj::ExtendedRange); null keeps the pre-pass hooks on 0x800CAC08 / 0x800CAA2C.
void install(Cpu& cpu, NativeObjectRange& range, NativeSetManager* set = nullptr);

struct Stats {
    u64 far_spawns = 0;           // spawns admitted by the far range only
    u64 near_spawns = 0;          // spawns the original range admitted (every enemy spawn is one)
    u64 orig_seen = 0;            // far lives that reached the original spawn condition
    u64 far_leaves = 0;           // leave tests answered "out" by the far range
    u64 fades_skipped = 0;        // spawn fade-ins started at full alpha (far ART GADGET holders)
    u64 sounds_held = 0;          // sound-effect requests of a far life before orig_seen, held (sound fix, B13)
    u64 sounds_held_beyond = 0;   // ... of a far-class life the original would have released (out of range)
    // The randomness owner rule (B10): effects made for a far-class object, their draws taken out of the global
    // generator while the original does not have the object, and effect draws made outside any effect update.
    u64 effects_owned = 0;
    u64 effect_draws_far = 0;
    u64 effect_draws_outside_update = 0;
};
const Stats& stats() noexcept;

}  // namespace gekko::far_world
