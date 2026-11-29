# Far World W-E: no cut-off edge for the content the game has resident (as built, 2026-11-29)

Branch `rewrite/far-world-edge`, worktree `H:\NukkoroGit-far-edge` (the integration of W-B and W-C on ARCHITECTURE.md).
User directive (2026-11-29): "Rewrite the system to eliminate cut off edge." Scope: what the game has resident (its
loaded landscape blocks in the BDT mask, its live objects, W-B's far entities) is drawn to the host horizon instead of
being cut at the guest camera's far plane, with Far World ON. Evidence: `distance-streaming-re` areas 04 (sections 4.1,
4.5, 4.6, 12) and 02 (5.7, REWRITE SPEC), the disassembly cited below, and the runs under "Results". Scratch:
`H:\ShadowTheHedgehogDiskGC_Extract\far-world-scratch\edge`.

Commits: `9c6d039` (merge fix: the merged tree did not compile), `02b981e` (W-E), this file. Executable measured:
`.build\exeE6` (md5 44f947e1, built from 02b981e); baseline "M" = `.build\exeM` (md5 0f7753ac, 9c6d039: the merge
without W-E).

## 1. The merge fix (9c6d039)

The merged tree failed to compile: W-B's `gekko::far_world` namespace (`far_world/far_world.h`) hides W-C's top-level
`far_world` inside `namespace gekko` (`FogErratum`, `set_enabled`, `set_output_pixels` "not a member"). The driver
(`frames.cpp`, `render_states.cpp`, `rw_driver.h`) and `lifted_render.cpp` now name `::far_world` explicitly. No
behaviour change (the gate below runs on top of it). Nothing else was broken: the build was clean after it.

## 2. What the approach in the brief had to change, and why

The brief proposed giving render-path frustum tests a far plane at the horizon. Read against the code, every such test
drives GUEST code or guest memory, so changing its verdict changes guest state - which the ON state-identity rule
(and area 04 REWRITE SPEC (a) 2-4) forbids:

| test | what a "visible" verdict does in the guest | why the verdict must stay the original's |
|---|---|---|
| world-sector walk 0x804626A8 (plane 0 = far; planes written by the native frustum build 0x80485318) | appends the sector to the camera's sector array, which grows by 50 entries via RwMalloc / RwRealloc (0x80462850) | more listed sectors = different heap allocations = different heap layout (04 12(a)2); the state digest hashes all guest memory |
| sector-loop sphere test (0x80486718 from 0x80460450) | runs the atomic's render callback `atomic+0x48` - guest code: the game's wrappers write the light manager's group (0x80048308), material colours / alpha / UV state (0x800387A8, 0x80038648, 0x800384AC, 0x80164798), geometry flags; the pipeline consumes lock / interpolator flags and stamps RwGlobals' light frame | all guest memory |
| 11 self-cull functor draws (02 5.7) | run the class's draw body (frame transforms, RpAtomicRender) | guest memory |
| ElecCoreWall 0x80264C64 | changes object state +0x30 / +0x5C | gameplay (04 finding 5) |

So the correct design is area 04's REWRITE SPEC (d) 2, the "host band": every guest verdict stays exactly what it was;
the HOST draws, read-only, what those verdicts drop and the host view holds. The guest's frustum, sector arrays,
stamps (+0x60), sphere cache, render callbacks and camera +0x80 / +0x84 / +0x88 are never touched.

## 3. Design as built

Files: `runtime/include/far_world/far_edge.h`, `runtime/src/far_world/far_edge.cpp` (caller census and the seam,
`shadow_runtime_common`), `runtime/scaffold/rw_driver/far_edge.cpp` (the host draws), small hooks in
`runtime/src/gekko/system.cpp` (native frustum test), `runtime/scaffold/rw_driver/{frames.cpp, pipelines.cpp,
rw_driver.h}`, `runtime/src/gekko/lifted_render.cpp` (report line), `CMakeLists.txt` (two sources). No new guest hook:
the liveness roots are unchanged (every new guest literal is `// liveness-roots: value-only`; the build's roots check
passed).

### 3.1 Callers classified (render vs gameplay) - `far_world::classify_frustum_caller`

