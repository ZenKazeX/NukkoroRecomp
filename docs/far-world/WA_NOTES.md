# Far World W-A: the native world cache (as built)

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

## 4. Results

(filled in below as measured)
