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
| A6 | (No longer a Far World deviation.) Erratum E7, BK_SOLDIER's never-written look-at byte +0x359 initialised, is on in both modes since the user's decision of 2026-12-01, like E1 / E2 | The original's result depends on stale heap contents that the jet count alone changes; see docs/GAME_ERRATA.md E7 | `gekko/game_errata.cpp` |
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

## Region visibility (REGION_VIS.md, 2026-12-01)

None for the guest: the region rule only withholds host draws of the world cache (read-only use of the guest's mask
and BlockChange overrides). It removes a deviation of step 14 instead: the cache drew land the original never shows
from the player's region (Mad Matrix's hub tower inside the corridor arena, r3-01). Host-side only, listed for
completeness:

| # | Difference to step 14's drawing | Reason | Where |
|---|---|---|---|
| R1 | A cached block outside the current mask no longer draws its triangles that lie in the region of an exclusive block (no box of one meets a box of the other) while that block is in the eye's mask (current mask without backdrop-only blocks) | The BDT boxes are an exclusion map for co-located areas (r3-01 section 6); V1 / V2 | `far_world/region_vis.*`, `scaffold/rw_driver/far_world.cpp` |
| R2 | A block BlockChange forces out of the mask is not drawn by the host either | V3: the force-out is part of the mask the original draws by | `far_world_hook::mask_overrides`, `far_world.cpp` |
| R3 | Without the landstream owner (`SHADOW_NATIVE_LANDSTREAM=0`), R2 follows BlockChange one frame ahead at the first and last frame of a contact | The overrides are read at draw time, before the next build consumes them | `far_world_read_guest` |
| R4 | A block whose structure holds the eye region's scene and reaches into it (V5, co-located areas: Mad Matrix's hub 55-59 around its corridors, Air Fleet's carrier 1, Cryptic Castle 41 / 44 / 6, The Doom 26, Lost Impact 29) is not drawn at all while that region is an eye region | User decision 2026-12-01: the hub does not exist from the corridors; the original shows only the corridor there | `far_world/region_vis.*` `colocated`, `far_world.cpp` |
| R5 | Glare that stands in no region box, and every layer of a block that is nothing but glare, is drawn by the host only while its block is in the current mask (V6, region light) | The original only ever composes a glare (bloom) source for the current region; bloom does not fall off with distance | `region_vis.h` `placeless`, `world_cache.cpp`, `far_world.cpp` |
| R6 | A triangle of a cached block outside the current mask is not drawn while the mask point (TBlockManage +0x3C, else player 0) is nearer to its centroid than d_own, its distance to the block's own BDT boxes; triangles clustered with it at load may go with it (within 2.28 x their d_own, measured) | V7, never nearer than the original: the original shows a block's triangle only from inside the block's own boxes, so never from nearer than d_own (Mad Matrix's red tower entrance panel, block 90, r4-01 D1). Removes only host draws the original never makes from that point | `far_world/region_vis.*` `own_distance` / `near_hides`, `world_cache.cpp` `merge_world`, `far_world.cpp`, `far_world_hook::mask_point` |
| R7 | A cached block whose geometry belongs to a space separated from the eye's (V8b, REGION_VIS.md 4f: spaces = components of the walkable BDT boxes, separated when a warp-hole pair has its holes in two of them; Mad Matrix's hub and red tower interior, Black Comet's three areas) is not drawn at all while the mask point is in that other space; the tube's portal box 95 belongs to neither and stays drawn from both | User decision 2026-12-02 (V8b): areas reached only through a warp pair are separate spaces, never drawn from each other; the original never has the two in one mask (their boxes never meet) | `far_world/spaces.*`, `world_cache.cpp` (Spaces job, own_used), `far_world.cpp` |
| R8 | A passage block (V8c, REGION_VIS.md 4g: every region box free of active collision, no whole-stage box; Mad Matrix's circuit tube 94-96 and corridor start 60) is drawn by the host only while it is in the current mask | User decision 2026-12-02: what the original's mask sequence never shows from where the player is stays out of sight (the tube spiral at the red tower goal); the original shows a passage's land only from its own boxes | `far_world/spaces.*` (passage), `far_world.cpp` |

## Effects of cached land (REGION_VIS.md 4c-4e, 2026-12-01)

FW-T1 and FW-T2 remove deviations of the cache from the guest's own land drawing (frozen texture patterns, a missing
second texture). Host-side only; nothing reaches guest memory.

