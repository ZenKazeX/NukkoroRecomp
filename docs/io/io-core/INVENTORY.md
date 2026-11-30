# io-core inventory

Scope of io-core: the I/O layer UNDER the game's file readers - the one read (`device_read`) and everything host-side
that reads game files. io-core replaces no translated guest function itself; the guest file readers are io-callers'
and io-cri's (their own INVENTORY.md). Statuses: REPLACED (now on nio), REMOVED (not in the game), STILL GUEST (the
translated original runs), NATIVE OWNER (C++ owner from earlier work, unchanged here, its reads now on nio).

## Guest functions at the boundary

| Address | Function | Status | Note |
|---|---|---|---|
| 0x8037AAA0 .. 0x8037DF9C (23 entries) + 0x80371768 + 0x8037CF44 | DVD SDK entry points, __OSGetDIConfig, the SDK callback return | REMOVED (base 11abaf1) | refusing owners; 106 SDK bodies pruned; no translated caller (census in docs/distance-streaming/asyncio/README.md) |
| 0x8047B874 / 0x8047B988 / 0x8047BC60 / 0x8047C1A4 / 0x8047C3D4 | RtGCNFS open / close / read / sync / abort | NATIVE OWNER | read = `device_read` -> AssetSystem -> nio storage backend -> `Engine::read`; io-callers replaces the layer above |
| 0x80045150 | TBGRead's chunked read | NATIVE OWNER | through RtGCNFS's read (above); io-callers |
| 0x800453E0 | TBGReadManager::update (W2 publication at the reaper) | NATIVE OWNER | unchanged; io-callers |
| 0x800450C4 | whole-file sync load | NATIVE OWNER | through RtGCNFS; io-callers |
| 0x801E2A28 / 0x801E2B88 | exists gate / its index | NATIVE OWNER (`ds_asyncio::serve_exists`) | host-side model of the same rule: `nio::NameListPolicy` |
| 0x803CE59C .. 0x803CDADC (14 entries, table 0x80569FC8) | CRI gcCi device | NATIVE OWNER | ReqRd = `device_read` -> nio; io-cri replaces the layer above |
| 0x80044ED4 | directory scan | NATIVE OWNER | over the namespace (its entries come from the nio VFS's tree) |

## Host components

| Component | Status | Now |
|---|---|---|
| `NativeFileApi::device_read` | REPLACED underneath | same contract; bytes from `nio::Engine::read` (inline copy out of the mapped view) |
| `shadow::backends` host-directory storage (FileProvider per key, own pre-open thread, hand-written overlay) | REPLACED | `nio::Vfs` (Base + Extra + Mod layers) read through `nio::Engine::shared()`; files open on first use, metadata warm-up from the mount (full pre-open opt-in, GEKKO_ASSET_PREOPEN=1) |
| `shadow::backends` gamecube-disc storage (own FST walk over a FileProvider mapping) | REPLACED | `nio::open_gcm_pack` + `Vfs::add_pack(Layer::Base)` |
| `gekko::assets::MappedFile` / `prefault_range` / `release_view_pages` | REPLACED (wrappers) | `nio::MappedFile` / `nio::advise_willneed` / `nio::release_resident` |
| `gekko::assets::FileProvider` | KEPT (test-only user) | on nio's mapping code; no production user since the storage backends moved to nio |
| `ds_asyncio::Prefetcher` (own jthread + queue) | REPLACED | Prefetch-priority jobs on the shared engine; same interface and statistics |
| `VoiceArchive` (FILE* + mutex) | REPLACED | two mapped nio sources, lock-free reads |
| `NativeAssetManager::parse_file` (ifstream of the whole archive) | REPLACED | mapped view through nio (no second copy) |
| `mod_overlay` (host readers' view of the mods' files) | KEPT | still the lookup host-side readers use for a path; the storage itself applies the overlay through `nio::Vfs::add_overlay` |
| archives piece `shadow::assets::MappedFile` / `ExtractPool` (rewrite/ds-archives) | PENDING MERGE | not in this base; `nio::MappedFile` / `Engine::post` are drop-ins (README section 8) |
