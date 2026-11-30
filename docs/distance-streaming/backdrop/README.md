# Backdrop layers by geometry (ds-fix-backdrop, 2026-11-30)

Fix round on the integrated distance / streaming image (`distance-streaming-re\FIX_BRIEF.md`). Branch
`rewrite/ds-fix-backdrop`, base `rewrite/ds-integration` 2524fdb (exe md5 426a8657). Evidence:
`distance-streaming-re\r2-06-render-backdrop-routes\README.md` section 1 (rule 1.4, rewrite rule 1.5) and its tables
`_scratch\backdrop_layers.tsv`, `backdrop_regions.tsv`, `backdrop_occlusion.tsv`, `block_geo.tsv`; INDEX.md "Far World
issues found" item 1.

## 1. The problem

Far World W-A's world cache draws blocks the guest does not have resident. To avoid stacking every region's skyline
at once it skipped, for blocks outside the guest's current mask, every `_N_` / `_D_` layer ("skyline layers", by layer
slot) and every layer of a block that had a skyline layer and no `_COLI` member. landdisp carried the same slot rule as
`is_skyline_layer(layer) = layer == 0 || layer == 1`.

The tag is not a backdrop marker (r2-06 1.2): of the 106 `_N_` / `_D_` worlds on the disc only 77 are backdrops. 16 of
the 19 `_N_` worlds (13 of the 14 GUN Fortress ones: lamps and panels) and 13 of the 87 `_D_` worlds (Death Ruins 1 / 2
/ 3 / 6, 0412, 0510 3, 0511, 0600 0, 0602 14, 0617 / 0618, 0901) are small unfogged details inside their own block's
region. W-A dropped them from every far block.

## 2. Who decided "backdrop" (step 1 census)

| place | rule | runs with Far World OFF? |
|---|---|---|
| `runtime/scaffold/rw_driver/far_world.cpp` `far_world_draw_layer` | skip `is_skyline_layer(layer) \|\| backdrop_only` for non-current blocks | no: only with the world cache (`--far-world`) |
| `runtime/src/far_world/world_cache.h` `is_skyline_layer`, `world_cache.cpp` `integrate_geometry` (`backdrop_only = skyline && !coli`) | layer 0 / 1 by slot | no: the cache exists only with Far World on |
| `runtime/include/landdisp/land_display.h:64` `is_skyline_layer` | layer 0 / 1 by slot | no caller at all (library only; the landdisp owners draw every layer of every current block, as the guest) |
| `tools/stage_preview`, `tools/native_stage_clip` `far_scenery` | `_N_` / `_D_` by tag | dev viewer toggles, not in the game; left as they are |

The guest has no such rule: 0x800471BC draws every layer of every block that is resident and in its current mask. So no
place that decides "backdrop" runs with Far World OFF, and this change cannot alter Far World OFF output (checked: gate
12/12 bit-for-bit, section 5).

## 3. The rule (one shared function)

`runtime/src/far_world/backdrop_class.h` / `.cpp` (in `shadow_far_world`), pure functions, no state:

- `region_median_distance(triangles, boxes)`: the area-weighted median distance of the triangle centroids to the union
  of the block's own BDT boxes (r2-06's measure: numpy's `cumsum` / `searchsorted` on the area-sorted distances).
- `classify_block_layers(present, has_collision, median_distance(layer))`: every layer's class - `Absent`, `Scene`,
  `Backdrop` or `LocalDetail`. Medians are asked lazily, only where a rule needs them.

"Far" = median >= 1000 units.

1. **Backdrop block** (every layer backdrop): no `_COLI` member, an `_N_` or `_D_` world, and every loaded layer is
   `_N_` / `_D_` / `_G_` or far. On blocks whose layers are within {N, D, G} this is r2-06's "backdrop-only block"
   exactly.
