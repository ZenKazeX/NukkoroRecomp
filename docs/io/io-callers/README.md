# I/O rewrite, piece io-callers: the game-side file users, native

Branch `rewrite/io-callers` (worktree `H:\NukkoroGit-io-callers`, base 11abaf1 where the DVD SDK was removed). Brief:
`H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\IO_REWRITE_BRIEF.md`. RE record: `distance-streaming-re\08-async-io-cri-dvd\`,
`docs/RTGCNFS_SPEC.md` (every RtFS / RtGCNFS function from the disassembly), `docs/distance-streaming/asyncio/README.md`
(TBGRead's contract, the exists gate). Inventory of every guest function in scope: `INVENTORY.md`.

## 1. What was replaced

Before this piece, the game's file users above `device_read` were still translated GameCube code built around the
DVD model: the RenderWare file API (RwFopen / RwFread / RwFseek / RwFclose ... through the RtFS manager to the
RtGCNFS device), TBGRead's admission and queue, and its completion Task. They are now C++ owners
(`runtime/include/gekko/io_callers.h`, `runtime/src/gekko/io_callers.cpp`), listed in `extract/native-owners.txt` so
the generator emits only a thunk:

| guest function | owner |
|---|---|
| RwFopen 0x8047B1C8 | `serve_rwfopen`: mode strings ("+", "b", "r", "w", "a" at 0x2A28(r13)), device scan, default file system, FOpenOnFS |
| RtFSManagerFOpen 0x8047AFA0 | `serve_fsmanager_fopen` (TBGRead's open, called by the W2 owner) |
| _rtFSManagerFOpenOnFS 0x8047AE1C | `serve_fopen_on_fs`: the free-record scan under OSDisableInterrupts, the open slot, manager errors 4 / 8 |
| RtFSManagerGetFileSystemFromFileName 0x8047B094 | `serve_fs_from_file_name` |
| RwFclose 0x8047B3D8 | `serve_rwfclose` |
| RwFread 0x8047B430 (+ entry 0x8047B460) | `serve_rwfread` / `serve_rwfread_after_read` |
| RwFwrite 0x8047B478 | `serve_rwfwrite` |
| RwFseek 0x8047B4C0 | `serve_rwfseek` |
| RwFgets 0x8047B568 (+ entry 0x8047B5AC) | `serve_rwfgets` / `serve_rwfgets_after_read` |
| RwFeof 0x8047B6A0, isEOF 0x8047A898 | `serve_rwfeof`, `serve_is_eof` |
| RwFexist 0x8047B6CC, fExists 0x8047C43C, _rtFSFileExists 0x8047A840 | `serve_rwfexist`, `serve_gcn_file_exists`, `serve_fs_file_exists` |
| RtGCNFS write 0x8047C0A0 / setPosition 0x8047C0B0 / getStatus 0x8047C3FC | `serve_gcn_write`, `serve_gcn_set_position`, `serve_gcn_get_status` |
| TBGRead request 0x8004506C | `serve_bg_request`: the filter (+4: the exists gate), then the enqueue; a refused name is dropped silently |
| TBGRead enqueue 0x80045520 | `serve_bg_enqueue`: RwMalloc(0x60, 2), list append, the request's six words, the path copy |
| TFileControlAsycManager::update 0x8004580C (+ entry 0x80045868) | `serve_file_task_update`: RwFclose + the requester's callback, once |

Already native before (kept, now driven by the owners above): RtGCNFS open / read / close / sync / abort
(`native_rtgcnfs.cpp`), TBGReadManager::update and the publication at the reaper (W2, `native_expand_jobs.cpp`), the
whole-file sync load 0x800450C4 and ONE Open (`native_one.cpp`), the exists gate 0x801E2A28 (`ds_asyncio::serve_exists`,
now installed unconditionally: the `SHADOW_DS_NAME_GATE` switch is gone).

### How an owner is written (frames)

The game copies stack leftovers into heap records, so an owner must leave every stack byte the original leaves. Each
owner is the original function transliterated onto the guest's own register file:
- its frame (back chain, the LR word in the caller's frame, `_savegpr_N` / `stmw` areas, RwFopen's 0x80-byte
  device-name buffer at +8);
- every guest call from that frame with the original return site as LR (the sites are `// liveness-roots: value-only`
  constants) and the non-volatile registers exactly as the original holds them there - callees save them into their
  own frames;