Every caller of RwCameraFrustumTestSphere 0x80486718 (04 4.6, census of all `bl 0x80486718` sites), by return address:

| return | caller | class | evidence | W-E does |
|---|---|---|---|---|
| 0x80460454 | RW sector loop 0x804603E0 (atomics of every world pass) | render path | 04 4.5: a pass only calls `atomic+0x48`; the atomic is in r31 and the tested sphere is its +0x2C (0x80457720 returns `atomic+0x2C`, 0x804579CC) | draws the rejected atomic host-side when the host view holds it (3.3) |
| 0x80109E48, 0x8010C668, 0x80112D14, 0x8011A2E4, 0x80130C60 / 0x80130CDC, 0x801439F8, 0x8014C208, 0x80230A78, 0x80238EA8, 0x802662F0, 0x80358AD0 | HINTRING, ITEM_BOX panel, RING, ScatteringRing, CIRCUS_POLE (2 spheres), MORPHDOOR, NOBI_KUSA, ELEC_KYUU, VacuumRing, ELEC_FAN, EGG_LASTMECH fever ring | render path (02 5.7, REWRITE SPEC (b): "frustum culling of objects that have no state side effects (all except ELEC_COREWALL)") | 02 5.7 | counted only: on all three tapes not one of them was rejected while inside the host view (table 5.3), so no host stand-in was built |
| 0x80264CF8 | ElecCoreWall 0x80264C64 | gameplay | 04 4.6 / finding 5: state +0x30 / +0x5C changes inside the visible branch | nothing: guest far, guest aspect (unchanged native test) |
| any other | - | treated as gameplay | - | nothing (counted; 0 on all tapes) |

Other readers of the guest far / near planes (04 4.7) keep the guest values: TFogSet's ease and the event save /
restore (guest state), game camera code reading the near plane (0x801C2578, 0x801C4AF8), the 3D HUD markers'
[near, far] window and EffectShimmer's depth cull (presentation, left as they are - open item 7.4).

### 3.2 Sectors the guest walk dropped (landscape)

- `far_edge_begin` (driver `camera_begin`, after W-C's `far_world_view`): an in-stage bracket opened from the land layer
  draw 0x800471BC (found on the guest call chain as `layer_of_caller` does) notes its current world (RwGlobals +4). The
  guest's camera sync has already run its sector walk at this point (0x804863A4: frame sync -> 0x80461BF4 ->
  0x804626A8, then device begin).
- `far_edge_flush`, at the pass's first lowered draw (`pipeline_sector` / `pipeline_atomic`) or, if it draws nothing,
  at `camera_end`: the host walks that world's BSP (root world +0x1C; plane sectors +0 axis, +8 / +0xC children, +0x10 /
  +0x14 the guest's split rule; leaves +0x48 / +0x54 box) against W-C's `HostView` of this bracket (same displayed
  window, near plane), keeps the leaves `classify_box` holds, removes the ones the guest listed (camera +
  [0x805F25B0]: +0 array, +8 count) and draws the rest like `pipeline_sector` (sector mesh, the world's flags, MatFX by
  the sector's pipeline: sector +0x7C, world +0x6C, else the default [RwGlobals + [0x805F2738] + 0x40]) with the pass's
  own recipe - before the guest's own draws, so the farther content comes first in translucent layers. Without its
  writes: no white-raster bind, no alpha-test mode written. Then the atomics tied to those leaves that no listed sector
  carries (atomics also tied to a listed sector are the guest's to test), with a host-computed world sphere.
- The horizon: drawing is NOT cut at W-C's horizon (the BDT boxes' extent, `horizon_of`): BDT boxes are the designers'
  mask triggers, not geometry bounds, so skylines and models reach past them (Westopolis: 1,339 atomic draws past the
  horizon, table 5.3). Resident content is bounded by residency; the horizon bounds the haze. Counted.

### 3.3 Atomics the guest sphere test rejected (objects, W-B's far entities)

`System::native_frustum_test` (already the native implementation of 0x80486718 under native visibility, the default)
keeps its verdict and, with Far World on, forwards every `Outside` to `far_world::edge_rejected` with the caller's
return address, r31 (the atomic, when the sphere pointer is `r31 + 0x2C`) and the sphere. The driver
(`far_edge_rejected`) draws a SectorAtomics rejection when the bracket's host view holds it (`classify_sphere`, no
horizon cut), once per pass. `far_edge_atomic` draws as `pipeline_atomic` does through AtomicDefaultRenderCallBack
0x80456F04 (skinned palettes, MatFX, lights), without its writes (lock / interpolator flags, light-frame stamp; mesh as
the game last instanced it). The render callback decides what the host may stand in for:

