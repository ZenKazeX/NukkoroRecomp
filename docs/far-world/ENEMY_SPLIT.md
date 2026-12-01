# Far World enemy split: world residency vs gameplay activation

Branch `rewrite/ds-enemy-split` (worktree `H:\NukkoroGit-ds-enemy-split`), base ds-integration 81d1428 (step 11, exe
md5 85d5c0d6). Brief: `H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\ENEMY_SPLIT_BRIEF.md`.

User, 2026-11-30, after playing step 11 with `--far-world`: enemies appearing in the far distance before the player
gets there change the feel of the game, and BlackArms soldiers behind a door were firing while the player was far
away. New rule: stage geometry, collision and the non-enemy objects load and render far; enemies and everything that
spawns, carries or triggers them spawn and activate exactly as in the original game.

Markers: **VERIFIED** = read in the code / data at the cited address or measured in the cited run; **INFERRED** = the
reasoning is given. Scratch (scripts, traces, run folders): `<worktree>\.build\split-scratch\`.

## Superseded by the activation redesign (2026-12-01, `ACTIVATION.md`)

The classification below still decides WHICH classes are far. HOW they are far changed: a far-class entry no longer
gets its original object early (step 14: colliders, attack callbacks, every update, SAVEPOINT's 0x200 write and the
guest heap use ran from the far spawn). It gets an inert far life - the real object of its class, in the far arena,
outside the task tree, unbound, with no collider and no layout-state write - and the original object is built at
`orig_seen` exactly as without Far World. The randomness isolation (B10 / B11, section 7 below), the sound hold
(B13), the far leave (B2), the fade start (B6) and the 256 MiB heap (B8) are gone; ART GADGET entries with a link id
are no longer far. Tests: `far_world_activation_tests` replaces `far_world_enemy_rule_tests` and
`far_world_sound_tests`.

## 1. Classification of every layout class

`docs/far-world/enemy_split_classes.tsv` lists all 286 rows of the factory table (RE 01 `factories.tsv`) with the
category, the r2-02 verdict and couplings, and the reason. It is generated from `entity_range.cpp`'s `kClasses` table
(`.build/split-scratch/classes_tsv.py`), so the document and the code cannot drift apart. Runtime rule: only (a) and
(b) are ever spawned at the far range (`far_world::far_class`); every other row takes the original answer.

| Category | Rows | Classes | Far World |
|---|---|---|---|
| (a) world content, render / collision only | 2 | ART WORK, ART WORK ZONE | far (8x) |
| (b) non-enemy gadgets, gameplay-neutral far | 6 | ART GADGET, ART GADGET ZONE, STICK, JUMP_BOARD, DASHPANEL, SAVEPOINT | far (8x) |
| (c) enemies and the objects coupled to them | 43 | below | original rule |
| (d) local effect / trigger volumes | 17 | PARTICLE (0x258A), SET_SE_LOOP, SET_SE_ONESHOT, LIGHT_COLI, HINT COLLISION, HINT CONTROLLER, BlockChange, MissionClearCollision, DebugDebugMissionClearCollision, DARKSPINENTRANCE, E_B_COLI, E_P_COLI, TORNADO_COLLI, ELEC_CIRCUITCOLLI, GravityChangeZone, GravityChangeCollision, RainEffect | authored range |
| (o) other non-enemy classes, not proven neutral | 129 | RING, SPRING, HINTRING, containers, switches, stage gadgets ... | original rule |
| no layout create | 89 | table markers, data-only weapons / sticks / vehicles / characters | never spawned by the layout |

(c), 43 classes:
- **Enemy cores** (constructor 0x8018F80C, r2-01 1.2, VERIFIED): GUN_SOLDIER, GUN_BEETLE, GUN_BIGFOOT, GUN_ROBOT,
  BK_GIANT, BK_SOLDIER, BK_WINGLARGE, BK_WINGSMALL, BK_WORM, BK_CHAOS, BK_NINJA, EGG_PAWN, EGG_PIERROT,
  EGG_SHADOWANDROID. Their WARP / OFFSETPOS / DROP appearances are part of the same entries.
- **Larva nests:** BK_LARVA (spawns larvae, r2-01 table 1.3, VERIFIED).
- **Bosses** (own start-up, never leave by distance, r2-02 C): BLACK_BULL_0210, BLACK_BULL_0412, HEAVY_DOG_0410,
  HEAVY_DOG_0510, BLACK_DOOM, EGG_MECA_0310, EGG_MECA_0411, EGG_MECA_0511, Diablon, EGG_LASTMECH, DEVIL_DOOM.
- **Spawners:** SET GENERATOR (r2-02 C).
- **Turrets, gunships, armed units:** EggFleet (RNG fire timers, mission counter, r2-02 B), BA GUNSHIP (shoots after
  link switch and touch, r2-02 A), ARKCANNON, DEFENSE_SYSTEM, TANK, Helicopter (r2-02 B) - the last four INFERRED from
  their census couplings (targets, nearest-character aim, score).
- **Vehicles:** SET_VEHICLE, BK_TANK_COLI (the Black Arms tank's collision).
- **Combat partners:** SET_CHARACTOR (partner NPCs that fight beside the player; mission lock, resource request).
- **Alarm and combat triggers:** WATCH CAMERA (line-of-sight detection, r2-02 B), SETCOLLISION (sets link switches,
  which release held enemy entries, flag 0x20000), Monster / MonsterControl (own engagement gate 0x80138FC0, INFERRED).
- **Doors that may hold enemies:** DOOR, BASE DOOR, MORPHDOOR (INFERRED; none of them is in Westopolis, whose
  "doors" are landscape or ART GADGET models).

Everything in (c), (d) and (o) has the same runtime rule - the original - so a mistake between them changes only the
document, never the game. The category that matters is (a) / (b), and each of its eight classes is backed below.

### (a) and (b): why each one is neutral far

Common (VERIFIED): the reach census of W-B (`far-world-scratch\entities\reach.py`) found no random draw and no
resource request in the constructors; this split adds the target-list check that census missed (below). Ghidra
decompiles of the constructors (`ghidra\decomp\<addr>.c`): ART GADGET 0x800E5934, ART WORK 0x800E64FC, STICK
0x80121E94, JUMP_BOARD 0x8010F0A4, DASHPANEL 0x800FFC00, SAVEPOINT 0x80118E08 call neither 0x801E75EC (target-list
entry, kind argument) nor 0x801E7438, nor a random wrapper (0x8040FAE0 / FCD0 / FD48 / FEE0).

| Class | Couplings (r2-02) | Why the far life is neutral |
|---|---|---|
| ART WORK, ART WORK ZONE | collider only (A) | a collider in the world earlier: collision is world residency (B7) |
| DASHPANEL, JUMP_BOARD | contact collider only (A; JUMP_BOARD's census TARGETLIST is an adjacent-factory artefact, ctor 0x8010F0A4 has no target call) | acts only on contact; a contact far away is the player being there |
| SAVEPOINT | contact collider, checkpoint flag 0x400000 on contact (A) | idem |
| ART GADGET, ART GADGET ZONE, STICK | collider and attack callback (hp, score, Slot_Remove) (B) | broken only by a hit; a hit far away is the player's (or a near enemy's) shot reaching it: B7, the real collision of the real object. Its link-switch reads only choose its own state, which it would read the same way when the original spawned it |

Sound (B13: held until orig_seen), the spawn fade (B6: from alpha 1) and the constructor's randomness (B11: none in
these classes) are the only differences of a far life before orig_seen.

**Moved out of the far set (spec change, VERIFIED):** step 11 extended SPRING and HINTRING too.
- SPRING's constructor 0x801210F4 calls `0x801E75EC(.., 0x400)`.
- HINTRING's 0x8010A2B4 (from its constructor) calls `0x801E75EC` with kinds 0x200000, 0x400000 and 0x600000.

0x801E75EC allocates a 0x38 target entry (0x801E783C) and adds it to the TargetManager list (0x80060180 ->
0x801E7E04). The unranged list walkers (0x801E7C40 / 0x801E82C4; callers in the player 0x800B6E38 / 0x800B706C, the
weapons 0x8005FD8C, LightDash 0x8020695C, the walker 0x803492C4, ...) can then find a far spring or hint ring that the
original does not have. That is not provably neutral, so both keep their authored range. (W-B's census looked for
0x801E7438 only.)

## 2. Root cause of the door leak

What step 11 did with an enemy (VERIFIED in the step-11 `entity_range.cpp`):
- BK_SOLDIER and GUN_SOLDIER entries with AppearType 0-3 were spawned at 4x their authored range
  (`enemies_scale` 4).
- Until orig_seen their registry id, their lock-on / damage registration and their search cylinder were held; their
  AI ran (Tier B, B3).
- **Their leave was decided by the far range for every life of the class, far-spawned or not:**
  `leave_test` answered for the Enemy family with `4 x range x 1.1 + 50`.
- orig_seen, once set, was never revoked.

So an enemy whose gameplay had started - spawned near, or far and then orig_seen - stayed alive and fully active
(AI, search cylinder, weapons, lock-on, damage) up to 4.4x its authored range + 50. The original game despawns it at
range + 50 (0x800C9D54 / 0x80169FC8). Westopolis soldiers have range 3-10: the original lets them go at 350-1,050
units, step 11 at 1,370-4,450 units.

A soldier that had found the player kept its attack state and fired from there. This is the "far away" of the door
case. Its search area is small next to the original leave radius in every Westopolis soldier entry: SearchRange 0-180
units plus MoveRange 40-200 units against 350-1,050 (`soldier_search.py`, all 50 entries). So in the original, a soldier the player walks away from is despawned long
before the distance could matter; in step 11 it was not.

Evidence, VERIFIED in traces of the same Westopolis tape with the step-11 enemy logic (`far-world-scratch\entities\runs\f3_off`
against `f4_on_a`, `tools/far_world/split_check.py`, rule E3): 10 enemy lives stayed alive across one to three
original despawn / respawn cycles of their entry. Examples:
- BK_SOLDIER slot 208: orig_seen at pass 2398, then the original despawned and respawned it at 3986, while ON kept
  its one life.
- GUN_SOLDIER slots 28 / 93: the original respawned them 2-3 times inside one ON life.

The camera paths of the two runs part at pass 3019, so these counts are approximate in position, but the mechanism
needs no route: the step-11 leave radius was 4.4x the original's.

INFERRED for the user's door (no recording of that play exists): the soldiers behind the door were in the same
situation, active after the player had been near them (or had come within their authored range) and then kept alive
by the far leave radius. The pre-orig_seen AI cannot be shown to fire: every idle state's detection goes through the
held cylinder 0x801A6C7C (directly or through 0x8019B2C0; r2-01 R5), and 0x8019DA1C, the other user of the nearest
character, is the aim-point helper of an attack already decided (decompile: projection plus a random spread). The fix
makes the question moot: an enemy now has no far life and no far leave.

## 3. What was removed, rewritten and added

Removed (`runtime/src/far_world/entity_range.cpp`):
- the enemy family and its far range (`enemies_scale`);
- the hooks on:
  - 0x801A2D6C registry add (the held id 0xFFFFFFFF);
  - 0x801A2D24 registry remove (the held-id skip);
  - 0x801A2F60 registry lookup;
  - 0x801A9088 lock-on / damage start (hold, hand-over, R3 guard);
  - 0x801A6C7C search cylinder;
  - 0x801A7280 start-up (capture);
  - 0x801A6EB8 set task (enemy alpha, context);
  - 0x8018F80C / 0x8018ED64 core constructor and destructor (core to slot map);
- the death observer on 0x801A250C in normal runs (kept for the trace only);
- the enemy ground rule (`grounded`, B7a) and the ungrounded leave;
- the enemy extents of the randomness classifier and of the sound attribution (B11 / B13);
- the test `far_world_start_rule_tests` (rule R3: no hand-over left).

The liveness roots lose exactly 0x8018ED64, 0x8018F80C, 0x801A2F60, 0x801A6C7C, 0x801A6EB8, 0x801A7280 and
0x801A9088 (all three files, regenerated). The generated code then calls these functions by body again, as before
Far World.

Rewritten:
- `spawn_test` / `leave_test` decide only for `far_class()` entries; every other entry gets the original answer.
- The classification is an explicit table by factory name (`kClasses`, categories (a)-(d)) instead of an allow-list
  plus a per-entry AppearType exclusion.
- `classify` (randomness): effects, shake and rain keep their streams (B10). A draw inside a FAR life's spawn takes
  that life's stream. Everything else - every enemy draw included - goes to the global generator as in the original.
- `sound_held` (B13): the owner word, a gadget object bound to its slot, or the far spawn in progress; the enemy-core
  and enemy-extent cases are gone.

Added:
- `far_world::Category`, `class_category()` and `far_class()` (header);
- the trace's global-generator digest per pass (`"mt"`);
- trace-only registry observers (`reg` with the slot, `unreg` with the id) in both modes;
- `SHADOW_FAR_WORLD_RNG=global` (measurement);
- `tools/far_world/split_check.py` (rules E1-E3 plus the registry, notification, random and camera comparisons);
- the test `far_world_enemy_rule_tests`;
- this document and `enemy_split_classes.tsv`.

### The interface: world residency vs gameplay activation

ARCHITECTURE.md 2.2 has the table. In short:
- the world cache, world collision and landstream never ask the entity range anything (VERIFIED: no reference to
  `entity_range`, its config or stats outside `entity_range.cpp`, `system.cpp`'s install call and the tests);
- `WorldCollision` has no gameplay consumer now that no far enemy needs ground;
- the entity range decides residency for the (a) / (b) classes only;
- gameplay activation is the original game's code path, untouched.

## 4. Merge notes (ds-fix-sound, deviation B13)

`entity_range.cpp`: `sound_held` keeps its name, signature, comment block and the owner-word logic. Only its
fallback changed: `switch (entity_extent(c))` over three extents became `far_spawn_in_progress(c)`, because the
start-up and set-task extents needed the removed enemy hooks (`cur_startup_core_`, `cur_exec_core_`,
`slot_of_core`). A merge with a ds-fix-sound change to `sound_held` keeps that change and drops the enemy cases.
B13 is simpler now: a far life is always a gadget object, so the owner word decides every request a far life can make
except one made inside its own constructor. `native_se_manager.*` is not touched.

## 5. Results (exe `.build\split1\ShadowTheHedgehog.exe`, md5 0d92d927, commit 9d88280)

Release preset, built through the coordinator. Every run uses `SHADOW_RETAIL_SHOE_JETS=1`. Logs are in
`.build\split-scratch\` (`gate_split1.log`, `far_split1_*.log`, `meas_*.log`, `ab_split1_westopolis.log`); the
traces, behaviour traces and state reports are in `.build\split-scratch\meas\keep\`.

### Far World OFF: the gate, 12 / 12 bit for bit

`wt-fix-shoes\tools\native\gate.ps1`: **PASS, 12 of 12**, dead stack included:
- Westopolis state `6d9d956eec70`, audio `c64ee7883f980f73`, behaviour `1c58e3df08dd` (behaviour_diff --exact
  PASS), 10 screenshots `5ff173d70e8e`;
- Final Haunt state `46e94ea3142c`, audio `fa2abc800651039e`.

The OFF measurement runs, with the trace observers and the behaviour trace on, give the same state hashes
(`6d9d956eec70`, `46e94ea3142c`): the trace-only observers stay read-only.

### Far World ON: new references

| | step 11 (85d5c0d6) | split1 (0d92d927) |
|---|---|---|
| Westopolis state (with the 10 screenshots) | ee8af097ae62 | **2b6cadb480f1** (twice: determinism; the 10 PNGs byte-identical too) |
| Final Haunt state (with the 10 screenshots) | 7ff58c2bb33f | **692c944dfe71** |
| Westopolis CPU (one run, not a timing) | 44.6 s | 40.0 s / 34.3 s |
| far / near spawns, Westopolis | 530 / 272 | 1209 / 544 (the route differs after the camera divergence: more of the tape is replayed after a death) |

Screenshots: `.build\farworld\png-wp-split1\`, `png-fh-split1\` against `H:\NukkoroGit-ds-int\.build\farworld\png-wp-int11\`
and `png-fh-int11\`:
- Westopolis frame 1000 and Final Haunt frames 1200 / 2400 / 3000 / 3600 are byte-identical to step 11.
- The other frames show the same far landscape and the same far props: the street lamp, traffic light, tree, signs,
  barriers, hint ring and the bus shelter at full opacity in Westopolis 2500.
- What changed is the enemies (positions, poses, effects) and, after the routes part, the camera.
- No far enemy is visible early any more. In Westopolis 2500 the soldiers at the barrier stand inside their
  authored range, as in the OFF shot of the same frame (`.build\gate\split1\shots\png\f-2500.png`).

### ON against OFF (`tools/far_world/split_check.py`, behaviour_diff)

The same tape OFF (new exe, trace observers) against ON:
- step 11 ON;
- split1 ON (default);
- split1 ON with `SHADOW_FAR_WORLD_RNG=global` (no randomness isolation).

Passes are layout passes (18,862 on Westopolis, 7,069 on Final Haunt).

| Westopolis | step 11 | split1 | split1, RNG global |
|---|---|---|---|
| E1 far lives of enemy-coupled classes | 16 (14 GUN_SOLDIER, 2 BK_SOLDIER) | **0** | **0** |
| E2 enemy spawns, pass for pass, before the camera divergence | differ (index 3) | **equal (15 / 15)** | **equal (17 / 17)** |
| E3 enemy lives across an original despawn (whole run, approximate) | 10 | **0** | **0** |
| enemy registry sequence before the divergence | differs (16 / 11, held ids) | **equal (17 / 17)** | **equal (22 / 22)** |
| death / group notifications before the divergence | equal (2) | equal (2) | equal (3) |
| camera identical until pass | 3019 | 3559 | 4584 |
| global random generator digest identical until pass | (no digest) | 1 | 1 |
| behaviour trace (player, camera, counters, mission), first difference beyond epsilon | row 1036 (camera), counters from row 950 | row 1216 (camera), rings from row 1053 | rings +1 from row 1056, camera / player within 0.017 units (110 rows from row 1557); counters, gauges, lives, checkpoints equal over the whole tape |

| Final Haunt | step 11 | split1 | split1, RNG global |
|---|---|---|---|
| E1 | 3 BK_SOLDIER | **0** | **0** |
| E2 | differ (index 38) | **equal (42 / 42)** | **equal (42 / 42)** |
| registry before the divergence | differs (62 / 33) | **equal (48 / 48)** | **equal (48 / 48)** |
| camera identical until pass | 7069 (whole tape) | 5295 | 5295 |
| global random digest identical until pass | - | 98 | 1 |
| behaviour, first difference | ring pickup +1.4 ms at 2.98e9 ticks | rings 4->5 instead of 4->6 at 2.79e9 ticks, camera from row 1806 | ring 6->7 missing at 2.98e9 ticks, camera from row 1806 |

What still differs, and why (VERIFIED by the comparisons, the causes INFERRED where marked):
1. **The global random sequence.** The generator's digest differs from the first layout pass in every ON variant.
   - With isolation (default), B10 takes the effect system's per-particle draws out of the generator: 4.0 M draws on
     Westopolis, 1.6 M on Final Haunt. The original makes those draws from the generator, so ON consumes it
     differently at once.
   - With `RNG=global`, the far objects' own effects (gadgets with attached effects, `gekko/native_attached_effects.h`)
     add draws the original does not make (INFERRED: no far constructor draws, `entity far 0`, so the only far-life
     consumer left is presentation).
   - Everything that draws from the generator then gets other values: enemy decisions, and the ring scatter after
     damage. Every Final Haunt difference starts at one: after the hit at 2.756e9 ticks (14 -> 4 rings), the player
     picks up 1 of the scattered rings instead of 2 (default), or misses one later (global), and the routes part.
   - Step 11 matched Final Haunt over the whole tape. That is chance in the same lottery: its MT differed too (B10),
     and its enemy draws came from keyed streams.
2. **Far collision (B7):** Westopolis with `RNG=global` gains one ring at 2.1378e9 ticks, 6 ms after an original
   pickup. INFERRED: a ring released by or next to a far ART GADGET / STICK that the original does not have there yet.
3. **Task counts** (`sched.*` in the behaviour trace) differ from the first frames: the far objects are tasks. This is
   expected, not gameplay.
4. **Heap (B8)** and memory layout: the state hashes cover memory, so ON never equals OFF's hash. Behaviour is what
   is compared.

### Speed: exclusive A/B against step 11, Westopolis x10 (Far World off)

`wt-fix-shoes\tools\native\ab_tape.ps1`, A = step 11 (85d5c0d6), B = split1 (0d92d927), ABBA, 10 rounds:

| | median | min | mean |
|---|---|---|---|
| A step 11 | 20.547 s | 20.438 s | 20.556 s |
| B split1 | 20.531 s | 20.422 s | 20.692 s (one 22.250 s round; without it 20.519 s) |

**Not slower.** The one slow B round is the same kind of outlier step 11's own A/B shows (`int11` rounds of
22.1-22.5 s). Every state is `6d9d956eec70`.

Far World ON is cheaper too (one run each, not a timing): Westopolis 44.6 s (step 11) against 40.0 / 34.3 s, with no
enemy hooks, no cylinder test interception (39,359 per run in step 11) and no far soldiers.

### Tests

Built and run (`.build\split-scratch\ctest1.log`): far_world_enemy_rule_tests, far_world_sound_tests,
far_world_backdrop_tests, native_liveness_roots, native_liveness_roots_lifted, native_liveness_roots_game. **6 / 6
pass.**

Changed because the spec changed on purpose, each with the reason:
- `far_world_start_rule_tests` **removed**, replaced by `far_world_enemy_rule_tests`. It tested rule R3: one
  0x801A9088 per far enemy life across the orig_seen hand-over, the cylinder hold and the R2 hand-over. Enemies have
  no far life any more, so there is no hand-over left to test. The new test asserts the new spec:
  - no enemy hold hook is installed;
  - a BK_SOLDIER beyond its authored range is not spawned, and inside it is spawned as a near life;
  - an ART GADGET still loads far, with its orig_seen at the original range;
  - SPRING keeps its authored range;
  - the class categories (every enemy-coupled class never far, exactly 8 far classes);
  - Far World off installs nothing.
- `far_world_sound_tests`: **unchanged**, passes. It uses an ART GADGET, still a far class.
- The three liveness-roots files: regenerated (7 roots fewer, listed in section 3). No expectation was edited.

## 6. Open, and the plan for the rest of "separate, rewrite, enhance"

Open:
- The global random sequence still differs from OFF (section 5, item 1). It is now the cause of nearly every
  remaining ON / OFF gameplay difference. Enemies draw from the global generator in the original order, but the
  sequence they draw from is shifted.
- The door case has no recording; the root cause is VERIFIED on the tape (E3) and INFERRED for the user's play.
- (c) entries marked INFERRED (turrets, doors, Monster) are classified from census couplings, not read one by one.
  The runtime rule is the same for (c) and (o), so this does not change the game.
- SPRING and HINTRING now pop in at their authored range (visible, not gameplay).

Plan, in order:
1. **Make the global random sequence equal OFF.** Replace B10's blanket isolation with an owner rule: an effect draw
   is isolated only when its effect belongs to a far life before orig_seen. NativeAttachedEffects already sees every
   attach entry (object +0x40, SetMatrix 0x80426EB8); record the effects attached to far lives, and classify the
   draws of 0x80028754 by the effect being updated. The shake and rain draws then go back to the generator. Gate:
   the `mt` digest of ON equals OFF pass for pass on both tapes. With the E2 / registry equality above, the whole
   gameplay state should then follow OFF.
2. **Render-only far residency for (b) and (o).** Draw far gadgets, springs, hint rings, rings, containers and so on
   from their layout entry and model as host-side instances, with no guest object, task, collider, target entry or
   effect until the original spawns them. That gives ON state = OFF exactly; B2, B6, B7, B8 and B13 go away, and so
   does the guest cost of ~1,000 far tasks. This is not a stand-in: it is the original model, drawn by the native
   renderer. The user has to confirm that this reading of "no stand-ins" is acceptable.
3. **Far collision for the world only:** keep `WorldCollision` for host queries (camera, render), and give gadgets
   their collider at the original spawn (follows from 2).
4. **Per-class review of (c)-INFERRED and (o):** read each one's update for coupling, and promote proven-neutral
   classes to render-only residency (2).
5. **Enhance:** LOD and screen-size culling for the far instances (ARCHITECTURE 2.4), and a perf HUD line for far
   instances.


## 7. Randomness: the owner rule (task 2, 2026-12-01)

Replaces B10's blanket isolation. Code: `entity_range.cpp` `classify`, `on_effect_ctor`, `install_effect_owner_rule`.
Exe `.build\split7\ShadowTheHedgehog.exe` (md5 7e21f44c).

**The rule.** A draw comes from a keyed stream only when the original game would not make it at all:
- a draw inside a FAR life's spawn (its constructor, and the effects it makes there): that life's stream (B11);
- a draw of the effect system's random slot (0x80028754, return address 0x80028764) made for an effect whose owner is
  a far-class object the original does not have now: before orig_seen, past the original's release
  (`beyond_original`, cached per frame), or after the owner's life ended.

Everything else draws from the global generator as in the original, the damage shake (0x801A11CC / 0x801A11E4) and
RainEffect (0x800D5478 / 0x800D54AC / 0x800D54D8) included.

**Which effect a draw is for.** The six per-effect updates run through `guest_call` with the effect as the current
one: 0x804226BC, 0x8042736C, 0x80427E2C, 0x80429958, 0x8042B93C, 0x8042C3FC (f1 dt, r3 effect; each calls the
transform step 0x80426C84 and its emitters, e.g. 0x80427E2C -> 0x80428338, which holds 11 random draws). Measured:
every effect draw of both tapes comes from inside one of them (0 outside).

**Who owns an effect** (the effect base constructor 0x80426F8C, observed; creation chains measured with the trace's
`fx` events on Westopolis: 4,770 creations). The owner is decided innermost context first:
1. A child effect, made by an effect's update (0x8042736C -> 0x80427A90 -> 0x80423ADC; 2,289 of the 4,770), gets its
   parent's owner.
2. An effect made inside a layout spawn of a far class belongs to that object.
3. An effect made inside a gadget's update (under Gadget's exec 0x8015AD28 = gate vt+0x1C, then update vt+0x10;
   r3 the gadget) belongs to that gadget. This covers the base step's attach (0x800E5280 -> 0x8016749C) and a
   class's own path (STICK 0x80122A38 -> 0x8016760C).

**Measured** (global generator digest per layout pass against OFF, the trace's `mt`; callers per pass, the `rnd`
events; `.build\split-scratch\rnd_diff.py`, `phase_check.py`, `meas\keep\`):

| | OFF global draws | ON before (split2: B10 blanket) | ON owner rule (split7) |
|---|---|---|---|
| Westopolis: digest equal until pass | - | 1 | **68** |
| Final Haunt: digest equal until pass | - | 98 | **98** |
| Westopolis global draws (whole run) | 1,006,880 | 10,170 (4.0 M isolated) | 929,031 (3.12 M of far objects' effects isolated, 303 effects owned) |
| Final Haunt global draws | 334,500 | 5,506 (1.6 M isolated) | 291,528 (1.35 M isolated, 714 effects owned) |
| Westopolis camera identical until pass | | 3559 | **4584** |
| Westopolis behaviour | | camera / player differ from row 1216 | player within 0.019 units, all counters, gauges, lives and checkpoints equal over the whole tape; rings +1 from 7.11e9 ticks |
| Final Haunt camera identical until pass | | 5295 | 5295 |

**Why the digest still parts (the phase reason).** VERIFIED on Final Haunt:
- At pass 97 the original spawns STICK slots 358 / 359 and ART GADGET slots 1131 / 1133 (OFF `spawn` events). ON
  reaches orig_seen for exactly these slots in exactly that pass.
- From that pass the OFF generator serves the new objects' freshly created effects: their first emission, callers
  0x804256DC / 0x80425700 / 0x80425724. ON serves its own effects of the same objects, made at the far spawn and
  already in steady emission: callers 0x804284CC / 0x804285F4.
- The per-pass draw sets differ from pass 97 on, so the digest parts at 98.

Westopolis parts at pass 68 with no original spawn of a far class in the 67 passes before it. INFERRED: the mirror
case.
- The original releases near far-class objects of the start area (slots 167-170, 592-597) when the player leaves.
- Their effects then end or fade with their own draws, while ON keeps the objects and their effects (isolated as
  beyond_original).
- The OFF trace logs no leaves, so the release pass is not shown directly.

**What exact ON == OFF needs.** An effect's draw sequence depends on its age, so equality needs the far object's
effects to start when the original's do:
- either the far object has no guest effects (and no guest object) until the original spawns it, and none after the
  original releases it - render-only residency, plan item 2, waiting for the user's decision;
- or its effects are destroyed and re-created at orig_seen and at the original's release. That is not feasible
  without rewriting the effect system's state: the original's fresh effect also depends on the creation-time draws
  and timers.

The owner rule is as close as the current residency allows: the generator equals OFF up to the first far-class object
the original spawns or releases.
**Acceptance of the owner rule (split7, md5 7e21f44c, built from the commit's tree):**
- Gate OFF: 12/12, bit for bit.
- Far World ON, new references:

  | Tape | State | Runs | Screenshots |
  |---|---|---|---|
  | Westopolis | **a19a7734a80a** | twice, identical | 10 PNGs identical between the runs |
  | Final Haunt | **895a18932181** | three times, identical | run 2's f-1800 differs from runs 1 and 3 in one pixel (125, 6) by 1 level |

  The one-pixel difference is host presentation; the guest state is identical in every run.
- Screenshots against split2: they differ where enemies and effects differ, because the global random sequence now
  follows OFF longer.
- Stage-exit replay with `--far-world`: exit 0, no fault.
- A/B, Westopolis x10 with Far World off, against split2 (A):
  - A: median 20.516 s, min 20.313 s, mean 20.542 s;
  - B: median 20.531 s, min 20.266 s, mean 20.617 s (one 22.125 s round);
  - not slower, inside the spread.
- ctest: 6 / 6.