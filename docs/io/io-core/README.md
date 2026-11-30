# io-core: nio, the port's I/O engine and virtual file system

Branch `rewrite/io-core` (worktree `H:\NukkoroGit-io-core`, base 11abaf1 - the DVD SDK already removed from the game).
Brief: `H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\IO_REWRITE_BRIEF.md`. API: `docs/io/NIO_API.md`
(version 1.0, committed first at db16572). Inventory: `INVENTORY.md` beside this file.

## 1. What nio is

```
 game-side readers                                       host-side readers
 (RtGCNFS / RW file API, TBGRead, sync loads,            (native texture parse, voice archive,
  gcCi / ADXF / AFS / ADXSTM, directory scan)             Far World caches, tools)
        |  NativeFileApi::device_read (sync)                     |
        |  gekko::nio_assets::submit / read / prefetch (async)   |
        v                                                         v
 AssetSystem: namespace, guest tokens, replacements, read patch ---> nio::Source per asset (nio_assets::source)
        |  StorageProvider -> runtime::v1::Storage
        v
 storage backends = nio::Vfs  (host-directory: disc tree + extra files + mod overlay; gamecube-disc: GCM pack)
        |
 nio::Engine::shared()  -- priority queue (5 levels, FIFO within one), cancellation, boost on wait,
        |                  worker pool, IOCP (Windows) / thread-pool pread (portable), block cache with budget,
        |                  prefetch, host jobs, telemetry
        v
 nio::Source: lazily opened host files (mapped view + overlapped / pread handle), memory, virtual, slices
```

Headers (`runtime/include/nio/`, namespace `nio`, no guest knowledge):

