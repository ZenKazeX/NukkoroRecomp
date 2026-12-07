# Far World W-A: the native world cache (as built)

> Superseded by the Stage Scene (r15 W1, `docs/visibility-layer/W1_NOTES.md`): no priority, budget or eviction any more;
> the whole stage is built in the loading screen. This record describes W-A as built.

Branch `rewrite/far-world-cache`, worktree `H:\NukkoroGit-far-cache`, from `5d39d4d` (ARCHITECTURE.md). Owner of
ARCHITECTURE.md sections 2.1 (world cache) and 2.6 (memory). Inputs: the reverse-engineering record
`H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re` (areas 03, 04, 07, 08; cited as 03 ... 08 below).

## 1. What it does

With `--far-world` every landscape block the stage's BDT names is loaded by the cache on host worker threads into
native memory (the renderer's meshes and textures, host collision arrays) and drawn wherever the guest does not draw
it itself, in the same layer slot of the frame and with the same render states as the guest's own blocks of that
layer. The guest's TBlockManage, its mask buffers, slots, readiness bytes, heap and task tree are never written: the
cache only reads them. Without `--far-world` nothing is created, no hook is installed and no guest byte is read.

## 2. Design as built

### 2.1 Components and files

| File | Role |
|---|---|
| `runtime/src/far_world/world_cache.{h,cpp}` | The cache: stage inventory from the BDT, worker threads, the parsers (block geometry, collision, texture dictionary), integration into renderer handles, priority, admission, eviction, telemetry. Host-only (no guest memory, no `gekko/` header). |
| `runtime/src/far_world/memory_budget.{h,cpp}` | The pools (staging, geometry, textures, collision): bytes, peak, budget, charges / releases / evictions; the eviction choice (priority, then least recently drawn, then id). |
| `runtime/src/far_world/world_collision.{h,cpp}` | The collision API for far entities (W-B): every `_COLI` world of the stage in one triangle set with a ground-plane grid: `ray_cast`, `ground_below`, `triangles_near`, `triangle`; `active_collision()`. |
| `runtime/src/far_world/types.h` | `Box`, `Camera`, `ArchiveBytes` (shared with the scaffolding). |
| `runtime/scaffold/rw_driver/far_world.cpp` | The link to the running game: reads the guest's BDT / masks / slots (values only), feeds the cache once per frame, draws the cache's blocks after each land layer's draw, the HUD line and the exit report. |
| `runtime/include/gekko/far_world_hook.h` | The scheduler's hook: after a LandDispManager execute (0x8004620C) returns, the cache draws that layer. Null while off. |
| `runtime/src/gekko/gameplay_scheduler.cpp` | Two compares per task execute while off (the hook pointer is null); with the hook, the LandDispManager task is remembered and handed to the hook at its continuation. |
| `runtime/src/gekko/lifted_render.cpp`, `runtime/include/gekko/lifted_render.h` | `FarWorldSettings`, `LiftedRender::set_far_world` (the asset system as the cache's file source), shutdown before the renderer is destroyed, report lines, the HUD provider. |
| `runtime/src/gekko/effect_layer_overlay.{h,cpp}` | The telemetry line on the LEFT side when the FPS counter (`--fps-counter`, Num *) is on. |
| `runtime/src/shadow_main.cpp` | `--far-world`, `--far-world-budget-mb <MiB>` (default 512, 0 unbounded), `--far-world-workers <1..16>` (default 2). |
| `tools/far_world/far_world_probe.cpp` | The cache on one stage straight from the disc files, without the game (target `far_world_probe`, built on request). |
| `CMakeLists.txt` | Library `shadow_far_world` (linked PUBLIC into `shadow_render_lifted`), `far_world.cpp` in the lifted library, the probe target. All additions. |

### 2.2 Inventory (per stage)

Each frame the scaffolding reads `[0x8051DFA8]` (TBlockManage), its BDT pointer (+0x34), the BDT's name (+0, the
`%s` of every block name) and records (+0x44, 0x20 each, already byte-swapped by the guest). A new name or record count
starts a new inventory: every block id of the BDT gets its archive `stgNNNN/stgNNNN_%02d.one` (03 10.2), the region =
union of its boxes, and "no archive" when the file namespace does not have it (the guest's exists gate gives those an
empty slot, 03 5.5). Jobs are queued in this order: the stage's texture dictionary (`stgNNNN_texCM.one`, first
`.TXD` member, 03 10.3), every block's collision, then geometry by priority. A stage is let go after 120 frames
without a TBlockManage (menus, teardown) or when another stage appears.

