# Far World: modern far visibility and streaming (architecture, 2026-11-29)

User directive (2026-11-29): "Rewrite the system like how modern games behave. No GameCube limitations anymore. We
need to see everything in the far distance with smart memory management." Binding requirements, unchanged:
memory `far-visibility-requirements`, `fardist\PLAN.md` (plan v2 and the user's gate conditions), and the
reverse-engineering record `H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\INDEX.md` (1,208 functions,
8 areas; area READMEs hold the per-system REWRITE SPEC this document builds on).

## 0. The two modes

- **Far World OFF** (default until the user says otherwise): the original game, bit for bit. The existing gate
  (state, behaviour, screenshots, Final Haunt) passes unchanged, without relaxation. No Far World code path may touch
  guest state, guest heap layout, task order or the RNG when OFF.
- **Far World ON** (`--far-world` / launcher setting): everything below. Deviations from the original are allowed
  only where they come directly from the longer entity lifetime and the larger visible world, and each one is listed
  in `DEVIATIONS.md` with its reason. Repeated runs with the same configuration and inputs are deterministic.

## 1. What "modern" means here (and what the GameCube did instead)

| GameCube design (RE record) | Far World design |
|---|---|
| Landscape residency = a BDT mask around the camera, 32 fixed slots, one archive read in flight, guest heap only (03, 08) | A **native world cache**: every landscape block of the stage is known from the stage's block table at load; residency is decided by a priority (distance to every camera, screen size, travel direction) under a **memory budget**, not by a mask; loads run on host worker threads; data lives in native memory outside the guest heap |
| Objects exist only within 100 x range of the camera (01) | **Real entities from the render range** (the far range), one persistent entity per layout entry, from first sight to leaving; their *gameplay* switches on exactly when the original would have spawned them (`orig_seen`) |
| Far plane 3,180-25,000 units, black or coloured concealment fog pinned to it (04, 05) | Host-side render distance (to the horizon of the stage), reverse-Z depth so precision holds at any distance, the guest camera's far plane untouched (gameplay reads it, 04 finding 5) |
| Fog = concealment, with three port bugs (05) | Fog = thin atmospheric haze toward the new horizon in each stage's own colour; D1-D3 fixed; localized fog effects kept |
| No LOD (02, 04, 07) | Native LOD for distance: geometric simplification is generated offline from the original meshes (never stand-in art); impostor-free |
| One OS heap, gameplay-visible layout (06) | Guest heap untouched in layout for everything that was there in the original; the extra content lives in native memory pools with budgets, eviction and telemetry |

## 2. Components

### 2.1 World cache (landscape) - `runtime/src/far_world/world_cache.*`

**Superseded (r15 W1, 2026-12-07):** the cache's priority / budget / eviction streaming is replaced by the Stage Scene
(`runtime/src/far_world/stage_scene.*`: the whole stage built in the loading screen, complete before its first draw,
no eviction) and the region rules by the Visibility Service's region query (`visibility_service.*`).
`docs/visibility-layer/W1_NOTES.md`. The text below is the W-A design as it was.

- **Inventory at stage load:** from the stage's BDT boxes and block archive list (03 `block_archives.tsv`,
  `bdt_boxes.tsv`) every block's archive, bounds and size.
- **Native residency:** blocks are read through the native ONE layer (already production, `GEKKO_NATIVE_ONE`) on
  host worker threads, decompressed (PRS, C1), and parsed into native render data (meshes, materials, texture
  handles) - not into the guest heap. The guest's own TBlockManage keeps its original mask and slots and stays bit for
  bit; the cache is an additional, host-only world.
- **Priority:** `p = screen_size(block bounds, camera) * direction_weight`, all viewports (2P included). Evict lowest
  priority first; never evict a block inside the guest's current mask (the guest already has it) or inside the
  stage's always-resident set.
- **Budget:** configurable (default: whole stage resident when it fits; the largest stage needs about 4.5 MB
  decompressed per RE 03, so whole-stage residency is the normal case on PC; the budget exists for texture packs and
  mods). Telemetry: resident bytes, loads in flight, evictions, misses per frame (perf HUD, left side).
- **Region rule (2026-12-01, `REGION_VIS.md`):** the BDT boxes are also an exclusion map. A cached block outside the
  guest's current mask draws none of its triangles that lie in the region of a block it is never shown with (exclusive
  boxes) while that block is in the eye's mask; BlockChange force-outs apply to the host too; the backdrop rules stay.
- **Collision:** far entities need ground. The cache exposes its blocks to collision queries issued by **far
  entities and Far-World-added queries only**; original queries see the original block set (decision 4, default).

