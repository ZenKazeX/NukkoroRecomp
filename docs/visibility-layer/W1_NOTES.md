# W1 Stage Scene (r15 Visibility Layer) - notes

Branch `rewrite/vl-scene` from 05f9082, worktree `H:\NukkoroGit-vl-scene`. Plan:
`H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\r15-redesign\PLAN.md` sections 3 (RC4, RC5), 4.1, 4.4, 6a (D3).
Marks: VERIFIED (code read / run, with file or log) or INFERRED.

## 1. Design

### 1.1 Stage Scene (replaces the W-A world cache's streaming; RC4)

`runtime/src/far_world/stage_scene.{h,cpp}` (was `world_cache.*`, renamed with history), `scene_memory.{h,cpp}` (was
`memory_budget.*`: accounting only now).

- **Removed:** the priority (projected size x view / travel direction), the 512 MiB geometry budget, admission
  (`kAdmissionRatio`), eviction (`choose_victims`), the 4-in-flight cap and the per-frame load scheduling.
  `--far-world-budget-mb` is accepted and ignored. There is no eviction within a stage (decision D3).
- **Build at stage load:** when TBlockManage's BDT appears (it is set by SetBDT 0x8003AB90 during the stage's
  loading, before the guest's first area is resident: the stage start 0x801773CC waits for +0x979), the whole build
  is queued at once on the scene's workers (default: half the hardware threads, 2..4, below-normal priority):
  the V10a classifier, the V8 space map, the texture dictionary (texCM: the ADB pattern frames and the DUAL textures
  are in it), every block's 15 layer worlds (with their FW-T1 world-material names and FW-T2 dual passes, V1/V2
  foreign groups, V7 clusters, layer classes) and every block's `_COLI`. Files come through the mounted asset system
  (the same reader as before; nio-backed), never the guest heap.
- **The barrier `complete()`:** the game thread waits for every job, then integrates the results in a fixed order
  (classifier, space map, textures, blocks in ascending id, collision parts in ascending id), so renderer handles and
  pictures do not depend on worker speed. It runs at the first land layer hook of the stage (before anything of the
  stage is drawn by the host), at the guest's stage-ready latch (+0x979, before the stage starts), and in
  `void_zones()` / `spaces()`. So no frame ever draws a partial scene: land pop-in from loading is 0 by construction.
- **Layer worlds never wait for COLI:** the draw takes every built block the guest does not draw itself
  (`!(slot state 5 && current mask)`, 0x800471BC's rule), including current-mask blocks at slot state 4 (layers in,
  COLI loading) - the scene draws them whole until the guest's own draw takes over in the same pass.
- **Lifetime:** kept while the same BDT (name + record count) is seen; a restart / checkpoint continue rebuilds
  TBlockManage with the same BDT inside the 120-frame grace and the scene is kept (counted as `reuses`); a warp keeps
  TBlockManage. Freed when another stage's BDT appears, or after 120 frames without TBlockManage (stage exit to a menu).
  A stage whose BDT appears mid-frame is detected at the first land hook as well as at the frame end.
- **Guest untouched:** TBlockManage, its owner, the slots, collision and the readiness bytes (+0x40 / +0x978 / +0x979)
  are read only (values handed in as `FrameInput`). The scene allocates nothing in the guest and runs no guest code.
- **Collision:** published once at the stage-ready latch as before (no reader since the enemy split; WA_NOTES 2.7).

### 1.2 Visibility Service skeleton and the region query (PLAN 4.4)

`runtime/src/far_world/visibility_service.{h,cpp}` - host-only, API-neutral, no guest memory.
- One region query `region(RegionSubject)` with three subjects: `LandLayer` (V4 backdrop, V3 force-out, V5 co-located,
  V8b other space, V8c passage), `LandSubmesh` (V1/V2 foreign, V6 placeless / light-only), `Point` (the far-class
  entity range R3 today; W2/W3 instances later). V7 is `land_near()` (per layer: which near clusters), V10a is
  `land_void()` (the classifier is the scene's, the weight the fog erratum's, read at each layer draw).
- The eye of a pass (`begin_pass`): the current mask, BlockChange force-outs, BuildMask's point (from the landstream
  owner's taps or the guest words, as before), the scene's blocks and the space map. The eye regions, co-located set,
  space bits and passage set are computed there - the code moved verbatim from `far_world.cpp` (05f9082).
- Behaviour kept: the same decisions in the same order; the diagnostics' "show" mode shows the same rules (V1/V2, V5,
  V6, V8; never V3/V4). Changed only: the telemetry counters for V5/V8 count before the frustum test (they counted
  after), and the force-out counter likewise - pictures do not depend on it.
- The point query follows the owner's force-out tap at once (`set_forced_out`), as `point_land_shown` read the live set.

### 1.3 RC5 for land

- Scene draws: the host view of the viewport (`far_render.h` `classify_sphere`: displayed frustum, the stage horizon,
  1-pixel cull) - never the guest's eased far plane (VERIFIED `far_world.cpp` far_world_draw_layer; unchanged from
  05f9082, the fallback `sphere_in_view` has no far test either).
- Guest-drawn blocks: the guest's own BSP walk keeps its frustum (gameplay readers untouched); W-E `far_edge.cpp`
  draws the sectors and atomics its far plane drops, to the host horizon (unchanged, on with Far World).

