#pragma once

// Far World W-B: real far entities (docs/far-world/ARCHITECTURE.md 2.2, WB_NOTES.md).
//
// With Far World on, every eligible layout entry is spawned as the REAL entity - the game's own factory, constructor,
// task, model and animation, one entity per entry - as soon as the camera is within the entry's FAR range, and it
// leaves at the far range plus a margin. The original range test keeps running for each such entity, every frame, in
// the layout manager's pass: the first frame it would have spawned the entry sets `orig_seen`. Until then the
// entity's gameplay couplings are held (enemies: registry registration and id, lock-on / damage registration, the
// search-cylinder test); at `orig_seen` the held registrations are made. The spawn fade-in (enemy alpha +0xEC, the ART
// GADGET holder fade) is not run for an entity spawned by the far range.
//
// Which entries (eligible, class by class, from the evidence in WB_NOTES.md):
//  * props (far range = props_scale x the authored range): ART GADGET, ART GADGET ZONE, ART WORK, ART WORK ZONE,
//    STICK, JUMP_BOARD, DASHPANEL, SPRING, HINTRING, SAVEPOINT - classes whose constructors register nothing with the
//    target list, draw no random number and request no resource (bl-reachability census), and which act only on
//    contact;
//  * enemies (far range = enemies_scale x the authored range): BK_SOLDIER and GUN_SOLDIER entries whose AppearType
//    (misc word 9) is not OFFSETPOS (4) or WARP (5) - appear-gated entries keep their authored range.
// Sound (docs/distance-streaming/sound-fix/README.md): until orig_seen a far entity makes no sound-effect request -
// the original game has no such entity. Its PlaySimple / PlayFlags / Play3D requests are held (se_manager's
// far_request_filter): found by the request's owner word (a gadget object: its slot at +0x28 holds it as the live
// object at +0x0C; an enemy core) or, without one, by the enemy extents of the guest call chain. The same holds for an
// eligible entity alive while the original's out-of-range test would have released it (behind the player).
// Everything else keeps its authored range (local effect volumes, larva nests, containers, vehicles, generators,
// SET_CHARACTOR, ShootingGame, bosses, rings - their target-list registration -, flyers - their appear gate is not
// decoded yet -, all classes not listed above).
//
// Off: install() installs nothing (or, with SHADOW_FAR_WORLD_TRACE, read-only observers that decline every call).

#include "gekko/types.h"

namespace gekko {
class Cpu;
class NativeObjectRange;
class NativeSetManager;
}  // namespace gekko

namespace gekko::far_world {

struct Config {
    float props_scale = 8.0f;     // far range of the props family, in multiples of the authored range
    float enemies_scale = 4.0f;   // far range of the enemy family
    float leave_margin = 0.1f;    // leave at far range * (1 + margin) + 50 (the original's own margin)
};
void set_config(const Config& config) noexcept;
const Config& config() noexcept;

// Installs the entity range (Far World on) or, off, only the read-only trace when SHADOW_FAR_WORLD_TRACE names a
// file. After NativeObjectRange::install and s1_core::install.
// `set`: the native layout manager when the game installed it (its pass reports orig_seen through
// setobj::ExtendedRange); null keeps the pre-pass hooks on 0x800CAC08 / 0x800CAA2C.
void install(Cpu& cpu, NativeObjectRange& range, NativeSetManager* set = nullptr);

struct Stats {
    u64 far_spawns = 0;           // spawns admitted by the far range only
    u64 near_spawns = 0;          // spawns the original range admitted
    u64 orig_seen = 0;            // far lives that reached the original spawn condition
    u64 far_leaves = 0;           // leave tests answered "out" by the far range
    u64 ungrounded_leaves = 0;    // ... of them because the enemy's landscape block was no longer resident
    u64 registry_deferred = 0;    // enemy registry registrations held until orig_seen
    u64 registry_made = 0;        // ... and made at orig_seen
    u64 start_deferred = 0;       // lock-on / damage registrations (0x801A9088) held until orig_seen
    u64 start_made = 0;
    u64 start_left_to_startup = 0;  // rule R3: orig_seen while the start-up was still in state 3 (appear gate):
                                    // only the cylinder hold released, its own 3 -> 4 registers
    u64 start_repeats = 0;          // a second 0x801A9088 for the same far life, not run (R3 guard; must stay 0)
    u64 cylinder_blocked = 0;     // search-cylinder tests answered "outside" before orig_seen
    u64 fades_skipped = 0;        // spawn fade-ins not run (holder fade start, enemy alpha)
    u64 gated_events_before_orig = 0;  // death / group notifications of a far life before orig_seen (must stay 0)
    u64 unregistered_id_lookups = 0;   // registry lookups of the held id (must stay 0)
    u64 sounds_held = 0;               // sound-effect requests of a far life before orig_seen, held (sound fix)
    u64 sounds_held_beyond = 0;        // ... of an eligible life the original would have released (out of range)
};
const Stats& stats() noexcept;

}  // namespace gekko::far_world