- leaf callees that write nothing but their outputs are computed in C++ (strstr 0x803AD710, strncpy 0x803ADB0C,
  strcpy 0x803ADB50, the RtFS manager getter 0x8047B014); every other callee is called (OSDisableInterrupts /
  OSEnableInterrupts, the engine's strlen / strcmp slots, the file system's slots, RwMalloc, the requester's callback);
- calls between these owners (RwFopen -> FOpenOnFS, RtFSManagerFOpen -> GetFileSystemFromFileName, the Task's RwFclose,
  the request's enqueue) run inline, with the same frames and LR the `bl` would give.

### Calls that can switch threads: continuation entries

Two callees can hand the CPU to another guest thread: the file system's read slot (RtGCNFS's read yields twice per
chunk, at the original's points) and the requester's completion callback (game code). The owner makes those calls
with a CONTINUATION ENTRY as the return site - 0x8047B460 (RwFread), 0x8047B5AC (RwFgets), 0x80045868 (the Task). When
the callee returns at once (the usual case: one guest thread, the yields return immediately), the owner finishes
inline. When the callee left to the dispatcher (a real yield), the owner returns with the guest state exactly as the
original's at that call, and the entry owner finishes the function when the callee comes back - where the original
resumes. Config A of the test exercises the leave path on every read, config A1 the inline path.

## 2. What stays game-observable (Far World off, bit-for-bit)

- **Completion timing**: unchanged - the W2 owner still publishes a background read at the reaper of the pass after
  its spawn (completion Task built under group 0, first update in that pass, after the read manager). io-callers adds
  no publication point and moves none.
- **Order and pausing**: unchanged FIFO over lists 0 > 1 > 2, one spawn per update, the read pause 0x805EF1DC (setter
  0x80045320 stays game code; lift k+30, first spawn k+31).
- **Sizes**: byte counts and buffer sizes are the device's (`BgReadSizes`, roundup32 allocation by the W2 owner);
  RwFread / RwFwrite return `bytes / size` as divwu does (0 for size 0, as the interpreter).
- **The name gate**: `serve_bg_request` calls the filter through the manager's pointer exactly as the original; a name
  outside the 3,614-name list is dropped with r3 = 0, no node, no callback.
- **Heap use**: the enqueue's RwMalloc(0x60, 2) is a guest call in the original order; RwFopen / FOpenOnFS allocate
  nothing (the records are RtGCNFSystemInit's); the Task update frees nothing.
- **Stack bytes, records, registers**: as the originals' (section 4).

Everything of the DVD model that the original RW layer still implied is gone: no drive state, no async record
(refused by RtGCNFS, never produced: the game opens nothing asynchronously), no sector alignment above the device.

## 3. Real I/O and the publication rule

Every RtGCNFS open queues the file's host read on the I/O port (`gekko/io_port.h`): a host worker makes the whole
file resident (the OS reads it in large requests, then one touch per page), off the game thread, in priority order.
The game thread never waits at the open.

**The rule.** The guest sees a file's bytes only through the copy the original makes, at the original point (the
RtGCNFS read's transfer, `device_read`), in the original order. Right before the FIRST copy out of a file, the transfer
gate settles its host request, and never blocks:
- complete -> Ready, the copy proceeds;
- still queued or running -> InFlight: raised to the front of the queue and left to finish beside the copy (the copy
  and the worker bring the same pages in; whichever touches a page first takes the fault).

The copy comes from the same host file in every case, so guest memory, registers and timing-visible state are a
function of game state alone, never of host timing; host I/O only changes how many page faults the game thread takes.

A blocking variant (wait for a running request, drop a queued one - the literal "block at the publication point"
reading of the brief) was built first (image a625e69d): gate 12/12, but +0.70 % game-thread cycles on the exclusive
Westopolis A/B (every one of 5 pairs slower): dropping the queued requests made the game thread fault most pages itself
(2.3 MB made resident instead of 11 MB). The non-blocking rule replaced it (image 47df1290). A file
closed before any copy drops its request (`closed_unread`). For TBGRead the copy is at the reaper of the pass after the
spawn: a full pass of lead for the host read. For the sync loads (0x800450C4, ONE Open) the copy follows the open at
once: the rule degenerates to "the copy reads it" unless a worker was already on it.

The port is the brief's "tiny adapter": `io_port.cpp` implements it over today's asset system (two worker threads,
two priorities, cancellation, telemetry). `io_port_nio.cpp` implements the same interface on the nio engine
(`gekko::nio_assets::source` + `Engine::post` at High / Normal priority, `Ticket::cancel` / `wait`); CMake compiles it
instead of the adapter as soon as `runtime/src/nio/engine.cpp` is in the tree, i.e. automatically when the
coordinator merges rewrite/io-core first. It was checked against io-core's headers (f83494b, API 1.0) with a syntax
build; it is not vendored (no copy of nio headers in this branch, so the merge has nothing to reconcile there).

## 4. Proofs

`runtime/tests/io_callers_tests.cpp` (CTest `io_callers_tests`, labels reference / native-runtime): ORIGINAL runs the
functions as original words in the reference interpreter, NATIVE runs the production installer (`IoCallers::install`,
with the port and the gate). The same script of 84 calls per configuration covers every path: every RwFopen mode, the device scan
(found / unknown device / no device), the default file system and its absence, the manager's error callback (codes 4,
6, 8), every record busy, reads of every chunk shape (cache fill / serve, direct, past the end, size 0), every seek
origin (and the refused ones), an async record's seek preset, setPosition's methods 0..4, isEOF at -1, getStatus,
RwFwrite, RwFgets over "\r\n", "\n", "\r\r\n", "\r" and an unterminated last line (and max 1), RwFexist / fExists /
_rtFSFileExists, TBGRead requests (admitted, appended, dropped), enqueues into lists 0 and 2, the completion Task
(close + callback, again, without the flag, without a callback, with a callback that yields). Compared after every
call: r3 (r4 for setPosition), r1, r2, r13-r31, the non-volatile CR fields, LR and PC; the events of every stand-in in
order (with the stack pointer / LR / non-volatile registers at strcmp, the error callbacks, the filter, the callback);
every byte of the RtFS manager, the file system, the records, the caches, the buffers, the heap, the three read lists,
the Task and the stack window below the caller. Three configurations:

- **A** - both machines over the native RtGCNFS device; several guest threads ready, so every read slot yield really
  leaves to the dispatcher (the continuation entries are exercised; asserted: the owner machine logged yields);
- **A1** - one guest thread: the yields return at once and the owners finish inline (asserted: no yield);
- **B** - ORIGINAL additionally runs RtGCNFS's original words over the DVD SDK oracle (`dvd_oracle_fixture`): the
  whole chain as the console ran it against the native chain (stack window and the DVD command block excepted).

Negative controls (each must be reported by the comparison): one changed stack word in RwFopen's save area, one record
byte, one non-volatile register, one dropped event, one buffer byte. The I/O port's host tests: 400 requests at two
priorities with 1 and 4 workers, cancellation of every seventh, waits in a scrambled order, settle's three outcomes,
destruction with requests queued.

Results: see section 7.

## 5. Contracts that differ on purpose

- Volatile registers (r0, r4..r12, CTR, CR0/1/5-7, XER) after an owner are not the original's (the ABI makes them
  caller-dead); setPosition's r3:r4 result is kept.
- The enqueue's original stores into a NULL node before testing it (asyncio README erratum 3); the owner stops the run
  instead (RwMalloc never fails there).
- `ds_asyncio::Prefetcher` (fire-and-forget page-in) is no longer started: the port's ticketed requests replace it.

## 6. Merge notes for the coordinator

- Order io-core, io-callers, io-cri (the brief). After io-core, CMake picks `io_port_nio.cpp` by itself.
- Expected textual conflicts with rewrite/io-core: `runtime/include/gekko/ds_asyncio.h` / `ds_asyncio.cpp` (io-core
  moved the Prefetcher onto nio; io-callers removed the switches and stopped starting it - keep io-core's Prefetcher,
  keep io-callers' unconditional name gate and no prefetch start), `runtime/src/shadow_main.cpp` (exit-report lines:
  keep both), `CMakeLists.txt` (source lists: keep both), `runtime/src/gekko/system.cpp` if io-core rewired the open
  observer (the observer is io-callers' now: `IoCallers::install`).
- `extract/liveness-roots*.txt` must be regenerated after the merge (tools/ppcrecomp/liveness_roots.py --out, three
  files; the native_liveness_roots tests refuse stale files).

## 7. Results (2026-11-30)

| what | result |
|---|---|
| `io_callers_tests` | 252 calls against the original (84 x configurations A, A1, B), 0 failures; config A: 28 real yields (continuation entries exercised), A1: inline; 5/5 negative controls detected; port host tests (1 and 4 workers, 400 requests, cancellation, settle) pass |
| `native_rtgcnfs_tests` (open observer signature, transfer gate, close observer) | 35 calls, 0 failures |
| `ds_asyncio_tests` (switches removed) | 18,110 exists cases, 72,647 checks, 0 failures |
| tape gate, image 47df1290 (io-callers default, no switch) | **PASS 12/12** (`.build/gate/img-2/result.json`); the blocking variant a625e69d also passed 12/12 |
| owners hit in the gate's Westopolis run | RwFopen 94, RwFclose 94, RwFread 191, RwFgets 162, setPosition 160, TBGRead request 15, completion Task 15 (its continuation entry 0x80045868 once: a requester callback that left), RtFSManagerFOpen 15, RwFexist 2, fExists 2 |
| exclusive A/B, Westopolis x5, base e81416bf (ds-asyncio's 11abaf1 image, gate 12/12) vs 47df1290 | game-thread cycles 59.81 G vs 59.86 G (+0.09 %, pairs mixed: noise); CPU 20.02 s vs 19.97 s; state hash equal every run |
| stage load, warm (GEKKO_PF_LOAD_STAMP, the same 10 runs) | state0 -> init_done: A 28.98 ms, B 28.92 ms (means); guest start -> first gameplay frame: medians A 85.9 ms, B 87.8 ms (one B outlier at 97.0 ms) |
| stage load, cold | not measured: flushing the system file cache needs administrator rights (standby-list purge); the tapes always run warm |
| host I/O per Westopolis run | 109 opens queued, 83 first copies (15 found complete, 68 in flight), 26 closed unread; 10.75 MB made resident in 2 ms of worker time; the game thread never waited |

Still guest code in scope and why: `INVENTORY.md` (44 rows: boot-once constructors and registration, RtFS manager
bookkeeping, path helpers of the RW stream layer, glue wrappers whose calls are owners now, the read-pause setter and
the registry entry kept as guest calls for state identity, the disc-error screen remnants).