2. Otherwise an **`_N_` / `_D_`** world is backdrop when far, else a **local detail** (r2-06 rule 2).
3. Otherwise a **`_G_`** world is backdrop when far AND the block has a backdrop `_N_` / `_D_` (its skyline's glow).
4. Everything else is ordinary scene.

Rules 1 and 2 decide every `_N_` / `_D_` world exactly as r2-06's census. Rule 1's geometric extension ("or far") and
rule 3 go beyond r2-06 1.4, which only classified `_N_` / `_D_` worlds; they are needed so that the fix does not start
drawing backdrop scenery the tag rule hid:

- collision-less backdrop scenes keep their cards in `_O_` / `_OS_` / `_P_` too, all far from their region (medians
  from r2-06's geometry): Glyphic Canyon 60-66 (O 6.2-8.9k, P 3.1-8.0k), Lethal Highway 20-22 (O 3.7-4.2k), The ARK 20
  (O 39k), Space Gadget 48 (OS 15.5k), Lost Impact 45 (O 47k), Cosmic Fall 2 / 30 (OS 10.6-11.7k). r2-06's literal
  rule 1 (layers within {N, D, G}) does not cover them; the old tag rule hid them whole; rule 1 keeps them hidden.
- the `_G_` of a skyline block is the skyline's glow, as far from the region as the skyline (Westopolis 1 G 2.9k, 18 G
  4.5k, 19 G 3.5k; 0300 23 / 40, 0404 12 / 13, 0601 7, 0604 8, 0700 11, ...). Without rule 3 it would float with its
  skyline hidden. Near glows stay scene (GUN Fortress 24 G 342, 0210 1 G 761).

Where it runs: the world cache's worker classifies a block right after parsing it (`classify_block(geometry,
job.boxes)`, the BDT boxes travel in the geometry job), and the game thread copies the classes into `BlockInfo` at the
block's first load of the stage (`classified`; a reload of the same disc data is not re-taken). Nothing is shipped as a
table: the classes come from the loaded geometry. Cost: medians only for blocks with `_N_` / `_D_` (a few hundred
triangles each; whole-block medians only for collision-less `_N_` / `_D_` blocks), on the loader thread.

The draw rule (`far_world.cpp` `far_world_draw_layer`):

- blocks in the guest's current mask: as before (the guest draws them itself; Far World draws any layer of a current
  block the guest has not made resident yet);
- blocks the cache adds from outside the mask: skip the layers of class `Backdrop`, draw `LocalDetail` and `Scene`.

No backdrop that is drawn today is suppressed (r2-06 1.5's optional per-stage suppression is a user decision, not done).

## 4. Tests

`far_world_backdrop_tests` (ctest, labels `assets;far-world`): unit cases of the rules, then every block archive of
every stage folder on the disc next to the DOL, parsed by the cache's own `parse_block_geometry` and classified by
`classify_block` against the stage's BDT boxes:

- every `_N_` / `_D_` world against r2-06's census (`test_data/far_world/backdrop_layers.tsv`, a copy of r2-06's
  `_scratch\backdrop_layers.tsv`, made from the same disc by an independent Python decoder): 787 archives, 106 worlds, 77 backdrop / 29 local, 106 of 106 agree with the census;
- no block without `_N_` / `_D_` has a backdrop layer;
- the rule 1 / 3 cases above (Glyphic Canyon 60-66, Lethal Highway 20-22, 0500 20, 0503 48, 0504 45, 0603 2 / 30 all
  backdrop; Westopolis 19 O scene with D and G backdrop; Westopolis 1 / 18 G backdrop; GUN Fortress 24 G / O / OS / A
  scene; 0210 1 G scene; 0300 40 G backdrop, O scene).

## 5. Results

Image `.build\fix1\ShadowTheHedgehog.exe` md5 36c81d6d (base 426a8657). Scripts and logs: `.build\fix-scratch\`
(`build2.cmd`, `accept1.ps1` .. `accept3.ps1`, `gf_run.ps1`).

| check | result |
|---|---|
| ctest `far_world_backdrop_tests`, `landdisp_tests`, `fog_contract_tests` | 3 / 3 pass |
| gate (`SHADOW_RETAIL_SHOE_JETS=1`) | PASS 12 / 12, bit-for-bit (Westopolis state 6d9d956eec70, Final Haunt 46e94ea3142c) |
| A/B Westopolis x10, Far World OFF, A = 426a8657 | cycles median A 62.29 G [61.69..62.75], B 62.59 G [61.85..63.03]; cpu A 20.84 s, B 20.92 s: +0.5 % inside the run-to-run spread; the OFF path runs no changed code |
| A/B Westopolis x5, Far World ON | cycles median A 132.5 G, B 133.6 G (one B outlier 165.6 G, 55 s, excluded by the median); no measurable change |
| Westopolis ON, two runs | state 81e84c534c31 (= reference); all 10 screenshots byte-identical to the reference `png-farref` / `png-int6` set and between the runs; cache draws 4,713,098 (was 4,714,933: block 1 / 18 / 19 glow now hidden, block 19 `_O_` now drawn - none of it on the 10 shots) |
| Final Haunt ON, two runs | state 7ff58c2bb33f (= reference); 9 of 10 shots identical to 426a8657 ON, frame 1800 differs in ONE pixel by one level (the far glow of block 8, `_G_` median 3.7k, now hidden); the two runs identical; draws 2,192,378 (was 2,217,570) |
| GUN Fortress ON (tape `source\.build\play\gun-fortress-far`, 181 s, own script `gf_run.ps1`: run_tape only takes the two gate tapes; the tape's card / SRAM are gone, the gate's Final Haunt initial SRAM + card stand in, the tape plays to the end) | state 34e29d017c07 for base and both fix runs; cache draws 6,207,968 vs 5,870,789 on 426a8657 (+337,179: the local `_N_` lamps / panels of non-current blocks are drawn now); the 10 shots (frames 1200..10200) are identical to 426a8657 - in these enclosed hangar views the added details stand behind walls. Run 2 differs from run 1 in one pixel by one level on frame 7200 (run 1 equals the base there): GPU-side noise on this non-gate tape, not a state difference |

Far World ON stays deterministic: the same state hash and screenshot set across two runs on Westopolis and Final Haunt
(and on GUN Fortress up to the one-pixel, one-level difference above).

Not covered by a run: Death Ruins (stg0404, local `_D_` 1 / 2 / 3 / 6) has no tape here; its classes are checked by the
native test only.

## 6. Files changed (for the Far World owner)

The Far World code came from the `rewrite/far-world` branch; this branch changes, in the integrated tree:

- `runtime/src/far_world/backdrop_class.h`, `backdrop_class.cpp` (new): the shared rule. `kLayerCount`, `kLayerN`,
  `kLayerD` moved here from `world_cache.h` (plus `kLayerG`).
- `runtime/src/far_world/world_cache.h`: includes `backdrop_class.h`; `is_skyline_layer` removed; `classify_block`;
  `BlockGeometry::classes`; `BlockInfo::classified`, `layer_class` (and `backdrop_only` now means "every layer is a
  backdrop"); the geometry `Job` carries the block's BDT boxes.
- `runtime/src/far_world/world_cache.cpp`: `classify_block`; the worker classifies after `parse_block_geometry`;
  `integrate_geometry` takes the classes once per stage instead of the slot rule; `schedule_loads` passes the boxes.
- `runtime/scaffold/rw_driver/far_world.cpp`: `far_world_draw_layer` skips `LayerClass::Backdrop` layers of
  non-current blocks (was `is_skyline_layer(layer) || backdrop_only`); header comment.
- `CMakeLists.txt`: `backdrop_class.cpp` in `shadow_far_world`; the `far_world_backdrop_tests` target and test.

Outside Far World: `runtime/include/landdisp/land_display.h` (`is_skyline_layer` removed, a comment points to the shared
rule; it had no caller), `docs/distance-streaming/landdisp/README.md` (the (d)4 row),
`runtime/tests/far_world_backdrop_tests.cpp`, `test_data/far_world/backdrop_layers.tsv`, this file.
`docs/far-world/WA_NOTES.md` 2.5 / 6.2 still describe the slot rule: left for the Far World owner.