| Header | Contents |
|---|---|
| `types.h` | `Status`, `Priority` (Critical, High, Normal, Low, Prefetch), `FileId`, `Layer` |
| `source.h` | `Source` (size / view / positional read / native handle), `open_host_file`, `lazy_host_file`, `memory_source`, `virtual_source`, `slice_source`, `MappedFile`, `advise_willneed`, `touch_pages`, `release_resident` |
| `engine.h` | `Engine` (`submit`, `read`, `read_all`, `prefetch`, `post`, `cancel_group`, `drain`, `shutdown`, cache budget, `stats`, `report_line`), `ReadRequest`, `Ticket` (`wait`, `wait_for`, `ready`, `cancel`, `raise`), `Completion`, `CachePolicy`, `Backend` |
| `vfs.h` | `Vfs` (layers Base / Extra / Pack / Mod / Memory, the mod overlay rule, case-folded lookups, `preopen`), `Pack`, `open_gcm_pack` |
| `name_policy.h` | `NamePolicy`, `NameListPolicy` (the game's 3,614-name rule as data), `VfsNamePolicy` |

Game bridge: `runtime/include/gekko/nio_assets.h` (`resolve` a guest token, `source` of an asset with device_read's
exact bytes, `submit` / `read` / `prefetch` on the process engine, `host_vfs`).

## 2. Design

- **One engine.** `nio::Engine::shared()` is created on first use and serves every reader of the process: the storage
  backends' reads (so every `device_read`), the page-in hints of RtGCNFS opens (the former asyncio Prefetcher), the
  background opens of the tree (the former FileProvider pre-opener thread), the voice archive and the native texture
  parse. No reader keeps its own I/O thread any more.
- **Request queue.** Five priorities; FIFO within one (a sequence of queues, each a deque). A request is claimed by an
  atomic phase change (queued -> running); cancellation is the other change (queued -> done), so a cancelled request
  is never started and its destination never touched. `Ticket::raise` / a blocking `wait` pushes a second entry at
  the higher priority; whichever entry is popped first claims the request (priority inheritance without a re-sort).
  Prefetch hints are coalesced (same source, offset, length) and dropped when `max_prefetch_queue` are waiting.
- **Workers.** `min(4, max(2, hardware threads / 4))` by default. IOCP backend: the workers block in
  `GetQueuedCompletionStatus` on one port; a submission posts a wake packet; host files without a view are read with
  overlapped `ReadFile` (split into `max_chunk` pieces, at most `max_inflight_native` in flight; offsets are 64-bit),
  and the completion packets come back to the same workers. The handle is associated with the port once; a source's own
  synchronous reads on the same handle set the low bit of the event so they never post to the port. Thread backend
  (Android, Linux, macOS, or `NIO_BACKEND=threads`): the workers wait on a condition variable and call `pread`.
  `IoUring` is reserved and falls back to the thread backend.
- **Sources and mmap.** A VFS holds `lazy_host_file` sources: the open (CreateFile + mapping) happens once, on first
  use, by whichever thread comes first; a failed open stays failed. Mapped sources keep no handle (the view holds the
  mapping, as ES-M5 did). The OS page cache is the cache for mapped files: a read is one copy out of the view, served
  on the caller's thread (`Engine::read` inline path - exactly the cost the mapped FileProvider had).
- **Block cache.** For sources without a view (virtual files, unmapped host files, replacements wrapped as sources):
  fixed blocks (default 256 KiB), LRU, a byte budget (default 64 MiB, `NIO_CACHE_MB`), evicting on insert and when
  the budget is lowered. `CachePolicy::Default` sends reads up to 1 MiB through it; `Bypass` / `Fill` per request.
- **Prefetch.** A view: `advise_willneed` (PrefetchVirtualMemory / MADV_WILLNEED) plus one touch per page on a
  worker, so the pages are in the working set before the game thread copies. No view: the range's blocks are read
  into the block cache.
- **VFS.** Built on one thread, then sealed; afterwards immutable and lock-free. Layers lowest first: Base (the
  extracted tree, or a GCM image's FST as a pack), Extra (root files only where absent: the Japanese voices), Pack,
  Mod (the mod loader's overlay rule, unchanged: an existing path - any case - is served from the mod file and keeps
  the disc spelling; a new path is added with its directories; a file/directory clash is an error; later wins),
  Memory. FileIds are dense and survive replacement. The storage backends' keys are the FileIds.
- **Name policy.** The game's 3,614-name admission is data handed to `NameListPolicy` (the host-side model); the
  frame-exact guest owner stays `ds_asyncio::serve_exists`. The VFS answers "which files exist", the policy "which
  names the game may request" - a mod's new file never changes which requests run.
- **64-bit.** Every size and offset is `uint64_t`; native reads are split below 4 GiB per call; the VFS and the cache
  have no 32-bit field. The guest's 32-bit tokens stay a gekko concern (AssetAddressSpace), never nio's.
- **No single-thread globals.** The only process object is the shared engine, whose every member is thread-safe;
  VFSs, sources, policies and test engines are ordinary objects. Telemetry is atomic counters.

## 3. What was replaced or moved onto nio

| Before (base 11abaf1) | Now |
|---|---|
| `HostDirectoryStorage` / `GameCubeDiscStorage` over `gekko::assets::FileProvider` (a mapped file per key, its own pre-open thread) | `NioStorage` over a sealed `nio::Vfs`: reads by `Engine::read`, views from the sources, files open on first use; a metadata warm-up from the mount (the full pre-open is opt-in, `GEKKO_ASSET_PREOPEN=1`: section 6) |
| The mod overlay applied by hand inside the host-directory backend | `nio::Vfs::add_overlay` (same rule, tested) |
| The GCM FST walk inside the disc backend | `nio::open_gcm_pack` + `Vfs::add_pack` |
| `gekko::assets::MappedFile` (its own CreateFile / mmap code), `prefault_range`, `release_view_pages` | thin wrappers over `nio::MappedFile`, `nio::advise_willneed`, `nio::release_resident` (FileProvider kept for its tests, on the same mapping code) |
| `ds_asyncio::Prefetcher`: its own `std::jthread`, queue, wake / idle condition variables | the same interface and statistics, each page-in a Prefetch-priority job on the engine (coalesced per asset, cancelled at destruction) |
| `VoiceArchive` (switchable voices): two `FILE*` and one mutex around every fseek + fread | two mapped `nio::Source`s, lock-free positional reads |
| `NativeAssetManager::parse_file`: an `ifstream` read of the whole archive into a private buffer (the bytes paid for twice) | the file's mapped view through nio (the same page-cache pages the game's reads copy from); a read into a buffer only for a source without a view |
| `device_read` | unchanged contract and code; underneath it every byte now comes from `Engine::read` on the VFS |
| archives piece `shadow::assets::MappedFile` / `ExtractPool` (branch rewrite/ds-archives, not in this base) | `nio::MappedFile` is a drop-in (same `open(path, error)` returning `shared_ptr<const>`); ExtractPool's jobs become `Engine::post`. The switch is a one-file change at merge time (section 8) |

The DVD SDK itself is not touched here (removed in the base: 106 functions pruned, 23 entry points refusing owners).

## 4. Publication rule (the deterministic rule io-callers and io-cri use)

Real I/O completes whenever the host completes it. What the guest sees is published at the ORIGINAL point, chosen by
game state only:

1. a request is submitted where the original issued its read (or earlier as a `prefetch` hint);
2. at the original publication point (TBGRead: the reaper of the main-loop iteration after the spawn; ADXT: the pass
   the event manager polls; a sync load: the call itself) the caller calls `Ticket::wait()`: if the bytes are there it
   returns at once, else it blocks there (the request is raised to Critical first);
3. publications happen in the original order (FIFO), one per point.

Host timing therefore changes only how long a wait blocks, never which pass publishes, which order, or which bytes.
The engine itself never publishes anything to the guest. This piece's own guest-visible path (`device_read`) is
synchronous, as before: a read completes inside its call.

## 5. Proofs

- `nio_tests` (new, host-only, both backends): sources' read contract; 3,200 concurrent mixed sync/async reads from
  8 threads over 6 files (mapped, overlapped, pread, cached, bypass) with every byte checked; priority order, FIFO, a
  raise and a boost; cancellation before start (sentinel untouched, callback once), after completion (refused), by
  group, and at shutdown; a sparse 5 GiB file read around 4 GiB and at its end, mapped and native, with native reads
  split in 4 KiB pieces; the VFS's layers and the overlay rule (precedence, spelling, added directories, clashes,
  stable ids); the block cache (never over budget, LRU evictions counted exactly, hits, budget to 0, bypass); prefetch
  (coalescing, dropping, cache fill served); a synthetic GCM's FST; the name policy; the storage backend on nio
  (overlay, zero fill, refusals). Each property has a negative control.
