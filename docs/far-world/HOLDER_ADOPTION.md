# Holder adoption (design B spike, branch `rewrite/ds-far-holder`, 2026-12-03)

Brief: `H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\r11-streaming-architecture\SPIKE_B_BRIEF.md` (user ruling
2026-12-03 "Yes, try B"); architecture: `REPORT.md` there; the far-life machinery it builds on: `ACTIVATION.md` sections 2,
7, 10. Markers: **VERIFIED** (decompile / code read, or measured in the cited run), **INFERRED** (reasoning given).
Decompiles: `H:\ShadowTheHedgehogDiskGC_Extract\ghidra\decomp\<ADDR>.c`; vtables read from `game\sys\main.dol`
(`.build\hb-scratch\dolw.py`). Code: `runtime/src/far_world/entity_range.cpp` (`kHolderClasses`, `begin_holder`,
`holder_builder`, `set_record`, `close_adoption`, `holder_owner_dtor`, `put_back`, `release_holder`, `check_instances`).

## 1. The design as built

The layout entry owns the model holder (GadgetModelInfo); the gameplay object keeps the ORIGINAL lifecycle: SetManager's
TrySpawn runs the real factory create at orig_seen (nothing intercepts it), the scheduler destroys the object at the
original range leave. Per entry, at every frame, exactly one holder is drawn: the entry's.

