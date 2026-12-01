#pragma once

// Far World entity range: inert far lives (docs/far-world/ACTIVATION.md; classification: ENEMY_SPLIT.md).
//
// The original game decides every original object's life alone - the original range, pass, order, constructor and
// destructor; Far World changes none of it. Beside it, a layout entry of a far class (far_class() below) has a FAR
// LIFE whenever the camera is within its far range (props_scale x the authored range) and the original game does not
// have the entry's object: the REAL object, built by the class's own factory and constructor from its own entry, but
//  * in the far arena, a guest-addressable region outside the game's heap (far_world/far_arena.h), so every original
//    allocation keeps its address and its stale bytes;
//  * inert: its task joins no part of the task tree (no update, no gate, no callback is ever run), its slot is not
//    bound, no collider is registered, no layout state (entry flags, misc, aux, switches, kills) is written, no sound is
//    requested; the registers, the random generator and the task counter are as before (gekko/far_life_hook.h).
// It is drawn: its constructor puts the model into its layer world and places it from the entry.
//
// It ends at orig_seen (the original TrySpawn admits the entry: the far life is destroyed right before the factory
// builds the original object, which then lives exactly as without Far World), when the camera leaves the far range
// plus the margin, or when the layout is reset. When the original object releases its slot (orig_out), the far life is
// built again in that moment.
//
// Eligible (from the evidence in ENEMY_SPLIT.md, re-checked against the activation rules in ACTIVATION.md):
//  * (a) world content: ART WORK, ART WORK ZONE;
//  * (b) gadgets: ART GADGET, ART GADGET ZONE (not an entry with a link id: its model follows a link switch every
//    update), STICK, JUMP_BOARD, DASHPANEL, SAVEPOINT.
// Never: (c) enemies and every class coupled to them, (d) local effect volumes, every class not re-checked.
//
// Off: install() installs nothing.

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
    float leave_margin = 0.1f;    // a far life ends beyond far range * (1 + margin) + 50
};
void set_config(const Config& config) noexcept;
const Config& config() noexcept;

// The class categories of ENEMY_SPLIT.md, by the factory row's name (the layout factory table 0x8052C1A0).
enum class Category : u8 {
    Original = 0,   // not re-checked: the original rule only (also every name not listed)
    World,          // (a) world content: far lives
    Gadget,         // (b) gadgets with an entry-only constructor: far lives
    EnemyCoupled,   // (c) enemies and the objects coupled to them: the original rule, never far
    LocalVolume,    // (d) local effect / trigger volumes: the original rule
};
Category class_category(std::string_view name) noexcept;
// True for the classes that get far lives: World and Gadget.
bool far_class(std::string_view name) noexcept;

// Installs the far lives (Far World on). `set` is the native layout manager (its pass is the seam: far lives begin
// and end around it, orig_seen comes from the range owner's admitted spawns); without it nothing is installed.
// After NativeObjectRange::install, s1_core::install and NativeSetManager::install.
void install(Cpu& cpu, NativeObjectRange& range, NativeSetManager* set = nullptr);

struct Stats {
    u64 far_spawns = 0;           // far lives begun
    u64 rebuilt_at_release = 0;   // ... of them in the moment the original object released its slot
    u64 orig_seen = 0;            // far lives ended because the original admitted the entry's spawn
    u64 far_leaves = 0;           // ... because the camera left the far range
    u64 reset_ends = 0;           // ... because the layout was reset or the Scene layer torn down
    u64 refused = 0;              // constructors that removed themselves (data error): no far life on this layout
    u64 switch_driven_kept = 0;   // ART GADGET entries with a link id, kept at the original rule
    u64 left_at_load = 0;         // far lives still there when the next layout loaded (expected 0)
    // What the inert rules held back, and what a far life's code reached that it should not (expected 0).
    u64 colliders_held = 0;       // CharaColli registrations not made
    u64 orphan_tasks = 0;         // tasks made under a live parent, made parentless
    u64 uv_registrations_held = 0;  // UV-animation registrations not made
    u64 far_frames_synced = 0;    // far models' frames synced inside the far life (never on the game's sync)
    u64 far_effects = 0;
    u64 far_random_draws = 0;
    u64 random_restored = 0;      // far-life runs after which the random generator was put back
    u64 task_count_restored = 0;  // far-life runs after which the task counter was put back (every one that made a task)
};
const Stats& stats() noexcept;

}  // namespace gekko::far_world
