# landdisp: land display, culling and the camera clip planes, native (distance + streaming rewrite)

Piece `landdisp` of the native rewrite of the distance and streaming systems (brief:
`H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\REWRITE_BRIEF.md`). Branch `rewrite/ds-landdisp`, base
`rewrite/far-world` 7fe994a. RE record: `distance-streaming-re\04-land-display-culling-camera\README.md` (sections 4-12),
`r2-04-frame-order-io\README.md` 3a-3c. Every address below was re-read in `main.dol` (GUPP8P) for this rewrite; the
disassembly is quoted by address in the code comments.

## 1. What is native

`runtime/include/landdisp/` (header-only, namespace `landdisp`). Every function works on GUEST memory (the game's
big-endian structures at their guest addresses) through a port (`guest_port.h`), because the memory these functions
write is gameplay-visible: the sector arrays live in the shared heap, the render stamps and the world-sphere cache are
read by collision, the camera's clip planes are read back by TFogSet and events (04 REWRITE SPEC (a)). The two layers
the brief asks for:

**Original rules, bit-exact** (each PROVEN, section 2):

| file | functions | originals |
|---|---|---|
| `culling.h` | `frustum_test_sphere`, `world_sync_camera` (the BSP sector walk with its heap growth), `atomic_world_sphere` (the sphere cache), `sector_render_atomics` (stamps), `sector_render`, `for_all_sectors_in_frustum(_guest)`, `world_render`, `world_add_camera`, `world_remove_camera`, the world plugin's camera hooks `world_camera_begin` / `_end` / `_sync`, the clip-plane writers `camera_set_far` / `camera_set_near` / `camera_set_view_window` (with `camera_update_z`), and the RW leaves they need on guest memory: `frame_get_ltm`, `frame_update_objects`, `rw_sqrt` | 0x80486718, 0x804626A8, 0x80457720, 0x804603E0, 0x80460318, 0x80463538, 0x80460FAC, 0x80463180, 0x804631D4, 0x80461B6C, 0x80461BB8, 0x80461BF4, 0x8048665C, 0x804865A0, 0x804869A0; 0x804882E8, 0x8048827C, 0x80483390 |
| `land_display.h` | `land_disp_exec`, `land_draw_layer`, `layer_states` (driven by `recipe_for(flags)`, the recipe as data), `layer_world_pass`, `camera_render_exec` / `_states` / `_close_exec`; the layer table (`kLayers`), flags, render levels and the frame order (`FrameStep`, `frame_step_of_layer`) as data | 0x8004620C, 0x800471BC, 0x80046D80, 0x801D04D4, 0x801D0554, 0x801D0418 |
| `land_material.h` | `land_env_map_scale`, `clump_env_map_scale`, `atomic_env_map_scale`, `material_env_map_scale` (`env_map_clamp`), `world_for_all_materials`; the flip-books `texture_change_frame_at` (`flipbook_local_time`, `flipbook_key`), `texture_change_apply`, `texture_change_exec` | 0x80038148, 0x80038184, 0x80039058, 0x800390A0, 0x804616BC, 0x8004F0FC, 0x8004F1C4, 0x8004F3C4 |

**Modernized host side** (`host_band.h`, read-only by construction: it takes `host::ReadOnly<Port>`, which has no write
operation, so a guest write does not compile):

- `render_far(guest far, feature far)`: the host render distance, `max` of the two; it never reaches the guest camera.
- `read_guest_view`: what a host projection needs from the guest camera (near, far, fog plane, window, offset, LTM).
- `guest_frustum` / `host_frustum`: the camera's planes / box / eye as the walk reads them; the host frustum keeps the
  guest's side and near planes (whichever builder made them: RenderWare's, or System::native_frustum_build's displayed
  picture) and moves the far corners along their rays to the render far, the far plane through them, the box over the
  near and moved far corners (rounded outwards).
- `walk`: the sector walk of 0x804626A8 without its writes - same traversal order, same leaf test, no heap, no depth
  limit.
