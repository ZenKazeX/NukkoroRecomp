# Integration fixes after the distance/streaming/I-O integration

Fix round on `rewrite/ds-integration` 2524fdb (exe md5 426a8657). Brief:
`H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\FIX_BRIEF.md`. Three fix branches, merged in this order:
fix-misc, fix-backdrop, fix-hle. Each branch documents its own part here (fix-misc: this file's first sections).

## fix-misc (`rewrite/ds-fix-misc`)

Four smaller issues, one commit (or more) each.

### 1. io-callers' nio port: no job outlives the port (hardens 17543ce)

**What 17543ce fixed.** `io_callers_tests` hung in 6 of 10 runs once the port ran on nio: `nio::Ticket::cancel()`
does not stop a running job, the jobs wrote the port's counters through raw pointers, and `~NioPort` did not wait.
The integrator made the counters shared-owned and made the destructor wait for the uncancellable jobs it still held.

**What the review found still open.**

| race | before | now |
|---|---|---|
| a job that `settle()` left InFlight, or that `cancel()` could not stop (already running) | dropped by the port: nobody waited for it. Its job holds an `AssetSource`, which refers to the `AssetSystem` (`read_patch()` in `view()`), so it could read a destroyed asset system after the port and its owner were gone | kept in `detached_` (completed ones pruned on each add); the destructor waits for them too |
| a job completing during destruction | the destructor's `wait()` returned when the request was complete, but the engine dropped the job (and its captures: source, counters) only AFTER waking the waiters | nio releases a request's source, callback, job and captures BEFORE it is seen complete (`finish()` order), so a completed ticket means the engine holds nothing of the caller's |
| `settle()` vs `cancel()` | `cancel()` on a running job returned false and the ticket was dropped | same `detached_` path; `cancel()` still counts the request as cancelled (unchanged stats) |
| shutdown order with the engine's workers | the port uses the process engine `nio::Engine::shared()` (a function-local static, destroyed after every port at exit). If the engine has shut down first, every request is already complete (queued ones `ShuttingDown`, running ones finished before the workers joined) and a `Ticket` falls back to its own state (weak core), so the destructor returns at once | unchanged (documented in the destructor) |

**nio API 1.4 (additive, `docs/io/NIO_API.md` "Changes").** `Ticket::cancel_or_wait()`: the teardown primitive -
cancel if queued, otherwise wait; on return nothing of the request runs or is held by the engine. `~NioPort` calls it
on every ticket it holds, so a caller cannot repeat the "cancel() and forget" mistake. `kApiMinor` 4.

**Tests.** `io_callers_tests` gained `port_lifetime_tests` (no expectation changed):
- deterministic: every engine worker held by a gate job, 24 port jobs queued, 12 settled InFlight, the port destroyed:
  every asset source must be back to the asset system's own reference (negative control: before the destructor the
  queued jobs hold them). Before this fix the 12 settled jobs stayed queued with their sources;
- stress: 400 create / destroy cycles (8..103 requests each, settled / cancelled / waited / yielded / left in flight at
  random), each port destroyed with jobs in flight and its asset system right after it; after every destructor no job
  may hold a source.

**Results** (tests tree, MSVC 19.52, `.build/fix-scratch/loops2.log` / `loops3.log`):
- `io_callers_tests` **50 of 50** runs pass (slowest 0.28 s; lifetime: 400 cycles, 22,355 requests - 3,785 settled,
  3,696 cancelled, 3,750 waited, the rest in flight at destruction - jobs outliving their port: 0);
- `nio_tests` **50 of 50** (188 checks, 0 failures; the new `cancel_or_wait` checks: a queued job is cancelled and
  never runs, a running job is waited for, both jobs' captures are released when it returns, an invalid ticket is
  Refused, and `cancel()` on the running job is false as the negative control);
- negative proof: the same test against the 17543ce port (`io_port_nio.cpp` swapped in, then restored) fails both
  checks - the deterministic one, and the stress in 13 of 400 cycles (`ioc_old.log`).