### 1.4 Backend neutrality

All draws go through the RW driver's `builder_` into the FramePacket (`render::Material`, `Recipe`, `ExtraPass::Dual`);
meshes and textures through `renderer_.request_mesh / request_texture (Scope::Session)`. Nothing backend-specific was
added. Note for W5 (DX11): the scene uploads a whole stage's meshes and textures in one burst inside `complete()`
(Westopolis ~200 meshes + 93 textures; Mad Matrix the most) - the DX11 renderer's request path must accept that many
requests in one frame (INFERRED it does: requests are queued and uploaded by the renderer).

## 2. Telemetry

- Exit report: `[far-world] stage scene <stg>: built/with archive, failed, layers, triangles, textures, MiB (geometry,
  textures, collision), build ms wall, game-thread wait ms, worker ms` per build (stderr, at `complete()`), and per
  scene record lines + "largest" in the exit report.
- Land pop-in telemetry: "land not ready" = in-view block-frames whose block is not built and not drawn by the guest
  (05f9082 printed the same count as `misses`, e.g. 5 on the Westopolis tape); "layers lost" = layers of a pass never
  drawn for want of a synchronised camera (new counter).

## 3. Tests

`runtime/tests/far_world_scene_tests.cpp` (ctest `far_world_scene_tests`): every stage with a BDT on the disc - whole
build at the latch, no eviction over 600 frames, restart keeps the scene, two builds with 2 / 6 workers give the
renderer identical meshes in identical order, release returns every handle; region query sanity (empty eye: exactly
the region backdrops withheld, passage blocks aside; eye in a block's box: that block whole, the point shown).
`tools/far_world/far_world_probe.cpp`: `far_world_probe <files> all 0 2` - per-stage memory and cold / warm build time.

## 4. Results

Job `r15-redesign\jobs\W1-all.ps1` (exe md5 6b006202fbf2, commit 4d12e2c); summary `jobs\W1-all.summary2.txt`
(the first summary had a `$r` / `$R` name clash). Base = 05f9082 exe fcw3b (md5 03d09b463c46). All VERIFIED from logs.

| Check | Result |
|---|---|
| ctest | 36 / 36 (far_world_scene_tests passed) |
| Original gate (FW OFF, E7/E8 off) | PASS 12 / 12 (`.build\gate\w1-original\result.json`) |
| Westopolis tape ON | state 8b4bfa465dcd = base ON; checkpoints 315 / 315 = base ON = base OFF |
| Final Haunt tape ON | state a8e7e3d88d33 = base ON; 119 / 119 = base ON = base OFF |
| rec-west1 ON, 3 / 4 jets | 239 / 239 = base ON = base OFF; state.json c025c690accc / 2d72a4199d16 = base ON |
| rec-play1 ON (Sky Troops -> Mad Matrix: a stage switch) | 419 / 419 = base ON; vs OFF only the 84 mission lines; state 4ee184b4f6e5 = base ON |
| rec-madmatrix1 ON | first 419 lines = base ON = base OFF; run cut at 420 s (base 470 s): rerun `jobs\W1-mm.ps1` |
| Stage-exit replay ON | exit 0, full 420 s, no fault; state 1d36778ebdea = base ON |
| Lethal Highway tape (two restarts), ON | 66 s, 65 / 65 replay checkpoints; state f8cb718cc84c = base ON; ONE scene built for the whole run (kept over the restarts); capture differs from base only in the HUD text line (12,047 px, box y 39-60) |
| 1080p boot captures (stg0100, 0201, 0600, 0403, 0603; 14 frames 360-1920) | 70 / 70 pictures identical to base (no pixel > 24) |
| Land not ready (in-view block-frames not built, not guest-drawn) | 0 on every W1 run; base: Westopolis 5, Glyphic boot 69, Cosmic Fall boot 77, Mad Matrix boot 806, rec-play1 659, rec-madmatrix1 624 |
| far entities built (ON runs) | equal to base on every run (e.g. Westopolis 1219, rec-play1 4749, LH 2142) |
| ABBA Westopolis ON, 5 rounds | cycles 73.36 G (A) vs 75.64 G (B), +3.1 %, B lower in 3/5: inside the run-to-run spread (rounds 3-5 slower in both arms, audio mixer too); peak private 210.3 vs 210.8 MiB |

Memory per stage (probe, disc data, cold build): 62 stages with a BDT (denominator), every block built, 0 failed; max
9.83 MiB (stg0504 Lost Impact), mean 3.73 MiB; textures are the larger part (e.g. Westopolis 7.36 = 1.77 geometry +
5.37 textures + 0.21 collision). In game the scene adds about 0.5 MiB peak private on Westopolis (ABBA).

Load time: cold build wall 1-142 ms per stage (slowest stg0403 Mad Matrix 142 ms, 4 workers; warm 139 ms). In game
the game-thread wait inside the loading screen is 0 ms on most stages (the build finished during the guest's own
loading frames), 4-5 ms on Westopolis / Lethal Highway boots, 15.6 ms Sky Troops, 66-69 ms Mad Matrix. A restart
or checkpoint continue costs 0 (the scene is kept). Game timing: unchanged (all state hashes and checkpoints equal;
the wait is wall-clock only).
