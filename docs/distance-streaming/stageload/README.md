# Distance + streaming rewrite, piece **stageload**: stage build, teardown, init task, resource manager, restart / continue

Branch `rewrite/ds-stageload` (base `rewrite/far-world` 7fe994a). Brief: `distance-streaming-re/REWRITE_BRIEF.md`.
RE record used: `distance-streaming-re/06-stage-load-flow/` (README section 11 = the REWRITE SPEC), `r2-04-frame-order-io/`
(task-tree order, pass counts), `r2-05-formats-stage-table/` (stage table fields, setid). Evidence convention as in the
record: **VERIFIED** (read at an address) or **INFERRED** (reasoning given).

## 1. What is native

| Module | Files | What it is |
|---|---|---|
| Stage table | `runtime/src/stageload/stage_table.*`, generated `stage_table_data.inc` | the 59 rows of 0x804C5AE8 as typed C++ data (`StageRow`: id, name, flags, the four hooks, three routes {next, mission, clear text}, expert mission, intro text, message, clear-event column); the game's lookups `index_of` (0x80176FE8), `find` (0x80177020), `mission` (0x80176FC8) and the record setter's computation `stage_record` (0x80203BC4) |
| setid.bin | `setid.*` | parser of the disc file and the used-type bit test of 0x800CA7F0 with the original's index arithmetic |
| Manifest and loader plan | `stage_manifest.*`, generated `stage_manifest_data.inc` | every file of every stage load (2,075 rows: phase, order, bytes, flags), the boot-resident set, the pass offsets of the original flow, and `make_plan(stage, language)`: one stage's files in read order, each with the first pass at which the original can read it |
| Prefetch cache | `prefetch_cache.*` | host worker threads read a plan's files ahead of the guest into host memory (budget, LRU, pins); `read` / `lookup` hand the same bytes a disc read gives |
| Far World preload | `far_preload.*`, generated `block_budget_data.inc` | the whole-stage landscape preload plan outside the guest heap (block archives, host bytes, budget check) and the `StageLoadSink` hook points |
| Guest owners | `guest_owners.*` | 27 guest functions rewritten in C++ against the running game's memory (section 2) |