### 2.2 Entities: inert far lives - `runtime/src/far_world/entity_range.*`, `far_arena.*` (revised 2026-12-01)

Design and evidence: `ACTIVATION.md` (it names the five layers - rendering visibility, entity initialisation,
spatial placement, collision activation, gameplay activation - and the rule each follows).

- An entry of a far class has **one real object for one continuous lifetime**: built by its own constructor from its
  entry when the camera first comes within the far range, in the far arena; **inactive** (not in the task tree, not
  bound to its slot, no collider, no layout-state write, no sound) while the original game would not have the object.
- `orig_seen` (TrySpawn admits the entry): the object is **activated** in place of the factory's create - task linked,
  slot bound, the constructor's collider registrations and layout writes made in order - and is the original game's
  object from then on. The original range leave: it is **deactivated** in place of its destructor (colliders removed,
  update-made members released, its state put back as constructed, slot released, task unlinked) and stays.
- Gameplay ON = OFF is measured by the replay checkpoints (ACTIVATION.md 5); the allocation history differs (accepted).
- Never far: (c) enemies and the objects coupled to them, (d) local effect volumes, every class not re-checked
  (`enemy_split_classes.tsv`), and ART GADGET entries with a link id.
- Replaces the proxy path (`scaffold/rw_driver/far_objects.*`, stand-ins the user rejected) and the step-14 far spawn
  of the original object (whose colliders, callbacks, updates and persistent writes ran from the far spawn).

### 2.3 Randomness - retired

The keyed random streams (`rng_isolation.*`, B10 / B11) are gone: a far life runs no update and creates no effect,
and the generator is restored after every far-life run, so every draw in the game is the original's.

### 2.4 Render distance, depth, culling - `runtime/src/far_world/far_render.*` + `lift/render`

- Host render far plane derived from the stage's extent (all block bounds), never written to guest camera
  +0x80/+0x84/+0x88. Reverse-Z (infinite far) projection in the host renderer; guest near plane kept.
- Host frustum + screen-size culling for the world cache and far entities; the guest's own culling stays for guest
  content.
- LOD: offline-generated levels from the original meshes (quadric simplification with UV/normal preservation),
  selected by screen-space error; level 0 = the original mesh, always used near.

### 2.5 Fog and haze - `runtime/src/far_world/haze.*`

- E5 fixes D1-D3 (channel swap, ease stall, +0x20 end) and D4 (event far +0x44 byte order) behind their own erratum
  switch (on with Far World; decision 1 default).
- Haze: each stage's authored fog colour; start/end recomputed from the render distance; density capped at 0.35
  (decision 2 default; never reaches 1, black-fog stages included); the stalled clear colour replaced at clear time;
  a stage's first ready frame starts at the target colour.

### 2.6 Memory - `runtime/src/far_world/memory_budget.*`

- All Far World data in native pools (outside the 24 MiB / window heap), each pool with a budget and LRU+priority
  eviction. Guest heap layout stays the original's for original content.
- Far lives need guest-side memory (their objects are guest objects): the far arena (`far_arena.*`, guest
  0xA0000000) holds them, so the game's heap stays the console's and every original allocation keeps its address
  (measured, ACTIVATION.md section 5).

## 3. Validation (no change to existing expectations)

1. **OFF:** the full existing gate, unchanged, on every build of this branch.
2. **ON, rule gate:** per class, activation only inside the authored conditions; no attack, detection, damage,
   mission-counter or scripted event outside them; recorded routes produce the same events in kind and timing.
3. **ON, determinism:** two runs, same config and inputs -> identical state hashes.
4. **ON, memory:** budget respected, no leaks over repeated stage loads, telemetry in the perf HUD.
5. **Speed:** the user's rule - nothing gets slower with Far World OFF; ON is measured and reported per stage.

## 4. Work packages and ownership (each in its own worktree of this branch)

| WP | Branch | Owns |
|---|---|---|
| W-A world cache + memory budget + LOD data | `rewrite/far-world-cache` | 2.1, 2.6, offline LOD tool |
| W-B entities (since 2026-12-01: activation, `rewrite/ds-activation`) | `rewrite/far-world-entities` | 2.2, removal of the proxy path |
| W-C render distance + haze | `rewrite/far-world-render` | 2.4 (renderer side), 2.5 |
| W-D integration + gates | this branch | merge, settings, gates, DEVIATIONS.md |

Shared files (settings, CLI, CMakeLists, `extract/native-owners*.txt`) are changed only additively; the integrator
resolves conflicts.