### 2. `native_wait_points_retired_reach`: 0x80046900 stays retired, the tool sees switch tables

The failure: `0x80046900 in 0x8004679C: CAN RUN (data word 0x8051E4CC)`.

- 0x8004679C is not a function of its own: it is **case 2** ("state 2", the `_TEX` member scan) of
  LandALoadMananger::Exec 0x800466B4. Exec dispatches through a 13-entry switch table at **0x8051E4C4**
  (`lwz r0,0xB4(r3); cmplwi r0,0xC; bgt; lis r4,0x8052; slwi r0,r0,2; addi r4,r4,-0x1B3C; lwzx; mtctr; bctr`), and
  0x8051E4CC is entry 2 of that table. Its only entry is Exec's dispatch.
- Exec is in `extract/native-owners.txt` (the shared list), so it is owned in **both** builds; the fragment is emitted
  (the liveness analysis keeps every data-word target) but cannot be entered in the reference or the shipped
  (lifted) image. So the retirement is right, and it is not a lifted-only row (moving it to
  `wait-points-retired-lifted.txt` would be wrong: that list is for owners that exist only in the lifted build).
- Why the tool said CAN RUN: `closure_proof.table_consumers` counts every function that materialises an address up to
  0x40 bytes before the word. Two vtables sit right before the switch table - 0x8051E4A4 (RTTI 0x805E4964, slots
  0x80045FDC / 0x8004620C) and its secondary 0x8051E4B4 (offset -0x28, slots 0x800477A0 / 0x80039EFC) - and their
  ctor / dtor 0x8004625C / 0x80045FDC are live. They store those vtables; they never index into Exec's table.

Fix (`tools/platform/retired_wait_reach.py`): when a consumer's materialisation is the base of a compiler switch
dispatch (`cmplwi rI,N` + `bgt` before it, `lwzx` through it then `mtctr` / `bctr` after it) and the word lies inside
that table's N+1 entries, consumers that materialise an address before the table's base are dropped (a switch table
is a data object of its own). Verdicts can only move from CAN RUN to cannot; every other row is unchanged.
Negative control (`.build/fix-scratch/neg_reach.py`): with Exec removed from the owner set, the row is still
reported CAN RUN (through Exec).

**Results.** `native_wait_points_retired_reach` passes on this tree (`ctest2.log`, 14.5 s; reference tests tree
`recomp_pruned.csv`), together with `native_wait_points` and `native_wait_points_classifier`. Every other retired row
gives the same verdict as before (`cannot run (owned/pruned)`); 0x80046900 now reads `cannot run (no live entry)`.
Landstream's own tree (`H:\NukkoroGit-ds-landstream`, read only, no build; its tests tree has no generated
`recomp_pruned.csv`, so its lifted release csv stood in - 0x8004679C is in neither): its tool reports the same CAN RUN,
the patched tool run over its `closure_proof` / `extract` files passes (`.build/fix-scratch/ls_reach.py`).

### 3. `tools/native/ab_tape.ps1`: `-Workspace` and real `-Env` arrays; `run_tape.ps1`'s deletion guarded

- ab_tape called run_tape without `-Workspace`: from an `H:\NukkoroGit-*` tree run_tape looked for `H:\.coord`,
  `H:\game` and `H:\source\...` tapes, and every run failed.
- ab_tape joined `-Env` with commas and run_tape did not split `-Env`: only the first variable of an arm reached the
  game (the brief's "one env variable per arm" workaround).

Now:
- ab_tape calls run_tape **in-process** with a splatted hashtable: `-Extra` / `-Env` stay real `string[]` arrays end
  to end, and `-Workspace` is passed on. Only run_tape's per-run result lines are shown, as before.
- Both scripts: `-Workspace` defaults to `$env:SHADOW_WORKSPACE`, else the tree's parent (right for a `wt-*`
  worktree). When either script is itself started with `powershell -File`, PowerShell hands `-Env A=1,B=2` over as
  one string: it is split before every `NAME=` that follows a comma, so a value may still contain commas.
