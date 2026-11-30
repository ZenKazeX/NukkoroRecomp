# nio API (io-core) - the port's I/O engine and virtual file system

Branch `rewrite/io-core` (worktree `H:\NukkoroGit-io-core`), brief
`H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\IO_REWRITE_BRIEF.md`. API version **1.0** (`nio::kApiMajor` /
`kApiMinor`). Headers: `runtime/include/nio/` (namespace `nio`, guest-agnostic) and the game bridge
`runtime/include/gekko/nio_assets.h` (namespace `gekko::nio_assets`). Design, proofs and results:
`docs/io/io-core/README.md`.

Consumers (io-callers, io-cri): read the headers from this worktree, vendor them as
`// vendored from rewrite/io-core <commit>`, and code against them. The API stays source-compatible from 1.0 on;
additions are listed under "Changes", a breaking change is announced there first.

## Which header for what

| You need | Use |
|---|---|
| Read a GAME file (anything the guest opens: RtGCNFS, gcCi, TBGRead, sync loads, AFS, ADX, SFD) | `gekko/nio_assets.h`: `resolve` (token -> asset + offset), `source`, `submit`, `read`, `prefetch` |
| Read a host file that is not a game file (tools, caches, configs) | `nio::open_host_file` + `nio::Engine` |
| The host tree with layers (disc files, mods, packs, native files) | `nio::Vfs` (the storage backends build it; `nio_assets::host_vfs` returns it) |
| Map a file read-only | `nio::MappedFile::open` (replaces `gekko::assets::MappedFile` and the archives piece's `shadow::assets::MappedFile`) |
| "May the game request this name?" | `nio::NamePolicy` / `nio::NameListPolicy` (the 3,614-name list as data) |

Rule for game reads: always through `gekko::nio_assets` (or `NativeFileApi::device_read`, which is the same bytes),
never through the raw `nio::Vfs` - the asset layer adds the declared size, zero fill, native replacements (the
switchable voice archive is one) and the read patch (button glyphs).

## Types (`nio/types.h`)

- `Status`: `Ok, Pending, NotFound, OutOfRange, IoError, Cancelled, Refused, ShuttingDown`.
- `Priority`: `Critical < High < Normal < Low < Prefetch` (lower runs first; FIFO within one priority).
- `FileId` (dense u32 per VFS, `valid()`), `Layer` (`Base, Extra, Pack, Mod, Memory`).
- Every size and offset is `std::uint64_t`.

## Sources (`nio/source.h`)

`nio::Source` is one file's bytes; immutable, thread-safe. `size()`, `view()` (whole file in memory, or empty),
`read(offset, span, got)` (blocking positional read, short at EOF, never zero-fills), `native()` (host handle for
overlapped I/O). Factories: `open_host_file`, `lazy_host_file` (open on first use - what a VFS holds),
`memory_source`, `virtual_source(size, ReadFn)`, `slice_source(base, offset, size)`. OS hints: `advise_willneed`,
`touch_pages`, `release_resident`.

## Engine (`nio/engine.h`)

```cpp
nio::Engine& io = nio::Engine::shared();          // the one engine of the process
nio::ReadRequest r;
r.source = src; r.offset = off; r.length = len; r.dest = dst;   // dest null: engine buffer in Completion::buffer
r.priority = nio::Priority::High;                  // zero_fill = true by default (the game's contract)
r.on_complete = [](const nio::Completion& c) { /* engine thread, bytes in dst */ };
nio::Ticket t = io.submit(std::move(r));
...
if (t.ready()) ...;                                // poll
nio::Completion c = t.wait();                      // block (raises a queued request to Critical first)
t.cancel();                                        // only before it started: dest untouched, status Cancelled
t.cancel_or_wait();                                // teardown (1.4): cancel if queued, else wait; then nothing of it is held
io.cancel_group(g);                                // every queued request with ReadRequest::group == g
io.read(r);                                        // synchronous; inline when the bytes are in memory
io.prefetch(src, off, len);                        // hint; never blocks
io.post(nio::Priority::Low, [] { ... });           // a host job on the I/O workers
```

Backends: `Iocp` (Windows default: overlapped `ReadFile` on a completion port for host files without a view; the same
workers run queued jobs), `Threads` (portable: pread on workers; Android/Linux/macOS), `IoUring` (reserved, falls back
to Threads). Environment for `shared()`: `NIO_BACKEND=iocp|threads`, `NIO_WORKERS=<n>`, `NIO_CACHE_MB=<n>`.

Cache: the OS page cache is the cache for mapped files (copy from the view, `prefetch` = `advise_willneed` + page touch
on a worker). Sources without a view (virtual, unmapped host files) go through a block cache with a byte budget
(`Config::cache_budget`, LRU, `set_cache_budget`, `clear_cache`); `CachePolicy::Bypass` / `Fill` per request.

Telemetry: `Engine::stats()` (atomic counters: submitted / completed / cancelled / failed, sync and inline reads,
bytes, view copies, native and source reads, cache hits / misses / evictions / resident bytes, prefetch counts and
drops, boosts, queue depth, wait and service time) and `report_line()` for exit reports.

Completion order: requests of the same priority START in submission order; completions may arrive in any order (they
run in parallel). A caller that needs FIFO publication (TBGRead) publishes in its own order by waiting on its tickets
in that order - see "Publication rule".

## VFS (`nio/vfs.h`)

Build on one thread, then `seal()`; afterwards immutable and lock-free for every thread.

```cpp
nio::Vfs vfs;
vfs.add_directory(root / "files");                            // Layer::Base (or add_pack(open_gcm_pack(img), Layer::Base))
vfs.add_extra_file(jp_voice);                                 // only where the root lacks that name
vfs.add_overlay("stage/stg0100.one", mod_file);               // the mod loader's rule; later wins
vfs.add_source("native/x.bin", nio::memory_source(bytes));    // Layer::Memory
vfs.seal();
nio::FileId id = vfs.find("STAGE\\STG0100.ONE");              // case-folded, '\' == '/'
nio::SourcePtr s = vfs.source(id);  const nio::Vfs::Entry* e = vfs.entry(id);
vfs.preopen(nio::Engine::shared());                           // background opens at Priority::Low
```

Overlay rule (unchanged from the storage backend): an existing path (any case) is served from the mod file and keeps
the existing spelling; a new path is added with missing directories; a file/directory clash is an error.

## Name policy (`nio/name_policy.h`)

`NameListPolicy(names)` admits exactly the list's names after the game's normalisation (a-z upper-cased, `\` -> `/`);
a name of 0x80 bytes or more is `Admission::Unknown` (the original then compares stack bytes). `VfsNamePolicy`
admits what the VFS has. The guest's own gate stays the frame-exact owner `ds_asyncio::serve_exists`; the policy is
the host-side model of the same rule (Far World, native callers that never enter guest code).

## Game bridge (`gekko/nio_assets.h`)

```cpp
gekko::nio_assets::Target t;
if (gekko::nio_assets::resolve(assets, token, len, t) != gekko::nio_assets::Resolve::Ok) { /* device_read's refusal */ }
nio::Ticket k = gekko::nio_assets::submit(assets, t.id, t.offset, len, dest, nio::Priority::High);
...  // at the publication point:
k.wait();
gekko::nio_assets::prefetch(assets, id);   // replaces ds_asyncio::Prefetcher::submit
```

`source(assets, id)` is the asset's bytes exactly as `device_read` copies them (declared size, replacement, read patch),
safe on any thread after the mount. `device_read` itself now runs on the same engine (the storage backends are nio
VFSs; the synchronous path is `Engine::read`).

## Publication rule (for callers that replace a synchronous guest read with an asynchronous one)

Host I/O completes whenever it completes; the guest sees bytes only at the ORIGINAL publication point, decided by game
state, never by host timing:

1. Submit at the point the original issued the read (or earlier as a prefetch hint).
2. At the original publication point (TBGRead: the reaper of the next main-loop iteration; ADXT: the pass the event
   manager polls), call `Ticket::wait()`: if the bytes are there it returns at once, otherwise it blocks there (the
   request is raised to Critical). Never publish earlier because the data happens to be ready.
3. Publish in the original order (FIFO), one completion per point, as the original did.

This makes the guest-visible trace a function of the game state alone; the tape gate proves it.

## Changes

- 1.0 (2026-11-29): first version.
- 1.1 (2026-11-30, addition): `Engine::Config::max_prefetch_running` (default 1): Prefetch-priority work runs at most
  this many at a time. Source-compatible.
- 1.2 (2026-11-30, addition): `Vfs::Node::size` (a file node's size, so a tree walk needs no entry lookup). Lookup
  indexes and `Entry::path` are now filled on first need (any of `find`, `is_directory`, `entry`, `entries`); `source`
  and `root` never build them. Source-compatible; thread-safe as before.
- 1.3 (2026-11-30, addition): `nio::warm_metadata(Source&)` and `Vfs::warm_metadata(Engine&)`: read host files'
  metadata ahead without opening them for data or mapping them (the storage backends run it from the mount; the full
  `preopen` is opt-in, `GEKKO_ASSET_PREOPEN=1`).
- 1.4 (2026-11-30, addition, fix-misc): `Ticket::cancel_or_wait()`, the teardown primitive: cancels a request that has
  not started, otherwise waits for it to complete; on return nothing of the request runs or is held by the engine.
  `cancel()` alone leaves a running request (a posted job included) running, so an owner that goes away with tickets
  in hand calls `cancel_or_wait()` on each (io-callers' `NioPort` destructor does). Also: the engine now releases a
  request's source, callback, job and the job's captures BEFORE the request is seen complete (`wait`, `ready`,
  `cancel_or_wait`), not just after the waiters woke, so a completed ticket guarantees the engine holds nothing that
  refers to the caller's objects. Source-compatible; `kApiMinor` 4.