- Existing tests that now run on nio underneath: `asset_runtime_tests`, `asset_namespace_tests` (host tree vs the
  disc's FST, entry for entry), `runtime_storage_contract_tests` (both backends byte for byte, when the GCM exists),
  `button_glyphs_tests`, `ds_asyncio_tests` (the Prefetcher on the engine), and the file API / RtGCNFS / CRI device /
  TBGRead / directory scan reference tests (original guest code over the oracle fixture, whose reads now go through
  nio).
- Acceptance: tape gate, A/B timing, cold / warm load times - section 6.

## 6. Results

Final image: `.build/release` with the base's configuration (lifted renderer, shipping; the release preset's values),
commit fdc8a06, exe md5 67125856. Baseline A: the base image (11abaf1, ds-asyncio's release build, md5 e81416bf). Gate
and A/B ran with the workspace's tools (`wt-fix-shoes\tools\native\gate.ps1` / `ab_tape.ps1`, as ds-asyncio ran them;
this tree has no `tools/behaviour_layout.txt`). nio is the DEFAULT: there is no switch back to the old storage path.

- **Tests:** tests tree (ctest -j1, at 5a63f53) 13/13 pass - nio_tests, asset_runtime, asset_namespace, button_glyphs,
  ds_asyncio (72,647 checks), native_file_api_reference, native_directory_scan, native_cri_file_device, native_rtgcnfs,
  native_bg_read, native_one, native_expand_jobs, native_file_api. nio_tests at fdc8a06 (standalone /O2 /MT build):
  178 checks, 0 failures. `runtime_storage_contract_tests` is not registered on this machine (no GCM image under
  .build/platform); the GCM path is covered by nio_tests' synthetic image.
- **Tape gate: 12/12 PASS** on the final image (Westopolis state 6d9d956eec70, audio, behaviour exact, 10 screenshots
  5ff173d70e8e; Final Haunt state 46e94ea3142c, audio); also 12/12 on every intermediate image (7a6986a3, a9b1134c,
  218bec71, 68fbe0ca).
- **Exclusive A/B, Westopolis x5 (ABBA), final image:** game-thread CPU A 19.984 s vs B 20.000 s (+0.08 %), cycles
  59.686 G vs 59.672 G (-0.02 %): inside the run-to-run spread; deterministic counters equal in every run. Not slower.
