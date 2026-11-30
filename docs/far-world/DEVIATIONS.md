# Far World: intentional deviations from the original game

Every way in which a run with `--far-world` differs from the original game on purpose, with its reason. With Far World
off none of this applies: the game is the original bit for bit (checked by the existing tape gate, WB_NOTES.md).
Rules (user, 2026-11-28): a deviation is allowed only where it comes directly from the longer entity lifetime and the
larger visible world, or from the randomness isolation the user asked to be investigated; activation ranges,
collision, physics, damage, mission counters, scoring, scripted events and progression stay the original's.

Owner of the entries below: W-B (entities and randomness, branch `rewrite/far-world-entities`). Other work packages add
their own sections.

## W-B: entities

| # | Deviation | Reason | Where |
|---|---|---|---|
| B1 | Eligible layout entries (props: ART GADGET, ART GADGET ZONE, ART WORK, ART WORK ZONE, STICK, JUMP_BOARD, DASHPANEL, SPRING, HINTRING, SAVEPOINT; enemies: BK_SOLDIER and GUN_SOLDIER not appear-gated) are spawned as the real entity when the camera is within the far range (props 8x, enemies 4x the authored range) instead of 1x | The feature itself: real far objects and enemies, no stand-ins (user's requirement) | `far_world/entity_range.cpp` `spawn_test` |
| B2 | Such an entity leaves at far range x 1.1 + 50 instead of range + 50; one entity lives across what were several original lives (spawn, leave, respawn) | One persistent entity per entry, no pop-out at the original range | `leave_test` |
| B3 | Before `orig_seen`, a far enemy's AI runs (idle, patrol in its authored move area, motion) - Tier B, the user's choice - so its position and animation phase when the original would have spawned it differ from the original's freshly spawned state | "own animations, patrols and movement", one persistent entity (user, 2026-11-28) | AI start-up runs; only the couplings in B4 are held |
| B4 | Before `orig_seen` a far enemy is not in the enemy registry (its id is the held value 0xFFFFFFFF), has no lock-on target and no damage callbacks (0x801A9088 not run), and its search cylinder answers "outside"; at `orig_seen` the registry registration and 0x801A9088 are made (registry ids are therefore allocated in orig_seen order, not construction order) | The gameplay of a far entity must start exactly when the original would have spawned it: no detection, attack, lock-on, damage, death or mission-counter change outside the authored conditions | `on_registry_add`, `on_enemy_start`, cylinder hook, `activate` |
| B5 | An enemy whose lock-on / damage registration was held until `orig_seen` gets it in the layout pass of the orig_seen frame; in the original it comes at AI start-up state 3 -> 4, at least 3 frames after its spawn | The AI of the far enemy started long before; its start-up cannot be rerun | `activate` |
| B6 | No spawn fade-in for an entity spawned by the far range: the ART GADGET holder fade (0x80160004) runs but starts at alpha 1 (finished on its next tick) and the enemy alpha (+0xEC) starts at 1 | "No objects fading in" (user's requirement); the fade is presentation only (alpha is read only by display code, RE 02 5.6) | holder fade hook, `on_set_exec` |
| B7 | Far props have their collision in the world earlier and farther (a far shot or a far enemy can touch them) | The real entity has its real collision | - |
| B7a | A far enemy is spawned only where every landscape block at its position is resident, and leaves when one is unloaded while it is outside the original range + 50 | Without its ground it falls and dies before the original would have spawned it (seen on Final Haunt: 5 deaths, mission counters); extended landscape collision is W-A's | `grounded()` |
| B8 | The game's heap is 256 MiB (the mods' size) instead of 24 MiB | Far entities live longer and more of them are alive; the console heap ran out at 8x range (DRAW_DISTANCE.md) | `shadow_main.cpp` |
| B9 | The far-object proxies (`--draw-distance`, `scaffold/rw_driver/far_objects.*`) are never drawn | They are stand-ins, which the user rejected; the real far entities replace them | `LiftedRender::set_draw_distance` |

## W-B: randomness isolation

| # | Deviation | Reason | Where |
|---|---|---|---|
| B10 | The effect system's per-particle draws (0x80028754), the enemy display damage shake (0x801A11CC / 0x801A11E4) and RainEffect (0x800D5478 / 0x800D54AC / 0x800D54D8) take their numbers from keyed counter-based streams, not the global MT19937 | Presentation draws from far content would otherwise shift every later gameplay draw (RE 02 finding); the user asked for far entities not to alter gameplay-critical random sequences | `far_world/rng_isolation.cpp` |
| B11 | Every draw made inside a layout spawn (any class's constructor) or inside an enemy's start-up / AI update takes its number from the stream keyed by (stage, entry, life, phase FAR/NEAR); the NEAR counter starts at 0 at `orig_seen` | Entity randomness depends only on the entity itself, so the number and order of other live entities - which Far World changes - cannot change it, and the global generator keeps only player and system draws (fardist\PLAN.md design) | `classify` in `entity_range.cpp` |
| B12 | Consequently the global generator's sequence differs from the original's from the first isolated draw on, and the random choices of every entity differ from the original's (the same distribution, other values) | Unavoidable with any isolation: the original interleaves all draws in one stream. Repeated runs with the same configuration and inputs stay identical (determinism check, WB_NOTES) | - |
| B13 | A far life makes no sound-effect request before `orig_seen`, and no eligible entity makes one while the original's out-of-range test would have released it (no player within 100 x range + 50): its PlaySimple / PlayFlags / Play3D requests (its looping emitters' per-frame flush 0x801D4650, its motion-event sounds) are held, result 0 | The original has no such entity, so no such request. Without the hold the far props' looping emitters outnumbered the 32 channels and stole them every frame: Sky Troops had no sound effects; the props kept alive behind the player later filled all 32 channels with priority-2 loops (ds-fix-sound) | `sound_held` in `entity_range.cpp`, `se_manager::far_request_filter`; `docs/distance-streaming/sound-fix/README.md` |

## W-E: the cut-off edge (WE_NOTES.md)

None. W-E is presentation only: every guest frustum verdict, the guest camera, sector arrays, stamps, sphere caches,
render callbacks and material / light state stay the original's; the host draws, read-only, what the guest's far
plane drops. Checked: the ON state digest is identical with and without W-E on all three tapes (WE_NOTES 5.2).