Generators: `tools/stageload/gen_stageload_data.py <main.dol> <06-stage-load-flow> runtime/src/stageload` (table from the DOL,
manifest and block budget from the RE record's TSVs) and `tools/stageload/gen_inventory.py` (INVENTORY.md). Library
`shadow_stageload` (pure C++20, no `gekko/` header); the guest owners are compiled into their oracle only.

## 2. The guest owners (what they keep bit for bit)

Each owner reads and writes the same guest objects, calls the game's other functions through `guest_call` with the
original's return address as the link and with the callee's r1 at the original's frame (the original's `stwu` frame is
built, its back chain and the caller's LR word written), in the same order with the same arguments, and returns the
same r3. Owners call each other through their guest addresses, so each can be installed alone.

| Original | Owner | Kept exactly (VERIFIED from the disassembly) |
|---|---|---|
| 0x80178C2C StageManager ctor | `manager_ctor` | read pause ON (0x80045320(1)) before the record is set; loading screen with title id or -1 (mode 1 or G+0x126); state 0 |
| 0x801783D4 build | `build` | all 36 steps of RE 06 2.1 in order: 9 `operator new` sizes (0x28 SetManagerTask, 0x48 TStageInitalizeTask, 0x28, 0x28, 0x30 EffectManageTask with 0x100000, 0x38 key-no-input for game modes 4 / 5, 0x74 font, 0x30 TFogSet) and their task groups (6, 8, 9, 0x10, 0xA, 0xF, 3); the values re-read from G at the original's points; the stage-data float copied as stored to G+0x74 and land+0x180C; the row's build hook with r3 = row; dat.one queued last; 0.0 to G+0x30 / +0x1C / +0x24 |
| 0x801781B8 teardown | `teardown` | the release order (row hook, banks out, ScoreData, LandDisp, Scene reset, effect slots 0 then 3, set data release, PATH.PTP, light, motion purge, dat.one ONE object, action 1) |
| 0x80178A48 / 0x8017837C / 0x80177868 / 0x80178B2C / 0x80178B38 | `stage_update`, `retry_dat`, `dat_request`, setTeardown, `request_end` | the state machine 0 build / 1 retry / 2 run / 3 teardown; dat.one name, 0x58 ONE object, async open with callback 0x80177964 |
| 0x80177684 / 0x80177510 / 0x801773CC TStageInitalizeTask | `init_ctor`, `init_update`, `init_blocks_ready` | countdown 30 decremented FIRST in each update, pause lifted when it reaches 0 (the 30th update); point set once TBlockManage exists; readiness = TBlockManage +0x979 set and +0x978 / +0x40 clear (area 03's predicate with its "missing slot is ready" bug); players created only on flags 1 (1P character 0xE; two-player rows G+0x13C / +0x140 clamped to 14..19); settle count 3; init done 0x805F0CC8 = 1 |
| 0x8001299C / 0x800128D8 / 0x800127F8 / 0x80012A30 / 0x800122A0 ResourceManager | `resource_*` | the MSL map walked natively (lower bound with the map's own comparator, in-order successor); insert / erase are the game's; pending count +1 at every add AND reset then +1 per load in the update; a resource whose state is not 3 is loaded in ascending key order; dynamic keys = first free from +0x14 (0x17), 100 tries, -1 |
| 0x802062AC / 0x802046BC Restart / Continue | `restart_update`, `continue_update` | the three states with their countdowns, no file read, the player-holder rebuild, a new TStageInitalizeTask(flags 2) in group 3, the row's restart (+0x14) / continue (+0x10) hook |
| 0x80176FE8 / 0x80177020 / 0x80176FC8 / 0x80203BC4 / 0x80203C80 / 0x800B789C / 0x80178A2C / 0x801780C8 | stage table, record, singletons | served from the typed table; the record's flag spread including the unknown-id "EVEN" quirk (index -1 reads 0x804C5AA0); lazily set singletons |
| 0x800CA7F0 setid marks | `mark_used_types` | clears then sets descriptor +0x1B bit 0; word index truncated toward zero, bit through `slw` (shifts of 32..63 give 0) |

## 3. What is proven

`stageload_oracle_tests` (CTest, reference interpreter): machine O runs the ORIGINAL words of every owned function,
machine N the owners; both start byte-identical. Every callee outside the piece is a logging stand-in on both machines
(target, link, r1, the argument registers that callee reads - found by a register-liveness scan of each callee, varargs
by the format string - and a hash of the stack bytes behind stack-pointer arguments; f1 where the original passes it).
Stand-ins answer from one seeded generator and, one call in ten, overwrite a global the owners read (stage id / index,
mode bytes, TBlockManage readiness, the current StageManager, the dat.one slot, StageManager +0x29), which catches an
owner that reads a value at another point than the original. Compared after every call: the call logs, r3, r1, r2, r13,
r14..r31, the caller's link word, and every byte of the DOL's data / bss (0x80003100..0x80620000) and the scratch area.

Domains: every stage id plus unknown ids (-1, 0x7FFFFFFF, random); index -1..60; mode / flag bytes; game mode 0..6;
TBlockManage absent / present with every readiness combination; countdown -2..40, init flags 0..3 with random high bits,
settle 0..4; resource maps built by the functions under test (keys 0..0x30, dynamic keys to exhaustion, removals,
loads that succeed or fail and are retried, the task exec); setid.bin from the disc with random descriptor lists and
indices -70..100; restart / continue states -1..3 with countdowns -2..3; the StageManager states -1..4.

Negative controls (CTest `WILL_FAIL`), one original word changed on O: `--control-countdown` (30 -> 29),
`--control-key-order` (state test 3 -> 4), `--control-alloc-size` (0x48 -> 0x4C), `--control-record` (event-stage flag
from the wrong bit), `--control-restart-group` (group 3 -> 6).

`stageload_native_tests`: the typed table equals the DOL's 59 rows word for word (a stale generated file fails); setid.bin
parses (302 records) and the bit test equals the reference formula; the manifest reproduces the RE record's figures
(2,075 rows; Westopolis' resource pass 2,534,172 bytes; no boot-resident archive in any stage plan; dat.one at pass k+31);
the prefetch cache returns the disc's bytes for Westopolis' whole plan, reads each file once under concurrent readers,
keeps its budget and pins; the Far World preload finds every block archive of every stage with blocks and its bytes equal
the budget table.

Results: see section 9.

## 4. Installed

Default ON (`SHADOW_NATIVE_STAGELOAD`, CMake; OFF builds the A/B baseline with the guest bodies). `System::start`
installs `stageload::guest::install`; `extract/native-owners.txt` lists the owners (the "stageload:" block, which the
OFF build filters out); `native_file_api_tests` checks the list against `stageload::guest::installed_owners()`.

Installed (18 functions + 300 return-site entries): the record setter 0x80203BC4, the ResourceManager (add
0x8001299C, addDynamic 0x800128D8, remove 0x800127F8, update 0x80012A30, ResourceManagerTask exec 0x800122A0),
TStageInitalizeTask (ctor 0x80177684, exec 0x80177510, blocksReady 0x801773CC), StageManager (ctor 0x80178C2C, update
0x80178A48, build 0x801783D4, teardown 0x801781B8, retry 0x8017837C, dat.one request 0x80177868, requestEnd
0x80178B38), RestartAction 0x802062AC and ContinueAction 0x802046BC.

Proven but left to the game (`installed_in_game` in guest_owners.cpp): the setid marks 0x800CA7F0 (the setobj piece
may own it; the integrator keeps one owner) and the stage-table / record leaves and singletons (0x80176FE8,
0x80177020, 0x80176FC8, 0x80203C80, 0x800B789C, 0x80178A2C, 0x801780C8, 0x80178B2C). Those are a few instructions
each, called from dozens of sites every frame; through an owner entry they cost more than their bodies (first A/B with
them installed: game-thread CPU +1.7 %, cycles +0.8 %). The installed owners compute them inline.

**Every owner that calls guest code is resumable** (since rewrite/ds-stageload-exit; section 10). A callee can leave
to the dispatcher - a synchronous read yields (RtGCNFS per chunk, the ONE sync open), the task walker run by a Scene
reset or a kill hands the CPU back, a translated callee can miss - and a nested `guest_call` cannot cross that. So the
17 owners that call anything follow the io-callers continuation pattern (`guest_owners_continuable.h`,
`guest_owners_resumable.h`): at every call they hold the original's frame (back chain, LR word, saved registers stored /
reloaded as `stmw` / `lmw`) and its working registers (r28..r31, f31 as each original allocates them: callees save
them into their frames, and the game later copies stack leftovers into heap records - the tape gate's memory digest
showed it), call with the original's return site as LR and r1 exactly at the frame, and when the callee leaves they
return; the return site is an owner entry of its own ("entry:" rows of native-owners.txt, 300, generated with
`tools/stageload/gen_resumable_sites.py`) that resumes the function from the registers and the frame. No installed
owner makes a nested guest call. In the reference interpreter every such call leaves, so the oracle runs every resume
point and requires all 300 to have been resumed. The MSL map's framed helpers (end, find, begin) are called, not
computed, for the frame bytes' sake.

## 5. Contracts that differ on purpose

- **The stage table is read from typed native data**, not from the guest's 0x804C5AE8 bytes. Equal by test for the
  shipped DOL. A mod that rewrites the table in guest memory would not be seen by the owners (INFERRED: no game code
  writes the table; it lies in `.data` and every reader found in RE 06 / r2-05 only loads from it).
- **Frames and registers.** Each owner builds the original's frame (back chain, LR word, saved registers as `stmw` /
  `lmw`, f31 where the build / task exec save it) and keeps the original's working registers at every call; the oracle
  compares r14..r31 / f31 at every stand-in call and the stack bytes a callee reads behind a stack pointer. Since every
  calling owner is resumable, a register a callee changes through its save area comes back exactly as in the original
  (the earlier nested-guest_call limit is gone); the oracle's stage-id domain still keeps the dat.one name buffer from
  overflowing, as the game does.
- **Host-side modules** (manifest, plan, prefetch, Far World preload) are not observable by design: they touch no
  guest memory, task or read queue; pass counts of the original do not depend on read time (RE 06 2.4: pause, readiness
  and settle gates count passes).
- **Original bugs kept** (with the feature off they are the game): the unknown-id "EVEN" flags (0x80203BC4); a missing
  row read through guest address 8 by the build / blocksReady when the current id is unknown; the boss key 0x16 shared
  and the add that refuses a taken key (its caller leaks the object); a failed resource retried every pass (keeps the
  pending count above 0); `mission` and the setid marks without bounds; dat.one retry allocating a new 0x58 ONE object
  per refused request without freeing the previous one (0x80177868 overwrites 0x805F03C0). None is fixed here: no
  erratum switch was needed by this piece.

## 6. Far World hook points

`stageload::guest::set_sink(StageLoadSink*)` (host only, nullptr by default): `on_build_end(id, index)` at the end of the
build, `on_dat_requested(id)` after the dat.one request, `on_teardown(id)` at the start of the teardown, `on_restart` /
`on_continue` when the new init task is created. `FarPreloadSink` prefetches the stage's loader plan and, when its disc
bytes fit the host budget, every block archive (`plan_far_preload`), so the world cache (W-A `Sources::read`) gets them
from host memory. Budget facts (block_budget.tsv): the largest stage holds 3.17 MB of render stream bytes (stg0503), far
above the guest heap's 2.3-3.2 MB free in play, hence host memory only. The guest keeps streaming its own blocks (the
mask, readiness and collision are gameplay, RE 06 11(d)).

## 7. Seams (interfaces only)

| Piece | Seam | Here |
|---|---|---|
| asyncio | the read pause 0x80045320, the whole-file reader 0x800450C4, TBGRead requests | called by the owners at the original's points; `PrefetchCache::read` is the host byte source a native file layer can consult first |
| archives | ResourceOneFile / ResourceOneFileReq (vtable +0x8 dtor, +0xC load, +0x10 unload, +0x14 state), ONE objects 0x8004CFD8 / 0x8004CC94 / 0x8004CF90 | called through their vtables / addresses |
| landstream | TBlockManage 0x8051DFA8 (+0x40, +0x978, +0x979), set point 0x8003ACD0, force flip 0x8003A554, the dat.one callback 0x80177964 (BDT) | read / called by the init task; `plan_far_preload(stage, block_names)` takes the BDT's names |
| setobj | 0x800CBC54 set data load, 0x800CBC08 release; 0x800CA7F0 (owned and proven here as the setid part) | if setobj also owns 0x800CA7F0 the integrator keeps one owner |
| fog | TFogSet ctor 0x8016AD3C | called by the build |
| Far World W-A | `Sources::read` / `exists` | `PrefetchCache::read`, `FarPreloadSink` |

## 8. Corrections to the RE record (found while rewriting, VERIFIED at the addresses)

1. `06-stage-load-flow/stage_table.tsv` header names +0x10 `hook_restart_10` and +0x14 `hook_continue_14`: the code reads
   +0x10 in ContinueAction (0x8020492C) and +0x14 in RestartAction (0x802064EC). README 06 section 2 has it right.
2. RestartAction / ContinueAction create their TStageInitalizeTask(flags 2) under **group 3 (Scene)** (`li r4,3` at
   0x80206478 / 0x802048D0 -> 0x801EB614), the build under group 6. By r2-04 1.1 / 1.5(g) a Scene-direct task runs after
   all 13 subgroups, so the restart / continue init task sees block readiness in pass C, the build's in C+1.
3. The ResourceManager pending count (+0x10) is raised by every **add** too (stores at 0x80012A18 and 0x8001295C), not only per load
   in the update: it is already n after the build (pass k), reset and recounted in k+1. A resource left in state 4
   (failed) is loaded again in every update (0x80012A7C compares the state with 3 only) and keeps the count above 0.
4. TStageInitalizeTask ends in the update where the settle count reaches 3: two updates after the players' update, not
   "3 more updates" (0x8017761C..0x80177630).
5. The build calls 0x801727C4 twice (0x8017873C, 0x80178750), and the teardown makes six more pairs than RE 06 2.5 lists
   (0x80013BC4 -> 0x8004FFDC, 0x80099B58 -> 0x801DA1A0, 0x800DE308 -> 0x801DD048, 0x80021B08 -> 0x800C8F68,
   0x801782EC -> 0x8034C1EC, 0x80074598 -> 0x801748E8).
6. 0x80177868 returns 0 only when the ONE object cannot be created; its async result is 0x8004CC94's. A refused request
   leaks the 0x58 object on every retry (above).
7. The StageManager ctor (0x80178C2C) also resets TBlockManage's globals (0x8003AEB8) and calls 0x8004427C /
   0x80044670(f1 = 0.0) after setting state 0; the loading screen gets the stage id only in play mode without G+0x126.

## 9. Results and open items

Tests (tests tree, Release, coordinator): CTest `stageload|native_file_api_tests` 8/8 - the oracle (every owned
function against the original instructions, call logs with r14..r31 / f31 at every stand-in, all guest memory outside
the stack, half the calls on an 8-byte-aligned stack, every resume point of the resumable owners), the 5 negative
controls (WILL_FAIL), the native tests, and the owner list against extract/native-owners.txt.

Game (release preset, lifted renderer, MSVC 19.52; `SHADOW_RETAIL_SHOE_JETS=1`):

| Run | Result |
|---|---|
| gate, owners ON, first image (guest_call frames) | 10/12: both state digests differed (heap records the game fills from stack leftovers) |
| gate, ON, register image + framed map helpers | 10/12, same digests |
| gate, ON, `guest_call_in_frame` (callee frames at the exact owner frame on 8-byte-aligned stacks) | **12/12** (`.build/gate/sl-on3`) |
| gate, OFF baseline (`SHADOW_NATIVE_STAGELOAD=OFF`) | 12/12 (`.build/gate/sl-off`) |
| A/B Westopolis x5 exclusive, A = OFF, B = ON with the leaves installed | CPU median 20.469 / 20.813 s (+1.7 %): not accepted |
| A/B Westopolis x5 exclusive, final installed set | CPU median A 20.891 s / B 20.922 s (+0.15 %), cycles 62.59 / 62.70 G (+0.18 %); A spread 20.53..20.95 s, B 20.41..21.08 s: inside the spread (`.build/ab/west5b`) |
| gate, final image (the installed set above) | **12/12** (`.build/gate/sl-on4`) |

Open:
1. (closed on rewrite/ds-stageload-exit: no owner makes a nested guest call; section 10.)
2. The in-stage event-scene loader (TPjsEventActionScene) and the loose-file loaders stay the game's (INVENTORY).
3. The manifest comes from the RE record's generated table, not from the DOL at run time (cache misses only).
4. The host-side modules (prefetch cache, Far World preload sink) are not wired into the runtime: they wait for the
   asyncio piece's native file layer and Far World W-A's `Sources` (section 7).

## 10. Stage exit (fixed on rewrite/ds-stageload-exit, 2026-11-30)

**The fault.** On the integrated build (rewrite/ds-integration step 7, exe 7c28bef1) leaving stage 402 stopped the game:
`[guest_call] 0x801EB624 did not return to 0x8017825C: pc 0x8004EECC lr 0x8004ECB0`. StageManager::teardown's owner
called the Scene reset 0x801EB624 with a nested `guest_call`; the reset runs the task walker 0x8004ECAC over the Scene
subtree, which left to the dispatcher, and a nested guest_call cannot return across that. Reproduced from the
recording with the step-7 exe, Far World on and off (`.build/repro/int-on`, `int-off`: both stop at that line). The
tape gate never leaves a stage, so no gate run reached it; the oracle's stand-ins never left, so no test did either.

**The fix.** Every installed owner that calls guest code became resumable (section 4), not only teardown.

**Audit of the owners as installed at 2e089a6** (every nested call; "leave" = the callee can hand the CPU to the
dispatcher):

| Owner | Nested calls | Can a callee leave? | Now |
|---|---|---|---|
| teardown 0x801781B8 | 41 + the row's teardown hook | **yes, seen**: Scene reset 0x801EB624 (task walker) at 0x8017825C; also task kills (0x800C0770 TGameInfomation, 0x8004604C LandDisp), the banks out 0x801D64FC, the set-data release 0x800CBC08 (stageRelease -> ResourceManager remove -> unload / delete), the motion purge, the hook | resumable, 42 sites |
| retry 0x8017837C | the dat.one request (owner) | through the request | resumable, 2 |
| dat.one request 0x80177868 | sprintf, new, ONE ctor, OSReport, async open; sync open + callback (a branch no caller takes) | **yes** on the sync branch (0x8004CE1C reads synchronously; the callback reads texCM); the async branch only queues | resumable, 9 |
| requestEnd 0x80178B38 | action controller, 0x800BB1D0, 0x801E3238, the pause request 0x801E31EC | possible (pause-task code; not seen) | resumable, 4 |
| StageManager ctor 0x80178C2C | phase base, font holder, read pause, record setter, NowLoading open 0x802BF08C, action reset, TBlockManage reset, 0x8004427C / 0x80044670 | possible (the NowLoading open creates tasks; not seen) | resumable, 11 |
| RestartAction 0x802062AC / ContinueAction 0x802046BC | 59 / 63, the restart / continue hooks, player placement, set-object resets, a new init task | **yes, possible**: the hooks destroy and re-create stage tasks (kills -> the walker), the set resets release resources | resumable, 59 / 63 |
| TStageInitalizeTask exec 0x80177510 | read pause, start data / point, TBlockManage set point / flip, blocksReady (owner), NowLoading close + holders | possible (the NowLoading close kills its tasks) | resumable, 12 |
| blocksReady 0x801773CC | player creation 0x800AD680 (x1 or x2), placement, final-boss attach, set point | possible (player construction creates tasks and queues archives) | resumable, 7 |
| TStageInitalizeTask ctor 0x80177684 | Task base ctor | no (links a task) | resumable, 1 |
| ResourceManager add / addDynamic / remove | map end / find / insert / erase; remove: the resource's unload (vf +0x10) and delete (vf +8) | remove: **possible** (an unload releases archives and their RW objects); add / addDynamic: no | resumable, 3 / 3 / 5 |
| build, StageManager update, ResourceManager update, task exec | already resumable at 2e089a6 | yes (sync reads) | resumable, 88 / 11 / 4 / 2 |
| record setter 0x80203BC4 | none (its leaves computed inline) | - | plain owner |

**Test.** `stageload_oracle_tests` checks `stageload::guest::site_coverage()`: in the reference interpreter every call
of a resumable owner leaves to the dispatcher (the owner returns at the call; the interpreter runs the callee and
enters the site's owner entry) - the path a yield, the walker or a kill takes in the game - and all 300 return sites,
teardown's 42 included, must have been resumed (`resumable owners: 300 of 300 return sites resumed`).

**Regression run** (the recording of the fault; it and the card are copied into the out folder before use):

```
tools\stageload\replay_stage_exit.cmd <ShadowTheHedgehog.exe> <new out folder> --far-world
tools\stageload\replay_stage_exit.cmd <ShadowTheHedgehog.exe> <new out folder>
```

Run them through the machine coordinator (`.coord\coord.ps1 run -Kind game-run`, a .cmd calling the two lines). The
recording is `H:\NukkoroGit-ds-int\.build\crash-exit\rec1` (stage 402, recorded with Far World on), the card
`H:\NukkoroGit-ds-int\.build\step7\save-data` (override with STAGE_EXIT_REC / STAGE_EXIT_SAVE). Pass = exit code 0 and
no "Stop reason: execution fault" in the out folder's stdout.log.

## 11. Stage-exit fix: results (exe fe3e9d36, release preset, MSVC 19.52, built from rewrite/ds-stageload-exit)

| Check | Result |
|---|---|
| Reproduction with the step-7 exe 7c28bef1 (`.build/repro/int-on`, `int-off`) | both stop at 69.6 s game time: `[guest_call] 0x801EB624 did not return to 0x8017825C` (Far World on and off) |
| Regression replay, fixed exe, Far World ON (`.build/repro/fix-on`) | exit 0, runs past the exit to the 420 s budget; the recording's checkpoints 69 of 69 match |
| Regression replay, fixed exe, Far World OFF (`.build/repro/fix-off`) | exit 0, past the exit to 420 s; checkpoints diverge at 34 of 69 on `rng` (the recording was made with Far World on, whose randomness isolation differs - expected) |
| CTest `stageload|native_file_api_tests` (tests tree) | 8/8; oracle `resumable owners: 300 of 300 return sites resumed` |
| Tape gate (wt-fix-shoes gate.ps1, `SHADOW_RETAIL_SHOE_JETS=1`) | **PASS 12/12** (`.build/gate/exit1`) |
| Far World ON (`run_tape --far-world`) | Westopolis state **81e84c534c31**, Final Haunt state **7ff58c2bb33f** (the references) |
| A/B Westopolis x10 exclusive, A = 7c28bef1 (step 7), B = fe3e9d36 | game-thread CPU median 20.617 -> 20.602 s (-0.08 %; A 20.22..20.91, B 20.55..20.80), cycles 61.64 -> 61.63 G (-0.02 %): not slower (`.build/ab/x10`) |
