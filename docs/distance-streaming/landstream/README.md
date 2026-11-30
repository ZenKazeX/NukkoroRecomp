# landstream: the native landscape block streamer

Piece **landstream** of the native rewrite of the distance and streaming systems (brief:
`H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\REWRITE_BRIEF.md`). RE record: `distance-streaming-re\`
area `03-land-blocks-streaming` (TBlockManage, land manager, LandALoadMananger, BDT, readiness), `r2-04-frame-order-io`
(task order, the 14-pass block pipeline) and `r2-03-collision` (collision block selection, the far-entity routing
rule). Every function is listed in [INVENTORY.md](INVENTORY.md) with its status.

Code: `runtime/src/landstream/` (library `shadow_landstream`, pure native: no guest memory, no `gekko/` header).
Tests: `runtime/tests/landstream_reference_tests.cpp` (oracle against the original instructions, CTest labels
`reference;native-contract`) and `runtime/tests/landstream_native_tests.cpp` (native contracts).

## What is native

| file | original | what |
|---|---|---|
| `bdt.h/.cpp` | SetBDT 0x8003AB90, 0x801E2A28 / 0x801E2B88 | `parse_bdt` (little-endian file -> the swapped records, count clamped to 168 after the swap loop), `texcm_path`, `block_path`, `FileTable` (the baked 3,614-name disc table and its per-letter index, built from the DOL's own table - never the host file system) |
| `block_manage.h/.cpp` | TBlockManage 0x8003A17C..0x8003ADB4 | `BlockManage`: mask build, Stream, readiness +0x978 (with its bug) and latch +0x979, grace counter, force flip, overrides, point, queries (IsInMask, IsLoading, IsResident, BlocksAtPoint, AnyLoading, MakeBlockListAt); `apply_block_change` (BlockChange's override rule) |
| `land_manager.h/.cpp` | 0x800462EC, 0x800473A8, 0x80047338, 0x80046BB4, 0x80047618 | `LandManager`: 32 slots, first free slot, freeze / full refusal, UnloadSlot / UnloadAll in the original call order, texCM, the `_TEXnn` set table |
| `land_loader.h/.cpp` | LandALoadMananger 0x80046AF0, 0x800466B4, 0x8004652C, callbacks | `LandLoader`: the 13-state machine, one transition per exec, member selection, the three callbacks, archives destroyed only when the task is deleted |
| `streamer.h/.cpp` | group 10 of the task tree | `Streamer`: TBlockManage then the loaders in creation order, a loader created during Stream runs in the same pass, a killed loader is deleted at its next visit, nothing runs or is deleted while the tree is paused |
| `collision_select.h/.cpp` | the four collision facades' block loops | `collision_worlds_live` (0x80021934 / 0x80021CA4: mode-0 mask, live slots) and `collision_worlds_listed` (0x80021E24 / 0x80021FE4: the +0x828 list) |
| `extended_set.h/.cpp` | - (Far World) | `ExtendedSet`: the extended resident set E, `observe()` (the read-only `GuestView`), draw set, far-collision merge |
| `seams.h` | - | `ArchiveApi`, `ContentApi`: the interfaces to the other pieces (below) |
| `layout.h` | - | every guest offset and address this piece reproduces (for the oracle, an installer and read-only observers) |

## What is proven

`landstream_reference_tests` runs the original functions of PAL main.dol in the reference interpreter
(`rwcore_oracle.h`; each original pinned by its first and last words) against the native ones; the seam functions
(land manager calls for TBlockManage, the ONE layer, RenderWare destroys, material animation, the busy registry, the
task ctor) are host stubs that answer both sides identically and log every call, and the logs are compared in order.

| section | input domain | compared | negative control |
|---|---|---|---|
| PointInBox | 40,000 boxes / points on a 5-unit grid (equal faces common), NaN, +-inf, -0, point and player-0 forms | the verdict | closed max face |
| TBlockManage frames | 300 sequences x 60 frames, Exec form and BuildMask+Stream form; BDTs of 0-30 records with ids 0..167 (duplicates common); overrides -1..3; force flips; grace -1..2 and the warp's 2; point / player 0; slot states 0/1/2/4/5 advancing between frames; freeze and full-pool refusals | every TBlockManage field the functions write (+0x38, +0x40, +0x44, both masks, overrides, slots, the list to its terminator, +0x978, +0x979), every slot state, every land call in order | the readiness erratum (refused block = not ready) |
| queries | 3,000 random objects | IsInMask (modes -1..3), GetSlot, IsLoading, IsResident (states 0..6), BlocksAtPoint (count, ids, the heap-2 allocation size), MakeBlockListAt, AnyLoading (expired list, no TBlockManage) | closed-interval BlocksAtPoint |
| SetBDT / Reset | 400 little-endian BDTs (0-39 and 168-175 records), random words; 50 random 0x980-byte objects | swapped words, clamped count, texCM name produced by the original sprintf; Reset's bytes and calls | no clamp |
| paths | 4 stage names x 168 ids | block and texCM names from the original sprintf; the three format strings and the 15 layer tags read from the DOL | - |
| file table | all 3,614 names x 6 variants (as is, lower case, backslash, one bit changed, prefix, suffix) + edge names; first byte not 0x5B..0x7F, < 128 bytes | the 27 index words, every answer | table with one name removed |
| land manager | 2,000 Request / UnloadSlot / UnloadAll cases (frozen, full, partly free; worlds, tex sets 0..9, live and dead animation handles, COLI, texCM) + 400 LoadTexCM cases | return values, all 32 slots, the TEX table, every call in order | last free slot |
| loader | 1,500 blocks ctor..dtor: 0-15 layers in shuffled member order, COLI or not, `_ON_` extras, `_TEX01..03` members with present / absent sets and refused TEX opens, refused block opens, failed ONE allocation, results 0 now and then, callbacks delivered in random batches | state, cursor, TEX set, archives (by creation order), pending bytes, kill bit, the slot, the TEX table, every call in order, after every exec and every callback | - (each pass compares ~25 values and the call log; the frame and land sections carry the controls) |
| collision selection | 1,500 random masks / slots / COLI worlds / lists, dead handle | the COLI worlds each facade walks, in order (flags 1, landscape primitive stubbed) | the other form |

`landstream_native_tests` (no DOL):
- **Frame schedule.** With an archives seam that has the original pass counts (r2-04 1.5(e): read done within the pass
  after the request; a member job created in pass P calls back in group 0 of P+5), a block requested in pass N is
  listed, ready and drawn in **N+14** and its loader is deleted in N+15, exactly r2-04 1.5(f) and round 7's measured
  14.1 frames; one more read pass gives N+15; three paused passes shift it by at most three.
- **Extended set.** 80 blocks resident at once (no slot limit); the original core is identical, field for field over
  400 passes, with and without E (negative control: E writing one override is detected); draw set and merge below.
- **Errata switches** off = original, on = fixed.

## Results (2026-11-29, MSVC 19.52 Release, tests tree `.build/tests`, PAL main.dol)

`landstream_reference_tests`: PASS, every section. PointInBox 40,000 cases (control differs in 34); TBlockManage
300 x 60 frames, 17,662 requests and 6,245 unloads compared (control differs in 283 of 300 sequences); queries
297,000 cases (control 39); SetBDT / Reset 450 (control 12); paths 676 names; file table 27 index words + 21,688
lookups, 10,982 present (control 3); land manager 2,000 + 400 LoadTexCM (control 499); loader 1,500 blocks, 13,531
exec passes, 7,105 callbacks; collision selection 6,000 facade calls (control 1,356). Run time about 2 minutes.

`landstream_native_tests`: schedule N+14 / loader deleted N+15; one extra read pass N+15; a 3-pass pause while the
loader waits on the read N+17, while it waits on member jobs (which keep running) N+14; extended set, errata: PASS.

## What is installed

**The whole group-10 "Landscape" pass is owned natively and is the default** (`SHADOW_NATIVE_LANDSTREAM=ON`;
`runtime/src/gekko/native_landstream.cpp`, `landstream_owner::install` from `System`). Owned entries, listed in
`extract/native-owners.txt` so their translated bodies are no longer in the image:

| entry | original | how |
|---|---|---|
| 0x8003AAE8 | TBlockManage::Exec (BuildMask, Stream, grace) | guest-layout adapter: the guest object is loaded into `landstream::BlockManage`, the native exec runs, changed fields are written back; the slot pool is the guest land manager (Request + the loader ctor + UnloadSlot written over the guest layout) |
| 0x800466B4 | LandALoadMananger::Exec (+ StartLayers) | the native state machine over the guest loader object |
| 0x80046438 / 0x80046418 / 0x800463A8 | LayerLoaded / ColiLoaded / TexDictLoaded | over the guest objects |
| 0x80046A60 | LandALoadMananger dtor | over the guest object |

BuildMask, Stream, Request, the loader ctor and StartLayers are no longer reached. The guest objects stay exactly as
the original leaves them (TBlockManage, land manager, `_TEX` table, loader tasks allocated with the game's own
operator new), so the readiness readers, the layer draw, the fog task, the collision facades, WarpHole and the event
code are untouched. Wait point 0x80046900 (the loader's member-scan loop) is retired; the owners' guest-call targets
are liveness roots.

**What still runs as guest code inside the pass, and why** (all called through `guest_call` at the original call
site's stack depth and with its return address): the ONE layer and its member jobs (0x8004CFD8, 0x8004CC94,
0x8004CB20, 0x8004CA50, 0x8004C878, 0x8004B318, 0x8004BF68, 0x8004CF90) - the archives piece, not installed, behind
the `ArchiveApi` seam; RenderWare destroys and the current dictionary (0x80043A8C, 0x80043A68, 0x8048E114); the
material-animation manager (0x80045AC0, 0x80013BC4, 0x8004F9F4, 0x8004FBD0) and the env-map scale 0x80038148; the
busy registry (0x80014B90, 0x8025D580, 0x8025D4C8); the task tree (0x8004F014, 0x8004EF18, 0x8001C4F8, 0x801EB614);
operator new / delete (0x803A1380 / 0x803A1334: the heap must stay the original's); player 0's position (0x80009548,
0x80010244); and sprintf for the `_TEX` name only (the original's argument bug, called as it is). Outside the pass:
SetBDT / LoadTexCM (dat.one callback, group 0, a synchronous read), Reset / UnloadAll (TBlockManage ctor / dtor, stage
exit), the queries (IsInMask, GetSlot, IsLoading, IsResident, BlocksAtPoint, MakeBlockListAt, AnyLoading) - small
functions called by other subsystems, where per-call owners do not pay.

**Proof.** `landstream_owner_contract_tests` (reference build): the original instructions and the owners on two
machines, 200 stages x 80 passes, 32,783 owned calls (requests, refusals, failed allocations, unloads, empty and
COLI-less blocks, `_TEX` references, worlds 0, callbacks in random batches): every subsystem call in order,
TBlockManage, the land manager, the `_TEX` table and the heap after every pass, all guest memory outside the stack
after every stage - equal; a wrong Exec owner is detected. `native_file_api_tests` (owner list = runtime owners): PASS.

**Gate** (wt-fix-shoes `tools/native/gate.ps1`, `SHADOW_RETAIL_SHOE_JETS=1`, release preset, MSVC 19.52): ON image
`.build/release` **PASS 12/12** (`.build/gate/ls-on3`; owner hits Westopolis 18,888 Exec / 172 loader execs / 26
layer + 10 COLI callbacks / 12 dtors); OFF baseline `.build/release-base` PASS 12/12 (`.build/gate/ls-off`).

**A/B timing** (`ab_tape.ps1`, Westopolis, 5 interleaved rounds, exclusive; A = OFF, B = ON): game-thread CPU median
20.094 -> 20.031 s (-0.31 %, B lower in 4/5), cycles 59.944 -> 59.985 G (+0.07 %); both inside the run-to-run spread:
**not slower**. Every run's state hash is the reference's.

`SHADOW_NATIVE_LANDSTREAM=OFF` builds the baseline with the guest bodies (filtered owner list and wait points in the
build tree, the install compiled out).

What a first gate run found: the owners' guest-call targets whose only callers were the pruned bodies (0x8004B318 ...)
were pruned too ("guest_call: no translated code"); the reference-build contract cannot see this. Fixed by the
liveness roots (`tools/ppcrecomp/liveness_roots.py` over the new sources).

## Contracts that differ on purpose (each unobservable or outside the shipped domain)

| original | native | why it is not observable |
|---|---|---|
| +0x978 is not written by the ctor (a stale heap byte until the first Stream) | 0 | The only reader that runs before group 10 in the creation pass is TStageInitalizeTask (group 6), which also needs +0x979, and Reset cleared that; every other reader runs after the first Stream (r2-04 1.5(g), r2-03 3c). |
| `_TEX` name: sprintf("%s/%s_TEX%02d.one", stage, n) - the second %s dereferences the integer n | the intended name `stage/stage_TEXnn.one` | A bad pointer (crash) on hardware; only the test stage stg9900 has `_TEX` members (03 5.6). The oracle checks that the original passes exactly (stage, n). |
| Out-of-range ids / tex-set numbers write outside the arrays (BDT ids >= 168, `_TEX` digits outside 0..9, BlockChange ids >= 168) | rejected (`parse_bdt` fails) or ignored | No shipped file has them (BDT max id 98; `_TEX01/02` only; BlockChange ids <= 66). |
| FileTable lookup of a name whose first byte is 0x5B..0x7F reads past the 27-word index | "absent" | The table's names start with letters; no request starts with `[`..`DEL`. |
| Allocation failures: `new(0xD8)` in Request (slot returned at state 0), `new ONE` in state 6 (slot stuck at 2), MakeBlockListAt's leak | cannot fail / no leak | Native allocations do not fail; the guest heap is not used. |
| A member callback for a loader that was already deleted (stage teardown while a job is in flight) writes freed memory | the result is destroyed | Undefined behaviour in the original; r2-04 2b keeps group-0 jobs alive across teardown. |
| Handles (HandleUser, 0x80572544, the shared_ptr block list) | native pointers / `std::shared_ptr` | Only the selection and the list contents are observable; proven through the facades and MakeBlockListAt / AnyLoading. |
| Guest heap: per block a 0xD8 task, a 0x58 ONE, 0xC contexts, member-loader tasks | not allocated | RE 03 15(a)5: acceptable only if no guest logic depends on addresses (none found in this area); (library form). The installed owner keeps every one of them on the guest heap through the game's own operator new / delete, in the original order (proven by the owner contract). |

Original bugs that reach gameplay are kept, with erratum switches (proposals; not registered in GAME_ERRATA.md, each
needs the user's decision):
- `BlockManageErrata::refused_block_not_ready`: a current-mask block whose request was refused counts as not ready
  (03 5.4). Off = original (proven: the oracle's negative control is exactly this switch).
- `LandManagerErrata::unload_all_releases_in_flight`: UnloadAll also releases slots whose loader is still running
  (03 5.6 orphans / leaks).
Kept without a switch (unreachable on shipped data or a test stage): the `_TEX` set race (stuck in state 4), the
per-member vs per-layer TEX refcount, the TEX table not reset between stages.

## Far-visibility hooks (RE 03 15(d), r2-03 1.4)

- **Extended resident set E** (`ExtendedSet`): one entry per BDT block of the stage (`std::map`, no slot limit; an
  80-block stage holds all 80), states Wanted / Loading / Resident / Failed, a byte budget (0 = whole stage) with
  lowest-priority eviction that never evicts a block in the original's current mask, at most `max_in_flight` loads.
  The loading itself is the caller's (Far World W-A's world cache, which already reads and parses blocks on host
  workers): `StartLoad` / `loaded()` / `failed()`.
- **Separation:** E reads the core only through `observe()` -> `GuestView` (values). It is not in the mask buffers,
  +0x588, +0x828, +0x978 / +0x979, IsInMask (fog task, layer draw), AnyLoading / IsResident or the land slots; the
  core has no reference to E. Proven by the 400-pass identity check.
- **Render hook:** `draw_set(view)` = E-resident blocks that the original does not draw this frame (resident AND
  current), ascending.
- **Collision hook (feature on, far entities only):** `far_collision_blocks(form, ...)` = the original form's worlds
  plus E's collision blocks the original form lacks, merged by ascending block id (a block the guest has keeps the
  guest world). The far-entity routing at 0x801A6264 / 0x801A6458 (r2-03 1.4) is the caller's; original queries keep
  `collision_select.h` unchanged.
- **In the running game:** `gekko::landstream_owner::observe(Cpu&)` builds the same `GuestView` from the guest objects the owner keeps, so E reads the installed core through it.
- **Compatibility with Far World as it is:** `GuestView` carries exactly W-A's `FrameInput` mask fields (current,
  either, guest-drawn, +0x979) so the world cache can be fed from `observe()` once the core is native; today W-A reads
  them from guest memory (`runtime/scaffold/rw_driver/far_world.cpp`) with the offsets `layout.h` repeats.

## Seams with other pieces

| seam | interface | other piece | current guest behaviour the interface follows |
|---|---|---|---|
| ONE object, async open, ready poll, member names / search, sync and async member loads, destroy | `ArchiveApi` | **archives** (ONE / TOneFileAsync) | 0x8004CFD8, 0x8004CC94, 0x8004CB20, `[arc+0x34]+0x10`, 0x8004CA50, 0x8004C878, 0x8004C938, 0x8004B318, 0x8004BF68, 0x8004CF90; callbacks in group 0, P+5 (P+4 stored) |
| the read under open_async (one read in flight, FIFO, exists gate) | behind `ArchiveApi::open_async` / `ready` | **asyncio** (TBGRead) | 0x8004506C / 0x80045680; ready in the second pass after the request for an immediate read |
| the baked file table | `FileTable` (this piece) | asyncio uses the same gate (0x801E2A28 via fs+4) | proven here; asyncio may take `FileTable` |
| RW destroys, current dictionary, material animation, env-map scale, texCM filter, busy registry | `ContentApi` | RenderWare / runtime | 0x80043A8C, 0x80043A68, 0x8048E114, 0x8004FBD0 / 0x80045AC0 / 0x8004F9F4, 0x80038148, 0x80039640, 0x8025D580 / 0x8025D4C8 |
| task tree group 10 and the pause byte | `Streamer::run_group(paused, ...)` | stageload / the task tree | r2-04 1.1-1.3 |
| stage build / dat.one callback / teardown | `Streamer::stage_init`, `create_block_manage`, `teardown` | **stageload** | 0x800460C0, 0x80177964, 0x801781B8 |
| layer draw (resident AND current, slot order) | `LandManager::slots()`, `BlockManage::is_in_mask` | **landdisp** | 0x800471BC |
| fog (current mask, blocks 0..127) and land +0x1809 | `BlockManage::is_in_mask(b, 1)`, `LandManager::fog_enable()` | **fog** | 0x8016A788 |
| BlockChange overrides | `apply_block_change` | **setobj** (BlockChange lifecycle, contacts) | 0x800ED948 |

## RE record: corrections found while proving

- 03 3.2 Request: "first slot with state 0 ... `new(0xD8)`; ctor": when `new(0xD8)` fails the original still returns the
  memset slot (state 0) to Stream, which stores it; the slot stays free for another block while TBlockManage holds it
  (VERIFIED 0x80046364 `beq 0x80046390` -> `mr r3, r30`). Unreachable on hardware in practice, but it is a second way
  for a block to sit in a mask with a non-resident slot.
- 03 4.2 LayerRec: the ctor's {0, -1} handle never survives: the land ctor's memset(this, 0, 0x1800) and Request's
  memset(slot, 0, 0xC0) leave {0, 0}, which is what UnloadSlot resolves for layers without a world (VERIFIED 0x80047618
  order; 0x80046358).
- 03 3.1 PointInBox: the fcmpo / bge / cror pattern lets NaN coordinates pass both tests (a NaN point is "inside"
  every box) - the README's "p >= min" reads as if NaN failed it (VERIFIED by the oracle).
- 03 3.1 MakeBlockListAt: when no block holds the point the 0x34-byte object allocated at 0x8003A1CC is leaked
  (VERIFIED 0x8003A1F4..0x8003A210: no delete on that path).
- 03 3.1 AnyLoading: its argument is a weak pointer (0x8003A060 locks it, expired = "not loading"), not the shared
  list itself (VERIFIED 0x80039F30..0x80039F58).
- 03 3.2 StartLayers "return any": the flag register r21 doubles as a scratch register in the loop and is only set to 1
  after a started layer; the result is still "any layer started" (VERIFIED 0x80046680).

## Open items

- Owning the remaining guest calls of the pass as the archives / RenderWare pieces are installed (switch the guest calls behind `ArchiveApi` / `ContentApi`).
- Final Haunt A/B timing (only Westopolis was timed; the gate ran both tapes).
- `{0,0}` handle resolution between ClearHandles (0x80178CFC) and the next TBlockManage ctor (handle system,
  areas 07/08).
- The second-BDT case (two live TBlockManage tasks) is not modelled.
- BlockChange's contact walk (setobj / CharaColli) and the far-entity routing at 0x801A6264 / 0x801A6458 (W-B / W-A).
