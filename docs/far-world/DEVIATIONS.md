# Far World: intentional deviations from the original game

Every way in which a run with `--far-world` differs from the original game on purpose, with its reason. With Far World
off none of this applies: the game is the original bit for bit (checked by the existing tape gate, WB_NOTES.md).
Rules (user, 2026-11-28): a deviation is allowed only where it comes directly from the longer entity lifetime and the
larger visible world, or from the randomness isolation the user asked to be investigated; activation ranges,
collision, physics, damage, mission counters, scoring, scripted events and progression stay the original's.

Owner of the entries below: W-B (entities and randomness, branch `rewrite/far-world-entities`). Other work packages add
their own sections.

## W-B: entities (as changed by the enemy split, ENEMY_SPLIT.md, 2026-11-30)

The enemy split (user, 2026-11-30): world residency loads far; enemies and everything coupled to them spawn and
activate exactly as in the original game. Enemies therefore have NO deviation of their own any more: B3, B4, B5 and
B7a are retired (kept below, struck, for the history), and B1, B2, B6, B11 and B13 apply to the far classes only.

| # | Deviation | Reason | Where |
|---|---|---|---|
| B1 | Layout entries of the far classes - (a) ART WORK, ART WORK ZONE; (b) ART GADGET, ART GADGET ZONE, STICK, JUMP_BOARD, DASHPANEL, SAVEPOINT - are spawned as the real object when the camera is within the far range (8x the authored range) instead of 1x. Every other class keeps its authored range, enemies and the objects coupled to them above all (ENEMY_SPLIT.md category (c)); SPRING and HINTRING, extended until step 11, are back at their authored range (target-list entries at construction: not proven neutral) | The feature itself: real far objects, no stand-ins (user's requirement); enemies keep the original spawn (user, 2026-11-30) | `far_world/entity_range.cpp` `spawn_test`, `kClasses` |
| B2 | Such an object leaves at far range x 1.1 + 50 instead of range + 50; one object lives across what were several original lives (spawn, leave, respawn) | One persistent object per entry, no pop-out at the original range. Not for enemies: their leave is the original test (the step-11 leak, ENEMY_SPLIT.md "Root cause") | `leave_test` |
| ~~B3~~ | Retired by the enemy split: a far enemy's AI ran before `orig_seen` (Tier B) | Enemies have no far life | - |
| ~~B4~~ | Retired: registry id, lock-on / damage registration and search cylinder held until `orig_seen` | Enemies have no far life; the hooks are removed | - |
| ~~B5~~ | Retired: the held lock-on registration made in the layout pass of `orig_seen` | idem | - |
| B6 | No spawn fade-in for an object spawned by the far range: the ART GADGET holder fade (0x80160004) runs but starts at alpha 1 (finished on its next tick). (The enemy alpha +0xEC part is retired: enemies fade in as in the original) | "No objects fading in" (user's requirement); the fade is presentation only (alpha is read only by display code, RE 02 5.6) | holder fade hook |
| B7 | Far objects have their collision in the world earlier and farther (a far shot can touch them, an ART GADGET can be broken there) | The real object has its real collision; the user's split keeps collision far | - |
| ~~B7a~~ | Retired: far enemies only on resident ground | Enemies have no far life | - |
| B8 | The game's heap is 256 MiB (the mods' size) instead of 24 MiB | Far objects live longer and more of them are alive; the console heap ran out at 8x range (DRAW_DISTANCE.md) | `shadow_main.cpp` |
| B9 | The far-object proxies (`--draw-distance`, `scaffold/rw_driver/far_objects.*`) are never drawn | They are stand-ins, which the user rejected; the real far objects replace them | `LiftedRender::set_draw_distance` |

## W-B: randomness isolation

| # | Deviation | Reason | Where |
|---|---|---|---|
| B10 | The effect system's per-particle draws (0x80028754) of effects owned by a far-class object the original does not have now (before `orig_seen`, past the original's release, or after its life ended) take their numbers from a keyed counter-based stream, not the global MT19937. Owner: the effect base constructor 0x80426F8C inside the object's spawn or its update (Gadget exec 0x8015AD28), or the parent effect; the drawing effect: the six per-effect updates. Since 2026-12-01 (owner rule) the damage shake and RainEffect draw from the global generator again, as do the effects of the original's own content | The original makes no such draw; any other draw is the original's and must come from the global generator (ENEMY_SPLIT.md 7) | `classify`, `on_effect_ctor` in `entity_range.cpp`; `far_world/rng_isolation.cpp` |
| B11 | A draw made inside the spawn of a FAR life (its constructor, under 0x800CA8D8) takes its number from the stream keyed by (stage, entry, life). Narrowed by the enemy split: draws of enemies and of every object the original range spawned, and every enemy start-up / AI update draw, come from the global generator exactly as in the original | Far content must not shift the global sequence; enemies are the original's | `classify` in `entity_range.cpp` |
| B12 | Consequently the global generator's sequence equals the original's until the first far-class object with particle effects is spawned or released by the original (measured: Westopolis pass 68, Final Haunt pass 98; before the owner rule pass 1). From then on the original's fresh effect and Far World's older one draw in different numbers per frame (phase), and enemy choices and ring scatter differ. Repeated runs with the same configuration and inputs stay identical | The far object's effects exist before the original's; exact equality needs render-only residency (ENEMY_SPLIT.md 7) | - |
| B13 | A far life makes no sound-effect request before `orig_seen`, and no far-class object makes one while the original's out-of-range test would have released it (no player within 100 x range + 50): its PlaySimple / PlayFlags / Play3D requests (its looping emitters' per-frame flush 0x801D4650, its motion-event sounds) are held, result 0. Simpler since the enemy split: a far life is always a gadget object bound to its slot (or one whose spawn is in progress), and enemies, whose leave is the original's, are never kept past the original's release; the enemy-core and enemy-extent attribution is gone | The original has no such object, so no such request. Without the hold the far props' looping emitters outnumbered the 32 channels and stole them every frame: Sky Troops had no sound effects; the props kept alive behind the player later filled all 32 channels with priority-2 loops (ds-fix-sound, parts 1 and 2) | `sound_held` / `beyond_original` in `entity_range.cpp`, `se_manager::far_request_filter`; `docs/distance-streaming/sound-fix/README.md` |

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
