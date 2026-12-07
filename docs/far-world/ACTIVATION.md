# Far World activation: one persistent entity per entry (branch `rewrite/ds-activation`)

Brief: `H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\REDESIGN_BRIEF.md` (piece "activation"), with the
round-3 record `r3-02` (R-INIT), `r3-04` (collider registration), `r3-05` (lifecycle E1-E5), `r3-03`, `r3-01` 7-8, and
the user's corrections of 2026-12-01 (one real persistent entity with a continuous lifetime; gameplay equivalence, not
identical allocation history, is the requirement; no renderer-side concealment). Base: ds-integration 90aaeea (step
14). Markers: **VERIFIED** (code / data cited or measured in the cited run), **INFERRED** (reasoning given). Scratch:
`<worktree>\.build\rd-scratch\`. Decompiles: `H:\ShadowTheHedgehogDiskGC_Extract\ghidra\decomp\<address>.c`.

## 1. The five layers and the rule each follows

| Layer | Owner | Rule |
|---|---|---|
| Rendering visibility | the entity (this piece) for objects; `world_cache` / `backdrop_class` / `far_render` / `far_edge` for land (piece region-vis) | A far-class entry is drawn from the far range (8x its authored range) by its one real object; land per region-vis V1-V4 |
| Entity initialisation | the class's own constructor, once | The entity is built by its factory create and constructor from its entry when the camera first comes within the far range; at `orig_seen` it is ACTIVATED, not built again (section 2) |
| Spatial placement | the original game | Pose = entry pose composed with class state, rebuilt every update (r3-03 1); before its first update the entity is placed by its own constructor (every far-class constructor ends with its ApplyMatrix: ART GADGET 0x800E4AD8, ART WORK 0x800E5F00, STICK 0x801223F0, SAVEPOINT 0x80117D18, JUMP_BOARD 0x8010EAD4, VERIFIED in the decompiles) |
| Collision activation | the original game's timing | Colliders are registered exactly while the original game would have the object: at the activation (the constructor's registrations, held, in their order) and removed at the deactivation (r3-04 2) |
| Gameplay activation | the original game's timing | Update, gate, callbacks, sounds and layout-state writes only while active, i.e. from `orig_seen` to the original range leave |

## 2. One entity, one lifetime

A layout entry of a far class (`far_class()`: ART WORK, ART WORK ZONE, ART GADGET, ART GADGET ZONE without a link id,
STICK, JUMP_BOARD, DASHPANEL, SAVEPOINT) has ONE real guest object of its class. Code: `far_world/entity_range.cpp`,
`gekko/far_life_hook.h`, the native layout manager (`gekko/native_set_manager.cpp`).

| Moment | What happens (VERIFIED in the code; the guest functions named are the game's) |
|---|---|
| The camera first comes within the far range (after a layout pass, `extended_pass`) | **Built far, inactive.** The class's factory create and constructor run from the entry inside a *far run*: allocations from the far arena (guest 0xA0000000, outside the game's heap), on the arena's private stack, registers / random generator / task counter put back afterwards. Gadget::Gadget (native) does not bind the slot and links the task under no parent (the parent it was given is kept); the collider registrations 0x800C4F74 and the layout-state writes (Slot_FlagsSet 0x800CA298, FlagsClear 0x800CA284, SetAux 0x800C9D18, WriteMisc 0x800CA150) are **held** (recorded, not made); SE requests are not made; the holder fade-in 0x80160004 is not run (the model stays opaque); the model's frames are synced inside the run (0x8048C258). The constructor places the model: the entity is drawn. |
| Inactive | No update, gate or callback runs (not in the task tree), no collider is registered, the slot is not bound, nothing is written to the layout state. |
| `orig_seen`: TrySpawn 0x800CA8D8 admits the entry (`NativeObjectRange::FarPolicy::spawn_admitted`) and calls the factory create | **Activated in place of the create** (the create is hooked): the task linked under its parent as Task::Task links it (the parent's last child), the task counter +1, the slot bound (Slot_Bind 0x800CA0B8), then the held collider registrations and layout writes made in the constructor's order. Nothing is constructed. From now on it is the original game's object: the next update is its first (first-update one-shots happen now: ART GADGET / ART WORK / STICK state 0 -> 1, SAVEPOINT's state 0 read of the saved flag). |
| Active | The original game's object in every respect. |
| The original range leave: the gate marks it done (base gate 0x8015AC7C, ART GADGET's 0x800E43F0 after its fade-out), the scheduler 0x8004ECAC destroys its children and calls its deleting destructor | **Deactivated in place of the destructor** (the far classes' destructors are hooked) when every player is out of range (0x800C9D54), the entry may still have an entity (enabled, not held, not asked to leave, no data error, no restriction) and is within the far range, and the object is intact (class state word: ART GADGET +0x58 <= 1, ART WORK +0x68 <= 1, STICK +0x4C <= 1, SAVEPOINT +0x48 <= 2): its colliders removed (0x800C4AC4, reverse order), what its update made released as its destructor releases it (sound emitter 0x801D48FC, particle set 0x800CCB80, SAVEPOINT's second holder 0x800CDB44), its own bytes [+0x2C, size) and its holder's timers / bits / fade (+0x38..+0x48) put back as its constructor left them (DASHPANEL / JUMP_BOARD: also the two cool-down timers behind +0x40, 0x80169DF8), a hidden holder shown again (0x80162B00), the slot released (Slot_Release 0x800C9FD0, as Gadget::~Gadget), the task unlinked (as Task::~Task; parent kept), the task counter -1. SAVEPOINT's constructor child task (0x801198A4), destroyed by the scheduler with the object's children, is made again under it. It stays where it is, inactive, drawn. |
| Back within range | Activated again (the same object, the construction's side effects made again - the original game makes them at every spawn). |
| Destroyed for good: broken (state beyond intact), removed / killed, asked to leave, a layout reset | The destructor runs (the record is dropped first). When the entry may still have an entity, a new one is built far at the release (`slot_released`). |
| An original object built where the entry had no entity (the stage's first pass, a respawn right after a destruction) | Its construction is recorded (collider registrations, layout writes) and it is **kept as the entry's entity** (`adopt_pending`): deactivated at its range leave, activated again later. |
| Far range left (beyond 8.8x + 50) while inactive; AllLeave / restart / reset / unload; Scene reset 0x801EB624 | An inactive entity ends (its destructor in a far run). |

What the held side effects are for, and why replaying them is the original's behaviour: the original game runs the
constructor at every spawn, so a constructor's registrations and layout writes happen at every `orig_seen`; the
entity's activation makes exactly those, with the same arguments, at the same point of the same pass (VERIFIED for the
registration arguments: the world and the collider's shared_ptr, copied into the arena; 0x800C4F74 keeps a weak entry
made from it, the holder keeps the collider alive for the entity's whole lifetime).

### Per class (decompiles)

| Class | Create / ctor / dtor | Update-made state reset at a deactivation | Notes |
|---|---|---|---|
| ART GADGET (ZONE) | 0x800E4360 (ZONE 0x800E42D0) / 0x800E5934 / 0x800E56AC, 0x88 bytes | emitter +0x64, particle set +0x40, state +0x58, flags +0x80 (bit 3: leaving), hp +0x60, holder fade / blink | entries with a link id keep the original rule (their update follows the link switch) |
| ART WORK (ZONE) | 0x800E5E70 (0x800E5DE0) / 0x800E64FC / 0x800E6460, 0x90 | particle set +0x48, emitter +0x6C, state +0x68 | |
| STICK | 0x80121E94 / 0x80123044 / 0x80122DBC, 0x88 | emitter +0x68, particle set +0x50, state +0x4C | |
| SAVEPOINT | 0x801177D8 / 0x80118E08 / 0x801187E8, 0x58 | second holder +0x40 (the passed look), state +0x48, flags +0x50; the constructor's child task made again | its constructor's 0x200 is made at every activation |
| DASHPANEL | 0x800FF3D8 / 0x800FFC00 / 0x800FF894, 0x50 | the two cool-down timers | |
| JUMP_BOARD | 0x8010E8FC / 0x8010F0A4 / 0x8010ED38, 0x58 | the two cool-down timers | |

### Deliberate deviations (visual only)

- **No fade-in at `orig_seen`.** The original ART GADGET's constructor starts a 7-update fade-in from alpha 0
  (0x80160004); the entity's constructor ran long before, without it, and its activation builds nothing. The fade is
  presentation: alpha +0x44 and the holder bits are read only by the holder's own tick, alpha apply and fade end
  (0x80163394, 0x801601BC, 0x801600F4) and by the gate's faded test 0x8015FFDC, which matters only after a fade-out
  (VERIFIED, decompiles).
- **No fade-out before a deactivation.** The ART GADGET gate's fade-out runs as in the original (bits, alpha, the 7
  updates, the faded bit 10 that ends the object), but the alpha is not applied (0x801601BC is not run for an active
  entity's holder fading out while the entry keeps an entity): the parts stay in their record layers, opaque. Timing
  and the collider's lifetime are the original's. Counted: "fade-outs kept visible".

## 3. What was removed

| Removed | Why |
|---|---|
| The two-lives design of commit 9b47387 (a far life destroyed at `orig_seen`, the original built, the far life rebuilt at the release) | User, 2026-12-01: one persistent entity, no destroy-and-rebuild at an activation boundary (section 7) |
| The far list-node pools (pool swap around far runs) | They kept the game's pool history equal to OFF; not a requirement any more, and an entity that becomes active must use the game's pools (a far-pool node freed into a game pool, or the reverse, would be freed into the wrong allocator) |
| The UV-registry hold (0x801EB970 / 0x801EB860 not made in a far run) | Same reason; an entity's model now registers its UV animations at its construction and releases them at its destruction, like any model: a far UV animation runs (the two-lives trace measured UV jumps at `orig_seen`: 39 / 14 ART WORK hand-overs on `rec-play1`) |
| The renderer-side "rest draw" (drawing the original's fading parts opaque) | Concealment; not allowed without the user's approval. Built and measured in this session, not kept (section 7) |
| Earlier (commit 26fb252): `rng_isolation`, the sound hold B13, the far leave B2, the 256 MiB heap B8 | A far run draws nothing it keeps and requests no sound; an entity leaves by the original rule |

## 4. Measurement aids (Far World on unless said)

| Environment | Effect |
|---|---|
| `SHADOW_FAR_WORLD_TRACE=<file>` | JSON lines: eye per pass, entity built far / activated / deactivated / kept (adopt) / ended (why) / refused |
| `SHADOW_FAR_WORLD_HANDOVER=<file>` | per entity and frame around each activation / deactivation: parts drawn, lowest alpha drawn, pose (translation, rotation) and UV change of each part against the last drawn frame (`analyze_one.py`) |
| `SHADOW_FAR_WORLD_AUDIT=<file>` | every guest word of the image and the game's heap that a far run changed (snapshot before, compare after) |
| `SHADOW_FAR_WORLD_RANGE=<n>` | far range in multiples of the authored range (1..64, default 8) |
| `SHADOW_CHECK_LOG=<file>` (on and off) | the replay checkpoint (groups stage, rng, player, mission, camera; `gekko/replay_check.h`) every check interval; `SHADOW_CHECK_LOG_WORDS=1` adds the mission group's words |
| `SHADOW_HEAP_LOG=<file>` (on and off) | the game's own allocations and frees (no longer expected equal ON / OFF) |

## 5. Results

Exes: `.build\act9` (md5 44fd11c6, the one-lifetime code), `.build\act10` (46882fdb, + `SHADOW_CHECK_LOG_WORDS`),
`.build\act11` (0bdddc22, + `SHADOW_FAR_ARENA_FILL`, the deactivation without the out-of-range call), `.build\act12`
(d3939476, + `SHADOW_HEAP_FILL`), `.build\act29` (63b473bf, commit 21fc8c6: + erratum E7 and the fill bisection
filters - the delivered exe). Each later one adds only code that runs with Far World on or with a measuring variable
set; OFF code paths are the same in all of them (act29 OFF: every checkpoint of the four recordings identical to
act11 / act19 OFF).

### Gameplay: Far World ON equals OFF (checkpoints, `SHADOW_CHECK_LOG`, `cmpcheck.py`)

The checkpoint groups (`gekko/replay_check.h`): **stage** (stage, state, frame counter, mission timer, pause), **rng**
(the whole MT19937 state), **player** (P1 record: rings, score; position / rotation / velocity), **mission** (the
mission manager's first 0x40 bytes, hero / dark gauges, checkpoint reached, enemies defeated per team), **camera** (the
game camera's frame). Enemy positions and individual collision results are not digested separately: a different
collision result or enemy behaviour reaches rng, player, mission (defeats, gauges) or camera within the interval.

| Tape | Checkpoints ON = OFF | Notes |
|---|---|---|
| Westopolis gate tape | 315 / 315 (act9 and act11) | |
| Final Haunt gate tape | 119 / 119 (act9 and act11) | |
| `rec-play1` (Sky Troops, 602, Mad Matrix) | 154 / 419 whole lines; **every group but mission 419 / 419**; mission: the differing words are the mission manager's words 0, 2, 5, 6, 7 and in all 265 lines both values are guest heap pointers; every other mission word (state words, gauges, checkpoint, defeats) equal (act10, `SHADOW_CHECK_LOG_WORDS=1`) | internal layout only: the mission manager keeps pointers to heap objects the stage-602 load allocates, at other addresses because the allocation history differs (accepted, section 7.3) |
| `rec-west1` (the user's Westopolis run to the goal, 239 checkpoints) | **239 / 239 with 4 jets (act29 and act30, no heap fill; digest 2ED869A3 both) and with the retail 3 jets (act30, EF7E2750 both)**; before erratum E7: 177 / 239, player and camera from 178 s (act11) | the divergence was BK_SOLDIER reading its never-written look-at byte +0x359 (erratum E7, section 9): its stale heap contents differ because the allocation history differs. Found by bisection: zero-filling allocation 992900 alone, then byte 0x359 alone, restores ON = OFF |

### The hand-over as drawn (`SHADOW_FAR_WORLD_HANDOVER`, `analyze_one.py`; "seen": drawn in the frames before and after)

| Tape (act11 / act9) | Activations seen | Deactivations seen | Frames without a draw, alpha dips, pose jumps |
| `rec-west1` | 383 ART GADGET, 38 STICK, 10 JUMP_BOARD, 3 DASHPANEL, 3 SAVEPOINT | 16 ART GADGET, 3 STICK | 0, 0, 0 |
|---|---|---|---|
| Westopolis | 155 ART GADGET, 15 STICK, 10 JUMP_BOARD | 11 ART GADGET, 2 STICK | 0, 0 (lowest alpha 1.000), 0 (largest change 0) |
| Final Haunt | 57 ART GADGET, 6 STICK, 3 DASHPANEL | - | 0, 0, 0 |
| `rec-play1` | 33 ART GADGET, 171 ART GADGET ZONE, 143 ART WORK, 22 ART WORK ZONE, 15 DASHPANEL, 4 JUMP_BOARD, 7 SAVEPOINT, 29 STICK | 8 + 2 + 22 + 1 + 2 | 0, 0, 0 |

UV translations keep moving through a hand-over where the material scrolls (JUMP_BOARD / DASHPANEL arrows, some ART
WORK): the far object registers its UV animation at its construction now, so the scroll runs before and after.

Entities on the tapes (act9 stderr): Westopolis 487 built far, 243 activations, 189 deactivations, 25 originals kept,
34 destroyed for good while active (31 broken); Final Haunt 968 / 100 / 63 / 161 / 6 (5 broken); `rec-play1` 607 / 504
/ 474 / 63 / 11 (7 broken). Inside far runs: 0 effects, 0 random draws on all three. SAVEPOINT child tasks made again: 2
/ 1 / 5; children lost 0.

### Pictures (1920x1080, `shots9.ps1`, `shotdiff.ps1`; `.build\rd-scratch\shots\`)

Every frame of render frames 518-533 (Westopolis: the ART GADGETs of slots 171 / 172 activated at game frame 525),
2062-2077 (deactivations of slots 200 / 650) and 2582-2597 on `rec-play1` (ART GADGET activations, ART WORK
deactivations), for this branch ON (act10), this branch OFF and the two-lives build ON (act7, 77c9406c). Per-pixel
comparison (any channel > 24): around the activation, this ON and the two-lives ON are identical in frames 518-523 and
530-533 and differ only in 524-529, 47-63 pixels inside x 893..941, y 418..444 - the two-lives build's 6-update fade-in
of the original (the trace: alpha from 0.145) - while this ON draws the same object opaque throughout (sheet
`s10-wp-518-sheet.png`: columns two-lives ON | this ON | OFF). On `rec-play1` (2582-2597) the two
builds differ most in 2587-2590 (1,351-1,571 pixels in x 893..1081: the fade-ins of slots 538 / 539 / 424 / 425 in the
two-lives build), and the trace of this build shows those activations drawn at alpha 1 in every frame. The
deactivation window 2062-2077 shows no difference between the builds before the deactivated objects leave the view.
The pictures of `s10-wp-2062` and `s10-rp-2582` mostly show the player in front of the hand-over: the numeric trace
(previous table) is the frame-exact proof; the pictures confirm it where the objects are visible (Westopolis 518).

### Tests

`far_world_activation_tests` (reference interpreter, `act_test15.log`): classification; Far World off installs nothing
and leaves every seam empty; the far arena; inert before `orig_seen` (no bind, flag, collider, task parent, game-heap
allocation, random draw); (E) `orig_seen` activates the same object in place of the create (bound, linked under its
parent, collider registered, 0x200 written, nothing constructed); (F) the range leave deactivates it in place of the
destructor (collider removed, slot released, task unlinked, nothing replaces it); (H) back in range the same object is
activated again. Expectations changed on purpose (user, 2026-12-01): (E) used to compare image and heap with an OFF run
after a destroy-and-rebuild, (F) used to expect a new far life at the release.

### Far World OFF: the gate, 12 / 12 bit for bit

`wt-fix-shoes\tools\native\gate.ps1 -Env SHADOW_RETAIL_SHOE_JETS=1`: act10 (`.build\gate\a10\result.json`) PASS, 12
checks equal the references (Westopolis state 6d9d956eec70, behaviour 1c58e3df08dd, behaviour_diff --exact PASS, audio
c64ee7883f980f73, screenshots 5ff173d70e8e (10); Final Haunt state 46e94ea3142c, audio fa2abc800651039e). act11 (`.build\gate\a11`): PASS, the same 12 values.

### Speed (exclusive A/B, `ab_tape.ps1`; `ab_metrics.py`: median [min..max])

| Comparison | Game-thread CPU s | Cycles G | Peak resident MB | Guest committed MB | Verdict |
|---|---|---|---|---|---|
| Westopolis x10, OFF: step 14 (e3c2d198) -> act10 | 20.922 [20.719..22.547] -> 20.906 [20.672..21.031] (-0.07 %) | 62.69 -> 62.56 (-0.21 %) | 217.0 -> 217.0 | 24.0 -> 24.0 | not slower (inside the spread) |
| Final Haunt x5, OFF: step 14 -> act10 | 7.750 [7.719..7.797] -> 7.719 [7.656..7.766] (-0.40 %) | 23.14 -> 23.09 (-0.20 %) | 211.6 -> 213.0 | 24.0 -> 24.0 | not slower |
| Westopolis x5, Far World ON: step 14 -> act10 | 37.344 [37.234..37.656] -> 22.453 [22.062..22.594] (**-39.9 %**) | 111.92 -> 67.13 (-40.0 %) | 454.4 -> 224.0 (-50.7 %) | 256.0 -> 25.3 | faster, outside the spread |
| Westopolis x5, act10 OFF -> ON (the cost of Far World ON) | 20.516 [20.391..20.625] -> 22.469 [22.266..22.594] (+9.5 %) | 61.51 -> 67.25 (+9.3 %) | 216.8 -> 224.1 | 24.0 -> 25.3 | |

Package T measured Far World ON at +84 % game-thread CPU on step 14 (38.32 vs 20.84 s); with one inactive entity per
entry (no collider in the pair pass or the query lists, no update before `orig_seen`) it is +9.5 %. Headless runs draw
on the game thread and do not pace frames: render-thread time and frame-time stability are not measured by these
runs; retired instructions are not counted by the tools (cycles are).

### Memory safety

- **Far arena:** 0 failed allocations, 0 foreign frees on every run (stderr summary). `SHADOW_FAR_ARENA_FILL=0xA5`
  (every arena block filled when handed out) leaves every checkpoint of Westopolis (315), Final Haunt (119),
  `rec-play1` (419) and `rec-west1` (239) as without it: nothing built far reads memory it did not write.
- **Game heap:** `SHADOW_HEAP_FILL=0` in both runs makes `rec-west1` ON = OFF (239 / 239): the one gameplay difference
  found comes from a read of uninitialised game-heap memory somewhere in the game (not identified yet; section 6). The
  same fill also changes the camera group of an OFF run against an unfilled OFF run from the first checkpoint: the
  original game itself reads uninitialised heap memory.
- The audit (`SHADOW_FAR_WORLD_AUDIT`) and the heap log remain for finding the reader.


## 6. Open

- **Erratum E7 is on in both modes** (the user's decision, 2026-12-01; docs/GAME_ERRATA.md E7): with Far World only,
  `rec-west1` matched with 4 jets but not with the retail 3 (the original's stale byte made that soldier aim there).
- **Other stale readers.** E7 is the only reader the four recordings exposed (VERIFIED by the bisection: one
  allocation, one byte). Any other original read of unwritten heap memory can still make Far World ON differ from OFF
  on another run; the method (section 9) finds each one.
- **Enemy and collision digests:** the checkpoint has no per-enemy or per-collision group; differences reach rng /
  player / mission / camera (section 5). A dedicated digest was not added.
- **Retired instructions, render-thread time, frame-time stability** are not measured by the headless A/B.
- **State outside the object at a reactivation** (section 7.3): not reset beyond the listed members; INFERRED harmless
  for these classes.
- **Mad Matrix, the event / link-switch classes and stages without a tape** were covered only through `rec-play1`.
- **Savestates** with Far World on do not carry the entities' native book-keeping (the arena region is saved).
- **Other pools.** Far constructions now use the game's list-node pools (and the arena past their capacity); the
  pools' exhaustion only moves later nodes to operator new.

## 7. The hand-over: options and trade-offs

### 7.1 What the original does at the hand-over (VERIFIED, decompiles, record r2-02 5.6)

Of the far classes only **ART GADGET (ZONE)** fades; the two holder fade starters have one caller each:

| Step | Address | What it does |
|---|---|---|
| fade-in start | 0x80160004, the ART GADGET constructor's last call | holder +0x3C bits 7 (fading) and 9 (in), alpha +0x44 = 0, step +0x48 = 0.15 |
| fade-out start | 0x80160078, from the gate 0x800E43F0 (every player beyond range + 50; one-way: object +0x80 bit 3) | bits 7 and 8, clears 10; alpha keeps its value (1.0) |
| tick | 0x80163394 (update, no dt) | alpha +/- 0.98 x 0.15 = 0.147: 7 updates each way; in: >= 1 -> fade end 0x801600F4; out: <= 0 -> bit 10, the gate then ends the object |
| alpha apply | 0x801601BC (tick) | first call: every part clump from its world into layer 10 `_AL_`, holder bit 6; part colour data +0xC = alpha x 255 and its bit 1 |
| fade end | 0x801600F4 | parts back to their record layers (0x80163C14), bit 1 and bit 6 cleared |
| render callback | 0x801645D0 (per atomic) | colour data with bit 2 and without bit 0: outside a fade clears rpGEOMETRYMODULATEMATERIALCOLOR; in a fade sets it and writes the alpha into the shared materials |

### 7.2 Options weighed

| Option | Gameplay = OFF | Lifetime | Fade at the hand-over | Pose / UV phase | Cost / risk |
|---|---|---|---|---|---|
| Two lives (commit 9b47387): far life destroyed at `orig_seen`, original built, far life rebuilt at the release | yes, and the heap history identical too (VERIFIED then) | two objects per entry, destroy-and-rebuild at every boundary | the original's: ART GADGET fades in from 0 and out to 0 (measured below) | pose continuous; UV phase jumps (far life without UV registration) | rejected by the user (replacement objects) |
| Two lives + a renderer "rest draw" of the fading parts | yes | as above | hidden in the renderer | as above | concealment: rejected without approval. Measured: 0 dips on all hand-overs it covered, but drawn at `_AL_`'s time |
| Two lives + the fade skipped in the guest (step 14's B6) | not measured | as above | none | as above | still replacement objects |
| Migrate the far object into the game heap at `orig_seen` | INFERRED yes | one object, moved | none | continuous | every pointer into the object graph rewritten (the 600+ outside words of the earlier audit included); a conservative scan can hit data; no benefit once heap equality is not required |
| One life from the far spawn on the game heap, gameplay held (step 14's shape) | no in step 14 (the update ran from the far spawn) | one | none | continuous | the game's 24 MB heap would hold every far object (step 14 needed a 256 MiB heap) |
| **One life, built in the far arena, activated / deactivated (this branch)** | **yes, measured (section 5)** | **one object per entry for the stage** | **none (deviation 2)** | **continuous (measured)** | allocation history differs from OFF (accepted by the user); update-made state is reset per class at a deactivation (section 2) |

Measured in this session on the two-lives build (exe md5 77c9406c, `SHADOW_FAR_WORLD_HANDOVER`, `analyze_ho.py`,
Westopolis): of the 208 ART GADGET hand-overs at `orig_seen`, 159 windows showed the fade (lowest alpha 0.145; 155
were drawn on both sides of the switch); 12 fade-outs before the release were seen at alpha down to 0; no pose jump on any class; UV jumps at
`orig_seen` on `rec-play1` (ART WORK 39, DASHPANEL 6, SAVEPOINT 1). The rest draw removed the dips (0 of 155) - and was
then withdrawn (concealment).

### 7.3 Trade-offs of the chosen design

- **Allocation history.** An entity's construction happens at the far spawn in the arena; at `orig_seen` nothing is
  allocated on the game's heap, where OFF allocates the object, its holder, clones and shapes (VERIFIED: 1,561 ART
  GADGET-constructor allocations in `orig_seen` frames on `rec-play1`, `ctor_allocs.py`). Every later game allocation
  can sit at another address with other stale bytes. Accepted by the user; what this can change in gameplay is a read
  of uninitialised memory (r3-05: ELEC_WALL +0x74..+0x7C) - see section 6.
- **State at a reactivation** equals a fresh construction only for what the deactivation puts back (section 2, per
  class). State outside the object, its holder's timers and the listed members (e.g. a motion's phase in a holder's
  motion list) keeps its value: INFERRED harmless for these classes (their motions are stopped at the start key in the
  constructor, 0x80160344 / 0x80160D44, and only a broken object plays one - and a broken object is destroyed).
- **Broken objects are destroyed** (as in the original); their entry gets a new entity when it may.

## 8. History

The two-lives design (far life + original object, heap history identical to OFF) is commit 9b47387 and its
ACTIVATION.md; its measurements (sections 5 of that version) remain valid for that commit.

## 9. Game-heap history and stale reads (rec-west1, 2026-12-01)

Far World changes the game heap's allocation history (A4: inactive entities live in the far arena, nothing is
constructed at `orig_seen`). The original game reads some memory it never wrote; what it reads is then the heap's
stale contents, which depend on that history. `rec-west1` diverged from 178 s for that reason (VERIFIED: equal with the
whole heap zero-filled in both runs).

### 9.1 The shadow reservation (tried, not delivered: branch `rewrite/ds-activation-shadow`, commit 03a2a6b)

Idea (the coordinator's preference): make the game heap's history the original's while keeping one entity - at
`orig_seen` the class's own create runs for real and builds a never-drawn, never-updated **twin** holding exactly the
original's game-heap blocks; the twin's own destructor runs at the deactivation. Built and measured on `rec-west1`
with full heap logs (`SHADOW_HEAP_LOG_FULL`, `heapcmp.py` against OFF); each step moved the first difference later:

| Step | First heap record ON != OFF (frame) |
|---|---|
| twin construction (pools, UV registry, slot bound to the entity, the twin's collider registrations made with the entity's colliders) | 22,299 (frame 52) |
| twin's model stays in the worlds; its part roots take the entity's place on RenderWare's dirty-frame list, with the entity's transforms and dirty flags (hook on `_rwFrameSyncDirty` 0x8048C3A4) | 29,558 (126) |
| fade world moves and model releases made on the twin's holder; update-made members (emitter, particles) released inside the twin's destructor, in its order | 43,507 (408) |

It stops there for a structural reason: **the collision world holds the registered colliders, and the registered
colliders are the entity's.** The original's collider objects are referenced by the collision world while registered
and are freed by the object's own `+0x30` release after its holder is gone; the twin's colliders were never registered
(registering them would route every hit to the twin, which never updates - gameplay would break), so they die earlier,
inside the holder's collider clear, and every later allocation lands elsewhere. Making the twin's colliders the
registered ones means re-targeting their owner, shape and frame references to the entity - per collider type, deep in
code we do not own - and the same kind of problem follows for every other system that keeps references to the
registered object (effects, sound emitters by address, contact records). A twin also costs a second construction per
activation and a per-frame mirror. Not delivered; kept on the side branch for reference.

### 9.2 The reader, fixed: erratum E7 (delivered)

`SHADOW_HEAP_FILL=0` with `SHADOW_HEAP_FILL_RANGE=<a>-<b>` (only the allocations numbered [a, b), MSL malloc and the OS
heap together) bisected the allocations of a Far World ON run of `rec-west1` against the OFF checkpoints (player
group): **one allocation, number 992900**, a 0x438-byte `M` block from 0x8018CAD0 at frame 10459 - BK_SOLDIER's create.
`SHADOW_HEAP_FILL_BYTES=<a>-<b>` then bisected its bytes: **byte 0x359 alone** restores ON = OFF on every checkpoint.
The decompiles: BK_SOLDIER's constructors (0x8018CCEC -> base 0x8018CDB0) never write +0x359; its AI states store 0 /
1 there (0x8017F5EC, 0x8017FA80 and their siblings); its head-bone callback 0x8018F9E4 (node 0x15, registered by
0x8018E3BC) reads it every frame and, when nonzero and the target is in sight (0x8018D4D4), turns the head toward the
target - so the soldier's aim, and what its shots do to the player, follows a stale heap byte until the first state
stores it. Erratum E7 (docs/GAME_ERRATA.md) clears the byte at the base constructor's entry. First delivered with
`--far-world` only (act29); with the retail 3 shoe jets `rec-west1` then still diverged from 178 s - not a second
reader: the same byte, whose stale value in the original is nonzero in that configuration (Far World ON without E7
equalled OFF there, OFF with E7 equalled ON). The original's result depends on heap contents the jet count alone
changes, so the user chose E7 in both modes (act30, commit 0f4a527): `rec-west1` 239 / 239 with 3 and with 4 jets.

### 9.3 Acceptance of the delivered exe (act29, md5 63b473bf, commit 21fc8c6)

- Gate, Far World OFF, `SHADOW_RETAIL_SHOE_JETS=1`: **PASS 12 / 12** (`.build\gate\a29\result.json`).
- Checkpoints ON = OFF: Westopolis 315 / 315 (3957335F), Final Haunt 119 / 119 (320C2786), `rec-west1` 239 / 239
  (2ED869A3), `rec-play1` every group but mission 419 / 419 (mission: the pointer words only, as before; ON 0C4B35A8 /
  OFF D0E045EB, both identical to act11's).
- A/B Westopolis Far World OFF x10 vs step 14 (e3c2d198): cycles 61.41 [61.16..62.29] G vs 61.73 [61.36..62.11] G
  (+0.52 %, spreads overlap), CPU 20.47 vs 20.63 s, peak resident 217.0 vs 217.0 MB.
- A/B Westopolis Far World ON x5 vs step 14 ON: cycles 112.01 [111.86..137.39] G vs 67.32 [67.03..67.60] G (-39.9 %),
  CPU 37.55 vs 22.42 s (-40.3 %), peak resident 454.7 vs 223.7 MB, guest committed 256.0 vs 25.3 MB.
- This exe OFF vs ON x5: cycles +9.4 % (61.73 -> 67.55 G), peak resident +3.1 %.

### 9.4 E7 in both modes (act30, md5 d915e381, commit 0f4a527)

- `rec-west1` ON = OFF: 239 / 239 with 4 jets (2ED869A3) and with the retail 3 jets (EF7E2750). Westopolis, Final
  Haunt, `rec-play1`: every checkpoint identical to act29 (ON and OFF).
- Gate (`SHADOW_RETAIL_SHOE_JETS=1`): 10 / 12 - the two state.json memory digests change by E7's cleared bytes
  (docs/GAME_ERRATA.md E7); behaviour, audio and screenshots equal. With `SHADOW_ERRATA_E7=0`: 12 / 12.
- A/B Westopolis Far World OFF x10 vs step 15 (fcee6b64): cycles 62.34 [61.69..66.09] G vs 62.75 [61.99..65.93] G
  (+0.67 %, spreads overlap), CPU 20.84 vs 20.92 s, peak resident 216.8 vs 217.0 MB: not slower beyond the spread.

## 10. The ELEC classes and the land's far range (branch `rewrite/ds-far-classes`, 2026-12-02)

Record: `distance-streaming-re\r4-03-dev-vs-shipping-and-circuit-door\README.md` (rules R1-R4), the pop-in oracle
(`POPIN_ORACLE.md`). Decompiles: `H:\ShadowTheHedgehogDiskGC_Extract\ghidra\decomp`. Code: `far_world/entity_range.cpp`
(`kClassLives`, `may_live`, `within_far_range`, `switch_closed`), `gekko/far_world_hook.h` (`point_land_shown`),
`scaffold/rw_driver/far_world.cpp` (`far_world_point_land_shown`).

### 10.1 Three more far classes (VERIFIED in the decompiles unless marked)

| Class | Create / ctor / deleting dtor / update, size | State word (intact) | Holder | Constructor side effects (all made inside the far run) | Placed again at a deactivation |
|---|---|---|---|---|---|
| ELEC_BARRIER | 0x80263BC0 / 0x8026401C / 0x80263F88 / 0x80263E58, 0x50 (vtable 0x8054D094) | +0x48: 0 closed (intact); 1 opening -> Slot_Remove 0x8015AB78 | +0x3C | entry reads (0x800CA2FC / 0x800CA2BC / 0x800CA248 / 0x800CA1A4: position, rotation, link -> +0x40, type -> +0x30); model holder from BARRIER.BIN (0x801641F4); colliders per type (0x801623AC -> 0x80162468 -> 0x800C85DC: each registered with 0x800C4F74, held); the collider attribute 0x30301 / 0x30302 (vcall +0x58 = 0x800C0C78: a word in the collider's shape, not a sound); the switch read (0x800CBA84 -> 0x80169430); ApplyMatrix 0x80263C44 | none: its pose never changes (0x80263C44 rebuilds the same matrix every update) |
| ELEC_FIREWALL | 0x801F68EC / 0x801F75F8 / 0x801F7268 / 0x801F7024, 0xB8 (vtable 0x80543364) | +0x50: 0 wait, 1 rise, 2 settle, 3 rest (intact); 4 broken -> fragments 0x801F6970, Slot_Remove | +0x4C | entry and misc (0x14 bytes: scale x/y/z, search range, initial Y); holder from FIREWALL.BIN; colliders (0x801622EC: by name -> 0x80162468 -> 0x800C85DC -> 0x800C4F74, held) and their scale / offset (0x80161BB4 / 0x80161B24); a motion of the holder with two member callbacks (0x80054EF8: writes the motion object only; ticked by the holder's tick, which only the update runs); pose 0x801F6B00 | 0x801F6B00 (holder matrix from +0x54), 0x801F6DD4 (collider offsets from +0x54) |
| ELEC_BIGBLOCK | 0x80158A10 / 0x8015922C / 0x8015918C / 0x80158F58, 0x70 (vtable 0x8052BE24) | +0x5C: 0 wait, 1 move, 2 settle, 3 rest (intact) | +0x54 | entry and misc (0x1C bytes); holder from BIGBLOCK.BIN; colliders when misc word +0x48 != 0 (0x801622EC as above, held; scale / offset 0x80158D68); pose 0x80158A94 | 0x80158A94 (holder matrix from +0x60) |

None of the three constructors reaches the random generator (factories.tsv `rng_reach` empty), makes a task, an effect,
a sound request or a layout-state write (Slot_WriteMisc 0x800CA150 is in ELEC_BARRIER's ResetFromOwner 0x80263D34, which
only the layout's restart calls on a live object). Their updates (sounds 0x7242 / 0x723D, the player-distance triggers
0x80158C88 / 0x801F6CF4, the switch poll, Slot_Remove) run only while the entity is active, i.e. as in the original.

**Resources** (coordinator's note on r5-01 S1b, the gadget TXD purge): an entity is built by the class's own constructor
from the stage's own resources, the same ones the original object uses at `orig_seen`; it never makes a model the stage
did not request. For the three classes in Mad Matrix (`r5-01 _scratch\adb_purge.tsv`): DE0403BARRIER1-3.ADB (96 frame
references) and DE0000FIREWALL3.ADB (16) are not in the archive TXD (resolved elsewhere), DE0000BIGBLOCK1-4_1.ADB keep
48 of 64 frame textures and resolve 16 elsewhere: no frame texture is purged (VERIFIED from the table).

### 10.2 The rules

- **R1 (one entity, ClassLife).** As the eight first classes (section 2), with the class's holder offset
  (`ClassLife::holder`; the first eight have +0x38) and, for the two classes whose update moves the model, the
  placement functions run after a deactivation put the state back (`ClassLife::place`, as a far run, so the model's
  frames are synced inside it). A broken FIREWALL (state 4) or an opening BARRIER (state 1) is not intact: destroyed for
  good as the original destroys it (both Slot_Remove themselves, so the entry gets no new entity).
- **R2 (switch, ELEC_BARRIER).** An entity exists only while switch[entry link] is not 1 (`switch_closed`: a read of
  the table the getter 0x800CBA84 returns - its holder cached at 0x805EF7A0, words at table + 8 x link). Before the
  table's holder exists no entity is begun (the getter would make it, and register its static destructor, inside a far
  run). An inactive entity whose switch becomes 1 ends at the next pass ("switch"). An active one opens and removes
  itself as in the original; a deactivation is refused when the switch is 1.
- **R3 (the land's far range).** `FarRange::Land`: the entry is within the host horizon of the published view
  (`far_render.h`: the stage's farthest corner from the eye, so every point of the stage) and the land at its position
  is shown from the current eye region (`far_world_hook::point_land_shown`: some non-whole-stage, non-backdrop block
  whose BDT box holds the point is in the guest's current mask, or is drawn by the host there - not forced out by
  BlockChange, V3, not co-located with an eye region, V5; a point in no such box is shown). The entity ends when its land
  stops being shown ("region") and is built again when it is shown. Without a published view (the DEV exe: legacy
  renderer, no Far World land) Land falls back to 8x the authored range.
- **R4** unchanged: activation at `orig_seen`, deactivation at the original range leave, gameplay ranges untouched.

### 10.3 The circuit-board door of Mad Matrix (VERIFIED live, `rec-dev1`)

- **Census** (DEV exe, `GEKKO_CALL_CENSUS` on the 44 creates of every class placed in stg0403 plus ELEC_BARRIER's
  constructor and destructor, `r3` word 0 = entry; slots 0x809A6288 + 0x20 x index): ELEC_BARRIER cmn #8 created at
  game time 48.27 s and destroyed at 63.87 s (opened: its switch, link 1), cmn #55 created at 73.63 s and destroyed at
  103.18 s; ELEC_WALL cmn #16-#24 (the 3 x 3 crystal-wall grid, links 2 / 3) at 57.40 s; ELEC_ACCESS cmn #63 at 85.62
  s and 100.92 s. Far World ON and OFF give the same census. **No layout object of any stg0403 class is created
  between 109.2 s and the end of the tape (149 s)**: the F8 point at 125.96 s marks no spawn; at that moment the player
  stands on the terminal bridge (pictures, frames 7100-7160).
- **Pictures** (1920 x 1080, step 18 shipping `--far-world` vs this branch's exe fc3, same tape and frames): at render
  frame 2400 (stage clock 0:08.44, the corridor start) the yellow circuit-pattern door at the corridor's end -
  ELEC_BARRIER cmn #8, BARRIER.BIN, its ADB circuit pattern - is drawn by fc3 and absent in step 18; by frame 2960
  both show it (step 18 builds it at 100 x 10 = 1,000 units); it opens with the white flash of its state 1 at frames
  3360-3400 in both. `.build\fc-scratch\door_before_after.png` (crops), full frames `.build\fcruns\door-fc3-on\s-2400.png`
  and `.build\fcruns\bar-ship-on\s-2400.png`. The identity is therefore ELEC_BARRIER (r4-03's ranking 1), entry cmn #8
  rather than #55 (#55 is never in view on this tape: frames 3700-4140 are equal ON / OFF but for the shaft's far land).
- The green "barrier set to keep out any intruders" (frames 3530-3760) is the ELEC_WALL crystal grid assembling after
  its ELEC_WALLSWITCH fired - gameplay, not a range spawn.
- **ELEC_WALL stays at the original rule** (VERIFIED): its constructor 0x801F9CA4 draws the random generator four times
  (0x8040FAE0 at 0x801F9EC0 / 0x801F9F0C / 0x801F9F34 / 0x801F9F5C: fly-in spin axis and speeds), so a construction
  that is not made at `orig_seen` changes the random sequence; and it places its model and collider from members
  +0x74..+0x7C that nothing writes before its switch fires (r3-05 finding 6), so its pre-trigger pose depends on stale
  heap bytes. Making it far needs the four draws made again at the activation (the constructor's own code path) and an
  erratum that defines +0x74..+0x7C - both are decisions for the user.

### 10.4 Results (exe fc3, md5 e4fa5115, commit of this section's code a0ad68e)

- Gate, original path (`SHADOW_RETAIL_SHOE_JETS=1`, `SHADOW_ERRATA_E7=0`, `SHADOW_ERRATA_E8=0`, passed in-process as an
  array; every run's errata line E7 c=0, E8 off): **PASS 12 / 12**.
- Gate, modern path (`SHADOW_RETAIL_SHOE_JETS=1`): 10 / 12 equal to the references; the two state.json digests are the
  current modern ones, Westopolis 3180204493e7 and Final Haunt 4700079a19a9 (E7 c=6 / 8).
- Far World ON = OFF (checkpoint logs): Westopolis tape 315 / 315, Final Haunt tape 119 / 119, `rec-west1` 239 / 239 with 3 and with 4 jets, `rec-madmatrix1` 469 / 469, `rec-play1` every group but mission (84 lines, the mission manager's pointer
  words as before), `rec-dev1` as recorded (4 jets) 139 / 139 recorded checkpoints matched ON and OFF, ON = OFF 199 /
  199 lines. fc3 ON equals step 18 ON on every line of Westopolis, Final Haunt, `rec-madmatrix1` and `rec-play1`.
- Hand-over (`SHADOW_FAR_WORLD_HANDOVER`, `.build\fc-scratch\analyze_ho.ps1`): ELEC_BARRIER 7 and ELEC_BIGBLOCK 13
  activations seen (drawn before and after) on `rec-madmatrix1`, `rec-play1`, `rec-dev1`: 0 frames without a draw, 0
  parts lost, 0 alpha dips, 0 pose jumps. No ELEC_FIREWALL hand-over happens on these tapes. For the first eight
  classes the analyzer's figures are identical to step 18's traces (same tapes).
- Speed (exclusive A/B, Westopolis, vs step 18 md5 83254e69): OFF x10 cycles 61.23 [60.99..61.56] G -> 61.27
  [61.12..61.58] G, CPU 20.43 -> 20.46 s (inside the spread); ON x5 cycles 66.89 [66.81..67.61] G -> 67.23
  [66.95..67.52] G (inside the spread). Westopolis has no ELEC class: the added cost there is the per-candidate class
  pointer. Mad Matrix (`rec-madmatrix1`, not exclusive): 564 entities built far vs 54 (the 59 ELEC entries are built at
  every layout load / restart: 502 ended by layout resets), arena peak 178,720 vs 17,632 bytes, peak resident 232.6 vs
  231.5 MB; inside far runs 0 effects, 0 random draws.
- Pattern phase: the barrier's circuit pattern runs from its construction (stage start), not from `orig_seen`, so its
  phase differs from step 18's (pixels of the door only; INFERRED presentation, checkpoints equal).

### 10.5 ELEC_BOMB (the Dark mission's 30 bombs; user request 2026-12-02)

Review gate (VERIFIED in the decompiles: create 0x802642A8 (0x60), ctor 0x8026484C, vtable 0x8054D108: dtor 0x80264794,
update 0x802645E4, proximity 0x80264478):
- **Constructor:** entry position / rotation reads (0x80264430); the model holder from ELECBOMB.BIN (+0x38); the
  entry's aux record ElecBombData made when the entry has none (8 bytes, 0x80264ADC) and set with SetAux 0x800C9D18 - a
  layout-state write, held in the far run and made at the activation like the other classes' writes; with an aux the
  defused flag is read from it; part visibility callbacks (0x8015FE5C with 0x8026432C); a particle / material object
  (0x80166ED8, 0x8016A0E4); a **mission marker** (0x802B4660 -> 0x802B50C4: a marker clump and a task 0x8004E65C
  under the HUD's task, range 1,200, enabled), placed by 0x80264388. **No** random draw, no link switch, no mission
  counter, no target list, no nearest-character check, no sound in the constructor.
- **Update (only while active, i.e. as in the original):** within 150 units of the nearest character (0x80264478,
  score 0x35) state 0 -> 1 (SE 0x7248); state 1 -> 2: the mission counter (0x80074060 -> vcall +0x24), marker off,
  aux defused = 2, entry killed (0x800C9C44), camera shake, HUD flash. A defused bomb is destroyed for good (state > 0
  is not intact; the entry is killed, so it gets no new entity).
- **Gate result:** passes, with one addition: the marker's task is made under a live parent, so in the far run it is
  made parentless (as every far-run task). Before this change such a task stayed parentless after the activation, so
  it would never run (no marker within 1,200 units in Far World ON). **Generic fix (all classes):** the Task::Task hook
  keeps the parent it took away; the activation links each such task under its parent after the object (the
  constructor's order), the deactivation unlinks it again (the original's destructor destroys it with the marker),
  the task counter follows; an inactive entity's end destroys such a task only while its arena block is still live
  (a member's task is already destroyed by its owner). Before ELEC_BOMB the same happened for 6 tasks of the ELEC
  classes in Mad Matrix (the trace's "orphan" lines, return addresses 0x800504CC / 0x8004F4B8); the first eight classes
  make none (Westopolis, Final Haunt: 0).
- **ClassLife:** {create 0x802642A8, dtor 0x80264794, 0x60, state +0x40 <= 0, holder +0x38, Land, no switch, no
  re-placement (pose fixed)}.

Results (exe fc4, md5 ce4dbadf, merged with ds-integration 9b8c62b):
- All 30 placements (nrm #58-#86, #162) get an entity at every layout load of Mad Matrix (`rec-madmatrix1`: 342 far
  builds across its restarts, 18 originals adopted at stage start); oracle: ELEC_BOMB 0 pop-in placements (before: 30
  of 30, gap median 22,969 / max 27,083 units, an upper bound without occlusion).
- Gates: original PASS 12 / 12 (E7 / E8 off, array env); modern 10 / 12 with the current digests 3180204493e7 /
  4700079a19a9. Far World ON = OFF: Westopolis 315 / 315, Final Haunt 119 / 119, `rec-west1` 239 / 239 (3 and 4
  jets), `rec-madmatrix1` 469 / 469 (stage, rng, player, mission, camera), `rec-play1` all but the 84 mission pointer
  lines (as before), `rec-dev1` 199 / 199 and 139 / 139 recorded. Hand-over: ELEC_BOMB 30 activations, 12 seen: 0
  missing frames, 0 parts lost, 0 alpha dips, 0 pose jumps. Constructor tasks linked at activations: 19.
- Speed vs step 19 (md5 3a0a3303), exclusive Westopolis: OFF x10 cycles 60.93 [60.88..61.45] -> 60.97 [60.80..61.53] G;
  ON x5 67.11 [66.99..67.27] -> 66.86 [66.62..67.19] G: inside the spread. Mad Matrix arena peak 439,904 bytes (step 19:
  178,720).

### 10.6 Every far class follows the land; BREAK_BLAST (Westopolis roadblocks; user report 2026-12-03)

Diagnosis: `distance-streaming-re\r9-westopolis-roadblock-popin\REPORT.md`. The "roadblocks" are BREAK_BLAST (0x001C,
BLASTBREAK.BIN; 6 placements in stg0100 cmn) and ART GADGET records `barricade` / `block`. BREAK_BLAST had no far life
(not in `kClasses`), so it kept the original 100 x range (400-600 units) under a land drawn to the horizon; the first
eight classes had 8 x their authored range (2,400-11,200 units for the Westopolis props), still short of the horizon.
A finite multiple of the authored range is a stand-in for the land's own visibility, so both were pop-in by design.

- **BREAK_BLAST** (VERIFIED in the decompiles): create 0x800ECD2C (new 0x48, task group 0xB), ctor 0x800ED378, vtable
  0x80525B58, deleting dtor 0x800ED020, update 0x800ECFA0. Constructor: entry transform into +0x30 (0x800ECF14:
  0x800CA2FC / 0x800CA2BC), state +0x40 = 0, holder +0x38 from BLASTBREAK.BIN (0x800CE7D8), collider and hit callback
  0x800ECDB0 through 0x801622EC (the same path as ELEC_FIREWALL / ELEC_BIGBLOCK / ART GADGET, held while inert), pose
  0x800ECEC8. No random draw, effect, sound, task or layout-state write. Update (only while active): state 0 -> 1;
  state 2 (set by the callback on a class-0x10 attack, score 0x17) -> Slot_Remove 0x8015AB78. Intact: state <= 1; pose
  never changes. ClassLife {0x800ECD2C, 0x800ED020, 0x48, +0x40 <= 1, holder +0x38, Land, no switch, no re-placement}.
  Liveness roots 0x800ECD2C / 0x800ED020 added (they are now named by the runtime).
- **The first eight classes** (ART GADGET (ZONE), ART WORK (ZONE), STICK, SAVEPOINT, DASHPANEL, JUMP_BOARD) move from
  Authored x8 to Land (R3). ART GADGET (ZONE) entries with a link id keep the original rule (`switch_driven`, unchanged).
  Without a published host view Land still falls back to `props_scale` x the authored range.
- **Oracle rule** (`far_world_popin_oracle_tests`): every class with an entity must follow the land; the zero pop-in check
  counts only entries the Land rule governs (link-held ART GADGET entries are reported but keep the original rule).

Results (exe fcfl2, md5 bf11dae4, branch `rewrite/ds-far-land` from ds-integration a84e827):
- ctest 35 / 35 (build script now builds `shadow_recomp_generate` in the tests tree: `native_wait_points_retired_reach`
  had failed on every earlier build of this worktree because `recomp_pruned.csv` was never generated there).
- Oracle: 11,177 pop-in placements (was 21,670); BREAK_BLAST 0 of 180 (was 180), every moved class 0 except 5 link-held
  ART GADGET entries; Westopolis BREAK_BLAST 0 of 6 (was 6 of 6, gap 12,967 / 13,734).
- Gates: original 12 / 12 (E7 / E8 off); modern 10 / 12 with the recorded digests 3180204493e7 / 4700079a19a9.
  Far World ON = OFF: Westopolis 315 / 315, Final Haunt 119 / 119, `rec-west1` 239 / 239 (3 and 4 jets),
  `rec-madmatrix1` 469 / 469, `rec-dev1` 199 / 199, `rec-play1` all but the 84 mission pointer lines (as fc4).
- Hand-over (`rec-west1` 4 jets): BREAK_BLAST 5 activations, 5 seen, 0 missing frames / parts lost / alpha dips / pose
  jumps; the other classes' figures equal fc4's event for event (the ART GADGET parts-lost count 1,296 is fc4's too).
  Entities ended by the far range: 0 (fc4: 285 on `rec-west1`, 46 on the Westopolis tape) - one lifetime per entry.
- Arena peak 1,987,072 bytes (fc4 1,087,424) of 128 MiB, 0 failed allocations.
- Speed vs fc4, Westopolis tape: OFF x10 equal (61.2-62.8 G both arms); **ON x5 +5.8 % cycles** (67.1-67.7 G ->
  71.1-71.6 G; game thread 22.4-22.6 s -> 23.8-23.9 s): the cost of ~1,000 inactive props kept and drawn to the horizon.

### 10.7 The r10 round: 23 more far classes, and emitter markers hidden (2026-12-03)

Triage record: `distance-streaming-re\r10-unproven-far-triage\` (BRIEF.md, batch1/2/3_REPORT.md, pickup_REPORT.md: all
122 "unproven" classes; verdicts FAR_OK / NEEDS_MECHANISM / NO / NONE with addresses). Architecture record:
`distance-streaming-re\r11-streaming-architecture\REPORT.md` (one root cause: the render state exists only inside the
gameplay object SetManager builds at range; the dominant remaining blocker is the homing target list 0x801E7E04).

- **Added (Land range):** BRK_OBJ (the Westopolis breakable roadblocks the user saw), FOOTING, SECRET DISK, FIRE_RING,
  FALL_HIWAY, FALL_LARGE, Fruit, CAGE (switch_link), POP FOOTING, ELEC_PILLAR, CATAPULT, MAGMA GUARD, CLOSE WALL,
  ELEC_CIRCUIT (switch_link), UNBRK_CONTAINER, DAMAGE BLOCK, ELEC_SMALLPILLAR, CAPTURE_CAGE, MAGMA, MOVE_FOOTING,
  FootingRoll, PLANE RAIL, ROCKET. Rows and addresses in `kClassLives`. Every create and constructor was scanned four
  calls deep in the decompiles for random draws, effects, particle starts, sound emitters / requests, target-list
  registration, switch writes, mission counters, slot removal / kill, WriteMisc / SetAux: none (the scanner caught the
  known-bad ELEC_WALL, GOALRING, LONGSPRING and FIRE). CAGE and ELEC_CIRCUIT read their link from entry +0x22
  (0x800CA248), as ELEC_BARRIER.
- **Place functions now get (object, slot)**: UNBRK_CONTAINER's 0x800FC2C8 re-reads the entry pose into its body (a
  separate allocation the put-back does not cover); the (object) placements ignore r4.
- **Trade-offs:** MOVE_FOOTING / FootingRoll / PLANE RAIL keep their pose in a char-info block outside the object's
  bytes, so only the unmoved state is intact: a moved one is destroyed at the range leave and built afresh far (the
  original's respawn look, not one lifetime; DEVIATIONS A16). ROCKET's rocket body is made by its first update and
  still appears at orig_seen. POP FOOTING / CLOSE WALL have a second holder whose timers are not put back (visual only).
  BREAKWALL is held back: its constructor calls Slot_Remove when its BIN record is missing (0x80208F3C), not proven
  impossible for every placement.
- **Emitter markers (all far classes).** A model's first update runs 0x8015FE5C(holder, 0x8016A0E4) -> 0x801673C0 ->
  RpClumpForAllAtomics(0x80167D28): every atomic whose geometry has the int user data ATTR_PTCL_PTCLCATEGORY,
  ATTR_PTCL_PTCLID and ATTR_PTCL_PTCLFLAG (none -1, flag bit 2 clear) gets a particle emitter and its render bit
  (flags byte +2, bit 0x04) set to the static byte 0x805F2B28 (hidden). The original builds and updates the object at
  orig_seen, so the marker geometry is never seen; an inactive far object never updates and drew it until its
  activation (hand-over traces fl3: Fruit 32 activations seen, 3 parts drawn far -> 2 from the activation frame, 888
  frames "parts lost"; ART GADGET 1,296 frames since the first far classes). `hide_emitter_markers` applies the same
  render bit right after each far construction (no emitter: that stays the first update's job at the activation).

Results of the 23 classes (exe fcfl3, md5 30bbde69): ctest 35 / 35; original gate 12 / 12 (E7 / E8 off); modern 10 / 12
with the recorded digests 3180204493e7 / 4700079a19a9; Far World ON = OFF on every checkpoint line: Westopolis 315,
Final Haunt 119, `rec-west1` 239 (3 and 4 jets), `rec-play1` 419 (the 84 mission-pointer lines of earlier builds now
equal too), `rec-madmatrix1` 469, `rec-dev1` 199. Hand-over: BRK_OBJ 30 activations seen, BREAK_BLAST 5, UNBRK_CONTAINER
1, MOVE_FOOTING 2: 0 missing frames / alpha dips / pose jumps (Fruit parts: the marker, fixed above). Oracle: 9,630 pop-in
placements (11,177 at fl2), none of a Land class. Speed vs fl2 (Westopolis, not exclusive of the spike's build): OFF x10
62.75 -> 62.78 G (equal); ON x5 73.33 [71.87..77.32] -> 75.15 [74.17..76.63] G (+2.5 %, noisy).

Marker fix (exe fcfl4, md5 59031920; ctest 35 / 35 after adding its five data addresses 0x805F2500, 0x805F2B28,
0x805F5BE0 / E4 / E8 to the liveness roots): `rec-west1` ON (4 jets) 239 / 239 lines equal to OFF; 95 markers hidden; Fruit
parts lost 888 -> 0 frames, ART GADGET 1,296 -> 92. The 92 remaining frames are 8 objects whose part count falls 2 -> 1 -> 0
several frames AFTER their activation frame (not on it): the player breaking them (INFERRED: OFF has no draw trace).

### 10.8 Origin poses, the pose guard, ADB tasks, savestates (2026-12-04; HOLDER_ADOPTION.md 8)

- **Motion-driven models are drawn at the world origin when built far** (r12 1-central-city / 3-lethal-highway,
  VERIFIED): 0x801637C0 skips parts whose record +0x38 bit 0 is set and writes the pose only into the holder's motion
  list (+0x58, 0x80418328); only the update's holder tick 0x80163394 places them. A **first-pose step** (the pose half
  of the tick once: 0x80416EF4 per motion node without flag bits 1 / 2, no 0x800159AC, then RwFrameUpdateObjects
  0x8048827C on the parts with the record bit; after every far construction and in every holder scaffold) is in the
  code, but it does NOT place these models (VERIFIED: Central City with the guard off still shows the CAGE tower and
  the springs at the origin, `checks_w2c\ccg0.png`); the missing step is open.
- **The pose guard** (the safety net, generic): after every far construction, holder scaffold, deactivation and
  holder put-back, every atomic of the holder (with or without its render bit: the glare layer draws atomics without
  it) must lie within its model's scaled bound (morph-target sphere x LTM scale + 500) of the entry; a class whose state
  places it off its entry by data (a `place` function: ELEC_BIGBLOCK waits 1,000 below its entry) fails only when the
  part sits at the world origin instead. A failure ends the entity, ends every other inactive entity of the class, and
  stops far life for the class for the run (`pose undefined`, trace `pose_off` / `pose_undefined`). Measured stops:
  CAGE, FALL_LARGE, ART WORK (Lethal Highway: the motion-driven `skybeams`, glare layer 13), ART GADGET (Final Haunt).
  `SHADOW_FAR_POSE_GUARD=0` turns it off (measuring only).
- **TextureChangeMgr ADB task** (latent, r12 3): SetRecord 0x80162EB4 -> 0x8004FA40 makes one stage-lifetime task per
  source clump (ctor 0x8004F4A8, Task::Task returning to 0x8004F4CC; manager 0x80571C00, de-duplicated by 0x8004FD20,
  never pruned). A far run made it an entity's orphan, destroyed with the entity while the manager kept it. Now a far
  run links it under its live parent at once (the stage group, as the original's first SetRecord of that source) and
  keeps it counted; no far life owns it (`ADB tasks kept`, trace `adb_task`).
- **Savestates with Far World on** (r12 tool bugs a / b): a load drops every entity / holder record, restarts the far
  arena's bookkeeping above the restored region's committed bytes (a missing region is mapped again, empty), and the
  first layout pass after the load salvages the restored arena content: objects the game owns (active far entities,
  adopted holders' owners) stay, every other arena model leaves the layer worlds; entries get new entities from that
  pass on (`far_life_hook::state_loaded`, `FarArena::after_load`, `salvage`).
