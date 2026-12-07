#pragma once

// Far World entity range: one persistent entity per far-class entry (docs/far-world/ACTIVATION.md; classification:
// ENEMY_SPLIT.md).
//
// A layout entry of a far class (far_class() below) has ONE real object of its class, built by the class's own factory
// and constructor from its own entry when the camera first comes within its far range (the land's own visibility:
// the host horizon and the region gate; props_scale x the authored range without a host view), and kept for one
// continuous lifetime:
//  * INACTIVE while the original game would not have the object: its task joins no part of the task tree (no update,
//    gate or callback runs), its slot is not bound, no collider is registered, no layout state is written, no sound is
//    requested (gekko/far_life_hook.h). It is drawn: its constructor put the model into its layer world, placed from
//    the entry. Built far, it lives in the far arena (far_world/far_arena.h).
//  * ACTIVATED at orig_seen, in the original pass and order, in place of the factory's create: its task is linked, its
//    slot bound, its colliders registered and its constructor's layout writes made - what the original construction
//    makes then. From then on it is the original game's object: updated, gated, collided with.
//  * DEACTIVATED, not destroyed, when the original game would destroy it because every player left its range: its
//    colliders removed, what its update made released, its own state put back as its constructor left it, its slot
//    released and its task unlinked.
// An original object built where the entry had no entity (the stage's start) becomes the entry's entity. An object the
// game destroys for good (broken, removed, a layout reset) is destroyed; the entry may get a new entity far.
//
// Eligible (from the evidence in ENEMY_SPLIT.md, re-checked against the activation rules in ACTIVATION.md):
//  * (a) world content: ART WORK, ART WORK ZONE;
//  * (b) gadgets: ART GADGET, ART GADGET ZONE (not an entry with a link id: its model follows a link switch every
//    update), STICK, JUMP_BOARD, DASHPANEL, SAVEPOINT; the Mad Matrix ELEC gadgets ELEC_BARRIER (only while its link
//    switch is not 1), ELEC_FIREWALL, ELEC_BIGBLOCK, whose far range is the land's (ACTIVATION.md section 10).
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
    float props_scale = 8.0f;     // far range without a host view (legacy renderer), x the authored range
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
// The far range of a class's entity (ACTIVATION.md section 10): None = no entity (the original rule), Authored =
// props_scale x the authored range, Land = the land's own visibility (host horizon + the region gate, rule R3).
enum class FarRangeRule : u8 { None, Authored, Land };
FarRangeRule far_range_rule(std::string_view name) noexcept;

// Holder adoption (design B, docs/far-world/HOLDER_ADOPTION.md): the classes whose model holder is owned by the layout
// entry while the gameplay object keeps the original lifecycle (the original create at orig_seen, the original
// destruction at the range leave). The entry's holder is built early by a scaffold far construction (only its model
// holder is kept) and handed to the original constructor at orig_seen instead of a new one. True for the classes the
// table enables by default (SHADOW_FAR_HOLDER_CLASSES overrides it at run time; SHADOW_FAR_HOLDER=0 turns B off).
bool holder_adoption_class(std::string_view name) noexcept;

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
    // One lifetime (ACTIVATION.md section 2): activations at orig_seen, deactivations at the range leave, originals
    // built without an entity and kept as the entry's entity, active objects the game destroyed for good (of them
    // broken ones), what activations made and deactivations removed.
    u64 activations = 0;
    u64 deactivations = 0;
    u64 adopted = 0;
    u64 destroyed_active = 0;
    u64 broken_destroyed = 0;
    u64 colliders_made = 0;
    u64 colliders_removed = 0;
    u64 writes_made = 0;
    u64 fades_kept_visible = 0;   // fade-out alpha applications not made (the entity stays)
    u64 children_rebuilt = 0;     // SAVEPOINT's constructor child task made again at a deactivation
    u64 children_lost = 0;        // another class's constructor child destroyed with the object (expected 0)
    // The ELEC classes (ACTIVATION.md section 10): inactive entities ended because their link switch became 1 (R2) or
    // their land stopped being shown from the eye region (R3); poses placed again after a deactivation.
    u64 switch_ends = 0;
    u64 region_ends = 0;
    u64 replaced_poses = 0;
    // Tasks a constructor made under a live parent (made parentless in the far run): linked under it at each
    // activation, unlinked at each deactivation (ACTIVATION.md section 10.5).
    u64 orphans_linked = 0;
    u64 orphans_unlinked = 0;
    // TextureChangeMgr ADB tasks a far run made: joined their live (stage-group) parent at once, never an entity's orphan.
    u64 adb_tasks_kept = 0;
    // Particle-emitter marker atomics hidden after far constructions (the first update's render bit; ACTIVATION.md 10.7).
    u64 emitter_markers_hidden = 0;
};
const Stats& stats() noexcept;

}  // namespace gekko::far_world