- `band(world, camera, render far)`: what the host draws beyond the guest's culling in one world pass - the sectors the
  host frustum keeps that the guest did not list, and the rpATOMICRENDER atomics tied only to those sectors whose
  host-computed sphere (`world_sphere`: 0x80457720's arithmetic without its cache writes) the host frustum keeps.
- `layer_recipe(layer)`: the layer's render recipe from the live table, so band draws use the pass's own look;
  `frame_step_of_layer` places them in the frame (draw before the guest's draws of that pass).
- `env_map_coefficient`, `flipbook_frame`: the material rules for landscape the host loads itself (0.45 + clamp; the
  flip-book frame from the shared land clock, erratum E3's rule).

With render far <= guest far the band is empty, so a host that always asks for it costs nothing on stages that do not
extend. 2P: one call per world pass, so per viewport (the camera frame is replaced per viewport, r2-04 3c).

## 2. Proofs (`runtime/tests/landdisp_tests.cpp`, CTest `landdisp_tests`, labels `reference;native-contract`)

Two copies of the game in the reference interpreter: side A runs the ORIGINAL instructions, side B the native function
through a port whose guest calls run in side B's interpreter. Every guest function outside the piece is a recorded host
stub that answers deterministically from its arguments and its position in the call sequence (so both sides get the
same answers only while their call sequences agree). After every case: every recorded call in order with its arguments
(and f1 where a float is passed), the results, and every byte of the case's objects, the engine block (RwGlobals:
curCamera, curWorld, renderFrame, the dirty-frame list), the guest heap behind RwMalloc / RwRealloc (with every
allocation's size and hint), the layer table and the globals written (env-map scale, cutscene clock, block manager,
driver byte).

| suite | cases | input domain |
|---|---|---|
| frustum test sphere | 20,000 | random planes and spheres, huge / tiny values, NaN planes, infinite and NaN spheres |
| world sync | 3,000 | random BSPs (depth 2-10, plane types 0/4/8, +-0 split values), all four render orders, cameras with random planes (closest bytes usually the normal's sign), boxes incl. -0 and inverted, plane distances incl. +-NaN / +-inf / +-0 INPUTS; sector arrays absent / empty / partly filled, capacity 0-79, garbage counts; failing malloc / first or second realloc; dirty camera frames |
| atomic world sphere | 5,000 | geometries of 1-3 morph targets (or none), start / end morph -1..3, interpolator flags random, private bits random, LTMs rotated / scaled, type words random, frame roots clean or dirty (sync called) |
| world pass | 1,500 x 1-3 passes | the six-call pass (AddCamera, begin hook, sync hook, RpWorldRender, end hook, RemoveCamera) repeated on the same world and camera, atomics tied to several sectors, render flags off now and then, renderFrame wrapping at 0xFFFF, the sector-geometry callback returning NULL, original begin / end / sync failing; then ForAllSectors with a guest callback and the sector loop alone on every leaf |
| camera setters | 4,000 | projections 1 / 2 / 0 / 3 / -1, near / far zero, negative, huge, z ranges default or random, with and without a frame (dirty or clean root), view windows incl. +0 / -0 |
| layer states | 3,000 | the 15 table flags and random flag words, with and without a world, fog byte and driver byte random |
| layer draw / exec | 3,000 | 32 slots with random states, worlds, COLI worlds and block ids, the draw-COLI byte, no block manager, the mask query answering 0 / 1 / non-zero with a zero low byte, object worlds absent / empty / negative clump counts, live table flags random, layer 0x200 bit |
| camera render | 1,200 | light world present or not, exec / states / close |
| env map | 3,000 | material lists with NULL entries (the iteration stops), negative and zero counts, NULL world / clump / geometry, MatFX effect types, coefficients NaN / negative / > 1 / inf, the scale global random |
| texture change | 4,000 | cutscene clock -1 / negative / positive / huge, own clocks the same, periods 0 / negative / huge / normal, key counts -1 / 0-5, keys unsorted, current frames -1..5, dt normal and extreme |
| camera render (CpuPort) | compile | every function instantiated with the production port |
| host band | 1,500 | half random cameras, half cameras whose planes, corners and box the ORIGINAL frustum build (0x80485318) and RwBBoxCalculate (0x804844EC) made from real view windows (4:3, 16:9, 21:9) and far planes 800-4000; worlds with ties |

Host band checks: (1) the host walk with the guest frustum lists exactly what the original walk listed, in order;
(2) the host world sphere equals the original 0x80457720's result bit for bit; (3) the band at the guest far is empty;
(4) with render far = 4 x guest far: the band holds no listed sector, the farther frustum keeps every listed sector, and
band = farther walk - listed; (5) guest memory (objects and heap) is unchanged by every host function.

**Negative controls** (`landdisp::Mutation`; each must be detected or the test fails): the sphere test rejecting at
`d >= r` and computing its dot product unfused; the walk rejecting on `d > 0.0f` instead of the bits as int32, growing by
49, inverting the render order; the morph radius blend unfused and the radius ignoring the orthonormal type; the sector loop stamping only accepted atomics; the begin hook not incrementing renderFrame; RemoveCamera keeping
the count; the setters' fnmsubs written as `fma(-a, c, b)` (zero sign); the punch recipe setting Z test before Z write;
the layer draw querying the mask with mode 0; the env-map clamp sending NaN to 1; the flip-book time by `fmod`. (A first candidate, `right > max` instead of `>=` in the radius,
was dropped: equal values give the same radius, so it is not a different function. The two sphere-test controls are
found by the cases that put a sphere exactly on a plane's fused distance.)

Floating point: no contraction (`/fp:precise`; `-ffp-contract=off` elsewhere); fmadds / fnmsubs are `std::fmaf`
(`guest_port.h`). NaNs: a NaN the arithmetic GENERATES (0 / 0, inf - inf, inf x 0) is 0x7FC00000 on the Gekko and
0xFFC00000 on x86. Where such a value is STORED or passed on (the setters' zScale / zShift / reciprocal window, the
env-map coefficient) the native code applies the Gekko's rule (`gk_sub` / `gk_add` / `gk_mul` / `gk_div`; fnmsubs leaves
a NaN's sign alone, as PowerPC specifies). The first run found both cases (setters with near / far 0, coefficient 0 x
inf). In the sector walk, which decides on the sign of a distance's bits, a generated NaN needs infinite plane normals or
boxes, which neither frustum builder nor the world reader produce; that stays outside the domain (NaN / inf appear only
as input distances).

Results of the run: section 6.

## 3. What is installed (second round, 2026-11-30)

**Owners** (`runtime/src/landdisp/install.cpp`, installed by `LiftedRender::install_owners` in the lifted build;
**on by default; `SHADOW_NATIVE_LANDDISP=0` turns them off**):

| entry | owner | what runs natively |
|---|---|---|
| 0x8004620C | LandDispManager::Exec, whole layer | the 32 slots and the object world, each world pass: RpWorldAddCamera, the recipe, RpWorldRender with the sector loop, sphere cache and stamps, RpWorldRemoveCamera |
| 0x80046D80 | the recipe for CameraRender_States | the recipe |
| 0x80461BF4 | world camera sync hook | the hook and the BSP sector walk 0x804626A8 with its heap growth |

Guest calls left (each another owner's work): RwCameraBeginUpdate / EndUpdate (RenderWare camera and frame sync, the
driver's camera begin), the original camera sync 0x804862DC (rwcore; its frustum build is System's owner), the
sector geometry callback 0x80460B60 and the atomic render callbacks (the driver's lowered pipelines), RwFrameGetLTM's
hierarchy sync, RwMalloc / RwRealloc, the light manager, area 03's mask query 0x8003AA58 and getters 0x8003A868 /
0x8000DCC0, the device hint. The recipe's render states, alpha compare and Z-compare location go to the same driver
functions the lifted build's lowered sites call (`rw_render_state_set`, `rw_alpha_compare`, `rw_alpha_test_mode`).

**Blocker 1 (frustum ownership) - cleared.** The sector loop asks the installed owner of 0x80486718
(`System::native_frustum_test`) through `Cpu::serve_owner` with r3 = camera, r4 = sphere, lr = 0x80460454 (the loop's
own return, which the owner and W-E classify as SectorAtomics) and r31 = the atomic (W-E's `edge_rejected` argument);
the owner keeps ElecCoreWall's logic aspect and W-E's forwarding. When it declines (native visibility deferred), the
native original test decides. Production `guest_call` also reaches HLE owners: it enters the translated table's entry
thunk, which tests the HLE slots first (`Cpu::hle_clear` / `enter_slow`), so the camera sync's frustum build still
reaches `native_frustum_build`.

**Blocker 2 (land-pass detection) - cleared.** `landdisp::RenderSink`: landdisp announces `land_pass(begin/end,
layer, world)` around every world pass and `land_class(flags)` for every recipe; `RwDriver::set_land_explicit` turns off
the r31 read in `note_land_class`; `layer_of_caller` falls back to the announced pass when the call chain names no
layer (an effect drawn inside a pass keeps its own, innermost layer); W-E's `far_edge_begin` uses the announced pass.
With the owners off, the old detection runs (recipe size there corrected to 0x43C).

**Blocker 4 (W-E band) - done.** `far_edge_flush` takes its extra sectors and their tied atomics from
`host::band(world, camera, 1e7)` (the guest's own planes, the displayed frustum under native visibility, pushed to the
worlds' +-1e7 box; read-only; proven equal to the guest walk at the guest far). Draws, recipe and haze unchanged.
Not re-measured with Far World on (no ON screenshots or state-identity run was made in this round).

**Blocker 3 (gate) - cleared (third round, 2026-11-30).** The first installed image (L1) failed only the two state
digests: 161 bytes of DEAD stack below r1 (0x8060C238..0x8060C462, mirrored at 0x805B3468..0x805B3692) held other
leftovers than the original's (its WorldSyncCamera / RwFrameGetLTM frames). The owners are now faithful to the guest
stack (`runtime/src/landdisp/owners.cpp`): every frame they replace is written word for word at the original depth -
prologues, saved registers with the original's values, LR slots, back chains, the walk's locals (+8 .. +0x3C) and
traversal stack (+0x40 ..), _rwSqrt's word - including the callees they run natively (AddCamera, the recipe,
RpWorldRender, ForAll, the sector loop and sector draw, the sphere, RwFrameGetLTM), and the game's callees are entered
with `guest_bl` (a marked copy of rewrite/ds-fog eedd119: r1 unchanged, the original LR, the non-volatile registers
holding the original's values). The frames are listed at the top of owners.cpp. Proof: three owner suites in
`landdisp_tests` (sync + walk 1,500 cases, recipe 2,000, exec 1,500) compare the 0x3000 bytes below the caller's r1
(pre-filled with the same random bytes), r1, LR, r13..r31 and all memory with the originals: PASS. Known approximation
outside the proven domain: the walk's allocation-FAILURE path calls the variadic _rwerror with cr1eq cleared, as the
original, but with the FPRs as they are (the original's f1..f8 are spilled by that callee); a failed RwRealloc / RwMalloc
never happens on the tapes.

Result, image L3 (owners ON by default; `SHADOW_NATIVE_LANDDISP=0` turns them off): gate **PASS 12/12** - Westopolis
state 6d9d956eec70, audio c64ee7883f980f73, behaviour 1c58e3df08dd + `behaviour_diff --exact` PASS, 10 shots
5ff173d70e8e; Final Haunt state 46e94ea3142c, audio fa2abc800651039e (owner hits in the run: exec 283,050, recipe
169,875, sync 375,270).

Timing (owners on vs off, same image, exclusive A/B): section 7.

## 4. Contracts that differ on purpose

- **Sector-walk stack**: the original's traversal stack holds 76 entries with no overflow check (a BSP with more pending
  branches overwrites its saved registers, latent 04 (e)); the native grows. Same results wherever the original is
  defined.
- **Plane-sector types** other than 0 / 4 / 8 index the original's stack copy of the frustum out of bounds; the native
  reads the frustum array at `type / 4` (the stream reader refuses other types). The host walk stops on them.
- **Guest scratch**: the walk's RwError record lives in `port.temp()` (a GuestFrame above the calls' r1), not in the
  original's stack frame; RwErrorSet receives the same words.
- **The f1 a callee returns** (MatFX's env coefficient) is taken as a single value, as the callee's `lfs` gives it.
- **Host band** (all host-side, never guest state): see section 1; the host sphere of an atomic whose frame root still
  awaits its sync uses the stored LTM (the guest would sync first; the host may not write).

Original bugs kept (feature off and on, they are guest behaviour): the `_M_` recipe inheriting Z states, the 76-entry
stack, renderFrame's u16 wrap skipping an atomic untested for exactly 65,536 passes, opaque land using the previous
frame's TFogSet values, 2P running every pass twice with player 0's mask. Erratum E3 (per-block flip-book clocks) stays in
`game_errata` (hook at 0x80038148's entry, before this piece's function would run).

## 5. Far-visibility hooks (04 REWRITE SPEC (d)) and the seams

| hook | interface | status |
|---|---|---|
| (d)1 render far separate from guest far | `host::render_far`, `read_guest_view` | library; W-C's renderer already projects with infinite reverse-Z and never writes camera +0x80/+0x84/+0x88 |
| (d)2 host culling band | `host::band`, `host::walk`, `host::world_sphere`, `host::host_frustum` | library, proven (section 2). W-E's `far_edge_flush` (`scaffold/rw_driver/far_edge.cpp`) does the same job with its own walk against W-C's HostView; switching it to `host::band` is the integration step (not done here: it needs the image build and the gate) |
| (d)3 layer recipe per pass | `recipe_for`, `host::layer_recipe`, `frame_step_of_layer` | library |
| (d)4 backdrop rule for host-loaded blocks | `host::env_map_coefficient`, `host::flipbook_frame`; the backdrop test itself is `far_world/backdrop_class.h` (by geometry, r2-06 1.4: the former `is_skyline_layer`, layers 0 and 1 by slot, was wrong for 29 of 106 worlds and is removed; docs/distance-streaming/backdrop) | library; W-A's world cache applies the shared rule |
| (d)5 2P per viewport | `band` per world pass | by construction |

Seams with other pieces (guest calls today, interfaces named in `guest_layout.h` `fn::`):
- **landstream** (area 03): the block-in-mask query 0x8003AA58 (mode 1 = current mask, low byte tested), the land manager
  getter 0x8003A868, the slot layout (state +0, layer records +4 + 0xC L, COLI +0xB8, block +0xBC, +0x1808 / +0x1809), the
  RG1 member callback 0x80046438 that calls `land_env_map_scale`.
- **fog** (area 05): writes the guest near / far / fog plane through the setters proven here (`camera_set_far` /
  `camera_set_near`) and land +0x1809 (read by `layer_states`).
- **stageload** (area 06): the event far save / restore and the script command call `camera_set_far`.
- **RenderWare** (`rewrite/rw-merged`, not in this base): rwcore's native camera (frustum build, sync, begin / end) and
  the merged branch's `rpworld` world-camera port (`rw/world/worldcamera.h`: WorldCameraSync 0x804626A8, the hooks,
  RpWorldAddCamera / RemoveCamera, ForAllSectorsInFrustum, RpAtomicGetWorldBoundingSphere in `clump.cpp`) are the same
  functions in NATIVE layout (64-bit structures). This piece is their guest-layout counterpart: the same arithmetic
  order (checked against rw-merged's `clump.cpp` sphere code), proven against the same originals. When the game's
  RenderWare objects move to native memory, the rw-merged functions replace these; until then the guest-layout ones are
  what can run on the game's memory. Not duplicated: the frustum build itself (rwcore's).
- **MatFX** (rw-merged `rw-matfx`): 0x804A3334 / 0x804A39F8 / 0x804A38D8 are guest calls.

## 6. Results (2026-11-29, tests tree `.build\tests`, MSVC 19.52, Release, through the machine coordinator)

`landdisp_tests H:/ShadowTheHedgehogDiskGC_Extract/game/sys/main.dol`: **PASS**. All 11 suites without a mismatch (counts
in section 2); host band over the 750 realistic cases: 1,587 listed sectors, 3,009 band sectors, 711 band atomics at
4 x the guest far; the host walk equals the original's list in all 1,500 cases; guest memory unchanged by the host
functions. All 15 negative controls detected (between 58 and 2,923 mismatching cases each).

The first run failed in two suites, both fixed in the native code (not in the expectations): the setters stored x86's
default NaN where the Gekko stores 0x7FC00000 (near = far = 0 etc.), and 0x800390A0 passes a NaN coefficient through
(corrected reading, section 8). Two controls (`d >= r`, unfused dot) were undetected until cases with a sphere exactly
at a plane's fused distance were added; a third (`right > max`) turned out equivalent and was replaced.

Not run: the tape gate and A/B timing (nothing is installed, section 3).

## 7. Timing of the owners (2026-11-30)

Same image, owners off (A, `SHADOW_NATIVE_LANDDISP=0`) vs on (B, `=1`), `wt-fix-shoes\tools\native\ab_tape.ps1`, 4
interleaved rounds per tape under one exclusive reservation, headless; one environment variable per arm (`ab_tape.ps1`
passes two `-Env` pairs to run_tape as one string, `A=1,B=1` becoming A = "1,B=1").

Image L3 (faithful owners; runs in `.build\ab\west3`, `.build\ab\fh3`). The state hashes of both arms are equal:

| tape | game thread CPU, A median | B median | B vs A | game cycles B vs A | verdict |
|---|---|---|---:|---:|---|
| Westopolis | 20.023 s | 19.820 s | -1.01 % (lower in 4/4) | -0.77 % (4/4, outside the spread) | faster |
| Final Haunt | 7.656 s | 7.602 s | -0.71 % (2/4) | -1.17 % (4/4, inside the spread) | not slower |

Earlier image L2 (owners without the stack frames): Westopolis -1.32 % / Final Haunt -0.31 % CPU, inside the spread.

## 8. Corrections to the RE record

- 04 `functions.tsv` / section 3: 0x80046D80 is 0x43C bytes (0x80046D80..0x800471B8), not 0x304 (the recipe's fog
  branch ends at 0x800471A8).
- 04 section 4.5: WorldSyncCamera 0x804626A8 walks the root of the camera EXTENSION's world (ext +0xC), not of its world
  argument, which it only returns (0x80462718: `lwz r3,0xc(r28)`).
- 04 section 4.5: 0x804603E0 returns the sector in every case (also when the geometry callback returned NULL), so
  RpWorldRender's ForAllSectors never stops early.
- 04 section 4.2 table: the punch branch (0x800) sets Z WRITE before Z test (0x80046F84 state 8, then 0x80046F9C state
  6); the others set Z test first. Order of render-state calls is observable by the driver.
- 04 section 4.1: the block-in-mask result is tested by its low byte only (`clrlwi. r0,r3,24` 0x80047250).
- 04 section 4.7: RwCameraSetFar / SetNear use the raw far / near (not reciprocals) only for projection == 2 (parallel);
  every other value, including invalid ones, takes the reciprocal path.
- 04 section 4.5: RwCameraForAllSectorsInFrustum loops while its count is non-zero (a negative count would run ~2^32
  times); the count and the array pointer are read once.
- 04 section 4.9: 0x800390A0's clamp lets a NaN coefficient through unchanged (fcmpo, then bge / ble: an unordered
  compare takes both "keep" branches); "clamp(0.45 x coef, 0, 1)" holds only for numbers. Found by the oracle's first run.
- 04 section 4.9: 0x8004F0FC takes the cutscene clock when it is >= 0.0 (a NaN clock selects the set's own clock).
