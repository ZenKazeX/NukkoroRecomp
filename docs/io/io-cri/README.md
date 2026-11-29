# io-cri: CRI middleware's file layer on the new I/O engine

Piece `io-cri` of the I/O rewrite (brief: `H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\IO_REWRITE_BRIEF.md`).
Branch `rewrite/io-cri`, base 11abaf1 (the DVD SDK removed from the game image). RE record: `distance-streaming-re\08-async-io-cri-dvd\`
(sections 1, 4.9, 11), `docs/CRI_SERVERS.md`, `docs/DISC_SYSTEM_MAP.md` "Cut 3". Inventory of every guest function in scope:
`INVENTORY.md` beside this file.

Evidence marks: **VERIFIED** (read from the instructions at the address given, or proven by a test named here),
**INFERRED** (reasoning given).

## 1. What CRI's file layer is, and where its bytes come from

All CRI middleware reads - stage BGM, jingles, event and battle music, the voice archive `PRS_VOICE_E.afs` (4,480
entries), Sofdec movies - take one path (VERIFIED, 08 README 1 and the call graph):

    ADXT / ADXF / Sofdec (MWSTM)  ->  ADXSTM stream server  ->  cvFs (device table)  ->  gcCi device  ->  bytes
                                     0x803C09A4 per fs pass      0x803C8290 ...         0x80569FC8 table

- The **ADXSTM server** (ADXSTM_ExecServer 0x803C09A4 -> ADXSTMF_ExecHndl 0x803C0A20 -> adxstmf_stat_exec 0x803C0C24) runs
  once per CRI fs pass (svtype 4, at each retrace: ADXT_ExecFsSvr 0x803BE1E0). Per stream it opens the file through cvFs,
  takes free space of the stream's SJ ring (GetChunk lane 0), asks cvFs for `min(free, ReqRdSize, to EOS)` sectors
  (cvFsReqRd), and on the next pass, when cvFsGetStat says done, puts the bytes into the ring (PutChunk lane 1).
- **ADXF** reads AFS partitions (the voice TOC) through its own ADXSTM streams (adxf_ReadNw32 0x803C67D8), and turns
  (partition, file) into a sector range for ADXT_StartAfs (adxf_GetFnameRangeEx 0x803C6348).
- **Sofdec's MWSTM** binds and releases ADXSTM streams (MWSTM_ReqStop 0x80404408 -> ADXSTM_StopNw / ReleaseFileNw); its
  reads are ADXSTM server reads.
- **cvFs** is a device table: each call dispatches through the device's interface table. ADXGC_SetupDvdFs 0x803C5750
  registers the memory device and gcCi and makes gcCi the default (read-mode flag 0x8056A030 = 0: asynchronous reads).
- **gcCi** (0x803CDA00..0x803CEB00) is the only place where bytes enter: gcCiReqRd 0x803CE258 was `DVDReadAsyncPrio(...,
  prio 2)`, completed by gcCiExecServer 0x803CE924 on a later server pass.

So "how CRI gets bytes" is exactly the gcCi device. Everything above it is CRI's own stream / ring / AFS logic, which the
brief keeps ("the CRI decoders and the ADX/Sofdec playback logic stay as they are; only how they get bytes changes").

## 2. What this piece does

### 2.1 The I/O engine seam (`runtime/include/gekko/cri_io.h`, `runtime/src/gekko/cri_io.cpp`)

io-core's `nio` header did not exist when this piece started; it appeared during the work (rewrite/io-core db16572, API
1.0). `cri_io` therefore has two backends behind one API, chosen at compile time:

- **on nio** - when the tree has nio (`__has_include("nio/engine.h")`, i.e. after the coordinator merges rewrite/io-core
  first, as the brief orders): every request is a job on `nio::Engine` (`Engine::post` with a group key from a range
  of its own, `cancel_group` for a stream's cancel); the game's engine is `nio::Engine::shared()`, the process engine
  every reader uses, so one worker pool serves RtGCNFS, TBGRead, the sync loads and CRI. Priorities map Demand -> High,
  ReadAhead -> Normal, Idle -> Low. Jobs hold the bookkeeping by shared_ptr and check a stopping flag, so a job nio
  dequeues after the CRI engine is gone never touches its source. Syntax-checked against io-core's headers
  (`cl /Zs /W4`, headers copied into `.build\io-scratch`, not into the tree); its tests run in the merged tree
  (`cri_io_tests` constructs private engines with explicit worker counts, which on nio are private `nio::Engine`s);
- **own pool** - in this branch (no nio sources): the same semantics on its own worker threads (2 for the game).

No nio header is vendored into the tree (the merge brings the real ones; nothing to conflict). `cri_io::Engine`:

- asynchronous requests on a worker pool (nio's, or 2 own workers), three priorities (Demand > ReadAhead > Idle, FIFO in
  each), cancellation per group (a stream), 64-bit offsets and sizes throughout, a budget on queued + in-flight bytes
  (64 MiB in the game), coalescing of ranges already asked for, a coverage query (None / Queued / InFlight / Resident),
  telemetry counters, no globals that assume one guest thread (an instance per System; every member callable from any
  thread);
- `cri_io::Source` = a file as the engine sees it: a 64-bit size and "make this range resident". The game's source
  (`AssetSource` in native_cri_file_device.cpp) acquires the asset through the resource manager (thread-safe; the same
  path the asyncio Prefetcher and Far World's workers use), asks the OS to read the range ahead (`assets::prefault_range`:
  PrefetchVirtualMemory / MADV_WILLNEED, so the portable fallback is the same call) and touches one byte per page.
  Workers read host memory only.

The device talks to `cri_io::Engine` and `cri_io::Source` only. Why the device does not read through
`nio_assets::submit` into guest memory: the hand-off must stay at the original call (2.3), and there the synchronous
`device_read` - itself on nio after the merge (NIO_API.md "device_read itself now runs on the same engine") - is the
read; what CRI gains from the engine is that the range is resident before that call.

### 2.2 gcCi on the engine (`native_cri_file_device.cpp`)

The device keeps its guest-visible contract unchanged (state in guest memory with the original layout; the completion
on the next server pass; the original's bookkeeping, zero fill past the end of the file, error reports). New: a host-side
stream per guest handle (not guest state, not in savestates):

- **Open**: a stream (engine group) for the file; its first window (256 KiB) is asked for at Demand priority. ADXSTM opens
  a file in one fs pass and reads it in later ones, and ADXF's partition load reads the AFS TOC (the voice TOC: 8 + 4,480
  x 8 bytes) from offset 0 - so the TOC is resident before its first request.
- **ReqRd**: the hand-off (below), then read-ahead: when a read reaches past half of the furthest window asked for, the
  next 256 KiB window is asked for at ReadAhead priority (a seek elsewhere restarts the window there). BGM, jingles, voice
  lines and Sofdec movies are sequential streams.
- **Close**: the stream's queued requests are cancelled.
- **ADXT_StartAfs observer** (0x803C3E40, ADXF on the engine): a voice line names its AFS entry a pass or more before its
  stream opens (ADXT_StartAfs only records the request; 08 README 1, VERIFIED at 0x803C3E40..0x803C3F28). The observer
  computes the entry's sector range from ADXF's partition table exactly as adxf_GetFnameRangeEx does
  (`NativeCriFileDevice::afs_range`, read-only, proven against the original: 5.3) and asks for it at Demand priority, in
  one engine group per archive file. It changes nothing and always lets the original (and any handler chained there, such
  as the voice trace) run.

### 2.3 The publication rule (the deterministic hand-off)

**The bytes enter guest memory inside gcCiReqRd, through `NativeFileApi::device_read`, at the same call and with the same
copy as before.** The handle then reads "reading" until the next gcCiExecServer pass, which completes it with the
original's bookkeeping. The engine never decides a publication point and the hand-off never waits for the engine:

- if the range is resident (the engine got there first), the copy is a RAM copy;
- if a worker is still on it, or it was never asked for, the copy page-faults the range in itself, as it always did.

Either way the bytes, the call order and every guest-visible state change are those of the old device: the engine only
changes how long the host takes for the copy. This keeps, by construction:

- **ADXT status timing** - the event manager's wait for the event music to leave its prep states (0x80173828, up to 100
  passes) sees the ADXT status sequence the guest code computes from the device status sequence, which is unchanged;
- **audio output** - the ADX decoder reads the same bytes on the same passes (the gate's PCM hashes, section 6);
- **sizes and order** - one transfer at a time across the device, the same byte counts and 32-byte rounding.

Why not publish asynchronously at the completion pass instead (copy at gcCiExecServer)? Between a request and its
completion the guest's buffer would hold different bytes than in the reference runtime. Nothing in CRI reads a chunk
before it is put (VERIFIED: adxstmf_stat_exec takes the chunk with GetChunk lane 0 and gives it back only through
PutChunk lane 1 at completion), but the gate's state report digests all of guest memory, and the reference publishes at
the request. The copy point stays; the host work moved off the game thread.

### 2.4 The voice TOC (ADXF_LoadPartitionNw + ADXF_GetPtStat spin, partition buffer 0x805824F0)

VERIFIED from the instructions (0x803C7B40, 0x803C77F8, 0x803C7304; record 08 corrected below): Voice_LoadArchive 0x801D844C
calls ADXF_LoadPartitionNw(0, PRS_VOICE_x.afs, dir, 0x805824F0), which opens the archive as an ADXF range and reads ONE
sector (temporary buffer at 0x805B5050 rounded up to 32, 0x805B504C = 1 sector) per step; adxf_GetPtStat parses each
sector (AFS magic, count <= 0x10000, a 16-bit table: first offset at +0x118, sizes in sectors at +0x11A...) and issues the
next one-sector read. With 4,480 entries the TOC is 35,848 bytes = 18 sectors, i.e. about 18 request / completion pairs
of fs passes while Voice_LoadArchive polls ADXF_GetPtStat.

- **The game thread does not spin on the host.** The loop 0x801D84C0..0x801D84E0 is a `progress` wait point
  (`extract/wait-points.txt`: `0x801D84E0 0x801D84C0 progress`): after an iteration that changes no register and no
  memory, `Cpu::poll_point` advances the game clock to the next event (the retrace that runs the next fs pass). The guest
  clock moves only at wait points, so the number of passes the load takes is the reference's and the gate digests it.
- **Its bytes are resident before they are asked for**: the archive's open asks for the first 256 KiB window at Demand
  priority; the 18 sectors are inside it.
- What the brief's "complete it synchronously" (08 REWRITE SPEC (e)) would change: the passes the load takes are game
  time (the boot is ~18 x 2 passes longer than the load itself needs); finishing it in one call would move every later
  boot event and fail the gate's state check. Kept, not changed (section 7).

## 3. What was replaced, what stays guest code

See `INVENTORY.md`. In short:

- **Native (owners)**: the gcCi device, 14 entries (already native before this piece, now on the engine).
- **Native (observer, no guest effect)**: the AFS entry range of adxf_GetFnameRangeEx, read at ADXT_StartAfs.
- **Still guest code** (translated, unchanged): the ADXSTM server and API, ADXF, cvFs, MWSTM. Reason (section 7): their
  stack effects are gate-visible, and none of them touches the DVD model any more - their only edge to the disc is the
  cvFs -> gcCi interface table, which is native and on the engine.

## 4. The DVD model that is gone

gcCi's DVDFileInfo per handle, DVDOpen per open and per size query, DVDReadAsyncPrio / DVDReadPrio, the command-block
status poll, DVDCancel with its 2-second OSGetTime spin, the drive FIFO shared with RtGCNFS, priority 2, sector alignment
inside the device: all gone since base (11abaf1). This piece adds nothing of it back: the engine has no drive model, no
sectors (byte ranges, 64-bit), no shared FIFO with the game's reads (its own queue per System), no priorities of the
DVD SDK (its priorities are host scheduling only).

## 5. Proofs

### 5.1 The engine (host-only): `cri_io_tests`

64-bit offsets and lengths past 4 GiB (a 6 GiB source: a request at 5 GiB + 123 arrives intact, one crossing the end is
clipped, one at the end refused; control: the 32-bit truncation does not match), priority order (one worker held:
Demand FIFO, then ReadAhead FIFO, then Idle; control: plain submission order does not match), cancellation (exactly the
group's queued requests removed, coverage forgotten, other groups untouched, a running request finishes; control: the
cancelled ranges never reached the source), coverage states, coalescing, the budget (one byte over refused, accepted
again once drained), concurrency (4 workers, 64 groups x 32 requests, every ticket resolved once, counters equal the
outcomes, bytes seen = bytes reported), shutdown with 100 queued requests (dropped, no request after the destructor).

### 5.2 gcCi against the original instructions: `native_cri_file_device_tests`

The existing oracle (the original gcCi words of the DOL in the reference interpreter over `dvd_oracle_fixture`'s DVD
model, vs the native device over the same files; after every one of the script's calls: r3, r1, r2, r13-r31, the
non-volatile CR fields, LR / PC, the device's global block, prefix, every transfer buffer byte, every handle byte, the
error reports) now runs twice: the device as before, and **the device on the I/O engine** (2 workers, read-ahead,
cancellation at close). New negative controls in both passes: a flipped transfer byte and a changed handle field must
each be reported by the comparison. With the engine: one host stream per successful open, every read seen as a
hand-off, read-ahead requests ran.

### 5.3 ADXF's AFS range against the original instructions: `native_cri_afs_tests`

`NativeCriFileDevice::afs_range` against adxf_GetFnameRangeEx 0x803C6348 (original words with its original callees in the
reference interpreter) over a 16-bit table of 4,480 files (the voice archive's layout), a 32-bit table whose sums wrap,
an empty table, a 0x100-byte name without NUL, edge ids and files, and 3,000 seeded random queries: success / failure,
the failure outputs, name, dir, offset, size. Negative controls: the inclusive sum, the dropped base offset +0x114, the
ignored 16/32-bit layout flag - each must disagree with the original.

### 5.4 Acceptance (the game)

Results in section 6.

## 6. Results (2026-11-29/30, image of commit 9bd79ef, `.build\release`, md5 31d8ffc1)

Tests: `cri_io_tests` 37 checks, 0 failures; `native_cri_afs_tests` 3,016 queries (1,325 found, 1,691 refused), the
three controls disagree on 1,319 / 874 / 429 queries, 10,011 checks, 0 failures; `native_cri_file_device_tests` 153
calls x 2 (engine off and on), 0 failures, both negative controls caught in both passes.

Tape gate (`wt-fix-shoes\tools\native\gate.ps1`, env SHADOW_RETAIL_SHOE_JETS=1, engine ON = the default): **PASS 12/12** -
Westopolis state 6d9d956eec70, PCM c64ee7883f980f73, behaviour 1c58e3df08dd + exact diff, 10 shots 5ff173d70e8e; Final
Haunt state 46e94ea3142c, PCM fa2abc800651039e (`.build\gate\io-cri\result.json`). State run: 31 opens, 741 reads /
18.4 MB, hand-offs resident 609 / in flight 1 / cold 51; the 29 voice-line opens are of the composed voice archive (a
native Memory replacement in that data: not paged in, by design); voice TOC wait 477 polls over 590 ms of game time
(about 13 polls per retrace: a wait, not a spin).

A/B timing (`ab_tape.ps1`, exclusive, Westopolis, 5 ABBA rounds, same exe; A = SHADOW_CRI_IO=0, B = default): game-thread
CPU median 20.094 vs 20.141 s (+0.23 %, B lower in 1/5), cycles +0.60 % - **inside the run-to-run spread**; state, ticks
and counters equal in all 10 runs. No speed claim either way.

Cold / warm stage load (`.build\io-scratch\loadtime.ps1`, exclusive; Westopolis tape, 30 s of game time; cold = first run
on a fresh unbuffered copy of the game data; one run each, indicative only):

| arm | kind | process s | CRI hand-off copies | all asset reads |
|---|---|---:|---:|---:|
| engine on | cold | 2.62 | 6.7 ms (longest 3.7 ms) | 153 ms |
| engine on | warm | 1.82 | 0.4 ms | 3.3 ms |
| engine off | cold | 2.47 | 9.0 ms (longest 4.0 ms) | 111 ms |
| engine off | warm | 1.80 | 1.1 ms | 3.7 ms |

CRI's own read cost drops (cold -25 %, warm -64 %; 75 of 84 hand-offs found their range resident; both AFS entries made
resident), but CRI reads are 1.8 MB of the load; the whole-stage time is dominated by the other readers and single-run
noise: no whole-load-time claim.

## 7. Contracts, open items, corrections

- **Why ADXSTM / ADXF / cvFs / MWSTM stay translated.** The tape gate's state check digests every byte of guest memory
  at the end of the run (`state_report_json`: 64 KiB block digests of every region), and CRI's fs pass runs on the Vsync
  thread's stack (native_cri.h). A native owner of a guest function that calls other guest functions therefore has to
  reproduce, word for word, every stack write of the replaced function and of every callee it no longer calls (back
  chains, saved LR words, the saved values of r29..r31, the chunk temporaries at sp+8..0x1C), make every remaining
  guest call with the original's r1 and register values (`guest_call` adds a 16-byte frame of its own), and survive the
  SVM lock's hook calls, which leave to the dispatcher (NativeSvm::call with no guest-call depth). That is a
  register-exact re-translation of these functions - the generator's job - with no gain: they do no I/O themselves and
  have no DVD model left. What the brief asks of them - real async prefetch with a deterministic hand-off, no DVD model,
  the voice TOC resident, the read path of BGM / jingles / voice / Sofdec on the engine - is done at the one place where
  their bytes come from (section 2). A native rewrite of the ADXSTM server would be CRI_SERVERS.md step 4 (stream
  servers) and needs the continuation design of native_svm.cpp / native_sj.cpp plus frame-exact stack writes.
- **The voice TOC wait is kept** (section 2.4): the passes it takes are game time.
- **Correction to 08 README 10** ("ADXF partition buffer 0x805824F0 size: CRI internal"): the partition record is
  0x11C bytes + 2 bytes per file in the 16-bit layout ((count + 1) * 2 + 0x11A rounded down to 4, adxf_GetPtStat
  0x803C74C0..0x803C74D4) - 0x241C bytes for the 4,480-file voice archive; the 32-bit layout is (count + 1) * 4 + 0x11C.
  LoadPartitionNw reads the TOC one 0x800-byte sector at a time through a 32-byte-aligned temporary at 0x805B5050 + 0x20.
- **Correction to 08 README 1** ("the voice TOC ... pure spin, no yield"): on the console it was; in this runtime the loop
  is a `progress` wait point, so it waits for the next event instead of spinning (section 2.4).
