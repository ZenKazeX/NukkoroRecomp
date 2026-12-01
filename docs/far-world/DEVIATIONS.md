# Far World: intentional deviations from the original game

Every way in which a run with `--far-world` differs from the original game on purpose, with its reason. With Far World
off none of this applies: the game is the original bit for bit (checked by the existing tape gate, WB_NOTES.md).
Rules (user, 2026-11-28): a deviation is allowed only where it comes directly from the longer entity lifetime and the
larger visible world, or from the randomness isolation the user asked to be investigated; activation ranges,
collision, physics, damage, mission counters, scoring, scripted events and progression stay the original's.

Owner of the entries below: W-B (entities and randomness, branch `rewrite/far-world-entities`). Other work packages add
their own sections.

## Activation: inert far lives (ACTIVATION.md, 2026-12-01; replaces the W-B entity and randomness rows)

Since the activation redesign the original game's objects live exactly as without Far World: their spawn, leave,
constructor, destructor, colliders, update, sounds, randomness, persistent writes and heap addresses are the
original's (measured: ACTIVATION.md section 5). What Far World adds is drawn, not played.

| # | Deviation | Reason | Where |
|---|---|---|---|
| A1 | A layout entry of a far class - (a) ART WORK, ART WORK ZONE; (b) ART GADGET, ART GADGET ZONE (not an entry with a link id), STICK, JUMP_BOARD, DASHPANEL, SAVEPOINT - has a far life while the camera is within 8x its authored range (until 8.8x + 50) and the original game does not have its object: a real object of its class, built by its own constructor from its entry, drawn, and inert (no task-tree link, slot binding, collider, layout-state write, sound, random draw kept, or game-heap allocation) | Real far objects, no stand-ins (user's requirement); inert so that gameplay equals the original | `far_world/entity_range.cpp`, `far_world/far_arena.*`, `gekko/far_life_hook.h` |
| A2 | A far life's model is in its layer's object world (presentation lists) and holds references on the stage's model resources while it exists; both are undone when it ends, and every far life ends before a layout reset or Scene teardown | Drawing the real object needs its clump in the world | idem |
| A3 | The far arena (guest 0xA0000000, 128 MiB reserved) is mapped with Far World on | Far lives' memory outside the game's heap | `far_world/far_arena.cpp` |
| B9 | The far-object proxies (`--draw-distance`, `scaffold/rw_driver/far_objects.*`) are never drawn | They are stand-ins, which the user rejected; the real far objects replace them | `LiftedRender::set_draw_distance` |

Retired by the activation redesign: B1 (the far range spawned the ORIGINAL object: now a far life, A1), B2 (one object
across several original lives: the original object lives and leaves by the original rule), B6 (the ART GADGET fade
started at alpha 1: the original fades in as in the original; a far life has no fade), B7 (far collision: a far life
has none), B8 (the 256 MiB heap: far lives live in the far arena), B10 / B11 / B12 (randomness isolation and the
resulting phase difference: a far life keeps no draw and creates no effect), B13 (sound hold: a far life registers no
emitter and is never kept past the original's release). The earlier rows are in the git history of this file.

## W-E: the cut-off edge (WE_NOTES.md)

None. W-E is presentation only: every guest frustum verdict, the guest camera, sector arrays, stamps, sphere caches,
render callbacks and material / light state stay the original's; the host draws, read-only, what the guest's far
plane drops. Checked: the ON state digest is identical with and without W-E on all three tapes (WE_NOTES 5.2).