- **Stage load, final image** (`GEKKO_PF_LOAD_STAMP=1`: process age at StageAction::PlayAction; stg0100, 0201, 0301,
  0504, 0604 x 4 rounds, arms alternated; cold = the game data freshly copied with unbuffered I/O (robocopy /J) right
  before the run, so none of it is in the OS cache; warm = the same exe again at once), medians of 20 runs per cell:

  | | A (base) | B (nio) | B - A |
  |---|---:|---:|---:|
  | cold, boot to first gameplay frame | 940.8 ms [914.4 .. 1588.5] | 935.0 ms [914.8 .. 2511.7] | **-5.7 ms** |
  | cold, mount done | 111.7 ms | 112.2 ms | +0.5 ms |
  | warm, boot to first gameplay frame | 306.6 ms [299.1 .. 320.5] | 298.3 ms [291.7 .. 549.8] | **-8.3 ms (-2.7 %)** |
  | warm, mount done | 80.2 ms | 82.0 ms | +1.8 ms |

  Two B outliers are not I/O: one warm run stalled 340 ms before the mount began (process start-up, before any nio
  code runs), one cold run took 2.5 s in the stage load (A has a 1.6 s cold outlier of the same kind).

- **How the warm regression of the first version (+9.0 ms, 321.1 vs 330.1) was found and removed:**
  1. The mount rework (one scan straight into the VFS, lookup indexes and entry paths on first need, the contract
     tree produced in one pass) brought the mount from +4.7 ms to +0.9 ms; the gap was not mainly there.
  2. Finer stamps showed the rest in the renderer's start-up (renderer_begin -> renderer_end), on the first warm boot
     after a cold one: +20 ms. Variant runs (`GEKKO_ASSET_PREOPEN=0`, `SHADOW_DS_PREFETCH=0`) isolated it: the
     background pre-open (CreateFile + mapping of all ~3,600 files) contends with the renderer's start-up for the
     memory manager. Without it both arms were faster (A 89, B 87 ms of renderer start-up vs A 102, B 120), and the
     cold boot did not gain from it.
  3. Starting the pre-open at guest start instead moved the contention into the stage load (+53 ms): so the full
     pre-open is now opt-in (`GEKKO_ASSET_PREOPEN=1`); files open on first use, as the game reads them.
  4. What a cold boot does gain from is the files' metadata read ahead: `Vfs::warm_metadata` (GetFileAttributesEx
     per file, lowest priority, no data open, no mapping) runs from the mount; with it cold went from +10 ms to -5.7 ms.
  5. Engine workers start with the first queued request (no threads on the boot path before work exists).
- **Engine telemetry in the gate run** (exit line `[nio]`): backend iocp, 4 workers, 3,101 synchronous reads all served
  inline from mapped views (62.9 MB), 93 jobs (metadata warm-up + page-ins), 0 failed, 0 cancelled.

## 7. What still runs as guest code, and why

Nothing in io-core's scope is guest code: nio is host infrastructure. The guest functions that read files (RtGCNFS,
TBGRead, the sync loads, gcCi / ADXF / AFS / ADXSTM) are io-callers' and io-cri's; they keep calling `device_read`
until those branches merge, and `device_read` is on nio from this branch on. See `INVENTORY.md`.

## 8. Merge notes for the coordinator

- Order io-core, io-callers, io-cri. Their vendored `nio` headers (`// vendored from rewrite/io-core <commit>`) are
  replaced by this branch's.
- `rewrite/ds-archives`' `shadow::assets::MappedFile` (runtime/lift/assets/one_file.*): replace its body with
  `nio::MappedFile` (identical semantics; `bytes()` becomes `ByteView{data(), size()}`), and `ExtractPool::submit` with
  `nio::Engine::shared().post(nio::Priority::Normal, ...)` returning the future through a `std::packaged_task`. Its
  CMake target then needs `${SHADOW_NIO_SOURCES}`.
- Any test executable that compiles the storage layer from sources needs `${SHADOW_NIO_SOURCES}` (done here for the
  four existing ones).

## 9. Changes to the API after 1.0, and open items

- 1.1 (addition): `Engine::Config::max_prefetch_running` (default 1).
- 1.2 (addition): `Vfs::Node::size`; lookup indexes and `Entry::path` filled on first need.
- 1.3 (addition): `nio::warm_metadata`, `Vfs::warm_metadata`. Behaviour: the storage backends' full pre-open is
  opt-in (`GEKKO_ASSET_PREOPEN=1`, started at guest start); the metadata warm-up runs from the mount
  (`GEKKO_ASSET_WARM=0` turns it off).
- Build note: the base's `extract/liveness-roots.txt` lacks the exists gate's four literals in ds_asyncio.h, so a
  NON-lifted release configuration fails its liveness check; the game image (lifted renderer) checks
  `liveness-roots-game.txt`, which is consistent. Left as in the base.
- Open: the remaining +1.8 ms of warm mount (now inside a boot that is 8 ms faster overall); the io_uring backend (reserved, falls back to threads); the archives piece's MappedFile / ExtractPool at merge
  (section 8).
