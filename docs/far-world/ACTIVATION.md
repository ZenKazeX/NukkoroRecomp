# Far World activation: inert far lives (branch `rewrite/ds-activation`)

Brief: `H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\REDESIGN_BRIEF.md` (piece "activation"), with the
round-3 record `r3-02` (R-INIT), `r3-04` (collider registration), `r3-05` (lifecycle E1-E5), `r3-03`, `r3-01` 7-8.
Base: ds-integration 90aaeea (step 14). Markers: **VERIFIED** (code / data cited or measured in the cited run),
**INFERRED** (reasoning given). Scratch: `<worktree>\.build\rd-scratch\`.

## 1. The five layers and the rule each follows

| Layer | Owner | Rule |
|---|---|---|
| Rendering visibility | far lives (this piece) for objects; `world_cache` / `backdrop_class` / `far_render` / `far_edge` for land (piece region-vis) | A far-class entry is drawn from the far range (8x its authored range) by a real object of its class; land per region-vis V1-V4 |
| Entity initialisation | the original game | The object the game plays with is built by the original TrySpawn at `orig_seen`, in slot order inside the layout pass, from the state current then (R-INIT 0-9 hold by construction) |
| Spatial placement | the original game | Pose = entry pose composed with class state, rebuilt every update (r3-03 1); a far life is placed by its own constructor from its entry (every far-class constructor ends with its ApplyMatrix: ART GADGET 0x800E4AD8, ART WORK 0x800E5F00, STICK 0x801223F0, SAVEPOINT 0x80117D18, JUMP_BOARD 0x8010EAD4, VERIFIED in the decompiles) |
| Collision activation | the original game | Colliders exist exactly from the original constructor to the original destructor (r3-04 2). A far life registers none: no CharaColli list, target list or panel map ever holds a far object |
| Gameplay activation | the original game | Update, gate, callbacks, sounds, switch / flag / aux / misc / counter writes only inside the original life. A far life never runs an update |

Far World changes nothing of the original game's objects. It adds, beside them, **far lives**.

## 2. A far life

A far life is a real guest object of a far class, built by the class's own factory create and constructor from its
own layout entry (no substitute, no duplicate: at any moment an entry has either its original object, or its far
life, or nothing). It differs from an original object only in where it lives and what it may touch:

- **Memory: the far arena** (`far_world/far_arena.*`). A guest-addressable region at 0xA0000000 (128 MiB reserved,
  committed on demand), outside the game's heap. Its first 256 KiB are the far lives' private stack. Every
  allocation made while a far life's constructor or destructor runs comes from the arena: MSL malloc (operator new,
  hook on 0x803A3E14 / 0x803A3DA4) and the OS heap (`os_heap::serve_alloc_from_heap` / `serve_free_to_heap`, which
  also serve RenderWare's RwMalloc / RwFree natively). A pointer inside the arena is freed there by whoever frees it.
- **No task tree:** Gadget::Gadget (native) links the task under no parent; Task::Task (0x8004F014) under a live
  parent is made parentless and remembered (an "orphan", destroyed with the life). The scheduler never reaches a far
  object: no gate, no update, no callback, no first-update one-shot, no clock.
- **No slot binding:** Gadget::Gadget sets +0x28 = slot (so the constructor reads its entry) but does not bind the
  slot; Gadget::~Gadget of an arena object releases nothing. The entry's flags stay the original's (no live bit).
- **No collider:** CharaColli registration 0x800C4F74 is not made; removal 0x800C4AC4 of an arena collider is not made
  (it was never registered, and the removal would also erase other colliders' expired entries early).
- **No layout-state write:** inside a far life the native layout manager serves the entry / misc / aux / kill / leave
  writers (Slot_FlagsSet / FlagsClear / WriteMisc / SetAux / Remove* / Kill / SetDataError / MarkKilled /
  DeleteAux / GlobalLeave* / CommitKills / Bind / Release) without writing; Slot_ReadMisc copies without its
  data-error flag writes. SAVEPOINT's constructor write of 0x200 (0x80117DB8 -> 0x800CA298) is therefore made only by
  the original SAVEPOINT at `orig_seen`.
- **No sound:** a PlaySimple / PlayFlags / Play3D inside a far life is not made (native SE manager).
- **No fade:** the holder fade-in 0x80160004 is not run inside a far life (the holder stays opaque; the fade would
  need the holder tick, which only the update runs).
- **Pools of its own:** the game's fixed-block list-node pools (singletons 0x80571D30, 0x18-byte nodes, getter
  0x8005AA44; 0x80571D9C, 0x24-byte nodes, getter 0x800264A8) hand out the nodes of every pooled std::list, a far
  life's holder lists included. Measured (audit, `rec-play1`): without a pool of its own every far constructor took
  game pool nodes (0x80571D34 / 0x80571DA0 advanced), shifting every later original list node. Each far life run
  therefore swaps the 16-byte pool state with a far pool built in the far arena by the pool's own constructor
  (0x80050AD4 / 0x80027284).
- **No shared-registry entry:** the UV-animation registry (map at 0x80580B08, getter 0x8010A840) gets a node on a
  model's first registration (0x801EB970) and loses it on the last release (0x801EB860). Measured: far lives inserted
  nodes (count 3 -> 4, arena node pointers in the map header), so an original's later registration would allocate
  none. Inside a far life both calls are not made (the far model's UV animation is then the shared material's).
- **Its frames synced inside it:** the constructor places the model (RwFrameTransform), which puts the root frame on
  RenderWare's dirty-frame list (engine instance [0x805F265C] + 0xBC). Measured: the game's per-frame sync (0x8048C3A4)
  then tied the far atomics to the layer world's sectors (0x804620B4 -> 0x80461EC4) with ties from the game's heap -
  24-byte allocations outside the far life that shifted every later original allocation. The far frames are synced
  at the end of the far life's construction by the game's per-hierarchy sync 0x8048C258 (ties from the far arena) and
  taken off the list.
- **CPU and globals as before:** every register (GPRs, FPRs, CR, XER, CTR, LR, FPSCR, MSR, GQRs) is restored after a
  far-life run; MSR[EE] is off inside it (no interrupt is taken there); the MT19937 state (0x805E1894, 2,504 bytes)
  and the task counter 0x805EF278 (Task::Task ++ / ~Task --, no other reader) are put back.

Lifecycle (`far_world/entity_range.cpp`):

| Moment | What happens |
|---|---|
| After each layout pass (`extended_pass`) | For every far-class slot of the layout: a far life begins when the entry is enabled, not live, not held, not in data error, not skipped by an event's restriction or the global leave (non-ds1), the original would not spawn it in this pass, and an eye is within the far range; it ends when that no longer holds (eye beyond far range x 1.1 + 50) |
| `orig_seen`: TrySpawn's InRange admits the entry (`NativeObjectRange::FarPolicy::spawn_admitted`) | The far life is destroyed (children first, deleting destructors), then the factory builds the original object - exactly the call it makes without Far World |
| `orig_out`: the original object's Gadget::~Gadget released the slot (`far_life_hook::slot_released`) | The far life is built at once (when the entry may live far and it was not a leave request), so no frame lacks the entity |
| AllLeave, restart, full reset, unload (native layout manager), Scene reset 0x801EB624 | Every far life ends first, while its resources exist; none begins before the next pass |

Per-class re-check (the rules of the brief):

| Class | Result |
|---|---|
| ART WORK, ART WORK ZONE | complies: constructor = entry, misc, model + collider, ApplyMatrix |
| ART GADGET, ART GADGET ZONE | complies, **except entries with a link id**: their model follows a link switch in every update (0x800E5280 -> 0x80162B74 / 0x80162B00), which an inert object cannot follow - those entries keep the original rule (5 retail entries, r3-02 3.2) |
| STICK, JUMP_BOARD, DASHPANEL | comply |
| SAVEPOINT | complies: its 0x200 write is suppressed in the far life and made by the original at `orig_seen`; its "passed" look (first update, 0x400000) appears from `orig_seen` on |

## 3. What was removed

| Removed | Why it is dead |
|---|---|
| `far_world/rng_isolation.*` (B10, B11: keyed random streams, effect owner rule, effect-update wrappers, Gadget exec hook) | A far life runs no update, creates no effect and draws nothing it keeps (the generator is restored after every far-life run); every draw left is the original's |
| The sound hold B13 (`sound_held`, `beyond_original`, `se_manager::far_request_filter`) | A far life never registers an emitter (that is its first update) and is never kept past the original's release; only a request inside a far-life run could exist, and the SE manager refuses that one directly |
| The far leave B2 (`leave_test`, `NativeObjectRange::FarPolicy::leave_test`) | The original object leaves by the original test; a far life is not a slot object |
| `orig_seen` book-keeping in the native pass (`ExtendedRange::holds_extended_life` / `orig_seen` / `extended_pending`) | No slot is ever live by the far range |
| The holder fade start at alpha 1 for far spawns (B6) | The original object fades in as in the original; the far life has no fade |
| The 256 MiB heap for Far World (B8) | Far lives live in the far arena: the game's heap is the console's, as off |
| `far_world_enemy_rule_tests`, `far_world_sound_tests` | Replaced by `far_world_activation_tests` (classification checks kept) |

## 4. Measurement aids (Far World on unless said)

| Environment | Effect |
|---|---|
| `SHADOW_FAR_WORLD_TRACE=<file>` | JSON lines: eye per pass, far life begun / ended (why) / refused, candidates per layout |
| `SHADOW_FAR_WORLD_AUDIT=<file>` | every guest word of the image and the game's heap that a far-life run changed (snapshot before, compare after), with the heap cell; slow |
| `SHADOW_FAR_WORLD_RANGE=<n>` | far range in multiples of the authored range (1..64, default 8) |
| `SHADOW_HEAP_LOG=<file>` (on and off) | the game's own allocations and frees (MSL malloc / free, the OS heap: RenderWare, sound, MSL's pools), in order, one FNV digest per game frame; `SHADOW_HEAP_LOG_FULL=1`: every record with size, address and caller chain. A far life's never appear (the far arena) |
| `SHADOW_CHECK_LOG=<file>` (on and off, any tape) | the replay checkpoint (stage, rng, player, mission, camera groups) every check interval |

Scripts (`.build\rd-scratch\`): `compare.py <run>` (checkpoint and digest logs, ON against OFF), `heapdiff.py
<on> <off>` (full heap logs, frame run by frame run), `measure_replay.ps1` / `measure_tapes.ps1`, `accept7.ps1`.

## 5. Results (exe `.build\act7\ShadowTheHedgehog.exe`, md5 77c9406ca4d79eab3d4740d12a2a1794, commit 749c26e)

### Gameplay: Far World ON equals OFF (MEASURED)

| Tape | Checkpoints ON = OFF | Game allocations and frees ON = OFF (size, address, order) |
|---|---|---|
| `rec-play1` (Sky Troops, 602, Mad Matrix two lives) | 419 / 419 (one per second, `SHADOW_CHECK_LOG`) | 4,379,064 / 4,379,064 records identical |
| Westopolis gate tape | 315 / 315 | 3,559,793 / 3,559,793 identical |
| Final Haunt gate tape | 119 / 119 | 2,024,587 / 2,024,587 identical |

`rec-play1` against its own recording (made with step 14 ON): ON and OFF both match 49 / 398 recorded checkpoints and
diverge at the same tick (2,025,202,500, group rng, Sky Troops), where step 14 OFF diverged too (r3-01 3): the
recording carries step 14's far-life random draws (B12), which no longer exist. Step 14 ON against OFF differed from
Sky Troops on.

Far lives on the three tapes (stderr summary): `rec-play1` 1,081 begun (479 at the original's release), 504 ended
at orig_seen, 331 by the far range, 243 by a layout reset; Westopolis 677 / 192 / 244 / 46 / 193; Final Haunt
1,031 / 65 / 100 / 1 / 803. Inside far lives: 0 effects, 0 random draws, 0 refused constructors; colliders not
registered: 772 / 677 / 1,031; UV registrations not made: 298 / 40 / 155; frames synced inside: 1,284 / 683 / 1,734.

### What a far life still changes outside the far arena (audit, `rec-play1`, 2,176 far-life runs)

774 guest words in all, none of them read by gameplay:
- 465 + 79 + 57: list links into or back from the far arena (the layer world's sector atomic lists of the far models,
  restored when the far life ends);
- refcounts on the stage's model resources (cells of 160 bytes, +0x44), held while the far life exists and given back
  by its destructor (the heap logs show no allocation or free moved by them);
- one 48-byte free RenderWare matrix entry (a 64 KiB free-list block) left as identity by ART WORK's constructor: free
  content, never an allocation (the matrix free list's state is restored by the constructor's own free).

Before the fixes of this branch the audit and the heap log found (and the branch removed): the two list-node pools
(1,162 / 864 nodes taken), the UV registry (map nodes from the arena), the dirty-frame sync (sector ties from the game's
heap, 383 extra 24-byte allocations shifting every later one), and a far-life free of game-heap ties.

### Far World OFF: the gate, 12 / 12 bit for bit

`wt-fix-shoes\tools\native\gate.ps1 -Env SHADOW_RETAIL_SHOE_JETS=1`, `.build\gate\a7\result.json`: PASS, 12 checks
equal the references (Westopolis state 6d9d956eec70, behaviour 1c58e3df08dd with behaviour_diff --exact PASS, audio
c64ee7883f980f73, screenshots 5ff173d70e8e (10); Final Haunt state 46e94ea3142c, audio fa2abc800651039e).

### Far World ON: new references

| Tape | state md5 | game-thread CPU | screenshots |
|---|---|---|---|
| Westopolis | f9430d3e0a74 | 24.1 s | `.build\farworld\png-wp-a7\` (frames 1000 + 1500 k) |
| Final Haunt | 0f667eaa12a7 | 10.3 s | `.build\farworld\png-fh-a7\` (frames 600 + 600 k) |

`rec-play1` ON and OFF with screenshots every 120 presented frames from 20,320 (Mad Matrix arena, both lives):
`.build\rd-scratch\runs\shots-a7-on-png\`, `shots-a7-off-png\`. The game is the same in both (timer, rings, player,
camera); ON still shows the host-drawn slab of blocks 55-57, which is the region-vis piece's to remove (this branch
does not touch the world cache).

### Speed (exclusive A/B, `ab_tape.ps1`, ab_summary)

| Comparison | Game-thread CPU, median | Verdict |
|---|---|---|
| Westopolis x10, Far World OFF: step 14 (e3c2d198) -> this | 20.961 -> 20.891 s (-0.34 %) | inside the spread (not slower) |
| Final Haunt x5, OFF: step 14 -> this | 7.812 -> 7.781 s (-0.40 %) | inside the spread (not slower) |
| Westopolis x5, Far World ON: step 14 -> this | 37.812 -> 22.469 s (-40.6 %) | faster, outside the spread |
| Westopolis x5, this exe: OFF -> ON (the cost of Far World ON) | 20.625 -> 22.453 s (+8.9 %) | outside the spread |

Step 14's far objects ran every update, their effects and the random owner rule from the far spawn; far lives run
nothing per frame.

### Tests

`far_world_activation_tests` (new, reference interpreter): classification; Far World off installs nothing; the far
arena; a far life is inert (no slot binding, no entry-flag write incl. 0x200, no collider, no live task parent, no
game-heap allocation, no random draw); at orig_seen the original object is built and the image and game heap equal
an OFF run byte for byte (heap address included); at orig_out the far life is rebuilt at once. Affected ctest set of
the tests tree (`ctest1.log`): 28 / 31 pass; `se_manager_contract_tests` needs the private Lethal Highway image (run by
hand: PASS, 6,231 calls identical, `se_test.log`); `native_wait_points_retired_reach` needs the tests tree's generator
run (`recomp_pruned.csv`), not run here; `far_world_activation_tests` passes since its pool fakes (`act_test7.log`).
Expectations changed on purpose: `far_world_enemy_rule_tests` (C: "the far range spawns the ART GADGET", the far range
no longer spawns the original object) and `far_world_sound_tests` (the hold B13 no longer exists) are replaced.

## 6. Open

- **Presentation at the original range.** The original ART GADGET fades in at orig_seen (7 holder ticks) and fades out
  at orig_out, exactly as in the original; the far life is opaque. So an ART GADGET blinks once at its original range
  (B6 hid this in step 14 by writing the holder's alpha, which this branch does not do: it changes holder bytes the
  original leaves otherwise). Remedy without guest writes: a host-side alpha override in the renderer for a holder in
  its hand-over fade.
- **State digests ON vs OFF** differ while far lives exist: the layer world's sector lists hold far ties, model
  resources hold far references (end of Westopolis: 1 image block of 97, 27 heap blocks of 287). Allocation history
  and gameplay are identical (section 5).
- **Other pools.** 31 array-new pool constructors exist; only the two the far classes use were measured and are
  swapped. A class added to the far set must be audited (`SHADOW_FAR_WORLD_AUDIT`) and heap-logged first.
- **Savestates** with Far World on do not carry the far lives' native book-keeping (the arena region is saved).
- **Stages without a tape** (Mad Matrix only through `rec-play1`; no ART GADGET with a link id was on any tape).
