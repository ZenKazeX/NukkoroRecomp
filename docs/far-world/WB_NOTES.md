# W-B notes: real far entities and randomness isolation (branch `rewrite/far-world-entities`)

Work package W-B of docs/far-world/ARCHITECTURE.md (sections 2.2 and 2.3). Evidence: the RE record
`H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re` (areas 01, 02, 03), `fardist\PLAN.md`, the disassembly
and decompiles cited below, and the runs under "Results". Scratch (scripts, run outputs, traces, screenshots):
`H:\ShadowTheHedgehogDiskGC_Extract\far-world-scratch\entities`. Deviations from the original: DEVIATIONS.md.

## Superseded by the activation redesign (2026-12-01, `ACTIVATION.md`)

The classification below still decides WHICH classes are far. HOW they are far changed: a far-class entry no longer
gets its original object early (step 14: colliders, attack callbacks, every update, SAVEPOINT's 0x200 write and the
guest heap use ran from the far spawn). It gets an inert far life - the real object of its class, in the far arena,
outside the task tree, unbound, with no collider and no layout-state write - and the original object is built at
`orig_seen` exactly as without Far World. The randomness isolation (B10 / B11, section 7 below), the sound hold
(B13), the far leave (B2), the fade start (B6) and the 256 MiB heap (B8) are gone; ART GADGET entries with a link id
are no longer far. Tests: `far_world_activation_tests` replaces `far_world_enemy_rule_tests` and
`far_world_sound_tests`.

## Superseded in part by the enemy split (2026-11-30, `ENEMY_SPLIT.md`)

The user played the step-11 build and rejected enemies with a far life: they appeared far too early, and soldiers
kept firing while the player was far away. Since branch `rewrite/ds-enemy-split`:
- enemies and every class coupled to them keep the original spawn, leave and activation; the enemy hold hooks below
  (registry, lock-on hand-over, search cylinder, start-up capture, enemy alpha, enemy grounding, death observer) are
  removed, and the "Gated until orig_seen", "Ground" and R2 / R3 parts of this document describe the retired design;
- the far classes are (a) ART WORK, ART WORK ZONE and (b) ART GADGET, ART GADGET ZONE, STICK, JUMP_BOARD, DASHPANEL,
  SAVEPOINT: SPRING and HINTRING went back to their authored range (they register target-list entries at
  construction, 0x801E75EC, which the reach census below missed: it looked for 0x801E7438 only);
- randomness: only a far life's constructor draws are isolated (B11 narrowed); B10 stays;
- `SHADOW_FAR_WORLD_RANGE` takes one number (the props scale); `SHADOW_FAR_WORLD_RNG=global` turns the isolation off
  for measurement; the trace adds the global generator's digest per pass (`"mt"`) and registry observers in both modes;
  `tools/far_world/split_check.py` compares an ON trace with the OFF trace.

Results of the split (gate 12/12, new ON references Westopolis `2b6cadb480f1`, Final Haunt `692c944dfe71`, the ON /
OFF comparison, A/B): `ENEMY_SPLIT.md` section 5. The "Results" below are W-B's, for the record.

## How to enable

`ShadowTheHedgehog.exe --far-world ...` (default off). Off installs nothing (see "Far World OFF"). Measurement aids:

| Environment | Effect |
|---|---|
| `SHADOW_FAR_WORLD_TRACE=<file>` | JSON-lines trace: layout-pass eye, spawns (far / near, class, distance), orig_seen, registry and lock-on registrations (held or not), death / group notifications, far leaves, far props' holder state. Works with Far World off too, through read-only observers that decline every call (with it the OFF Westopolis state is still `6d9d956eec70`) |
| `SHADOW_FAR_WORLD_RANGE=<props>` | far range multiplier (default 8), Far World on only (an old `<props>,<enemies>` pair is accepted; enemies have no far range since the enemy split) |
| `SHADOW_FAR_WORLD_RNG=global` | measurement: no randomness isolation at all, Far World on only |

`tools/far_world/rule_check.py <off-trace> <on-trace>` is the rule check (below). The flag lives in
`far_world/far_world.h` (`gekko::far_world::g_enabled`, header-only so the lifted renderer can read it); the CLI only
sets it and gives the game the 256 MiB heap. Merge note for W-D: W-A / W-C add the same flag; keep one `g_enabled`.