- Compared with `wt-fix-shoes\tools\native\ab_tape.ps1` / `run_tape.ps1`: those were identical to the repository's
  copies (same two bugs); they work there only because a `wt-*` tree's parent is the workspace.

**run_tape's deletion of `-Out`** (now in its help, section DELETION). Every run deletes its run folder recursively:
`-Out` itself with `-Repeat 1`, else `<Out>\r1 .. rN` (`-Out` is kept). Before, the only guard was "not inside
`game\` or the tape directory": a mistyped `-Out` of `.`, a tree root, the exe's own folder (`.build\release\bin\Release`)
or a drive root would have been deleted. It now refuses (exit 2, before the reservation, nothing deleted) a drive
root; a folder that is or contains the workspace, the tree, `game\`, the tape directory, the exe's directory or the
user profile; and a non-empty folder that holds none of a previous run's files (`stdout.log`, `session.json`,
`card.raw`). Checked with a copy of the script whose delete and run steps were replaced by prints
(`.build/fix-scratch/guard/`): all twelve cases behave as listed (drive root, workspace, tree, exe dir, game, tape
parent, user profile and its parent, a foreign non-empty folder: refused; a previous run, an empty folder, a new
folder: accepted).

**Proof** (`.build/ab/envproof`, from this `H:\NukkoroGit-*` tree with `-Workspace`): a 1-round A/B of the
426a8657 exe against itself, arm A `-Env SHADOW_RETAIL_SHOE_JETS=1`, arm B
`-EnvB 'SHADOW_RETAIL_SHOE_JETS=1,NIO_WORKERS=3,NIO_CACHE_MB=32'` (given through `powershell -File`, so also the
comma split). The game's own exit report shows all of arm B's variables arrived: A `[nio] backend iocp workers 4 ...
resident 0/67108864`, B `[nio] backend iocp workers 3 ... resident 0/33554432`; both runs state 6d9d956eec70;
`ab.json` records `env_b` as a three-element array. The x10 A/B below also ran through the fixed script.

### 4. Far World rule R3: one 0x801A9088 per far life across the orig_seen hand-over

Evidence: `distance-streaming-re\r2-01-enemy-lifecycle\README.md` item 1c, finding 5 and section 1.7 (R3), INDEX.md
"Far World issues found" item 2. 0x801A9088 (lock-on target, body CharaColli, damage receiver and callback) is made
by the AI start-up 0x801A7280 at its 3 -> 4 transition, once the appear gate (status vt+0x38, state 3) reports the
enemy visible. For a far life W-B holds it until orig_seen (B4) and makes it there (B5).

Where the hand-over is in the integrated tree: `far_world/entity_range.cpp`, `EntityRange::activate`, reached from
setobj's native layout pass through `setobj::ExtendedRange::orig_seen` (the slot's own position in the pass, rule G3)
or, without the native pass, from the pre-pass hook on 0x800CAC08 / 0x800CAA2C.

What the code did: `activate` already made 0x801A9088 only when the start-up's own call had been held
(`start_deferred`), so a start-up still in state 3 got nothing at orig_seen - R3 held by construction, but nothing
said so, nothing checked it, and nothing would have caught a double registration.

Now (guard, no behaviour change for today's W-B set):
- the start-up context hook records each far life's start-up task (`Life::startup`); at orig_seen `activate` reads
  its state (task +0x8, the word 0x801A729C dispatches on). State 3 (the appear gate holding the enemy): no
  0x801A9088 at the hand-over, even if one were held; orig_seen releases the cylinder hold and the start-up's own
  3 -> 4 makes the single registration at the original frame. Counted as `start_left_to_startup`;
- the guard: each far life records its one 0x801A9088 (`Life::start_made`: made at orig_seen, or its own 3 -> 4 after
  it). A second one for the same far life is a rule violation: counted (`start_repeats`, in the exit summary and the
  trace as `start_repeat`) and not run. Near lives and Far World off are untouched (the hook declines as before; off
  installs nothing).
- R4 (re-stamping core+0xF8 at orig_seen) is NOT implemented: it is a user decision.

Test `far_world_start_rule_tests` (new, reference interpreter): the real W-B hooks over a hand-built layout entry,
core, status and start-up task in guest memory; 0x801A9088 is a guest stand-in that counts its runs, the search
cylinder a stand-in that answers "inside" (so only Far World's hold keeps the gate shut). (A) a gated entry in state 3
spawned far: 3 frames held, the hand-over makes nothing, the start-up's own 3 -> 4 registers, total exactly 1 over
three more frames; (B) R2: a non-gated entry reaching state 4 while far: held, made at orig_seen, total 1; (C) a
second 0x801A9088 for the same far life is counted and not run; (D) Far World off installs no hook.

**Results.** `far_world_start_rule_tests` passes (ctest). Far World ON: Westopolis summary `start held 16 / made
14 / left to the start-up 0 / repeats 0`, Final Haunt `start held 3 / made 1 / left to the start-up 0 / repeats 0` -
no gated entry is extended today, so nothing changed (hashes below).

### Acceptance (issues 1 and 4 change the exe)

Exe `.build/fix1/ShadowTheHedgehog.exe` md5 **de3c33ac** (de3c33acdaa377d6eb4e9acd683f4bc8), release preset,
MSVC 19.52, built from the sources of commits d9ccb51 + 1a1964c.

- **Gate** (wt-fix-shoes `gate.ps1`, `SHADOW_RETAIL_SHOE_JETS=1`): **PASS 12/12** (`.build/gate/fix1`): Westopolis
  state 6d9d956eec70, audio c64ee7883f980f73, behaviour 1c58e3df08dd (behaviour_diff --exact PASS), screenshots
  5ff173d70e8e; Final Haunt state 46e94ea3142c, audio fa2abc800651039e.
- **A/B** (this tree's fixed `ab_tape.ps1`, Westopolis x10, exclusive, A = 426a8657, B = de3c33ac,
  `.build/ab/fix1-x10`): game-thread CPU median 20.836 -> 20.867 s (+0.15 %, B lower in 4/10), cycles 62.293 ->
  62.569 G (+0.44 %, 5/10): **inside the run-to-run spread, not slower**. Deterministic counters equal in every run.
- **Far World ON** (`--far-world`): Westopolis state **81e84c534c31**, Final Haunt state **7ff58c2bb33f** - both the
  references; the 10 Westopolis screenshots (`.build/farworld/png-fix1`) are byte-identical to `png-int6`.
- **Tests:** the integration's ctest set plus the new tests: all pass (`ctest1.log`, `ctest2.log`; the one failure in
  `ctest1.log` was `native_wait_points_retired_reach` before the tests tree's generator had run - no
  `recomp_pruned.csv` yet - and it passes in `ctest2.log`).

### For the other fix branches

- nio is now API **1.4** (`kApiMinor` 4). A branch that adds its own nio change should take 1.5.
- `nio::Engine` `finish()` releases a request's holdings before the waiters wake: a callback or job capture whose
  destructor waits on its OWN ticket would now deadlock (none does in this tree: io-callers, io-cri `post`,
  ds_asyncio's `Done` guard checked).
- `ab_tape.ps1` / `run_tape.ps1` in this branch take several `-Env` variables per arm and need no `-Workspace` from a
  `wt-*` tree; from `H:\NukkoroGit-*` pass `-Workspace` or set `SHADOW_WORKSPACE`. run_tape now refuses an `-Out`
  that is not empty and not a previous run's folder.
- `far_world::Stats` gained `start_left_to_startup` / `start_repeats`, and the exit summary line has two more fields
  (`left to the start-up N / repeats N`).
- CMakeLists.txt: one new test block right after `setobj_contract_tests` (`far_world_start_rule_tests`).
