# Distance + streaming rewrite, piece "asyncio": the game's asynchronous file I/O

Branch `rewrite/ds-asyncio` (base `rewrite/far-world` 7fe994a). Brief:
`H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\REWRITE_BRIEF.md`. RE record: `distance-streaming-re\08-async-io-cri-dvd\`
(REWRITE SPEC section 11) and `r2-04-frame-order-io\` (task tree, completion pass rule, worker windows, no flush at
teardown). Evidence marks: **VERIFIED** (read from the instructions at the address given, or proven by a test named
here), **INFERRED** (reasoning given).

Scope: the TBGRead background reader (FIFO, one read in flight, main-thread allocation, whole-file read, completion
Task under group 0, read pause 0x805EF1DC), the name-list exists gate 0x801E2A28 (3,614 names), the whole-file sync
load 0x800450C4, and RtGCNFS / the game file API boundary. CRI (ADX / AFS / SFD) is out of scope; its reads share no
queue with the game's in this port (section 7).

## 1. What was already native, and what this piece adds

Most of this area was made native before the rewrite (docs/NATIVE_STREAMING_REPLACEMENT_PLAN.md; the defaults since
2026-11-08, S4). The rewrite builds on it and does not duplicate it:

| Layer | Native code | State | Proof |
|---|---|---|---|
| DVD SDK entry points | `native_file_api.cpp` | owners (never decline) | `native_file_api_tests`, `native_file_api_reference_tests` |
| RtGCNFS open / read / close / sync / abort | `native_rtgcnfs.cpp` | owners | `native_rtgcnfs_tests` |
| TBGRead's chunked read 0x80045150 | `native_rtgcnfs.cpp` | owner (`GEKKO_NATIVE_BG_READ`, default 1) | `native_bg_read_tests` |
| TBGReadManager::update 0x800453E0, the read's publication at the reaper, no TBGRead object (W2) | `native_expand_jobs.cpp` | owner (`GEKKO_NATIVE_EXPAND_JOBS`, default 5) | `native_expand_jobs_tests`; census runs (STREAMING_DIFFERENTIAL_VALIDATION.md 9) |
| Whole-file sync load 0x800450C4, ONE layer | `native_one.cpp` | owners (`GEKKO_NATIVE_ONE`, default 1) | `native_one_tests` |
| **Exists gate 0x801E2A28 + index 0x801E2B88** | **`ds_asyncio.cpp` (new)** | **C++ owner behind `SHADOW_DS_NAME_GATE=1`; pure model for native callers** | **`ds_asyncio_tests` (new)** |
| **TBGRead byte counts** | **`ds_asyncio.h` `BgReadSizes` (new)** | **library** | **`ds_asyncio_tests` against 0x80045150** |
| **Host page-in of every RtGCNFS open** | **`ds_asyncio.cpp` `Prefetcher` (new)** | **behind `SHADOW_DS_PREFETCH=1`** | **`ds_asyncio_tests` (host-only)** |
| **read_sync hazard instrumentation** | **`native_rtgcnfs.cpp`** | **always (counts only)** | **exit report line** |

`INVENTORY.md` lists every guest function of area 08 with its native counterpart and status.

## 2. Contract kept bit-exact (feature off)

From 08 REWRITE SPEC (a) and r2-04 1.5 / 1.7 / 2b, with the reference being the current native runtime's behaviour
(contract C2, user decision 2026-11-04):

1. **Admission**: the answer comes from the baked 3,614-name list in main.dol with the original's normalisation; a name
   missing from it is dropped by 0x8004506C with no callback and no state change. Never the host file system (a mod
   adding a file must not change which requests run; the 24 stages without a `.fog` depend on the drop). The C++ owner
   reads the list and its index from guest memory exactly as the original does (section 3).
2. **Queue policy** (unchanged code: the W2 owner of 0x800453E0): FIFO, lists 0 > 1 > 2 (every requester passes 1), at
   most one spawn per update, only with in-flight 0x805EF1D8 == 0 and pause 0x805EF1DC == 0, open on the game thread,
   failed open dropped silently, node freed at spawn, `alloc(roundup32(len), 2)` on the game thread when the request
   has no buffer, word +8 := roundup32(len).
3. **Bytes**: the whole file from offset 0 regardless of the request's size; reported size = the 0x2000-chunk sum with
   the last chunk rounded up to 32 (`BgReadSizes::reported`, proven against 0x80045150).
4. **Publication**: W2's rule - the completion Task (0x48, Task ctor under the read manager's parent = group 0) is built
   at the reaper's entry of the main-loop iteration after the spawn; it first updates in that iteration's tree pass,
   after the read manager (so the next spawn precedes the previous callback, r2-04 1.5(d)). In-flight +1 at the spawn,
   -1 at that reaper.
5. **Pause**: unchanged guest code (setter 0x80045320 from the StageManager ctor and TStageInitalizeTask's 30-pass
   countdown; lift in k+30, first spawn k+31, r2-04 1.5(b)); it blocks spawns only.
6. **No flush at teardown** (r2-04 2b): queued requests, an in-flight read and pending completions survive into the next
   stage. Nothing in this piece adds a flush (an erratum-switch candidate, section 8).

## 3. The exists gate, rewritten (0x801E2A28 / 0x801E2B88) - VERIFIED from the instructions

Index build 0x801E2B88 (called once at boot through the getter 0x801E2B54 from 0x801E2694, before 0x801E26A8 installs
the filter; guard byte r13+0x4565):
- `memset(0x80584B60, 0xFF, 0x6C)`; count = the data word 0x805F7520 (`lwz r8, -0x3260(r2)`) = 3,614;
- for i = count-1 down to 0: first byte of `table[i]` (0x8053F638, signed) in 'A'..'Z' -> `index[c - 'A'] = i`
  (0x801E2C00 `stw r7, -0x104(r4)`), so each letter ends with its FIRST name;
- `index[26] = count` (0x801E2C1C); for j = 25 down to 0, `index[j] < 0` -> `index[j] = index[j+1]` (0x801E2C28..44).

Exists 0x801E2A28(path), frame 0xA0, buffer at sp+8, r28..r31 saved at sp+0x90:
- copy loop (ctr = 0x80, 0x801E2A48..0x801E2AAC): each byte, signed compare: 'a'..'z' -> minus 0x20, '\' -> '/', else as
  is; stored, then tested for NUL. At most 0x80 bytes; a path of 0x80 bytes or more is left unterminated in the buffer.
- bucket (0x801E2AB0..0x801E2AE8): c = buffer[0] (signed). **c < 'A' -> [0, index[1])** (`lwz r29, 4(r3)` with r3 =
  0x80584B60), else `[index[c-'A'], index[c-'A'+1])` (`lwz r0, -0x104(r3)` / `lwz r29, -0x100(r3)` with r3 = 0x80584B60 + c*4;
  past 'Z' these are words after the 27-word index).
- start == -1 -> 0 (0x801E2AEC); else the first i < end (signed) with `strcmp(table[i], buffer) == 0` -> 1, else 0.
  strcmp 0x803AD96C is a leaf (no frame).

Facts checked on the DOL's list by `ds_asyncio_tests`: 3,614 names in the disc's FST order (grouped by first letter; not strictly byte-sorted: 2 inversions), no duplicates, upper case, '/' separators,
every name starts with 'A'..'Z', longest 41 bytes. Consequences: for real input the c < 'A' range never matches (no
name starts below 'A'), and a path of 0x80+ bytes never matches (no name that long).

The C++ owner (`ds_asyncio::serve_exists`):
- writes the original's frame (back chain, saved LR at the caller's sp+4, r28..r31 at +0x90, the buffer bytes exactly as
  the copy loop stores them) and leaves r3, r0, r1, LR and r28..r31 as the epilogue does;
- reads the index, the pointer table and the strings from guest memory (so it equals the original under any memory
  state it accepts), and compares byte by byte, continuing past an unterminated buffer into the stack words as strcmp
  does;
- declines (writes nothing; the original instructions run) only when the bucket range would scan outside
  `[0, count)` - possible only for a first byte past 'Z' with odd memory after the index.

The pure model (`NameListGate`) builds the same index from the list and answers `Yes / No / Unknown` (Unknown: a first
byte past 'Z', or an unterminated buffer against a name of 0x80+ bytes - the two cases where the original reads memory
outside the list). `NameListGate::shared()` is published from guest memory at the owner's first call (switch on; otherwise it stays null
and Far World keeps the namespace answer) and is the far-visibility query "is this a disc file the game could
request" (`contains`).

## 4. TBGRead byte counts (VERIFIED)

`BgReadSizes::allocation(len) = roundup32(len)` (0x800454A4..0x800454B8). `BgReadSizes::reported(len, chunk)`: while
the remaining count is greater than the chunk (signed compare) add the chunk, else add the remainder rounded up to 32;
chunk 0 reads the file in one RwFread and returns len x count. Proven against the loop 0x80045150 with an RwFread that
delivers every count, over lengths 0..0xFFFFFFE0 (including the signed-compare region past 2^31) and chunks 0, 0x100,
0x2000, 0x7FFFFFFF. A negative chunk (>= 0x80000000) never ends for some lengths in the original; the game passes only
0x2000 (`li r7, 0x2000` at 0x800456C0).

## 5. Modernized: host I/O off the game thread (`Prefetcher`) - not observable

The files are RAM-resident through mapped views (FileProvider / the storage backend's views): a read is one host copy
into guest memory, and the only host I/O left is the page-in of a cold mapping. Until now that page-in happened as
4 KiB major faults on the game thread, inside the guest's read (`MappedFile::prefault()` existed but had no caller;
fog-colour-intel NOTES round 5).

With `SHADOW_DS_PREFETCH=1` every file the RtGCNFS open owner resolves (TBGRead spawns, whole-file sync loads, ONE Open,
RwFexist / FileLength probes) is handed to one `std::jthread`:
- the game thread pays one short mutex + notify per open (`Prefetcher::submit`), never a wait;
- the worker acquires the asset through the resource manager (thread-safe; the same path Far World's workers use),
  calls `assets::prefault_range` (PrefetchVirtualMemory / MADV_WILLNEED: large asynchronous reads) and touches one byte
  per page, so the pages are in the process's working set before the game thread copies them;
- the worker reads host memory only, never guest memory or game state; nothing the guest sees changes (bytes, calls,
  order, timing). If the worker is behind, the copy takes the faults itself, exactly as before.

Why this is where the time is: a TBGRead spawned in iteration N is copied at the reaper of N+1, one frame later
(about 16 ms of lead for the OS); a sync load copies right after its open, and still gains from the OS reading the
whole range at once instead of fault by fault. Warm-cache runs (the tape gate, A/B timing) see little either way: the
gain is the cold first load after boot.

## 6. Native hazards in this piece

| Hazard (08 11(e), fog-colour-intel round 5) | Where | What was done |
|---|---|---|
| `MappedFile::prefault()` has no caller: first touches page-fault on the game thread | asset providers | `prefault_range` (MappedFile::prefault is now a call of it) used by the Prefetcher on a host thread (section 5) |
| W2 `read_sync` without the thread-ready check | `NativeRtGcnFs::read_sync` (W2's chunked read at the reaper, NativeOne's reads) | Analysed: the default runtime has exactly one guest thread (os.threads stops the run at an OSYieldThread with a second one), so the elided yields could only differ when an interrupt is pending - it is then taken at the next dispatch, as in every reference run (changing it would change the reference). Now **counted**: `yields_elided_not_noop` (RtGCNFS exit line) counts every elided yield where OSYieldThread would not have returned at once. Must read 0 with no pending interrupt; non-zero is evidence, not silently ignored. NativeOne keeps its own pre-check (it declines with a thread ready). |
| PrsAhead decode-ahead waits up to 50 ms per member on the game thread; up to 96 MiB speculative | `prs_ahead.cpp` / `game_memory.cpp` | **Not in this piece** (PRS / TExpandBG belong to the archives piece). Recorded as a seam. |

## 7. Contracts that differ on purpose

- The exists owner's volatile registers (r4..r12, CTR, CR0/1/5-7) are not the original's; the ABI makes them
  caller-dead and no caller reads them (the repository's owner rule, as `native_bg_read_tests`).
- CRI shares no drive queue here: in the native file API a read completes inside its entry point
  (native_file_api.h), so the console's single DVD FIFO at priority 2 (r2-04 2a) is not modelled; it was never
  gameplay-visible (r2-04 2a rule).
- Far World's file-exists check (`lifted_render.cpp`) now also requires `NameListGate::shared()->contains()` - the game's own admission - when the list is published (switch on); a file a mod adds outside the list is then not cached far either. With Far World off nothing changes; with the list unpublished the namespace answers as before.

## 8. Errata candidates (not implemented; keep with the feature off)

- Teardown keeps queued / in-flight reads (r2-04 2b): a stale `.fog` completion can reach the next stage; a switch
  would cancel requests whose requester was destroyed.
- The reader overruns a caller buffer smaller than the file (sizes ignored).
- Enqueue writes the node before checking the allocation; path copies of 0x40 / 0x44 bytes (no disc name is longer
  than 41).

## 9. Installed or library

See "Installation status" at the end of this file (filled from the gate and timing runs).

## 10. Corrections to the RE record

- 08 README inventory row 0x801E2A28 says "c<'A' -> whole table". Wrong: the range is `[0, index[1])` (`lwz r29,
  4(r3)` at 0x801E2ACC). Unobservable with the disc's list (no name starts below 'A').
- 08 README 4.3 / 5: the index count 0x805F7520 is a data word (3,614 in the DOL), not written at run time.
- 08 REWRITE SPEC (a) 1 "max 0x80 chars": the copy stops after 0x80 bytes WITHOUT a terminator; matching then depends
  on the stack bytes after the buffer (never for disc names, all shorter).

## Installation status

**Installed as the default** (commit 11abaf1 and later): the DVD SDK removal, the exists-filter owner
(`SHADOW_DS_NAME_GATE`, "0" = original) and the prefetcher (`SHADOW_DS_PREFETCH`, "0" = off).

- **Gate 12/12 PASS** (2026-11-29, `wt-fix-shoes\tools\native\gate.ps1 -Env SHADOW_RETAIL_SHOE_JETS=1`, the same script
  and references Far World used; exe md5 e81416bf, `.build\gate\asyncio-default\result.json`): Westopolis state
  6d9d956eec70, audio c64ee7883f980f73, behaviour 1c58e3df08dd (behaviour_diff --exact PASS), 10 screenshots 5ff173d70e8e,
  Final Haunt state 46e94ea3142c, audio fa2abc800651039e.
- **Exit-report counters on every gate run**: `[file-api] opens 0 ... callbacks 0 ... removed-DVD-entries 0` (no DVD
  entry point was entered); RtGCNFS `yields ... where OSYieldThread would not have returned at once 0`; exists filter
  owner 24 calls (Westopolis; 22 found), 0 declined; prefetch ~109 opens submitted, ~95 files / ~11 MB paged in, 2-3 ms
  of worker time per run.
- **Tests** (Release `tests` tree): ds_asyncio_tests, native_file_api_tests (with "the DVD SDK is removed in
  production"), native_file_api_reference_tests, native_bg_read_tests, native_cri_file_device_tests,
  native_directory_scan_tests, native_rtgcnfs_tests, native_one_tests, native_expand_jobs_tests: 9 of 9 pass.
- **A/B timing** (exclusive, Westopolis tape, 5 interleaved rounds, the same exe; A = new defaults, B =
  `SHADOW_DS_NAME_GATE=0 SHADOW_DS_PREFETCH=0`; `.build/ab/asyncio2`): game-thread CPU A 20.109 s [19.766 .. 20.297] vs
  B 20.094 s [19.875 .. 20.203], cycles 60.17 G vs 59.93 G, audio / frame-callback / reverb per frame equal - every metric
  "inside the run-to-run spread" (ab_summary.py's rule): not slower. State md5 6d9d956eec70 in all 10 runs.
  The DVD removal itself has no runtime cost by construction (no removed entry point is entered: counter 0).
  Note: `wt-fix-shoes/tools/native/ab_tape.ps1` passes `-Env` to run_tape comma-joined and run_tape does not split it,
  so only the first variable of an arm reached the game; a first A/B (`.build/ab/asyncio`) was void for that reason.
  The valid run used a scratch copy that calls run_tape in-process (`.build/ds-scratch/ab_tape_envfix.ps1`).
- **Load time, warm cache** (`GEKKO_PF_LOAD_STAMP=1` in the same runs; ms since process start): stage build to first
  gameplay frame (`state0` -> `play`) median 30.4 ms (A) vs 30.6 ms (B); process start to `play` median 327 ms (A) vs
  340 ms (B), ranges overlapping (A 321.6 .. 353.7, B 317.6 .. 347.7). Warm: no measurable gain or loss - the files
  were already resident.
- **Load time, cold cache: NOT measured.** A cold run needs the OS standby list purged between runs (administrator
  rights, e.g. RAMMap "Empty Standby List"), which this session does not have. That is where the prefetcher is meant
  to pay (page-in on a host thread with PrefetchVirtualMemory instead of 4 KiB faults on the game thread).

## DVD SDK removal (user directive 2026-11-29: "remove the DVD SDK completely and rewrite it with a modern system")

### Census (how every DVD SDK function and every former DVD caller is reached; table in INVENTORY.md)

The image is generated from main.dol with `extract/native-owners*.txt` (thunks for owned functions) and the lift-site
lists (lowered call sites); everything without a live caller is pruned. Classification per function: OWNER (thunk),
PRUNED (no body in the image), EMITTED (translated body). VERIFIED on the generated code (`recomp_pruned.csv`, and a
search of every generated shard for a call of a DVD SDK function); census script `.build/ds-scratch/dvd/census_md.py`.

| piece | functions | how it was reached before | now |
|---|---|---|---|
| SDK DVD library 0x803798F8..0x8037E300 (DVDLow*, __DVDFSInit / DVDConvertPathToEntrynum / FST walk, the drive state machine, the waiting queue 0x8037DA88.., error store, __fstLoad, the DI handler) | 128 | only from the 22 entry points below and from each other | 106 PRUNED; 22 entry points are thunks, now REFUSING owners |
| __OSGetDIConfig 0x80371768 | 1 | EXI's devkit test (pruned) | refusing owner |
| OS reboot from disc 0x80373A00.. (__OSBootDol path: ReadAbs / CheckDisk / CancelStream / Prepare reset) | 8 | OSResetSystem (a native owner that ends the program) | PRUNED |
| OSInit's DVDInit / DVDInquiryAsync, game init's DVDInit, DVDSetAutoFatalMessaging, OnReset's __DVDTestAlarm | 5 sites | translated call sites | lowered to nothing (`lift-sites-native.txt`; OSInit is a native owner) |
| RenderWare RtGCNFS 0x8047B818..0x8047C4E0 | 46 | RwFopen / RwFread through the fs table | open / read / close / sync / abort are native owners over `device_read` (no DVD call); submit, callback, drive switch PRUNED; fs helpers without DVD calls stay translated |
| CRI gcCi 0x803CDA00..0x803CEB00 (cvFs "DVD" device under ADXF / ADXSTM / Sofdec) | 26 | through its interface table 0x80569FC8 | the 14 entries are native owners over `device_read` (NativeCriFileDevice); the rest PRUNED except 3 small helpers without DVD calls |
| disc-error / cover screen 0x8032D138..0x8032E290 | 22 | per-frame drive check from game main, the RtGCNFS error callback, the readers' load-hold query | the drive check's call site is lowered to nothing; the hold query (always 0) and the RtGCNFS error callback (always "retry ok") are native owners; the screen 0x8032D4CC and its texts PRUNED |
| directory scan 0x80044ED4 (DVDOpenDir / ReadDir) | 1 | debug movie list | native owner over the namespace |
| TBGRead reader thread, sync loads 0x800450C4, ONE Open | - | RwFread -> RtGCNFS | W2 owner + RtGCNFS owners; no thread, no DVD |
| ARAM / AR | - | memory <-> ARAM only (motion clips, GCAX banks, CRI ring) | not DVD; unchanged |
| boot (apploader / FST) | - | the console's IPL and apploader | never run: the executable boots the DOL directly; no FST in guest memory (0x80000038/3C stay 0); the namespace is built from files/ |

Calls of a DVD SDK function from translated code in the generated image: **none**. Data words naming a DVD SDK function:
one (0x805EEC38, the SDK's default callback pointer), read only by pruned SDK code.

### What changed in this branch

- **The emulation is gone from the game.** `NativeFileApi::install()` (production) installs the 23 DVD SDK entry
  points and the SDK callback-return entry as REFUSING owners: entering one stops the run with
  "file API <name> entered from LR <caller>: the DVD SDK is removed" and counts `removed_entries` (exit report
  `[file-api] ... removed-DVD-entries`). No DVDFileInfo, command block, callback continuation ('NFCB'), disc ID,
  inquiry, drive status, cancel or FST logic remains in the game binary. The addresses stay in
  `extract/native-owners.txt` only so the generator emits a thunk instead of the SDK's body.
- **The oracle survives as a test fixture.** The old emulation moved verbatim to
  `runtime/tests/support/dvd_oracle_fixture.cpp` (`NativeFileApi::install_dvd_oracle_fixture`), linked only into the
  six reference tests that run ORIGINAL RtGCNFS / gcCi / directory-scan / TBGRead code (native_bg_read_tests,
  native_cri_file_device_tests, native_directory_scan_tests, native_rtgcnfs_tests, native_file_api_tests,
  native_file_api_reference_tests). `native_file_api_tests` gains "the DVD SDK is removed in production" (every entry
  stops the machine, is counted, writes nothing; negative control: the fixture's DriveStatus does not stop).
- **The one read**: `NativeFileApi::device_read(token, address, length)` is the native file system's read for every
  former DVD caller. Host side: path -> entry in `AssetNamespace` (files/ plus mod replacements, 64-bit sizes),
  token -> (asset, 64-bit offset) in `AssetAddressSpace`, one copy out of a memory-mapped file.
- **Async host I/O, prefetch, caching** (now default ON): `ds_asyncio::Prefetcher` pages every opened file in on a host
  thread (PrefetchVirtualMemory + touch); the OS page cache is the cache (mapped views, shared, evictable).
- **The disc-error and cover-open states are impossible**: no drive exists, so no drive status, cover, retry, fatal or
  wrong-disc state can be produced. The game's per-frame drive check is not called; the load-hold query answers 0 and
  the RtGCNFS error callback answers "no error" unconditionally; the screen's code is not in the image.

### What stays guest-visible (bit-for-bit with Far World off)

- The 32-bit token each guest record keeps (RtFile +0x70, gcCi handles): guest memory is digested by the gate, so the
  values are unchanged. They are handles, not disc offsets: host-side offsets and sizes are 64-bit. A file whose size
  does not fit the guest's 32-bit length word is refused at open (no disc file comes close).
- Completion visibility, request order, the read pause, byte counts and sizes, the name-list drop, CRI status timing:
  unchanged (sections 2-4); nothing in the removal touches them.

### Not kept (not observable)

DVD priorities, the drive FIFO shared with CRI, chunking and sector alignment inside the device, the 0x800 cache's
meaning as a drive optimisation (its bytes in guest memory are kept by the RtGCNFS owner), thread priorities of the
reader, the fatal-message flag, the disc ID / BI2 as read through the SDK (the boot still writes the 0x20-byte header
and BI2 to low memory, which OS code and the gate digest read).