| Moment | What happens |
|---|---|
| First sight (after a layout pass, `extended_pass`; the entry may live: not live, enabled, not held / leaving / data error, the original would not spawn it now, its land shown = `FarRange::Land`) | **Scaffold far construction** (`begin_holder`): the class's own create in a far run (arena, private stack, registers / RNG / task counter put back), then the class's placement when its constructor does not place the model (SPACEGADGET 0x8026ABA8). Inside the run: the target insert 0x801E7E04 and the expired-node sweep 0x801E7D30 are not made, link-switch writes 0x80169460 are not made, emitters 0x801D4598 / effects 0x80426F8C / layout writes (Slot_* writers, held as before) are counted. Any effect, emitter, switch write or layout write stops B for the class for the run (logged). The first holder-builder call is noted (address and r4 / r5). The holder is taken from the scaffold object (SPACEGADGET +0x48, CONTAINER S+0x30 -> K, K+0x28 -> B, B+0x78), a strong reference taken (an arena cell {holder, control block}, use count +1), its colliders released (0x80161C64, the holder destructor's own call) and its motion list cleared when not empty (0x801608E0), its entry pose noted (every frame of the parts' hierarchies: modelling + LTM matrices; holder +0x38..+0x48), then the scaffold object destroyed in far runs (CONTAINER: S+0x30 cleared, the keeper K destroyed 0x80168CC0 which drops B, then S). Every journalled event is discarded. |
| Drawn, no gameplay object | The holder's clumps stay in the object world (put there by SetRecord 0x80162EB4 -> 0x80163C14 -> RpWorldAddClump 0x8046334C inside the scaffold); its collider list +0x64 is empty: no collider is registered. |
| orig_seen (`spawn_admitted`, the entry has a holder without an owner) | The adoption window opens; the original create runs. The first builder call with the noted arguments hands back the entry's holder: shared owners (0x8015FBE4 / 0x8015FDBC) get `{holder, ctrl}` in the builder's out parameter with one more use (exactly what the builder leaves there); raw owners (0x801641F4 / 0x80164360 after the owner's `new 0x74`) get the block deleted and r3 = the holder. SetRecord on the adopted holder with the same record index returns 1 without cloning, UV registration or world add. The constructor's collider registrations (0x801622EC / 0x801623AC -> 0x80162468 -> 0x800C85DC -> 0x800C4F74), target insert, random draws and every other side effect happen as without Far World. The window closes at the next admission / pass end: the slot's object must hold exactly the entry's holder (`adopt_verified`). |
| Original destruction (the owner's deleting destructor: SPACEGADGET 0x8026B584, CONTAINER-B 0x800F8C4C) | Hooked: the object's colliders leave the holder first (0x80161C64), motions cleared (when any), the original destructor runs unchanged (it drops its reference; the entry keeps one), then: entry dead (Slot_Remove / Slot_Kill clear the enabled bit; asked to leave; data error), layout teardown, or outside the far range -> the holder is released; otherwise it is **put back**: frames written back to the entry pose and the hierarchy marked dirty (RwFrameUpdateObjects 0x8048827C) inside a far run (synced and taken off the dirty list there), holder timers / bits / fade restored, shown again (0x80162B00) when the update hid it. |
| Holder end (no owner) | Released when the entry may not live (dead, far range / region left, the original would spawn), at a layout reset / Scene reset (`layout_reset`), or when the owner goes during the teardown. Release = drop the entry's reference in a far run (0x800CDB44 -> the holder destructor 0x80163D58: clumps out of the world, UV registrations off, blocks freed) - what the original holder's end does. |

Switches: `SHADOW_FAR_HOLDER=0` (B off: nothing of it installed; the far entities as in fcfl2),
`SHADOW_FAR_HOLDER_CLASSES=<name,...>` (replaces the table's default classes). Far World OFF: nothing installed (the
far-world install returns before any hook).

## 2. What was verified before coding (VERIFIED in the decompiles)

| Assumption | Evidence |
|---|---|
| Holder builder | 0x8015FBE4(out, type, name): `new 0x74` + 0x801641F4 (GadgetModelInfo, vtable 0x8052C620; +0x30 library from 0x80012700, +0x70 type, init 0x80164170), wrapped by 0x8015FC54 (control block `new 0x14` 0x8015FCB0: vtable, use +4, weak +8), assigned to `out` by 0x800CEE34 (copy-construct, +1), temp released 0x800CDB44. 0x8015FDBC is the same with 0x80164360 (resource by id 0x8001277C). Use-count increment 0x80009E4C / 0x800097E0, release 0x8000945C (vt+0xC deleter at 0, vt+0x10 at weak 0). |
| SetRecord | 0x80162E4C(holder, key) -> 0x80162EB4(holder, index, flag): +0x28 = index, clones each part 0x804580E0, UVA 0x801EB970, part node pushed onto +0x4C (0x801631D0), then 0x80163C14 (world add) and 0x80163A44. Not idempotent (a second call adds a second part set). |
| Clump add | 0x80163C14 already idempotent: a part clump is moved only when its world 0x804635BC differs from the layer world DAT_8051E338[level*6]. |
| Collider list | holder +0x64 (std::list, sentinel +0x68): 0x80162468 pushes {key, sp<collider>, record} (0x80162208) after 0x800C85DC registered the collider (0x800C4F74 weak entry). 0x80161C64 releases every entry (0x80161D20 -> 0x800C7C98 -> sp reset 0x800547B4) and clears the list (0x80161CCC); the holder destructor 0x80163D58 calls exactly it (with 0x80162710, 0x801608E0 motions, 0x80162BE8 clumps / UVA). |
| SPACEGADGET | create 0x8026B500 (new 0x58), ctor 0x8026B5F8: char info +0x40 (0x8015D174, new 0x6C), entry 0x8026B20C, holder 0x8015FBE4(tmp, 1, "SPACEGADGET.BIN") -> 0x800CE7D8(+0x48), 0x8026AF0C (SetRecord(type), collider 0x801623AC, break-model hit callback on the collider 0x80096E54). No ApplyMatrix in the constructor: the update's state 0 places the holder (0x8026ABA8 -> 0x801637C0). Break: hide 0x80162B74, colliders 0x80161C64, SE, debris, 0x800C9EBC = flag 0x10000 + Slot_Kill 0x800C9F1C (enabled bit cleared). Restart 0x8026B2A4 may rebuild the parts (type change). Dtor 0x8026B584: 0x800CDB44(+0x48), char info, Gadget dtor. |
| CONTAINER | create 0x800F6A38; B ctor 0x800F8CF8 (behaviour vtable 0x805265F0: +0x30 0x800F7A80 place holder, +0x34 0x800F8660 init, +0x3C 0x800F7B24 place from entry); init: body 0x801E4678, target 0x801E4470 -> 0x801E7438 -> 0x801E7E04 (manager 0x80060180, lazily made: word 0x805EF2A0), 0x800F6FC8: 0x8015FDBC(tmp, 0, 0xCA) -> 0x800CE7D8(B+0x78), SetRecord(misc word, 1), collider 0x801622EC; S 0x80168AF4 makes the parentless keeper K (0x80168D28, sp<B> at +0x28); S dtor 0x80168A60 moves K under group 0xF unless S+0x30 = 0; K dtor 0x80168CC0 drops B; B dtor 0x800F8C4C releases weak ptrs, CB, the holder sp, the body (target deleter 0x801E7680: the expired-node sweep 0x801E7D30 of manager+8). |
| ELEC_WALL | create 0x801F8F94, ctor 0x801F9CA4: holder RAW at +0x44 (`new 0x74` + 0x801641F4(.., 1, "WALL.BIN")), deleted by the dtor 0x801F992C through its vtable; four random draws 0x8040FAE0; the model placed by 0x801F91EC from +0x74 (position) / +0x80 (rotation), and +0x74..+0x7C are written only when its link switch fires (update 0x801F944C state 1 -> 2: 0x800CA2FC entry position). |

## 3. Results (exe hb2, md5 911c567a; worktree uncommitted on ds-integration a84e827 + the ds-far-land changes)

Scripts: `.build\hb-scratch\` (`build_hb.cmd`, `build_run.ps1`, `hb_accept.ps1`, `hb_report.py`, `analyze_ho.ps1`,
`gen_roots.py` for the three liveness-roots files); runs `.build\hbruns\`, gates `.build\gate\hb2-original`, A/B
`.build\ab\`. hb2 = hb1 + `hide_emitter_markers` ported from rewrite/ds-far-classes (coordinator note 2026-12-03),
applied to every scaffold holder after the build (render bit of particle-emitter marker atomics; 0 such atomics on
CONTAINER / ELEC_WALL in these runs).

- **ctest** (release + tests trees): 35 / 35, incl. `native_wait_points_retired_reach`, `native_liveness_roots`,
  `_lifted`, `_game` (the three roots files regenerated for the new guest addresses).
- **Original gate** (E7 / E8 off, retail jets): **PASS 12 / 12** (Westopolis state 6d9d956eec70, audio, behaviour exact,
  10 screenshots 5ff173d70e8e; Final Haunt state 46e94ea3142c, audio). Far World OFF installs nothing.
- **Far World ON = OFF** (checkpoint logs, every group): Westopolis tape 315 / 315, Final Haunt tape 119 / 119,
  `rec-west1` 239 / 239 with 3 and with 4 jets, `rec-madmatrix1` 469 / 469, `rec-dev1` 199 / 199, `rec-play1` 335 / 419
  (only the known 84 mission-pointer lines differ, as fcfl2). **ELEC_WALL through B** (`SHADOW_FAR_HOLDER_CLASSES=
  SPACEGADGET,CONTAINER,ELEC_WALL`, `rec-madmatrix1`): 469 / 469 = OFF, with 628 scaffolds that drew the random
  generator (put back) and 38 adoptions: the constructor's four draws happen at orig_seen as OFF.
- **Holder counters** (stderr `far world holders`): Westopolis tape 34 scaffolds, 7 adoptions (7 verified), 5 put back,
  17 released (reset 16, teardown 1); `rec-west1` 17 scaffolds, 15 adoptions (15 verified), 11 put back, 1 released dead
  (a crate broken); Final Haunt 42 / 1; `rec-play1` 31 / 1; Mad Matrix 120 scaffolds (CONTAINER), with ELEC_WALL 748 /
  38 (16 put back, 666 raw deletes kept, 1 released dead). On every run: 0 scaffolds refused, 0 classes stopped, inside
  scaffolds 0 effects / 0 emitters / 0 switch writes / 0 layout writes, every CONTAINER target insert suppressed (one per
  scaffold), every shared holder's use count exactly 1 after the scaffold (0 bad refs); 0 missed / mismatched / busy /
  wrong-holder adoptions, every adoption's SetRecord skipped with the same record index (0 mismatched), 0 frames changed
  at a put-back, 0 left at load. **One drawn instance**: 0 violations in 320,654 (Westopolis), 243,270 (`rec-west1`),
  1,989,846 (Mad Matrix with ELEC_WALL) entry x pass checks.
- **Hand-over** (`analyze_ho.ps1`, events at adoption `hb_adopt` and put-back `hb_back`): CONTAINER Westopolis tape 7 /
  3 seen, 5 / 1 seen; `rec-west1` 15 / 14 seen (2 frames without a draw 4 frames after one adoption, inside the
  original object's life - INFERRED view culling / the crate's own state, not the hand-over frame), 11 / 1 seen; 0 parts
  lost, 0 alpha dips, 0 pose jumps at every hand-over frame. ELEC_WALL (override) 38 / 22 seen, 0 missing, 0 parts lost,
  0 pose jumps; its alpha "dips" (686) are its own translucent crystal material (amin < 1 in every frame of the class).
  Put-backs are rarely "seen" (the crate leaves at 100 x range + margin, mostly off screen).
- **Audit** (`SHADOW_FAR_WORLD_AUDIT`, Westopolis tape, first writer per word): 424 of 2,915 changed words outside the
  arena are first written by holder operations: `hb_pose` 393 (RenderWare frame sync / world-sector ties of the put-back
  holder: game heap 0x809EE..0x8145B), `hb_ctor` 21 (the collision world statics 0x80571D34 / 3C / A0 / A8 = list-node
  pool counters, list-node pool cells 0x807FD / 0x809DD, 0x807A25C4..), `hb_release` 10. None in the target manager
  0x80576F54, the switch table, the layout state, the random generator. The same categories as the far entities'
  constructions (ACTIVATION.md 3: game list-node pools and RW sync are allowed).
- **Pop-in oracle**: SPACEGADGET 0 of 378 (was 378), CONTAINER 0 of 189 (was 189); total 9,063 pop-in placements
  (Land classes 0). SPACEGADGET is not on any tape (stages 0500 / 0503 / 0603): verified only in the decompiles.
- **Speed** (Westopolis tape, Far World ON, cycles): exclusive A/B x5 fcfl2 72.22 [71.04..72.45] G -> hb2 75.20
  [74.04..75.27] G (+4.1 %); isolation x3 on hb2 (exclusive, sequential): B off 73.14 [73.02..73.28], hooks without
  classes 74.48 [73.11..74.85], default 74.25 [73.75..74.45]. So about +1.2 % is this worktree's other far classes (B
  off vs fcfl2) and about +1.5 % is B (hooks + 34 crates drawn); spreads overlap. OFF x5: 61.10 [60.97..66.14] ->
  61.25 [61.05..61.65] G (inside the spread). The ON state.json digest differs from fcfl2's ON digest (allocation history:
  no holder allocated at orig_seen); OFF digests equal (3180204493e7).

## 4. What failed, and why

- **ELEC_WALL (stopped, not worked around)**: the mechanics work (above), but the early holder has no defined pose:
  its constructor places the model from +0x74..+0x7C, which only the switch-fired update writes (0x801F944C, state 1
  -> 2: entry position, fly-in). A scaffold holder is therefore drawn at whatever the arena block held (the origin with
  a random spin), and the original before the switch shows the wall assembled nowhere (stale heap bytes; in play the
  walls appear only with the fly-in). Drawing it at the entry pose would show a barrier that does not exist yet. Its 171
  oracle pop-ins are a gameplay reveal, not a range spawn. Default OFF; needs a user decision (an erratum defining
  +0x74 or "no early holder before the switch").
- **SPACEGADGET untested live** (no tape on its stages); the design and the addresses are verified in the decompiles,
  the shared-holder path is the CONTAINER one (live-verified) with a different builder (0x8015FBE4) and a placement run.

## 5. Open items and trade-offs

- **Lifetime**: the gameplay object is created and destroyed at the original times (user ruling 2026-12-03), and a
  scaffold object is built and discarded per holder (allocation history differs from OFF: no holder / clones / control
  block at orig_seen; ON state.json differs, checkpoints equal).
- **Put-back pose jump**: a moved object (a spun SPACEGADGET, a settled crate) is drawn back at the entry pose at the
  range leave (where the original respawns it); the rotation of SPACEGADGET stops while no object exists.
- **Update-made holder state not restored**: material colours (ELEC_WALL's update), UV phase, part render bits (the
  marker bit stays set, as the original's first update leaves it). Only frames, timers / bits / fade, hidden are put back.
- **Original-built objects without an entry holder** (the stage's first pass): their own holder dies with them; the
  entry's scaffold is built in the next layout pass (a possible one-frame gap at 100 x range + margin).
- **Runtime refusal by audit** is not wired: the audit is measurement only; the run-time refusal covers effects,
  emitters, switch writes, layout writes.
- **Raw-owner path** (0x801641F4 hook + holder-dtor keep) is exercised only by ELEC_WALL under the override.

## 6. Migrating B to all classes

Generic (holds for every GadgetModelInfo class): the builders (0x8015FBE4 / 0x8015FDBC shared, 0x801641F4 /
0x80164360 raw), SetRecord idempotence by record index, the collider list +0x64 and its release 0x80161C64, the motion
list 0x801608E0, the frame snapshot / put-back, the release through the holder's own destructor, the scaffold in a far
run with target insert / sweep / switch writes suppressed and effects / emitters / layout writes refusing the class.
Per-class data (one table row): the create, the deleting destructor of the holder's OWNER (the object, or a member such
as the pickup base's B), the holder's offset in that owner, shared or raw, a placement function when the constructor
does not place the model (SPACEGADGET), whether the scaffold needs the target manager, and the scaffold teardown kind
(task, or pickup base K -> B). Classes that need more: models whose pre-orig_seen pose is not defined by the entry
(ELEC_WALL), classes with several holders (a holder table per class: e.g. SAVEPOINT's second holder), classes whose
model is drawn by a per-object draw task (RING-type OnDraw 0x8004E65C) rather than the object world, and classes whose
update changes material state the put-back does not cover.

## 7. Rollout wave 1 (ROLLOUT_B_BRIEF.md; user: "Yes, roll it out", 2026-12-03)

### 7.1 Generic changes
- **Several holders per class**: a row lists up to three holder offsets in the owner, in the constructor's builder order.
  The scaffold records only builders of the class's kind (shared 0x8015FBE4 / 0x8015FDBC, or raw 0x801641F4 / 0x80164360:
  a shared builder calls the GadgetModelInfo ctor inside) and requires exactly one call per offset; the adoption hands
  the holders back one per builder call in that order; SetRecord is skipped per holder (same record index); the
  verification, put-back, release and the hand-over trace cover every holder.
- **Switch and layout writes inside a scaffold are suppressed, not refusing**: link-switch writes 0x80169460 and
  0x801694B4 (the same without the changed bit) are not made; layout writes (Slot_* writers, SetAux, WriteMisc) were
  already held and are now discarded; the real constructor makes them at orig_seen. Effects and emitters still refuse.
- `needs_switches`: no scaffold before the link-switch table's holder exists (0x805EF7A0; the getter 0x800CBA84 makes
  it). `needs_targets` is set on every wave-1 row (0x80060180 is reachable from all of them).
- `rebuild`: classes whose constructor reads state their object changes (the entry's aux, link switches): at the
  original destruction the holders are released and a new scaffold is built in the same moment (the look the original
  would respawn with), instead of the put-back.

### 7.2 Rows (VERIFIED: create / ctor from r10 `unproven.tsv`, decompiles scanned to depth 3 from the ctor; destructors
read from the vtables in main.dol, `.build\hb-scratch2\scan.py`, `reach.py`, `w1_reach.txt`)

| Class | create | owner dtor | owner, holder offsets | kind | flags | evidence |
|---|---|---|---|---|---|---|
| WEAPON_CONTAINER | 0x800FCE70 | 0x800FEF1C (B) | pickup B +0x78 | shared (0x8015FDBC 0xCE) | | init 0x800FE944 -> 0x800FD3F8; place 0x800FDE3C |
| HRD_CONTAINER | 0x800F9B28 | 0x800FBCBC (B) | pickup B +0x78 | shared (0x8015FDBC 0xCB) | | init 0x800FB6E4 -> 0x800FA0B0; place 0x800FABA8 |
| SECRET CONTAINER | 0x8027850C | 0x8027A508 (B) | pickup B +0x78 | shared | | init 0x80279C74; place 0x80278E6C |
| BOMB | 0x800EE11C | 0x800F0E58 (B) | pickup B +0x78 | shared ("BOMB.BIN") | | init 0x800F02DC; place 0x800EF35C |
| HEALING_UNIT | 0x801077F4 | 0x80109720 (B) | pickup B +0x7C | shared | | init 0x8010912C; place 0x8010881C |
| SPRING | 0x80120554 | 0x80120AA4 | +0x38 | shared | | ctor 0x801210F4 |
| LONGSPRING | 0x8010F8F0 | 0x8010FF4C | +0x38 | shared (id 0xD9) | | ctor 0x801102F4 |
| BALLOON | 0x800E6E54 | 0x800E7738 | +0x38 | shared (id 0xC2) | | ctor 0x800E8044 (target 0x801E7438) |
| BA Mine | 0x80300554 | 0x80300B8C | +0x38 | shared | | ctor 0x803011C8 |
| ELEC_SPRING | 0x801593A4 | 0x80159958 | +0x44 | raw | | ctor 0x80159FB4 |
| Researcher | 0x8031A3AC | 0x8031A430 | +0x38 | shared | | ctor 0x8031A7AC (mission marker task: orphaned in the scaffold) |
| SUPER COMPUTER | 0x8022DD1C | 0x8022E68C | +0x38 | shared | | ctor 0x8022EA1C |
| TARGETSWITCH | 0x80124984 | 0x8012509C | +0x38 | shared | | ctor 0x80125400 |
| GravityChangeSwitch | 0x80247104 | 0x802471A8 | +0x3C | shared | | ctor 0x80247580 |
| BombingWall | 0x803164E4 | 0x80316568 | +0x44 | shared | | ctor 0x803165E8 |
| ELEC_CORE | 0x801F47A8 | 0x801F5738 | +0x38 | raw | | ctor 0x801F5DA0 |
| WEIGHT | 0x8012AFB0 | 0x8012BA7C | +0x30 | shared | | ctor 0x8012C0C8 |
| ELEVATOR | 0x80147EBC | 0x80148D78 | +0x38 | shared | | ctor 0x801490D4 |
| DEFENSE WALL | 0x80229A8C | 0x8022A7A0 | +0x38 | shared | | ctor 0x8022AAF0 |
| ELEC_WAKKA | 0x802316C4 | 0x802318C4 | +0x38 | raw | | ctor 0x80231958 |
| ELEC_ROLLHEXA | 0x802674D4 | 0x80267910 | +0x3C | raw | | ctor 0x80267C88 |
| BREAKWALL | 0x8014065C | 0x8014136C | +0x38 | shared | | ctor 0x801418C8 |
| TURNOVER | 0x801259A0 | 0x80126D64 | +0x38 | shared | | ctor 0x80127138 (builder args from the create) |
| Coaster | 0x80132F4C | 0x80133018 | +0x48 | shared | | ctor 0x80133978 (WriteMisc held; particle records into the scaffold object only) |
| Cream | 0x80134BCC | 0x80134C50 | +0x5C | shared | rebuild | ctor 0x80134FCC (SetAux) |
| CITYGADGET | 0x802F74A8 | 0x802F752C | +0x50 | shared | rebuild | ctor 0x802F75A0 (SetAux) |
| GUN_BUILDING | 0x8032C3BC | 0x8032C844 | +0x38 | raw | switches, rebuild | ctor 0x8032CBD4 (switch read / write) |
| SWITCH | 0x801234E8 | 0x80123A94 | +0x38, +0x40, +0x48 | shared (id 0xE1 x3) | switches, rebuild | ctor 0x801240E8 |
| FIRE_VINE | 0x8014F1AC | 0x801502D0 | +0x44, +0x4C | shared | | ctor 0x801506C0 |
| BA Switch | 0x803024E4 | 0x80303378 | +0x38, +0x40, +0x48 | shared | switches, rebuild | ctor 0x80303700 -> 0x80302988 |

Every non-pickup constructor reaches the holder placement 0x801637C0 (pose from the entry before orig_seen); the
pickup bases place as CONTAINER (vt+0x3C -> vt+0x30). No row's create or destructor is hooked elsewhere or shared with
another row or a ClassLife row.

### 7.3 Left out of wave 1 (VERIFIED)
- HINTRING, NOBI_KUSA: a draw task under a live parent (0x8004E290 -> 0x8004E65C; 0x8004DFF4); NOBI_KUSA builds no
  holder: wave 3 (draw-task classes).
- STONE_POLE: its constructor builds no holder (0x800D8304 -> 0x800D8030 reads the entry only); the model comes later.
- SHOOTING_PANEL: its constructor reads the global panel table 0x805F0068 and writes it (0x8013D858): refused.

### 7.4 Turned off after the first wave-1 runs (exe w1 6148ce33, w1b f73f47e8 with the pose check)
- **SECRET CONTAINER** (rule break, VERIFIED): on `rec-play1` (stg0402) its behaviour object B outlived a layout
  restart (no destruction of the adopted owner between two restarts): the holder stayed owned, the next orig_seen found
  it busy and built its own (4,425 two-instance checks), and the run stopped at the stage change to 0403 with a guest
  load from 0x56655655 inside the world teardown (pc 0x80164718, back chain 0x80460FD8 / 0x801EB69C). The same run with
  every other wave-1 class and without SECRET CONTAINER: complete, ON = OFF but the known 84 mission lines. Off until
  its owner's lifetime across restarts is understood.
- **SPRING, LONGSPRING, TURNOVER, TARGETSWITCH** (rule break, VERIFIED by the scaffold pose check `pose_d` /
  `at_origin` in `hb_built`): every scaffold has motions and a root frame at the world origin (SPRING 47 / 47,
  LONGSPRING 49 / 49, TURNOVER 2 / 2, TARGETSWITCH 6 / 6 on the Westopolis / Final Haunt / `rec-play1` runs; up to
  49,586 units from the entry): 0x801637C0 skips motion-driven parts, only the update's motion apply places them
  (r12 play-test finding). Off until the generic first-pose step.
- **BA Switch**: its constructor makes an effect / emitter (the scaffold refused it on Final Haunt: effects 3): wave 2.
- WEAPON_CONTAINER / HRD_CONTAINER stay on but entries whose place (vt+0x3C) rebuilds the holder (the misc type differs
  from the init's) make two builder calls: their scaffold is refused (8 per Westopolis run) and they keep the original
  rule.

### 7.5 Results (exe w1c, md5 f7fcd5f1; acceptance `.build\hb-scratch2\w1_accept.ps1`, runs `.build\fcruns\fcw1c-*`)
- ctest 35 / 35 (both trees, incl. `native_wait_points_retired_reach`, the three `native_liveness_roots*`).
- Original gate (E7 / E8 off): **PASS 12 / 12**.
- Far World ON = OFF (checkpoint logs): Westopolis tape 315 / 315, Final Haunt tape 119 / 119, `rec-west1` 239 / 239
  (3 and 4 jets), `rec-madmatrix1` 469 / 469, `rec-dev1` 199 / 199, `rec-play1` 335 / 419 (only the 84 mission lines).
- Holder counters (every ON run): 0 scaffold effects / emitters / switch writes / layout writes, every target insert
  suppressed, 0 bad references, 0 scaffolds at the origin; adoptions verified 9 / 9 (Westopolis tape), 1 / 1 (Final
  Haunt), 26 / 26 (`rec-west1`), 22 / 22 (`rec-play1`), 48 / 48 (`rec-madmatrix1`), 9 / 9 (`rec-dev1`): 0 missed /
  mismatched / busy / wrong; SetRecord skipped for every adopted holder (30 for 26 adoptions on `rec-west1`: SWITCH's
  three holders), 0 mismatched; put-backs 7 / 19 / 0 / 9 / 8, 0 frames changed; rebuilds 2 (SWITCH, `rec-west1`); 0
  left at load; one drawn instance: 0 violations in 773,342 / 282,760 / 586,710 / 454,004 / 952,884 / 329,256 checks.
- Hand-over (`analyze_ho.ps1`): at every hand-over frame 0 parts lost, 0 alpha dips, 0 pose jumps (CONTAINER,
  WEAPON_CONTAINER, HRD_CONTAINER, BALLOON, SWITCH, ELEC_ROLLHEXA 60 adoptions, ELEC_SPRING 18). ELEC_SPRING's 7
  "parts lost" (`rec-madmatrix1`) are later frames of the 30-frame window (the first frame after each of its 12 seen
  adoptions draws as many parts as before; INFERRED: the spring's own use / view).
- Pop-in oracle: 8,045 pop-in placements (9,063 before wave 1: the 1,018 placements of the 24 enabled wave-1 classes
  now follow the land; Land classes 0). At run time, refused scaffolds (WEAPON / HRD_CONTAINER above) keep the original
  rule.
- Speed (Westopolis tape, Far World ON, x5 A/B vs fl5 md5 72c3ed11): 73.80 [73.26..75.61] -> 74.75 [74.14..75.84] G
  cycles (+1.3 %, spreads overlap); OFF 62.16 [61.36..62.25] -> 61.89 [61.33..62.53] G.

## 8. Fix round after the play-tests (r12; exe w2e md5 145cca1f, 2026-12-04)

### 8.1 Changes
- **First pose** (r12 1): `first_pose` applies the pose half of the holder tick 0x80163394 once (0x80416EF4 per motion
  node of +0x58 without flag bits 1 / 2, no 0x800159AC; RwFrameUpdateObjects 0x8048827C on parts with record +0x38 bit
  0) after every far construction and in every scaffold before the motion clear. It does NOT place the motion-driven
  models (VERIFIED, Central City with `SHADOW_FAR_POSE_GUARD=0`: CAGE tower and springs still at the origin,
  `.build\hb-scratch2\checks_w2c\ccg0.png`). Open.
- **Pose guard** (ACTIVATION.md 10.8): stops SPRING, LONGSPRING, TURNOVER, TARGETSWITCH, DOOR (B) and CAGE,
  FALL_LARGE, ART WORK (Lethal Highway), ART GADGET (Final Haunt) for the run where a model sits at the origin; with
  them every other inactive entity / holder of the class goes. ELEC_BIGBLOCK (1,000 below its entry by its misc data)
  is not stopped: classes with a placement function fail only at the origin.
- **Doors on B** (r12 3, VERIFIED): DOOR {create 0x80144360, owner dtor 0x801455C8, +0x38, shared; init 0x80145248},
  BASE DOOR {0x802569F4, 0x802574C8, +0x38 / +0x40 (the second record = part + 1000), 0x80256C34}; removed from the
  EnemyCoupled list (B keeps the object on the original lifecycle). MORPHDOOR makes a draw task (0x8004DFF4): wave 3.
  Both have motions: the guard stops DOOR where its scaffold pose is the origin (Final Haunt, rec-play1, Lethal Highway).
- **SECRET CONTAINER fixed and re-enabled**: an owner that outlives a layout reset or is still alive at the next
  orig_seen keeps its holders - the entry gives them up (`orphan_holders`: its reference dropped, the holders end with
  their owner as the original's) instead of holding them owned. rec-play1: complete, ON = OFF (but the 84 mission
  lines), 17 orphanings, 0 two-instance checks.
- **Scaffold SetAux** (CITYGADGET, Cream read the aux back at once: a scaffold crashed on 0x00000004 in 0x802F7688):
  made inside the scaffold for its own reads and undone after it (the real constructor makes it at orig_seen).
- **ADB task** and **savestates**: ACTIVATION.md 10.8.

### 8.2 Results (w2e)
- ctest 35 / 35; original gate PASS 12 / 12 (E7 / E8 off).
- Far World ON = OFF: Westopolis tape 315 / 315, Final Haunt tape 119 / 119, `rec-west1` 239 / 239 (3 and 4 jets),
  `rec-madmatrix1` 469 / 469, `rec-dev1` 199 / 199, `rec-play1` 335 / 419 (only the 84 mission lines).
- Holder traces: 0 scaffold effects / emitters, every scaffold SetAux / switch write / target insert suppressed;
  adoptions verified 9 / 2 / 27 / 27 / 27 / 48 / 9 (Westopolis tape / Final Haunt / `rec-west1` x2 / `rec-play1` / Mad
  Matrix / `rec-dev1`), 0 missed / mismatched / busy / wrong; 0 instance violations; ADB tasks kept 7 (Mad Matrix,
  `rec-play1`, `rec-dev1`) with ON = OFF.
- Hand-over: 0 alpha dips and 0 pose jumps at every hand-over frame; ART GADGET parts lost 92 on `rec-west1` (1,296
  before: the origin parts are gone with the guard).
- Lethal Highway, the user's tape at 1.048e9 / 1.058e9 / 1.600e9 / 2.303e9 / 2.320e9 / 2.340e9 / 2.360e9: ON and b0
  mean brightness equal to OFF at every tick (25 / 46 / 25 / 5 / 20 / 81 / 63 vs 24 / 46 / 24 / 5 / 19 / 81 / 62;
  w2d before the all-atomics guard: 156 / 193 = the white screen); sampled pixels differing from OFF 0.4-4.0 %. Memory
  dump at 1.058e9 ON (`rwworld.py`): 927 arena clumps in the layer worlds, none at (0,0,0) / (0,y,0).
- Central City fresh boot at 45 s: no tower; 0.22 % of sampled pixels differ from `shot_boot_off.png`.
- Savestates with Far World on: the user's snapshot (devfl5, Far World on) loads and runs (3,601 passes in 60 s; 9
  objects kept, 642 stale arena models removed); an OFF state (Central City) loads (region mapped again); this build's
  own ON state loads (672 removed).
- Oracle: 7,405 pop-in placements (DOOR / BASE DOOR 0 of 355 by rule; at run time the guard stops DOOR where its pose
  is undefined).
- Speed vs w1c (Westopolis, x5): ON 70.89 [70.72..71.03] -> 70.61 [70.51..70.70] G; OFF 59.50 [59.38..60.09] -> 59.18
  [59.06..59.28] G.

## 9. First pose found, pose guard per entry (exe w3b md5 03d09b46, 2026-12-04)

- **Why the first pose failed (VERIFIED):** 0x800159AC is not a time step. In the holder tick's motion loop it is the
  write-out of the motion hierarchy (node +0x14) to the part frames: 0x800159AC zeroes the hierarchy's +0x14 / +0x18 and
  calls 0x800158C4, which walks the hierarchy's node list (0x80015740), the frame hierarchy (0x8048857C with
  0x800156E4) and the clump's atomics (0x80457CA4 with 0x80015354). The apply 0x80416EF4 alone computes the bones but
  writes no frame. `first_pose` now runs the tick's motion loop as the tick does it (flags bit 0 clear: apply when bit
  1 is clear, then the write-out), then RwFrameUpdateObjects on the record-bit parts; no time, UV, blink or fade state is
  touched (the tick's timers / fade halves are not run).
- **Motion-driven holders are rebuilt, not put back, at the owner's destruction** (the owner's destructor takes the
  motions with it; the put-back frames of SPRING were at the origin, guard VERIFIED): a new scaffold in the same moment.
- **Pose guard per entry:** a failure ends / releases only that entry's entity / holders and refuses that entry until
  the next layout load; counted per class (`far world pose undefined: <class> <n> entries`).
- **Results:** 0 `pose undefined` and 0 scaffolds at the origin on every run (Westopolis / Final Haunt tapes, `rec-west1`
  x2, `rec-play1`, `rec-madmatrix1`, `rec-dev1`, Central City boot ON and with the guard off, Lethal Highway, the three
  savestate loads); first poses 19-553 per run. Central City with `SHADOW_FAR_POSE_GUARD=0`: no tower, cages and springs
  at their entries. Lethal Highway (the user's tape, 7 ticks): ON / b0 brightness equal to OFF at every tick (diff
  0.4-4 %); memory dump at 1.058e9 ON: 1,219 arena clumps, 1,341 atomics, none with an LTM at (0,y,0) (clump root frames
  of motion models stay at identity, as the originals' do). Hand-over at activation: CAGE 4 / 4 seen, SPRING, LONGSPRING,
  TURNOVER seen, 0 pose jumps. Gates: ctest 35 / 35, original 12 / 12, ON = OFF on every tape / recording (rec-play1:
  only the 84 mission lines), adoptions all verified (12 / 3 / 36 / 36 / 27 / 48 / 9), 0 instance violations, rebuilds
  2 / 9 (motion holders), ADB tasks kept 7. Oracle 7,405. A/B vs w2e (Westopolis, x5, noisy machine): ON min 70.76 ->
  71.16 G, OFF min 59.13 -> 59.19 G.
