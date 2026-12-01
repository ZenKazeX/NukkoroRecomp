# Region visibility: results (2026-12-01)

Design: `REGION_VIS.md`. Exe `.build\rv1\ShadowTheHedgehog.exe`, md5 b67e9ebd194e35d560bfb20eb5fee06f (commit b51d34c;
later commits change tests and docs only). Every run went through `.coord\coord.ps1 -Session ds-region-vis`. Scripts and
raw outputs: `.build\rd-scratch\` (`runs\batch_mm.cmd`, `runs\batch_boot*.cmd`, `accept.ps1`, `shots.ps1`,
`ana\region_census.py`). MEASURED = read from a run; VERIFIED / INFERRED as in the round-3 record.

## 1. Far World OFF: gate

`gate.ps1 -Env SHADOW_RETAIL_SHOE_JETS=1`: **PASS, 12 of 12 equal the references** (state 6d9d956eec70, behaviour
1c58e3df08dd, shots 5ff173d70e8e, Final Haunt state 46e94ea3142c, audio c64ee7883f980f73 / fa2abc800651039e;
`.build\gate\rv1\result.json`). MEASURED. The code that runs with Far World off: one null-pointer test per mask build
in the landstream owner (the hook is null without `--far-world`).

## 2. Mad Matrix (rec-play1)

Replays of the user's recording (r3-01's procedure, copies of `rec` and `save`), whole tape, screenshots every 120
frames from 600, plus the arena every 60 frames. MEASURED:

| Run | Switches | Checkpoints | Region rule (exit report) |
|---|---|---|---|
| rule on | `--far-world` | 398 / 398 | 2,278 resident foreign triangles, 25,836 submesh draws withheld |
| rule off | `SHADOW_FAR_WORLD_REGION=0` (step 14's drawing) | 398 / 398 | 0 withheld |
| cache off | `SHADOW_FAR_WORLD_CACHE=0` (r3-01's reference) | 398 / 398 | - |
| show | `SHADOW_FAR_WORLD_REGION=show` | 398 / 398 | the withheld triangles drawn without depth test |

- **No ghost slab, crystals visible** (`region_vis/madmatrix_arena.jpg`, frames 20,160 .. 22,440: rule off / rule on /
  cache off / show): with the rule on the arena shows the open bridge, the four red ART GADGET crystals ds1 #62-#65 and
  the barrier platform, as with the cache off; with the rule off the dark slab stands in the middle as in r3-01; "show"
  draws exactly the slab.
- **Nothing else on the tape changes:** rule on vs rule off differs only from frame 20,280 on (Mad Matrix); every
  Sky Troops and stg0602 capture is identical (0.0000 of sampled pixels; `region_vis/recplay1_shotdiff.tsv`), while the
  cache still adds up to 13.5 % there (the real far islands r3-01 saw).
- **The guest is untouched:** all four runs match all 398 checkpoints of the recording.
- **What the cache still adds in the arena** (rule on vs cache off, 13-34 % of the picture,
  `region_vis/madmatrix_on_vs_cache_off.jpg`): bright glow and structure behind the corridor's translucent walls,
  where cache-off shows the walls' own green. Geometry outside the corridor's boxes (x beyond +-700, above y -200):
  the hub structure and its glare layers, which V1 keeps as far scenery (INFERRED from the boxes: no withheld triangle
  remains there; not separated per layer). See "Open".

## 3. The census stages (cache on vs off, every difference classified)

### 3.1 Static: every stage, every eye (VERIFIED from the disc)

`far_world_region_tests` parses every block of every stage with its region map (the cache's own parser) and writes
`region_census.tsv` (stage, block, layer, class, foreign set, set without backdrop-only blocks, withheld in the game,
triangles, area). `ana\region_census.py` (independent Python, r2-06 `geo.pkl`) gives the same rule per eye: for every
box centre as eye, the share of the far (non-mask, non-backdrop) land area the rule withholds; the worst eye per stage:

| Stage | Withheld area (all eyes, units^2) | Worst eye share | What is withheld (largest groups) | Class |
|---|---|---|---|---|
| stg0403 Mad Matrix | 1.32e8 | 5.7 % (hub eye) | hub outer structure 55-59 `_OS_` / `_G_` inside the corridors 62-68, 75-77, 84-88, 92-94 (the slab and its siblings at the other corridor mouths); 97 / 98 corridor pieces inside the hub's lower boxes | ghost: two areas in one space, split by the boxes (r3-01 VERIFIED for 55-57 / 62-65) |
| stg0501 Air Fleet | 1.14e8 | 5.2 % | ship hulls 19 / 24 / 40 / 43 `_OS_` reaching 1-10k units out of their boxes into exclusive areas 29-38, 60-64 | ghost by the rule (exclusive areas); INFERRED: hull parts the area's own blocks show in another form. Not seen live |
| stg0300 Cryptic Castle | 6.6e7 | 7.2 % | 41 / 44 `_O_` (the same mesh in both: alternative states) inside 9-11, 19-23, 32 | ghost by the rule; INFERRED: 41 and 44 hold the same triangles (equal centroid sets) for two exclusive areas, i.e. co-located variants |
| stg0603 Cosmic Fall | 3.5e7 | 5.3 % | 29 `_OS_` / `_G_` (28 + 18 triangles) inside 26 / 27 | ghost by the rule; the towers 15 / 17 / 24 (r3-01's census rows) are kept (test) |
| stg0201 Glyphic Canyon | 1.2e7 | 1.1 % | 4 `_P_` / 7 / 9 / 10 `_OS_` pieces inside exclusive neighbours | ghost by the rule; small (r3-01's 1.19e9 were the backdrop blocks 60-66: unaffected, V4) |
| stg0202 Lethal Highway | 6.8e6 | 0.5 % | 13 `_OS_` (25 triangles) inside 12; 3 `_OS_` inside 21 | ghost by the rule; small |
| stg0301 Prison Island | 0 | 0 % | nothing (r3-01's rows were backdrops or non-exclusive neighbours) | legitimate far terrain only |
| stg0100 Westopolis | 4.9e5 | 0.2 % | 21 `_OS_` (151 small triangles) inside 13 | ghost by the rule; tiny |
| stg0604 Final Haunt | 4.6e7 | 2.8 % | glare cards (`_G_`) of 1 / 3 / 20 inside exclusive areas; 12 `_OS_` 20 triangles | ghost by the rule; glow cards |
| stg0402 Sky Troops | 7.2e5 | 0.4 % | 10 `_OS_` (75 triangles) inside 12 / 13 | ghost by the rule; not visible on rec-play1 (identical captures) |

The C++ census (`region_vis/region_census.tsv`, 787 archives, 1,618,185 triangles, 9,669 foreign of which the
"withheld in the game" ones are the table's) and the Python census agree on every stage's withheld area to three
digits (VERIFIED: two implementations, two decoders). Mad Matrix: the 12 triangles of 55-57 `_OS_` in the arena volume
below the split are all withheld from the arena's eye mask {62, 63, 64, 65, 89} and from no hub eye; Cosmic Fall's
towers 15 / 17 / 24 `_OS_` (2,789 triangles) have no foreign triangle.

Everything the cache draws that is not in this table is legitimate far terrain by the rule (its own region, or a region
the original shows together with the eye's).

### 3.2 Live: boot captures (MEASURED)

No tape reaches 0201, 0202, 0501, 0603, 0300, 0301; each was booted (`--boot-stage`, `--tv-format ntsc`, 80 s, no
input) four times: rule on, rule off, show, cache off; captures every 300 frames from 1,200.

| Stage | rule on vs off | rule on vs cache off | show vs on |
|---|---|---|---|
| stg0201 | 0 | 0.8 % (far ruins on the horizon, left and right: legitimate far terrain) | 0.17 % (two spikes hidden by depth anyway) |
| stg0202, 0501, 0603, 0300, 0301 | 0 | 0 (enclosed start areas: the cache adds nothing visible) | 0 / 0 / 0 / 0.05 % / 0 |
| stg0403 | 0 | 21 % (the start corridor: far hub glow, as 2.) | 12 % (the slab behind the corridor walls) |

The start views of these stages are enclosed, so the live check covers their starts only; the static table covers
every eye. Covering the rest live needs tapes through those stages (Open).

## 4. Westopolis and Final Haunt, Far World ON (new references)

`run_tape.ps1 --far-world -Env SHADOW_RETAIL_SHOE_JETS=1`, 10 captures each (Westopolis from frame 1,000 every 1,500,
Final Haunt from 600 every 600), rule on and rule off (`SHADOW_FAR_WORLD_REGION=0`). MEASURED:

| Tape | State (rule on = rule off = step 14 ON) | Shots md5 (rule on, concatenated) | Withheld draws | Rule on vs rule off / vs step 14 |
|---|---|---|---|---|
| Westopolis | a19a7734a80a | e6122bb8d464 | 0 (176 resident foreign triangles, never in a withholding eye) | 0.0000 / 0.0000 of sampled pixels, all 10 |
| Final Haunt | 895a18932181 | 88b20f250002 | 4,026 submesh draws (glare cards of 1 / 3) | 0.0000 / 0.0000, all 10 |

The far scenery of both stages is unchanged; Final Haunt's withheld glare cards are not in view at the ten capture
frames. Captures: `.build\farworld\png-{wp,fh}-{on,r0}-rv1`.

## 5. Speed (exclusive A/B against step 14, e3c2d198; MEASURED, `ab_summary.py`)

| A/B | Game thread CPU, step 14 -> rv1 (median) | Cycles | Verdict |
|---|---|---|---|
| Westopolis x10, Far World OFF | 20.656 -> 20.766 s (+0.53 %, B lower in 7/10) | 62.078 -> 61.901 G (-0.28 %) | inside the run-to-run spread |
| Final Haunt x5, Far World OFF | 7.812 -> 7.781 s (-0.40 %) | 23.371 -> 23.323 G (-0.20 %) | inside the spread |
| Westopolis x5, Far World ON (region rule on vs step 14 ON) | 38.094 -> 38.016 s (-0.21 %) | 113.864 -> 113.826 G (-0.03 %) | inside the spread |

Deterministic counters equal in every run of both arms (OFF state 6d9d956eec70; ON state a19a7734a80a, the same as
step 14's ON state). Far World ON cost of the rule: not measurable on Westopolis (151 foreign triangles in the stage);
the rule's work is one AND per split submesh per draw and the load-time grouping on the worker threads.

## Open

- The arena's remaining cache picture (2.): far hub structure and glare seen through the corridor's translucent walls.
  It is outside the corridor's boxes, so V1 keeps it, and it changes the corridor's look (yellow-white instead of the
  walls' green). Whether the original's designers meant it to be invisible from the corridor cannot be told from the
  boxes; a per-layer A/B (`_G_` vs `_OS_`) is the next step if the user wants it gone. Not a gameplay effect.
- Air Fleet, Cryptic Castle, Cosmic Fall, Final Haunt withheld groups were classified from the geometry and the boxes,
  not from pictures along a route (no tapes).
- V3 (BlockChange) is exercised by no tape; the hook and its fallback are covered by code reading only.
- The symmetric case (corridor geometry seen from the hub) is handled by the same rule (97 / 98 inside the hub's lower
  boxes are withheld from hub eyes); not checked live (rec-play1 never stands in the hub).