## Design as built

### Entity range (`runtime/src/far_world/entity_range.cpp`, `runtime/include/far_world/entity_range.h`)

The game's own spawn decides, through one seam added to the native owner of the range functions
(`NativeObjectRange::FarPolicy`, `runtime/src/gekko/native_object_range.cpp`; unset = the original code path):

- **Spawn** (0x800CA970 called from TrySpawn 0x800CA8D8): the original test runs first. If it says no and the entry is
  eligible, the far test `|pos - eye|^2 <= (100 * range * scale)^2` decides; a yes runs the game's own factory
  create, so the entity is the real one (constructor, task, model, motion, collision), one per entry. A life that
  began beyond the original range is a **far life** with `orig_seen = false`.
- **orig_seen**: a pre-hook on the layout pass (0x800CAC08; two viewports 0x800CAA2C; it declines and the pass runs)
  evaluates, for every live far life, the original spawn condition exactly as the pass would (enabled, not held
  0x20000, restricted mode, a class, flag 0x80800, `(100 * range)^2` in single precision against the same eye or eyes).
  The first pass in which it holds sets `orig_seen` and makes the held registrations (below). A near life has
  `orig_seen` from its spawn. The s1/core scan owner of 0x800CAC08 (which decides spawns with the original range only)
  is switched off under Far World.
- **Leave** (0x800C9D54, all callers except link release-near 0x801ED970, which keeps the original test): an eligible
  entry leaves when every player is beyond `far * 1.1 + 50`. An enemy also leaves once its landscape block is no
  longer resident, but only when it is outside the original range + 50 as well (inside it the original behaviour
  stands).
