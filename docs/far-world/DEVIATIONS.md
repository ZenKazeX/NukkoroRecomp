# Far World: intentional deviations from the original game

Every way in which a run with `--far-world` differs from the original game on purpose, with its reason. With Far World
off none of this applies: the game is the original bit for bit (checked by the existing tape gate, WB_NOTES.md).
Rules (user, 2026-11-28): a deviation is allowed only where it comes directly from the longer entity lifetime and the
larger visible world, or from the randomness isolation the user asked to be investigated; activation ranges,
collision, physics, damage, mission counters, scoring, scripted events and progression stay the original's.

Owner of the entries below: W-B (entities and randomness, branch `rewrite/far-world-entities`). Other work packages add
their own sections.

## Activation: one persistent entity per entry (ACTIVATION.md, 2026-12-01; replaces the W-B entity and randomness rows)

A far-class entry has one real object for a continuous lifetime: built far (inactive), activated at `orig_seen` in
place of the factory's create, deactivated at the original range leave in place of the destructor (ACTIVATION.md
section 2). While active it is the original game's object; gameplay is measured equal to Far World off (ACTIVATION.md
section 5). Allocation history and addresses are not the original's (accepted by the user, 2026-12-01).

| # | Deviation | Reason | Where |
|---|---|---|---|
| A1 | A layout entry of a far class - (a) ART WORK, ART WORK ZONE; (b) ART GADGET, ART GADGET ZONE (not an entry with a link id), STICK, JUMP_BOARD, DASHPANEL, SAVEPOINT - has its object while the camera is within 8x its authored range (until 8.8x + 50) and the original game would not have it: the same real object the original game then plays with, built once by its own constructor from its entry, drawn, and inactive (no task-tree link, slot binding, collider, layout-state write, sound, random draw kept) | Real far objects with one lifetime, no stand-ins or replacements (user's requirements); inactive so that gameplay equals the original | `far_world/entity_range.cpp`, `far_world/far_arena.*`, `gekko/far_life_hook.h` |
| A2 | The inactive object's model is in its layer's object world and holds references on the stage's model resources; it registers its model's UV animations at its construction | Drawing the real object needs its clump in the world; a far UV animation runs | idem |
| A3 | The far arena (guest 0xA0000000, 128 MiB reserved) is mapped with Far World on; an object built far lives there, also while active | Far objects' memory outside the game's 24 MB heap | `far_world/far_arena.cpp` |
| A4 | At `orig_seen` nothing is constructed: the object is activated (task linked, slot bound, its constructor's collider registrations and layout writes made); at the original range leave nothing is destroyed: it is deactivated (colliders removed, update-made members released as its destructor releases them, its own state put back as its constructor left it, slot released, task unlinked). The game heap's allocation history differs from the original's | One lifetime (user, 2026-12-01) | idem |
| A5 | ART GADGET: no fade-in at the activation (the constructor that starts it ran far, without it) and no fade-out alpha before a deactivation (the fade's timing runs, its alpha is not applied) | The object is there all the time; the fade is presentation only (ACTIVATION.md 2, "Deliberate deviations") | idem |
| A6 | Erratum E7: BK_SOLDIER's never-written look-at byte +0x359 is 0 at its construction (the original reads a stale heap byte until its first AI state stores one) | The stale byte depends on the game heap's history, which Far World changes; without it a soldier can aim differently than in the original (rec-west1 from 178 s) | `gekko/game_errata.cpp` (docs/GAME_ERRATA.md E7) |
| B9 | The far-object proxies (`--draw-distance`, `scaffold/rw_driver/far_objects.*`) are never drawn | They are stand-ins, which the user rejected; the real far objects replace them | `LiftedRender::set_draw_distance` |

Retired: B1 (the far range spawned the original object), B2 (one object across several original lives, gameplay from
the far spawn: now the object is active only while the original game would have it), B6 (the ART GADGET fade started at
alpha 1: now A5), B7 (far collision), B8 (the 256 MiB heap), B10 / B11 / B12 (randomness isolation), B13 (sound hold),
and the two-lives design of commit 9b47387 (a far life destroyed at `orig_seen` and rebuilt at the release). The
earlier rows are in the git history of this file.

## W-E: the cut-off edge (WE_NOTES.md)

None. W-E is presentation only: every guest frustum verdict, the guest camera, sector arrays, stamps, sphere caches,
render callbacks and material / light state stay the original's; the host draws, read-only, what the guest's far
plane drops. Checked: the ON state digest is identical with and without W-E on all three tapes (WE_NOTES 5.2).
