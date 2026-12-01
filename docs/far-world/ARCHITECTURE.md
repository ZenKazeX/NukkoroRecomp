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

### 2.2 World residency vs gameplay activation - `runtime/src/far_world/entity_range.*` (revised 2026-11-30)

The user's split (2026-11-30, `ENEMY_SPLIT.md`): what loads and renders far is the **world**; **enemies and
everything that spawns, carries or triggers them** spawn and activate exactly as the original game does. The two
halves are separate components with one-way interfaces:

| Layer | Owner | Decides | Reads | Never reads |
|---|---|---|---|---|
| World residency: landscape geometry | `world_cache.*`, landstream | which blocks are resident host-side, by camera priority and budget | the stage's BDT and archives, the camera | entity ranges, the layout, any entity state |
| World residency: landscape collision | `world_collision.*` | which blocks' collision answers the queries Far World adds | the world cache | entity ranges (no entity asks it since the enemy split) |
| World residency: far layout objects | `entity_range.cpp` (`far_class`, `spawn_test` / `leave_test`) | spawn of the (a) / (b) classes at 8x their authored range, leave at that + 10 % + 50 | the layout entry, the eye | - |
| Gameplay activation | the original game (layout pass 0x800CAC08 / 0x800CAA2C, TrySpawn 0x800CA8D8, the range owner) | spawn, leave, registry, lock-on, AI, weapons, mission counters of every (c) / (d) / other class | the original range | anything Far World computes |

- `orig_seen` remains only as the book-keeping of a far object: the first pass in which the original would have
  spawned it ends its sound hold (B13); nothing else is held or handed over.
- Replaces the proxy path (`scaffold/rw_driver/far_objects.*`, stand-ins the user rejected).
- **Retired (2026-11-30):** the enemy far life and every hold around it - registry id, lock-on / damage hand-over,
  search-cylinder hold, start-up capture, enemy alpha, enemy grounding (`WB_NOTES.md`, `ENEMY_SPLIT.md` "Removed").
  Their leak (an enemy kept alive and active beyond the original leave radius, firing at a far player) is the reason.
- **Never extended:** (c) enemies and the objects coupled to them, (d) local effect volumes, and every class whose far
  life is not proven gameplay-neutral (`docs/far-world/enemy_split_classes.tsv`, all 286 factory rows).
- **No fade-in:** the ART GADGET holder fade starts at full for far-spawned objects.

### 2.3 Randomness isolation - `runtime/src/far_world/rng_isolation.*`

- The game's MT19937 (0x805E1894) is reached through four wrappers (0x8040FAE0, 0x8040FCD0, 0x8040FD48, 0x8040FEE0).
- Feature ON: draws made by a far entity (before `orig_seen`), by effects (vtable +0x20 -> 0x80028754 -> 0x8040FEE0,
  RE 02 finding) and by the enemy damage shake / RainEffect go to **keyed counter-based streams** (key: stage, slot,
  respawn count, phase FAR/NEAR, draw counter). The global MT keeps player and system draws, so far content cannot
  shift the player's randomness. Deterministic across runs.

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
- If a far entity needs guest-side memory (its object lives in the guest), the heap is extended for Far World ON
  only (the existing `extend_legacy_heap` path), and the extension is recorded as a deviation.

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
| W-B entities + RNG isolation | `rewrite/far-world-entities` | 2.2, 2.3, removal of the proxy path |
| W-C render distance + haze | `rewrite/far-world-render` | 2.4 (renderer side), 2.5 |
| W-D integration + gates | this branch | merge, settings, gates, DEVIATIONS.md |

Shared files (settings, CLI, CMakeLists, `extract/native-owners*.txt`) are changed only additively; the integrator
resolves conflicts.