- **Eligible**: props x8 (ART GADGET, ART GADGET ZONE, ART WORK, ART WORK ZONE, STICK, JUMP_BOARD, DASHPANEL, SPRING,
  HINTRING, SAVEPOINT); enemies x4 (BK_SOLDIER, GUN_SOLDIER with AppearType, misc word 9, not 4 OFFSETPOS / 5 WARP).
  Chosen from evidence: a bl-reachability census from each class constructor (`far-world-scratch\entities\reach.py`)
  found no target-list registration (0x801E7438), random draw, resource request or range read in the prop
  constructors, and the props act only on contact. RING registers its rings in the target list at construction
  (LightDash's unranged search 0x8020695C would find far rings): kept at its authored range. Everything listed in
  ARCHITECTURE 2.2 "never extended" keeps its authored range, and so do the flyers (their FlyerCommon appear gate,
  vcall +0x238, is not decoded) and every other class. Westopolis AppearType census (`census_appear.py`): 9 of its
  BK_SOLDIERs are OFFSETPOS (excluded), none WARP.
- **Ground** (found by the Final Haunt run, see Results): a far enemy is spawned only where the game has its ground:
  at least one BDT box (TBlockManage `[0x8051DFA8]` +0x34) contains the entry position and every block whose box
  contains it has a resident slot (+0x588, state 5, i.e. its collision is in the resident list +0x828). The AI
  start-up (0x801A7280) waits only for blocks that are LOADING (0x80039F04 / 0x8003A4E8), so an enemy on a block the
  game never requested starts and falls through.

### Gated until orig_seen (enemies; ARCHITECTURE 2.2)

| Coupling | Hook | Before orig_seen | At orig_seen |
|---|---|---|---|
| Enemy registry and its id (0x801A2D6C, only caller the core ctor 0x8018F80C) | registry add | not registered; the core's +0x28 holds 0xFFFFFFFF; removal 0x801A2D24 of that id is skipped; lookups of it are counted (observer on 0x801A2F60) | `guest_call` 0x801A2D6C, id written to +0x28 |
| Lock-on target and damage callbacks (0x801A9088, status vt +0xC at start-up 3 -> 4) | 0x801A9088 | not run (no lock-on candidacy, no damage receiver) | `guest_call` 0x801A9088(status) |
| Search cylinder (0x801A6C7C; every AI state and the 11 appear gates) | 0x801A6C7C | answers "outside" | the original test |
| Unranged target searches (0x802074A8, 0x80295E2C, 0x8020695C, 0x803492C4) | - | find nothing of the entity: they walk the target list, which it is not in | - |
| Mission counters, link switches, entry flags (deaths through 0x801A8998 -> 0x801A250C) | 0x801A250C observed | no damage callbacks and no fall (ground rule); every notification of a far life before orig_seen is counted | - |
| Spawn-pausing resource requests | - | no eligible class requests one (census); SuctionPillar and bosses are not eligible | - |

Core -> entry mapping: the core constructor 0x8018F80C is observed; a core made inside TrySpawn's extent (found by
walking the guest back chain for a return address in 0x800CA8D8..0x800CA970) belongs to the entry being spawned.
Allowed before orig_seen (Tier B, the user's choice): drawing, motion, AI idle and patrol inside the authored move
area. No spawn fade for a far life: the ART GADGET holder fade-in (0x80160004) runs as in the original (it prepares
the holder) but starts at alpha 1, so its next tick finishes it; a far enemy's alpha +0xEC is set to 1 in its set
task's first exec (0x801A6EB8), unless an appear gate hides it.

### Randomness isolation (`runtime/src/far_world/rng_isolation.cpp`, ARCHITECTURE 2.3)

Disassembly (main.dol): the four wrappers set r3 = 0x805E1894 and reach two cores; 0x8040FB60 returns
`frsp(2^-32 * u)` and 0x8040FD70 `frsp([0x8051B638] * u)` (K = 1/(2^32-1)), u the tempered MT word. Each wrapper's
entry classifies its caller and declines; its core then either declines (the global MT, as before) or serves the
same function of a 32-bit value from a keyed counter-based stream (SplitMix64 of key and counter) and leaves the MT
untouched. Classification: LR 0x80028764 effects (EffectSystem slot +0x20 -> 0x80028754); 0x801A11D0 / 0x801A11E8
the damage shake; 0x800D547C / 0x800D54B0 / 0x800D54DC RainEffect; otherwise the innermost of: inside a layout spawn
-> the stream (stage, slot, life, FAR or NEAR); inside an enemy's start-up / AI update 0x801A7280 or its set task
0x801A6EB8 -> that enemy's stream. Everything else (player, cameras, system, other gadgets, bosses) keeps the global
MT. The NEAR key is new at orig_seen, so its counter starts at 0 there. As PLAN.md chose, entity draws are keyed in
the NEAR phase too: only then can the number of live far entities not shift any entity's randomness.

## Files

| File | What |
|---|---|
| `runtime/include/far_world/far_world.h` | the switch |
| `runtime/include/far_world/entity_range.h`, `runtime/src/far_world/entity_range.cpp` | entity range, gating, ground rule, trace |
| `runtime/include/far_world/rng_isolation.h`, `runtime/src/far_world/rng_isolation.cpp` | keyed streams |
| `runtime/include/gekko/native_object_range.h`, `runtime/src/gekko/native_object_range.cpp` | the FarPolicy seam; `every_player_outside` factored out (same arithmetic, same stop messages) |
| `runtime/src/gekko/system.cpp` | `far_world::install` after the range owner |
| `runtime/src/shadow_main.cpp` | `--far-world`, heap extension |
| `runtime/src/gekko/lifted_render.cpp` | proxies forced off under Far World |
| `CMakeLists.txt` | the two sources |
| `extract/liveness-roots*.txt` | regenerated: 20 hooked entries and one data word; return addresses are marked `value-only` |
| `tools/far_world/rule_check.py` | the rule check |

The proxy path (`scaffold/rw_driver/far_objects.*`) is disabled under Far World, not deleted: `--draw-distance` and
the launcher slider still reach it with Far World off. Deleting it removes a shipped setting (display.cfg key, tape
setting replay, launcher); that is W-D's / the user's call.

## Results

Executable `H:\NukkoroGit-far-entities\.build\keep\f4\ShadowTheHedgehog.exe` (md5 74dcb278), release preset (Shipping,
MSVC 19.52), built from commit fdc6899 (later commits change docs only). All runs through the coordinator, with
`SHADOW_RETAIL_SHOE_JETS=1` as the gate references require (W-C's run of the unmodified base without it failed 7/12).

### Far World OFF: the existing gate, unchanged

`wt-fix-shoes\tools\native\gate.ps1 -Exe <f4> -Env SHADOW_RETAIL_SHOE_JETS=1`: **PASS, 12 of 12** (Westopolis state
`6d9d956eec70`, audio `c64ee7883f980f73`, behaviour `1c58e3df08dd` + behaviour_diff --exact PASS, 10 screenshots
`5ff173d70e8e`; Final Haunt state `46e94ea3142c`, audio `fa2abc800651039e`). Log
`far-world-scratch\entities\gate_off_f4.log`, result `far-world-scratch\entities\gate\off-f4\result.json`. The first
build (f1) passed 12/12 too (`gate_off_f1.log`).

Generated code: naming the hooked entries in the runtime makes the generator call them through their entry thunk
(e.g. `fn_801A6C7C(c)` instead of `fn_801A6C7C_body(c, 0u)`), so the shards differ from the base's; behaviour is
unchanged (gate) and the cost is within noise (speed below).

### Far World ON: rule check (`tools/far_world/rule_check.py`)

Westopolis tape (`runs\f3_off` vs `runs\f4_on_a`, `rule.json` there) and Final Haunt tape (`runs\f2_fh_off` vs
`runs\f4_fh_on_a`). Frames are layout-pass indices (the game's frame counter restarts at a checkpoint).

| | Westopolis | Final Haunt |
|---|---|---|
| far lives (classes) | 530 (ART GADGET 440, STICK 33, HINTRING 17, GUN_SOLDIER 14, JUMP_BOARD 14, SAVEPOINT 4, SPRING 4, BK_SOLDIER 2, DASHPANEL 2) | 982 (ART GADGET 917, STICK 26, JUMP_BOARD 18, SPRING 13, BK_SOLDIER 3, DASHPANEL 3, SAVEPOINT 2) |
| R1 gated events (registry, lock-on/damage start, death/group) of a far life before its orig_seen | 0 of 30 | 0 of 2 |
| R2 gameplay starts (orig_seen of far lives, spawns of near lives) in the pass the original spawned the same entry, while the camera paths are identical | 204 of 204 | 344 of 344 |
| R2 original spawns inside a far life matched by its orig_seen | 98 of 98 | 101 of 101 |
| R3 lookups of the held registry id | 0 | 0 |
| camera paths identical up to | layout pass 3019 of 18861 (game frame 3070, ~51 s) | the whole tape (7068 passes) |
| runtime counters | registry held 16 / made 14, lock-on held 16 / made 14, cylinder tests blocked 39,359, gated events before orig_seen 0 | registry held 3 / made 1, cylinder blocked 211, 62 enemies left because their ground was unloaded, gated events 0 |

After pass 3019 the Westopolis runs differ (the enemies' random choices come from their own streams, B11/B12, and far
soldiers were already patrolling, B3); the frame-for-frame comparison ends there, the R1/R3 invariants hold for the
whole run. Before the ground rule (exe f1) Final Haunt had 5 death notifications of far BK_SOLDIERs before
orig_seen (spawned at ~6,000 units on blocks the game had not requested: they fell) and Westopolis diverged at pass
1486; the rule check caught it, the ground rule fixed it (f2 onwards).

### Far World ON: determinism

Two identical ON runs, same exe, configuration and tape: Westopolis state `81e84c534c31` both (and the screenshot
run), traces byte-identical (`runs\f4_on_a`, `f4_on_b`); Final Haunt state `7ff58c2bb33f` both, traces identical
(`runs\f4_fh_on_a`, `f4_fh_on_b`). The same held for f3 and for f1 (three Westopolis runs).

### Screenshots

`far-world-scratch\entities\shots`: ON / OFF pairs of the same presented frame (native screenshots, 1280x720,
Westopolis tape; ON = f4, OFF = the f3 OFF run, whose OFF code is identical). `on-2100-crop.png` / `off-2100-crop.png`
and `on-1900-crop.png` / `off-1900-crop.png` (3x crops of the street's far end): with Far World the far street lamp,
traffic light, poles, signs and a tree stand there, real props at full opacity; the original does not show them there
yet. `on-2500.png` / `off-2500.png`: the bus shelter the original has just spawned and is fading in (translucent; OFF
spawned ART GADGETs at game frames 2533-2556) is already there and opaque with Far World. Every far prop's holder had
alpha 1.0 at its first pass (trace `holder` events: 1,817 of 1,817 in run on1, 514 of 514 in f4_on_a).
Not captured: a far enemy in view. Far soldiers are alive far (trace: e.g. slots 207 / 208 from game frame 1286 until
their orig_seen at 2449 / 2460, 2,300-2,440 units away) but none was inside the tape camera's view and the guest far
plane / fog at the sampled frames (render distance and haze are W-C's).

### Speed (process CPU, headless Westopolis tape, exclusive reservation, ABBA x 3)

| | runs (s) | mean |
|---|---|---|
| base (pristine 5d39d4d built from `git archive` in scratch, md5 2026af8b) | 20.52 20.20 20.33 20.09 20.02 20.33 | 20.25 s |
| W-B, Far World off | 20.11 20.38 20.28 20.41 20.16 20.31 | 20.28 s (+0.1 %, inside the base's own spread) |
| W-B, Far World on (8 / 4) | 41.42 41.36 | 41.4 s (+104 %) |
| on, range 4 / 4 | 32.81 (exe f3) | +62 % |
| on, range 1 / 1 (hooks and isolation only, no extension) | 21.08 (f4), 21.19 (f3) | +4 % |
| Final Haunt: base / off / on | 7.97 / 7.97 / 16.80 | on +111 % |

Logs: `far-world-scratch\entities\speed\*\run.txt`, `runs\*\run.txt`. Off is not slower. On, the cost is the number of
live objects (PLAN.md measured ~20 us per live object per frame, superlinear through CharaColli's broad phase); the
hooks themselves cost ~4 %.

## Where the architecture was wrong or incomplete (what was done instead)

1. **AI start-up does not guarantee ground.** ARCHITECTURE 2.2 lists only the couplings; a far enemy whose block is
   not requested starts, falls and dies before orig_seen (mission counters, switches). Done: the ground rule (far
   spawn only on resident blocks; leave when they go and the original would have let it go). It keeps the rules; the
   price is that a far enemy appears when its block becomes resident (inside the guest's mask) rather than at the full
   far range - with W-A's extended collision set the same rule lets it appear at the far range.
2. **Registry id while held.** The id is gameplay-visible (walker stagger parity). A held enemy carries 0xFFFFFFFF
   until orig_seen (never a real id; its removal is skipped; lookups counted: 0).
3. **Lock-on timing.** The held 0x801A9088 runs in the layout pass of orig_seen (DEVIATIONS B5).
4. **NEAR draws keyed too** (PLAN.md's design; ARCHITECTURE 2.3 can be read as FAR only): B11.
5. **RING not extended** (target-list registration at construction; LightDash's unranged search).
6. **Skipping the holder fade-in** (first version) left the holder unprepared; it now runs from alpha 1.

## Open items

- Collision beyond the guest's mask is W-A's: until it is merged, far enemies appear only on resident ground; then
  point `grounded()` at the world cache's collision set (it only asks whether a block's collision is available).
- Flyers (BK_WINGSMALL, BK_WINGLARGE, GUN_BEETLE): decode the FlyerCommon appear gate (vcall +0x238) and extend them;
  other enemy classes (BK_WORM, BK_GIANT, BK_NINJA, GUN_ROBOT, EGG_*): appear fields per class (RE 02 open question).
- RING, ITEM_BOX, containers, CityLaser, BRK_OBJ, Fruit, FallBuilding, Helicopter: each needs its own gating (target
  list, damageability, distance triggers) before it can be extended.
- ON cost (+104 % Westopolis): make far objects cheaper without observable change (CharaColli spatial broad phase,
  PLAN.md round 3), or tie the far range to the render distance W-C picks.
- All far enemies of a block appear in the frame its ground becomes resident (a pop at that distance) until W-A.
- A screenshot with a far enemy in view (needs W-C's render distance or another route).
- Hidden appear-gated enemies (excluded) and the two-viewport pass are implemented but not exercised by the tapes.
- The global MT sequence differs from the original from the first isolated draw (B12): a tape recorded with Far World
  on is needed for a long ON replay of the same route.
- No contract test was added (the tests preset needs the private test data); the evidence is the runs above.