| # | Difference to the original | Reason | Where |
|---|---|---|---|
| E1 | A cached block's texture patterns show the frame of the oldest live land set's clock (with erratum E3 on, the clock every live land set has); a block the guest never loaded has no clock of its own | The block is drawn without its own TTextureChange; with E3 this is exactly the frame the guest shows on its own blocks with the same pattern | `far_world.cpp` far_world_pattern_texture, `far_world/patterns.*` |
| E2 | In a black-void zone (V10a), unfogged additive cache layers beyond the guest far plane are scaled by 1 - w instead of being cut at the far plane; while w eases between zones (at the original's own fog easing rate) the cut is a fade | The original's far clip is hard; a fade continuous in w avoids a pop when the eye changes zones (r4-02 7.4 "No pop-in") | `far_world.cpp` far_world_draw_layer, `shaders/mesh.hlsl` fogged |
| E3 | V10a's classifier bounds the far-plane share at 25 % (r4-02 7.2: 20 %) | r4-02 measured Mad Matrix without block 68 (19.7 %); with it 20.6 %; no other zone is decided by this bound (REGION_VIS.md 4e) | `far_world/void_zones.h` kVoidHiddenMax |

## Far classes: the ELEC gadgets and the land's far range (ACTIVATION.md section 10, branch `rewrite/ds-far-classes`)

| # | Deviation | Reason | Where |
|---|---|---|---|
| A7 | ELEC_BARRIER (while its link switch is not 1), ELEC_FIREWALL and ELEC_BIGBLOCK are far classes with the A1-A4 lifetime. Their far range is the land's (R3): every entry of the stage within the host horizon whose land is shown from the current eye region has its (inactive) object, instead of 8x its authored range | The circuit door / firewall / block popped in at 100x range into a land view that reaches the horizon; one real persistent object, no stand-in, no fade (user's Far World rules) | `far_world/entity_range.cpp` (`kClassLives`, `within_far_range`) |
| A8 | An inactive ELEC_BARRIER ends when its link switch becomes 1, at the next layout pass; no entity is built while the switch is 1 or before the switch table exists | The original never shows a barrier whose switch is 1 (its constructor ends it at once; its update opens and removes it) | `switch_closed` |
| A9 | An inactive Land-class entity ends when the land around it stops being shown from the eye region (BlockChange force-out V3, co-located area V5) and is built again when it is shown | The object follows its land (no object without its land, no object inside a co-located area the original never shows from here) | `far_world_hook::point_land_shown`, `RwDriver::far_world_point_land_shown` |
| A10 | ELEC_FIREWALL / ELEC_BIGBLOCK: after a deactivation the model is placed again (pose and collider offsets) from the state put back, by the class's own placement functions in a far run; the FIREWALL's material colour (0x801F6EEC) is not re-made | The constructor's pose is what the original shows at its next spawn; the colour is the shared material the next update writes | `ClassLife::place` |
| A11 | Inactive ELEC entities do not run their holder's tick (0x80163394, called only from their updates): a holder motion of an inactive barrier / firewall / block stands still until `orig_seen`. Whether the circuit texture-pattern (ADB) frames also stand still depends on whether the ADB swap is per holder or per shared texture (TextureChangeMgr 0x80013BC4 holds the gadgets' ADBs too, so INFERRED: it keeps running; not measured) | Running the tick far would be far simulation of presentation state | - |
| A12 | An ELEC_BARRIER's circuit pattern runs from its construction at the stage start, so its phase at any frame differs from the original's (which starts at `orig_seen`) | One lifetime: the entity is built once (INFERRED presentation only; checkpoints equal) | - |
| A13 | ELEC_BOMB is a far class with the land's range (A7); its aux record is allocated in the far arena (made at the far construction, set on the entry at the activation) | Every bomb visible with the land (user, 2026-12-02); the aux write happens at `orig_seen` as in the original | `kClassLives` |
| A14 | A task a far construction makes under a live parent (ELEC_BOMB's mission marker, 6 ELEC tasks) is linked under that parent at the activation and unlinked at the deactivation, instead of staying parentless | Without it the task never ran after the activation (no marker) | `link_task` / `unlink_task` |
| A15 | Every far class has the land's range (A7): BREAK_BLAST becomes a far class; ART GADGET (ZONE), ART WORK (ZONE), STICK, SAVEPOINT, DASHPANEL and JUMP_BOARD move from 8x the authored range to the land's (link-held ART GADGET entries keep the original rule) | A finite multiple of the authored range popped in under a land drawn to the horizon (Westopolis roadblocks, user 2026-12-03); activation and deactivation stay at the original ranges | `kClassLives` |
| A16 | MOVE_FOOTING / FootingRoll / PLANE RAIL: a moved platform is destroyed at the range leave and built afresh far at its entry pose (only the unmoved state is intact: the pose lives in a char-info block outside the object bytes) | No pop-in; the respawn look is the original's; one lifetime would need the block put back (r10 M1) | kClassLives |
| A17 | Particle-emitter marker atomics of a far-built model are hidden at the far construction (the render bit the first update sets, 0x80167D28), not at the activation | The original never shows them (built and updated at orig_seen) | hide_emitter_markers |