### 2.3 Loading (host threads)

The ARCHITECTURE asked for "the native ONE layer (GEKKO_NATIVE_ONE)". That layer (`gekko/native_one.h`) is the set of
native owners of the guest's ONE functions: it works on guest archive objects in the guest heap and is driven by guest
code. Using it for a host-only cache would allocate in the guest heap and run guest code - exactly what the cache must
not do. So the cache uses the same formats' host-side code instead: the mounted asset system (`AssetSystem`, the
file source the native file API serves the guest from, mods' replacements included) for the bytes, and
`runtime/lift/assets` (ONE container, PRS, RenderWare chunk streams, world sectors, texture dictionaries; the importer
the native renderer and the stage tools already use) for the parse. The bytes are acquired on the worker through
`ResourceManager::acquire` (mutex-protected; a mapped view or a replacement's bytes) and released when the parse ends.

Member selection follows the guest's loader (03 10.2): per display layer the FIRST member whose name contains the
layer's tag (`_N_ _D_ _OS_ _OSL_ _O_ _OW_ _OL_ _P_ _AF_ _A_ _AL_ _K_ _M_ _G_ _GL_`, table 0x8051E328 order),
collision the first containing `_COLI`. Each layer's world: every atomic sector merged into one mesh, one submesh per
material, the corridor light-slot fix applied as `RwDriver::sector_mesh` applies it to the guest's sectors. `_TEXnn`
texture sets are not used: no shipped stage but the test stage stg9900 has them, and the guest's own path for them is
broken (03 5.6, the sprintf with one `%s` argument); materials resolve against texCM by name (case-insensitive, the
first texture of a name wins).

Workers: `--far-world-workers` threads (default 2) at below-normal priority, one job each at a time, results queued
back to the game thread. Geometry loads in flight are capped at 4.

### 2.4 Integration and residency (game thread, once per frame in `submit_frame`)

Finished jobs are integrated in finishing order: textures become renderer textures (`request_texture`, Session scope,
mip chain generated; texture packs looked up as for the guest's textures), geometry becomes one renderer mesh per
block layer (`request_mesh`). Priority per block, over every camera drawn this frame (each viewport's pass):
`p = max over cameras of (projected radius in pixels of the block's bounds) * (1 + 0.5 max(0, view-direction cosine) +
0.5 max(0, travel-direction cosine))`; bounds = the geometry's once loaded, the BDT region before. Blocks in either of
the guest's mask buffers and stage-wide blocks (region spanning 90 % of the stage on both ground axes) get the top
priority and are never evicted. Admission: the highest-priority absent block is queued while the geometry pool fits
its estimate (its last measured size, else 256 KiB); when it does not fit, resident blocks wanted 1.25 times less are
evicted (lowest priority, then least recently drawn, then id) if they free enough, otherwise loading waits. The budget
is enforced again every frame (a pool over budget evicts its least wanted blocks).

### 2.5 Drawing (the land layers' frame slots)

The 15 LandDispManager tasks each draw one display layer (04 section 1). The native scheduler calls the hook right
before each one's execute and again after it has returned; the cache draws an alpha-blended layer (flag 0x40: `_AF_`
`_A_` `_AL_`) at the first call - its blocks are the farther ones, so far-to-near holds - and every other layer at the
second (depth sorts them; additive blending is order-free). The scaffolding opens a bracket on the in-stage camera (`*0x8056FF1C`, the
camera 0x8004620C passes to 0x800471BC) - the camera the guest's own brackets of this frame have synchronised (a frame
hierarchy still marked stale defers the layer to the next hook) - and draws, for this layer, every resident cached
block that:

- the guest does not draw itself: not (slot state 5 AND in the current mask), 0x800471BC's rule, read at the first
  layer of each pass (frame or viewport);
- for `_N_` / `_D_` (the skyline layers) and for every layer of a backdrop-only block (skyline layers and no `_COLI`
  member: Westopolis 19, 20, 23), only while the block is in the guest's CURRENT mask. These are the designers'
  region-specific skylines and low-detail backdrops; drawing every region's at once would stack them over the real
  geometry the cache now shows (04 12(d)4, 03 15(d));
- (since 2026-12-01, `REGION_VIS.md`) is not forced out of the mask by BlockChange (V3), and of a block outside the
  current mask, only the submeshes whose foreign set does not meet the eye region (V1/V2). **Correction:** "every
  resident cached block the guest does not draw" was wrong for co-located areas: some stages put two areas into one
  space and let the BDT boxes choose which exists (Mad Matrix hub 55-57 vs corridor 62-65, r3-01); the boxes are an
  exclusion map, not only a streaming map;
- passes the view test (bounding sphere against the camera's side planes, displayed width, and its near plane; at
  least half a pixel). The far distance is not tested here: the host render distance is W-C's (ARCHITECTURE 2.4).

States: the layer flags' blend / depth / alpha cut-off / cull rules of 0x80046D80 (as `layer_recipe`), fog when the
layer has the fog flag and the land manager's fog byte (+0x1809) is set, with the driver's current fog planes and
colour. Materials as `pipeline_sector` builds them (one-stage combine, prelit and modulate from the world flags,
material colour, ka, texture and sampler, the alpha cut-off when the texture has alpha). Blended layers are drawn far
to near. Inside the glare window only the glare layers (`_G_`, `_GL_`) are drawn, as glare sources like the guest's.
Land draws carry key 0 (the land does not move) and the land layer's effect-layer tag.

### 2.6 Memory (ARCHITECTURE 2.6)

All of it is host memory outside the guest's heap and window: the renderer's meshes and textures (GPU / driver
memory, counted by the bytes handed over), the collision arrays and grid, and staging (parsed results waiting for the
game thread). Pools and budgets: geometry = `--far-world-budget-mb` (default 512 MiB, "whole stage resident when it
fits", which is every shipped stage by the 03 census: at most 4.47 MB of decompressed members), textures and collision
unbounded and reported. Only geometry is evicted. The guest heap is not extended: the cache needs none.

### 2.7 Collision for far entities (the API W-B calls)

`far_world::active_collision()` (game thread) returns the stage's `WorldCollision` or null. It holds every block's
`_COLI` world (platform-independent RenderWare sectors: triangles `{u16 v0, v1, v2, material}` after positions, the
layout checked against Westopolis' data), in ascending block order, in a 512-unit grid over x / z (y is up).
Queries: `ray_cast(origin, unit direction, max_t, &hit)` (nearest hit, either face, normal facing the origin),
`ground_below(point, max_drop, &hit)`, `triangles_near(centre, radius, &refs)` (broad phase, fixed order),
`triangle(ref, a, b, c)`. The original collision queries (0x80021934, 0x80021CA4, 0x80021E24, 0x80021FE4) are not
touched and keep seeing only the guest's own block set.

Determinism: the set is published whole, once per stage, at the first presented frame whose TBlockManage readiness
latch (+0x979) is set; the game thread waits there for any collision parse still running (normally none: the
collision jobs are queued first, at the inventory). It is never evicted until the stage changes. So the answer to a
query depends only on the stage and the frame, never on how fast the workers were.

## 3. How to enable

    ShadowTheHedgehog.exe --far-world [--far-world-budget-mb <MiB>] [--far-world-workers <n>] [--fps-counter]

The FPS counter (`--fps-counter` or Num *) shows the cache's line on the left side: stage, resident MiB (geometry /
budget, textures, collision), blocks resident of those with an archive, loads in flight, evictions, misses this
frame. The exit report prints two `[far-world]` lines. `far_world_probe <files> <stage> [budget MiB]` runs the cache
on a stage without the game.

Diagnostics (environment, Far World on only): `SHADOW_FAR_WORLD_TINT=1` draws the cache's blocks red,
`SHADOW_FAR_WORLD_ALL=1` also draws the blocks the guest draws itself (double draw: an alignment check),
`SHADOW_FAR_WORLD_XRAY=1` draws them without the depth test (where they are on screen, whatever is in front).

## 4. Results (2026-11-29)

All runs headless through the machine coordinator, with the gate's own scripts
(`wt-fix-shoes\tools\native\gate.ps1`, `run_tape.ps1`, `ab_tape.ps1`, `-Env SHADOW_RETAIL_SHOE_JETS=1` as the
release validation runs them). Scratch folder: `H:\ShadowTheHedgehogDiskGC_Extract\far-world-scratch\cache` (= `S`
below). Executables: `S\exeBase\ShadowTheHedgehog.exe` (md5 6c4be6f0) = clean `5d39d4d`, built by W-C's session at
13:36 before its tree was modified (every modified file there is newer than that build); `S\exeGate.exe` (md5
04096313) = commit 13e9a3e; `S\exeFinal.exe` (md5 8f959b36) = the final commit (see 4.1).

### 4.1 Gate, Far World OFF

| Executable | Result | Log |
|---|---|---|
| 13e9a3e (`exeGate.exe`) | **PASS, 12 of 12** equal the references: Westopolis state 6d9d956eec70, audio c64ee7883f980f73, behaviour 1c58e3df08dd + `behaviour_diff --exact` PASS, 10 screenshots 5ff173d70e8e, Final Haunt state 46e94ea3142c, audio fa2abc800651039e | `S\gate\off\result.json`, `S\gate_off.log` |
| final (`exeFinal.exe`), first run | 11 of 12: every state / audio / behaviour check equal; the screenshot set differed in ONE pixel by ONE level (f-7000.png, pixel 487,144) | `S\gate\final_off\result.json` |
| final (`exeFinal.exe`), repeated | **PASS, 12 of 12** (screenshots 5ff173d70e8e again) | `S\gate\final_off2\result.json` |

### 4.2 Far World ON: the guest is untouched

The same gate with `-Extra --far-world` (`S\gate\on\result.json`, `S\gate_on.log`): **11 of 12 equal the OFF
references** - Westopolis state, audio, behaviour (exact), Final Haunt state and audio - and only the screenshot hash
differs (the picture is the point of the feature). So with the cache on, no guest byte (state report), no audio sample
and no behaviour sample changes on either tape: the cache is an additional, host-only world. Every ON run also
reported the same state hash 6d9d956eec70 (run_tape lines in `S\shots_speed.log`, `S\tint.log`, `S\xray.log`), and two
ON runs drew exactly the same number of block layers (5,168,765 draws).

### 4.3 Far World ON: residency, telemetry, eviction

Westopolis tape, exit report (`S\shots_on\stdout.log`):

    [far-world] FAR WORLD stg0100  resident 7.5 MiB (geo 1.6 / 512, tex 5.4, coll 0.5)  blocks 23/23  loading 0  evicted 0  misses 0
    [far-world] stages 1; loads 23 (failures 0), evictions 0, worker time 15.5 ms; draws 5168765, misses 5; textures 93
    (names not found 0); peak resident 7.45 MiB; collision published, 9856 triangles, 0.47 MiB (game-thread wait 0.0 ms);
    layer hooks 566100, layers drawn 283050, deferred 18918

The whole stage (23 block archives, 93 texCM textures) is resident 7.45 MiB at peak, loaded in 15.5 ms of worker
time; the collision publication never had to wait. With `--far-world-budget-mb 1` (`S\shots_on_b1\stdout.log`): geometry
held at 1.0 of 1 MiB, 12 of 23 blocks resident at the end, 31 loads, 19 evictions, 19,820 block-frames missed, state
still 6d9d956eec70. The HUD line (left side) is in the captures with `--fps-counter`: `S\shots_on_b1png\f-4000.png`
("geo 1.0/1 ... evicted 12" at that frame), `S\shots_onpng\*.png`, `S\shots_tintpng\*.png`.

Probe (the cache without the game, `S\probe_*.txt`): stg0100 23/23 blocks, 41,602 triangles, 19 collision blocks
9,856 triangles; stg0201 21/21; stg0403 (the largest, 139 BDT records) 79/79 blocks, 80,131 triangles, 39 collision
blocks; stg0604 24/24, 17,403 collision triangles. 0 failures, every renderer handle given back at release
(`meshes live 0, textures live 0`). Ground queries under BDT region centres hit 22/28 (stg0100), 36/36, 138/139,
36/37 (the misses are regions over voids). Budget 1 MiB on stg0100: 7 evictions, geometry 1.0/1.

### 4.4 Far World ON: what the picture shows (Westopolis)

- **Alignment** (`SHADOW_FAR_WORLD_TINT=1 SHADOW_FAR_WORLD_ALL=1`, `S\shots_allpng\*.png`): the cache's blocks drawn
  over the guest's own lie exactly on them (the street, the buildings, the textures, red-tinted, no offset).
- **In view** (`SHADOW_FAR_WORLD_XRAY=1`, `S\shots_xraypng\*.png`, counts `S\xray_counts.txt`): the cache's far blocks
  cover up to 79 % of the screen when the depth test is ignored (f-4000: 725,950 pixels; f-11500: 669,362; f-7900:
  594,232) - the whole city beyond the street walls is drawn every frame.
- **Normal ON** (`S\gate\on\shots\png`, `S\shots_onpng`, `S\shots_tintpng`; against `S\gate\off\shots\png`,
  `S\shots_offpng`, diffs `S\diff_gate`, `S\diff_dense`): on this tape the far blocks are almost entirely behind the
  guest's own near geometry. 8 of the 10 gate frames are pixel-identical to OFF; f-4000 and f-5500 differ in 167 and
  220 pixels (far geometry over the top-left edge and between buildings). Across the 46-frame series the tint run shows
  no other cache pixel. The Westopolis route runs through walled streets and shafts: the guest's BDT masks already
  load what is visible there within 30,000 units. Open-view stages (Glyphic Canyon, GUN Fortress, Final Haunt's
  corridors under W-C's haze) are where the cache's blocks become the horizon; no tape of an open-view stage was
  available to this package (open item 6.1).

### 4.5 Speed

ABBA, Westopolis, 5 rounds each, exclusive reservation (`S\ab_off`, `S\ab_on`; `ab_summary.py`):

| Comparison | game-thread CPU median [min..max] | cycles median | Verdict |
|---|---|---|---|
| OFF: base 6c4be6f0 vs 13e9a3e | 19.641 [19.484..19.766] s vs 19.719 [19.641..19.734] s (+0.40 %, lower in 1/5) | 58.738 vs 58.811 G (+0.12 %, lower in 3/5) | inside the run-to-run spread: no measurable change |
| ON vs OFF (same exe) | 19.844 vs 20.094 s (+1.26 %) | 59.091 vs 60.199 G (+1.88 %) | ON costs about 1.9 % game-thread cycles (outside the spread) |

The OFF code added: one null-pointer test per task execute and continuation in the scheduler, one in `submit_frame`.
The ON cost is the per-layer hook (camera bracket, view tests over 23 blocks, 340 draws a frame) and the per-frame
guest reads; loading itself runs on the workers (15.5 ms of worker time for the stage). Audio timings are unchanged in
both comparisons. The final commit's OFF path is the same source as 13e9a3e's (the later commits touched only ON
paths: HUD text, diagnostics, the recipe source).

### 4.6 The edge (coordinator directive 2026-11-29, "eliminate cut off edge")

How this cache meets W-E (the guest's own resident content drawn to the horizon) and W-C (horizon, haze):

- **Which blocks:** the cache draws every block the guest does not draw itself this frame - not (slot state 5 AND
  current mask), read at the first layer of every pass, so per viewport - including the blocks the guest holds in its
  previous mask buffer (resident, not drawn). W-E extends exactly the blocks the guest draws. So every block is drawn by
  one of the two, never both (no double draw, no gap), in every viewport.
- **Distance:** the cache never culls by distance; only the side planes and the near plane, and a half-pixel size. The
  horizon W-C derives (the farthest corner of the stage's BDT extent) contains every block by construction, so the
  cache's blocks reach the horizon wherever the projection does (W-C's infinite reverse-Z). On this branch, without
  W-C, the projection still clips at the guest far (30,000 in Westopolis). When merged, `sphere_in_view` can be replaced
  by `far_world::classify_sphere(view, ...)` from W-C's `far_render.h` with no change of result (its horizon test
  never rejects a block of the stage).
- **Haze:** the cache's recipe is `layer_recipe()` once the frame has one (the far proxies' recipe, which W-C's
  `far_fog` finishes): its blocks get the same haze colour, planes and 0.35 cap as everything else, only where the
  layer fogs (flag 0x04 and the land fog byte).
- **Skylines:** `_N_` / `_D_` layers and backdrop-only blocks only while the guest's current mask holds the block (2.5);
  these are the designers' per-region backdrops. Whether the guest's current backdrop should be hidden when the real
  far city is drawn is a look decision (open item 6.2).

### 4.7 Final executable

The OFF path of the final commit is the same source as 13e9a3e's. Its first OFF gate run differed from the references
in one screenshot pixel by one level; the repeated run passed 12 of 12 with the reference screenshot hash. The release
validation records the same one-pixel, one-level flake on an unchanged executable (docs/RELEASE_VALIDATION.md, "One
screenshot hash differed once"). The final ON gate (`S\gate\final_on\result.json`) gives the same result as 4.2: 11 of
12, only the screenshot hash differs (83d3615b893d, the same as the 13e9a3e ON run).

### 4.8 Merged with W-B and W-C (`rewrite/far-world` a61a790, merge commit 3c46a28)

Before merging, the branch's line endings were restored to the repository's (LF; `gameplay_scheduler.cpp` CRLF as
it was): the earlier commits had rewritten whole files with CRLF (commit "restore the repository's line endings").

Conflicts (5 files; CMakeLists.txt merged cleanly once the endings matched) and their resolution:
- `shadow_main.cpp`: ONE `far_world` option member and ONE `--far-world` parse (the integration's) and ONE help entry
  drive all three parts: `gekko::far_world::g_enabled` (W-B, set before System::start), `LiftedRender::set_far_world`
  (W-C: reverse-Z, horizon, haze, E5 / E6 errata) and `LiftedRender::set_far_world_cache` (this cache; renamed from
  W-A's `set_far_world` so the two are distinct). `--far-world-budget-mb` / `--far-world-workers` kept.
- `lifted_render.h/.cpp`, `rw_driver.h`, `frames.cpp`: both sides kept. `RwDriver::set_far_world_cache` likewise.
  The far_world names are qualified `::far_world::` where `gekko::far_world` (W-B's switch header) is visible -
  including two W-C calls in `lifted_render.cpp` that did not compile in that translation unit after the merge.
- The cache's view test is W-C's `far_world::classify_sphere` on the bracket's published host view (frustum, horizon,
  one-pixel diameter); without a view of this frame the cache's own test remains.
- Cached blocks take W-C's infinite reverse-Z (the pass camera) and its haze through `layer_recipe()` (4.6).
- New diagnostic `SHADOW_FAR_WORLD_CACHE=0`: Far World without the cache (A/B of the cache alone).

Results on the merged executable (`S\exeMerge.exe`, md5 fb9c6d5e):

| Check | Result | Where |
|---|---|---|
| Gate, Far World OFF | **PASS, 12 of 12** | `S\gate\merge_off\result.json` |
| Westopolis ON state | 81e84c534c31 with the cache and without it (`SHADOW_FAR_WORLD_CACHE=0`) = W-B's separate ON runs (WB_NOTES "determinism") | `S\merge_on\runs.log` |
| GUN Fortress (pause-restart tape, start area) ON state | 527c3d09ed8f with and without the cache (OFF 926bc8af0649) | same |
| W-B rule check, Westopolis OFF vs ON traces | PASS: R1 0 of 30 gated events before orig_seen, R2 204 / 204 and 98 / 98, R3 0; runtime "gated events before orig_seen 0" - the same figures as W-B's own runs | `S\merge_on\rule.json` |
| Cache telemetry ON | Westopolis 23/23 blocks, 7.45 MiB peak, 0 failures; GUN Fortress 30/30 blocks, 6.14 MiB peak, 9,232 collision triangles, 0 failures | `S\merge_on\west-on\stdout.log`, `gf-on\stdout.log` |
| Screenshots | `S\merge_on\{west-on, west-on-nocache, gf-on, gf-on-nocache, gf-off, gf-on-xray}\png`; HUD line in `west-on`, `gf-on` | |

The cache changes no state with the merged Far World either. In the pictures, with W-C's haze, the cache's
contribution is again only the HUD line at the sampled frames: the GUN Fortress tape's start area is the hangar
(x-ray: one cached block layer drawn, hidden), Westopolis as in 4.4. Speed of the merged build was not measured.

**W-B's ground rule and `active_collision()`:** not wired. W-B spawns a far enemy only where the game's own block is
resident because the enemy's movement and fall use the GAME's collision queries, which (by decision 4) see only the
game's block set. Pointing `grounded()` at the cache's collision would let enemies spawn where the game has no ground
and they would fall - the failure W-B's rule fixed. Using the cache's collision needs the far enemies' own collision
queries routed to `active_collision()` (a W-B change in the entity code), not a change of the spawn test; left open.

## 5. Where the architecture was changed, and why

- **"Read through the native ONE layer (GEKKO_NATIVE_ONE)"**: that layer is the native owners of the guest's ONE
  functions; it works on guest archive objects in the guest heap. The cache reads through the mounted asset system
  and parses with `runtime/lift/assets` instead (2.3), so nothing of the guest is allocated or run.
- **"Never evict a block inside the guest's current mask"**: kept, and extended to both of the guest's mask buffers
  (the previous one is what the guest keeps resident without drawing; the cache draws it). Stage-wide blocks
  (90 % of the stage on both ground axes) are protected as the "always-resident set".
- **Collision**: never evicted and published once per stage at a guest-visible point (2.7), so far-entity queries are
  deterministic; ARCHITECTURE 2.6's eviction applies to geometry only.
- **The skyline rule** (`_N_` / `_D_`, backdrop-only blocks drawn only while current) is from distance-streaming-re
  04 12(d)4; ARCHITECTURE 2.1 does not mention it.
- **LOD data and the offline LOD tool** (the W-A row of ARCHITECTURE section 4) are not done in this package: a whole
  stage's landscape is at most 80,131 triangles (stg0403) and costs 1.9 % game-thread cycles to draw in Westopolis,
  so LOD is not what limits the far view; it remains open (6.3).

## 6. Open items

1. **An open-view tape.** The Westopolis tape's views are enclosed: the cache's blocks are drawn (x-ray) but almost
   entirely occluded (4.4). A recorded route through Glyphic Canyon or GUN Fortress would show the far landscape in
   ordinary screenshots; with W-C's horizon and haze merged, those are the stages to check.
2. **The guest's current skyline backdrop** (`_D_`/`_N_`, blocks 19 / 20 / 23 in Westopolis) stays drawn by the
   guest; where the real far city stands behind it, the backdrop can hide it. Suppressing a guest layer is a renderer
   decision for W-D / W-E (presentation only, no guest state), not done here.
3. **LOD** (ARCHITECTURE 2.4 / W-A row): not built (5).
4. **Material effects on cached sectors**: environment maps (MatFX) and texture-change flip-books (ADB, E3's land
   clock) are not applied to the cache's draws; the guest's own blocks keep them. Lights: world sectors are unlit
   (prelit), as the guest draws them.
5. **`_TEXnn` texture sets** (only stg9900, the test stage) resolve against texCM (2.3).
6. **Settings**: CLI only (`--far-world`, `--far-world-budget-mb`, `--far-world-workers`); no display.cfg key or
   launcher control (W-D's integration). Merging with W-B / W-C: both also add a `--far-world` flag; one flag should
   drive `LiftedRender::set_far_world` here and W-C's `far_world::set_enabled`.
7. **Legacy scheduler** (`--legacy-scheduler`): the guest traversal runs instead of the native one, so the layer hook
   never fires; the cache loads but draws nothing there.
8. **2P**: two viewports are handled (per-pass guest reads and cameras), but no 2P tape was run.