| `atomic+0x48` | host |
|---|---|
| 0x80456F04 default | drawn |
| 0x801645D0 model holder (props, W-B far entities) | drawn: the light group from the low byte of atomic + plugin([0x805E47F8]) + 0xC (0..16, via `layer_lights`), and the holder (+8) flags (+4): fading (bit 2) with bit 0 = material colour from holder +9/+0xA/+0xB/+8 (0x801647AC), with bit 1 = alpha from holder +0xC and modulated (0x80164798), with neither = not modulated; bit 0 alone = colour. Read from the disassembly 0x801645D0..0x80164794 |
| 0x80038304 / 0x800383DC / 0x8003851C parameter block (atomic + plugin + 0x18) | no block: drawn (they only call the wrapped callback). With a block: light group +0x24; per material (0x800387A8) channels >= 0 at +0..+0xC replace the colour (x255, truncated), then R/G/B x (+0x18/+0x1C/+0x20) + 0.5 and A x (+0x10 + 4 x the selected viewport word [0x805F1218]) + 0.5, truncated; A and C also scale the env-map coefficient by A'/255 (0x80038648). A and B also set UV-animated materials to the block's time (0x800384AC): those atomics are held (left where the game's far plane leaves them) |
| anything else, or a wrapper whose wrapped callback (plugin + 0x1C) is not the default | held (counted) |

### 3.4 Depth and haze of these draws (W-C)

The host draws go through the same pass and recipe as the guest's draws of that layer: W-C's infinite reverse-Z
projection (`packet.far_world`), and `recipe()` / `layer_recipe()` end in `far_fog`, so the haze is the stage's E5
colour from `share x H` to the horizon `H`, capped at 35 %, and only where the guest fogs (FOGENABLE / +0x1809 / layer
flags). Content past the horizon gets the full 35 % (no step, no black fog). Nothing in the renderer clips at the guest
far plane any more (checked: `renderer.cpp` 1793 / 1980 make the far plane infinite for every perspective pass and the
view's depth). So the haze is consistent from the near plane to the horizon and beyond.

### 3.5 Switches

On with `--far-world` (`RwDriver::set_far_world` -> `set_far_edge`). `SHADOW_FAR_EDGE=0` turns W-E off inside an ON
run. Measuring: `SHADOW_FAR_EDGE_TRACE=1` (render-callback census in the report), `SHADOW_FAR_EDGE_TINT=1` (host draws
flat), `=2` (also without depth test: "x-ray", shows where the host draws land). The exit report (`[far-edge]` lines,
stdout) gives the counters below. With Far World off: no sink is set, the only added work is a flag test in
`camera_begin` / `camera_end` / `pipeline_sector` / `pipeline_atomic` and one in the native frustum test's Outside
branch.

## 4. The boundary with W-A (`rewrite/far-world-cache`)

| content | drawn by |
|---|---|
| a block slot with state 5 AND in the CURRENT mask (0x800471BC's own rule, 04 4.1): the sectors the guest walk lists | the game |
| the same worlds' sectors the guest walk drops (beyond its far plane) and their atomics | **W-E** (`far_edge_flush`) |
| atomics in the layer object worlds (models, props, enemies, W-B's far entities) the guest sphere test rejects | **W-E** (`far_edge_rejected`), except the held callbacks (3.3) |
| every block that is NOT (state 5 and in the current mask): not loaded, loading, or resident in the other mask buffer | **W-A** (native world cache, its WA_NOTES "the guest does not draw itself") |

The two rules are complements of the same predicate, so nothing is drawn twice and nothing falls between them: once
both are merged a block is either the game's world (W-E extends it past the far plane) or W-A's (drawn without a far
cut; W-A tests only the side and near planes). W-A's skyline rule (`_N_` / `_D_` only in the current mask) is
consistent with this: those layers are drawn by the game, so W-E extends them too. Coordination is only through
`far_world::HostView` / `classify_*` (W-C) and the slot / mask predicate; W-E does not touch W-A's files.

## 5. Results

### 5.1 Gate with Far World OFF

`wt-fix-shoes\tools\native\gate.ps1 -Exe .build\exeE6\ShadowTheHedgehog.exe -Env SHADOW_RETAIL_SHOE_JETS=1`:
**PASS, 12 of 12** (Westopolis state `6d9d956eec70`, audio `c64ee7883f980f73`, behaviour `1c58e3df08dd` +
behaviour_diff --exact PASS, 10 screenshots `5ff173d70e8e`; Final Haunt state `46e94ea3142c`, audio
`fa2abc800651039e`) - the same values W-B recorded. Log `far-world-scratch\edge\gate_off_E6.log`, result
`far-world-scratch\edge\gate\off-E6\result.json`.

### 5.2 Far World ON: state identity (render-only)

Same tapes, same configuration (`--far-world`, `SHADOW_RETAIL_SHOE_JETS=1`, headless 1280x720), M (without W-E) vs E
(with it), state.json = full guest-memory digest (`state_report_json`, renderer handle words cleared):

| tape | M --far-world | E --far-world |
|---|---|---|
| GUN Fortress stg0600 (pause-restart tape) | 527c3d09ed8f | 527c3d09ed8f |
| Final Haunt stg0604 | 7ff58c2bb33f | 7ff58c2bb33f |
| Westopolis stg0100 (host-a) | 08a90f563c19 | 08a90f563c19 |

Identical in every run made (shots runs, dense runs, tint / x-ray runs, `far-world-scratch\edge\shots\runs.log`) and in
the 8 timing runs per tape (run_tape states: Westopolis ON `81e84c534c31` M = E, Final Haunt ON `7ff58c2bb33f`).

### 5.3 What the host drew (exit report, E with SHADOW_FAR_EDGE_TRACE=1)

| | GUN Fortress | Final Haunt | Westopolis |
|---|---|---|---|
| land-layer world passes | 62,899 | 67,423 | 136,682 |
| BSP leaves in the host view / listed by the game | 186,467 / 172,989 | 116,469 / 101,151 | 250,236 / 237,472 |
| extra sectors drawn by the host (meshes) | 12,348 (123,816) | 4,712 (81,360) | 4,185 (88,636) |
| extra leaves with no polygons | 1,130 | 10,606 | 8,579 |
| sector-loop rejections / in the host view | 1,037,264 / 232,796 | 1,618,090 / 650,675 | 2,489,660 / 1,339 |
| atomics drawn by the host | 230,822 | 650,675 | 1,339 (all past the horizon) |
| held by their render callback | 1,974 (0x80038304 with UV animation) | 0 | 0 |
| callbacks seen | 0x801645D0 146,380; 0x8003851C 45,032; 0x800383DC 39,410; 0x80038304 1,974 | 0x801645D0 650,665; 0x8003851C 10 | 0x801645D0 1,339 |
| self-cull draws rejected / in the host view | 17,952 / 0 | 21,491 / 0 | 81,604 / 0 |
| ElecCoreWall rejections | 0 | 0 | 0 |

### 5.4 Screenshots before / after

`far-world-scratch\edge\shots\<run>\png\f-<frame>.png`; "before" = M --far-world (`gf-M-on`, `fh-M-on`, `west-M-on`;
W-C's `far-world-scratch\render\shots\*-B-on` are the same frames of the W-C exe), "after" = E (`gf-E-on`, `fh-E-on`,
`west-E-on`), W-C's frames (GF 500/2200/3900/5600, FH 1000/2500/4000/5500, West 1000/4000/7000/10000). Pixel
comparison (`edge\diff.py`, `edge\dirdiff.py`):

- W-C's 12 frames: **0 pixels differ** M vs E.
- Dense sampling (`*_dense`: GF and FH every 80 frames, 80 shots; Westopolis every 230 frames, 57 shots): GF 0 frames
  differ; FH 2 frames (f-3120: 2 px, f-5440: 26 px - `shots\crop-fh-5440.png`, 4x crop, M left / E right: a few
  pixels around an enemy's shield effect change); Westopolis 1 frame (f-4830: 3 px).
- Where the host draws land: `shots\gf-E-on_xray` (SHADOW_FAR_EDGE_TINT=2, no depth test) against `gf-E-on`:
  `shots\xray-gf-2200.png` (left normal, right x-ray; 11,628 px) - the host's sectors are the structures beyond the
  hangar's far wall along the floor line, i.e. correctly placed and hidden by the near geometry in the normal picture.

Finding: on the three recorded routes the guest far plane is essentially never the visible edge - what it cuts lies
behind nearer geometry (GF's start hangar, FH's corridors), and Westopolis' far plane is already past nearly everything.
The band W-E adds is correct and drawn (5.3, x-ray) but changes at most 26 pixels of a sampled frame. A hard edge where
"the world stops" on these routes is therefore the residency edge - blocks outside the game's mask - which is W-A's
(section 4). No screenshot of a visible far-plane edge removed by W-E could be produced from these tapes; none is
claimed.

### 5.5 Speed (game-thread cycles, headless, `run_tape.ps1 -Exclusive`, 2 rounds x 2 runs, SHADOW_RETAIL_SHOE_JETS=1)

Script `edge\speed.ps1`, log `edge\speed\speed.log`.

| | M (G cycles) | E (G cycles) | E vs M |
|---|---|---|---|
| Westopolis OFF | 59.01, 58.79, 60.04, 59.88 (mean 59.43) | 58.90, 58.90, 59.23, 58.97 (59.00) | -0.7 % (inside M's own 2 % spread): not slower |
| Final Haunt OFF | 22.81, 22.94, 22.77, 23.14 (22.92) | 22.99, 23.06, 23.17, 22.68 (22.98) | +0.3 % (inside the spread 22.68..23.17): not slower |
| Westopolis ON | 121.50, 121.54, 129.63, 130.59 (125.82) | 122.23, 122.76, 129.42, 148.84 | round 1 +0.8 %, round 2 first runs -0.2 %; one E run 148.84 is an outlier (the round drifted +7 % for M too) |
| Final Haunt ON | 50.74, 50.96, 50.60, 50.43 (50.68) | 51.07, 51.50, 51.39, 51.53 (51.37) | +1.4 % (650,675 host atomic draws + the BSP walks) |

GPU cost not measured (headless).

## 6. Rule check

- Never wrote guest camera +0x80 / +0x84 / +0x88, planes, sector arrays, stamps, sphere caches, materials, light
  groups or flags (read-only paths; ON digest identical, 5.2).
- Far World OFF: gate 12/12, OFF not slower (5.1, 5.5).
- No test expectation, gate reference or tape changed.

## 7. Open items

1. **Held atomics**: 0x80038304 with UV-animated materials (GF: 1,974 tests) - needs the per-instance UV animation time
   (0x800384AC -> 0x8045593C / 0x8045567C) evaluated host-side.
2. **Self-cull draws** (rings, item boxes, ...) have no host stand-in; on the tapes none was rejected inside the host
   view (INFERRED reason: their objects' spawn ranges lie inside the far plane). If a stage shows one, a per-class stand-in is needed.
3. **Visible-edge evidence**: the recorded routes do not show a far-plane edge (5.4). A route that looks down a long
   outdoor line (GUN Fortress outside the hangar, Westopolis' boulevards near the mask boundary) recorded with Far World
   on would show both W-E's band and W-A's blocks; with both merged the edge check should be re-run there.
4. EffectShimmer's depth cull and the 3D HUD markers keep the guest [near, far] window (presentation, 04 12(b)).
5. Mesh locks: an atomic the game never draws keeps an unconsumed lock; the host draws the mesh as last instanced
   (no rebuild per frame).
6. The Vulkan backend ignores W-C's infinite projection (W-C open item); W-E's draws there would be clipped at the
   guest far plane.
7. A guest frustum test the native visibility path defers (unconfigured first frames) is not forwarded
   (`deferred_*` in the native-visibility stats); with `--legacy` visibility W-E's atomic band is inactive.
