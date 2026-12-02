# Region visibility: results (2026-12-01; V7 in section 7, its draw speed in 8, FW-T1 / FW-T2 / V10a in 9, V8b in 10, V8c in 10.7)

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

## 6. V5 / V6: the hub glow from the corridors (2026-12-01, second pass)

User decision: hide the far hub glow viewed from the Mad Matrix corridors through a general region-aware rule; keep
the corridor's original colours, the hub's own view, all legitimate far scenery; no fog, fade-in, stand-in or pop-in;
Far World OFF bit for bit; pictures at 1920x1080. Design and the rejected candidates: `REGION_VIS.md` 4a. Exe
`.build\rv3\ShadowTheHedgehog.exe`, md5 398b5588dd1e11291fc6cbb1c761d994 (commit 928c4c0). Everything below MEASURED
unless marked.

### 6.1 Far World OFF

Gate (`-Env SHADOW_RETAIL_SHOE_JETS=1`): **PASS, 12 of 12** (state 6d9d956eec70, behaviour 1c58e3df08dd, shots
5ff173d70e8e, Final Haunt state 46e94ea3142c, audio c64ee7883f980f73 / fa2abc800651039e; `.build\gate\rv3`).

### 6.2 Mad Matrix, rec-play1, 1920x1080 (`region_vis/madmatrix_arena_v6_1080p.jpg`)

| Run | Checkpoints | Exit report |
|---|---|---|
| rule on (V1-V6) | 398 / 398 | co-located block-layer draws withheld 17,816; placeless / light glare draws withheld 48,152 |
| rule off (`SHADOW_FAR_WORLD_REGION=0`, step 14's drawing) | 398 / 398 | 0 |
| cache off | 398 / 398 | - |
| show | 398 / 398 | the withheld geometry drawn over everything |

Share of sampled pixels that differ from the cache-off picture (the original's look) in the arena, frames 20,160 ..
22,800 (`region_vis/recplay1_shotdiff_v6_1080p.tsv`): step 14 / V1 only (first pass) / V1-V6:

| Frame | step 14 drawing | rule V1-V4 (rv1, 720p) | rule V1-V6 (1080p) |
|---|---|---|---|
| 20,400 | slab + glow | 0.338 | 0.069 |
| 21,600 | slab + glow | 0.336 | 0.087 |
| 22,560 | slab + glow | 0.358 | 0.071 |
| arena range | - | 0.16 .. 0.36 | 0.006 .. 0.087 |

The corridor walls are green again, the slab is gone, the crystals and the bridge are visible. The residual
(0.6-8.7 %) is glare (MEASURED on the V5-only build at 720p with the diagnostic switches: skipping every glare layer
brings it to 0.4-1.0 %), INFERRED to be the cards of the hub blocks 26-35, which stand inside their own regions beside
the corridor; those regions are shown with the corridor in the original's box graph, so no data-driven rule found here
separates them from legitimate glare (Open).

Before Mad Matrix (Sky Troops, stg0602) every capture is identical with the rule on and off (0 of 161 captures differ),
while the cache still adds up to 13.4 % there: the far islands stay.

**The hub's own view (VERIFIED from the boxes, `ana\hubeye.py`):** from every one of 94 hub eye points (each hub box
centre at floor height), block 54 (the glow) and at least one of 55-57 are in the current mask, so the guest draws them
and no host rule applies; V5 never hides 55-59 from a hub eye (their co-located areas are corridor blocks, never in a
hub mask). The tape does not enter the hub (no live picture).

**The corridor start** (stage start, block 60; `--boot-stage stg0403`, 1080p): rule on vs rule off 19.3 % of the
picture (the glow ahead, V6). Against the cache-off picture: 21.2 % with step 14's drawing, 7.4 % with V1-V6
(INFERRED: the hub structure 55-57 far ahead, which V5 hides only once a corridor block it reaches into is in the mask;
not separated per block, Open).

### 6.3 Every census and teleport stage, 1920x1080 boot captures and the static census

Boot captures (`--boot-stage --tv-format ntsc`, 80 s, captures every 300 frames from 1,200), rule on vs rule off:
identical on 0201, 0202, 0501, 0603, 0300, 0301, 0200, 0404, 0503, 0601, 0100, 0604, 0402 (max 0.0000); 0403 19.3 % (the
corridor start, above). stg0700 cannot be booted (`--boot-stage` refuses: not a Select Mode stage): static only.

Static (every eye = every region box centre; C++ census `region_vis/region_census.log` and Python `ana\v5v6b.py`
agree on every co-located pair). Share of the far (non-mask, non-backdrop) area the new rules withhold for the worst
eye, and the classification:

| Stage | V5 co-located (B > C) | Worst eye V5 | V6 (placeless glare / light-only blocks) | Classification |
|---|---|---|---|---|
| 0403 Mad Matrix | 55-59 > corridors 63-67, 76, 81-86, 92-94; 98 > 94-96 | 79.7 % (inside a corridor: the hub) | 54, 55, 83, 97, 98 placeless; 54 / 64 / 77 light-only | intended: the hub does not exist from its corridors (user decision) |
| 0501 Air Fleet | 1 > 7, 9, 11, 17 | 16.3 % | - | co-located: the areas inside the carrier 1 do not see the carrier's hull around them (INFERRED from the bounds; no tape) |
| 0300 Cryptic Castle | 44 > 9, 10, 22, 33; 41 > 22; 6 > 3 | 31.4 % | - | co-located variants (41 / 44 hold the same triangles for exclusive areas, INFERRED) |
| 0401 The Doom | 26 > 7 | 15.0 % | 25 (0.1 %) | co-located; no tape |
| 0504 Lost Impact | 29 > 34, 42, 46 | 32.2 % | 29 / 30 / 32 (0.2 %) | co-located; no tape |
| 0604 Final Haunt | - | - | 1 / 3 / 20 (up to 16.5 % of far area, glare cards) | region light; no change in the 10 tape captures (6.4) |
| 0601 Black Comet | - | - | 11 / 20 (23.6 %) | region light; no change at the boot view |
| 0700 The Last Way | - | - | 9 / 18 / 20 (38.2 %) | region light; static only |
| 0301 Prison Island | - | - | 16 (13.5 %) | region light (the sea block's glare); no change at the boot view |
| 0600, 0906 | - | - | 24; 1, 4 (<= 2.5 %) | region light |
| 0200 Digital Circuit, 0400 Central City, 0510 | - | - | light-only blocks 45-48; 29; 4 | region light; 0200 identical at the boot view |
| every other stage | none | 0 | none | unchanged |

Westopolis, Final Haunt, Cosmic Fall (towers 15 / 17 / 24 kept), Glyphic Canyon (backdrops kept, V4), Sky Troops
(islands kept), Lethal Highway and Prison Island have no co-located area. The shares count glare cards by their area,
which overstates what is visible (a card is a bloom source, not a surface).

**Teleport-joined stages** (WARP_HOLE / ELEC_ENTRANCE / ELEC_EXIT in the layout, 01 `range_census.tsv`): 0200 (7 + 4 + 4),
0403 (37 + 32 + 6), 0404 (2), 0503 (4), 0601 (6), 0700 (2). Covered: the box-graph test (`ana\components.py`: every one
is a single component, so connectivity cannot separate them), the static census above, and 1080p boot captures of
0200, 0404, 0503, 0601 (identical rule on / off at the start), 0403 (rec-play1 and boot). 0700: static only.

### 6.4 Westopolis and Final Haunt, Far World ON, 1920x1080 (new references)

| Tape | State (rule on = rule off = step 14 ON) | Shots md5, rule on (10 captures) | Withheld | Rule on vs rule off |
|---|---|---|---|---|
| Westopolis | a19a7734a80a | e610baac5cbd (= rule off) | nothing (176 foreign triangles never in a withholding eye) | 0.0000 on all 10 |
| Final Haunt | 895a18932181 | c9de6f0d63df (= rule off) | 4,026 V1 submesh draws, 15,604 V6 glare draws | 0.0000 on all 10 |

Final Haunt's withheld glare (blocks 1 / 3 / 20, cards in no region box) is not in view at the ten capture frames.

### 6.4a Westopolis, the user's full run rec-west1 (step 14, `--far-world`, 196 s to the goal), 1920x1080

Replays of `H:\NukkoroGit-ds-int\.build\step14\rec-west1` (copied; with a copy of step 14's `save-data`, whose console
settings preselect 60 Hz) on rv3, captures every 600 frames from 600 (20): rule on, rule off, cache off.

| Run | Checkpoints | Region rule |
|---|---|---|
| rule on | 195 / 195 | 176 resident foreign triangles; 2,885 V1 submesh draws withheld (block 21's triangles inside 13's region); V5 0, V6 0 |
| rule off | 195 / 195 | 0 |
| cache off | 195 / 195 | - |

Rule on vs rule off: 0.0000 on all 20 captures; rule on vs cache off: at most 0.0002 (frame 4,800). Westopolis' far
scenery is unchanged (`region_vis/westopolis_recwest1_1080p.jpg`); the withheld triangles of block 21 are not in view at
these frames. The run stays deterministic with every rule state (195 of 195 checkpoints).

### 6.5 Speed and memory (exclusive interleaved A/B against step 14 e3c2d198; `ab_summary.py`, median [min .. max])

| A/B | Game-thread CPU, step 14 -> rv3 | Game-thread cycles | Verdict |
|---|---|---|---|
| Westopolis x10, Far World OFF | 20.844 [20.562 .. 22.641] -> 20.781 [20.531 .. 20.969] s (-0.30 %, B lower 7/10) | 62.340 -> 62.183 G (-0.25 %) | inside the spread |
| Final Haunt x5, Far World OFF | 7.797 [7.719 .. 7.875] -> 7.828 [7.719 .. 7.891] s (+0.40 %, 1/5) | 23.373 -> 23.318 G (-0.24 %, 4/5) | inside the spread |
| Westopolis x5, Far World ON, 1920x1080 | 38.750 [37.891 .. 39.109] -> 38.219 [37.812 .. 47.219] s (-1.37 %, 4/5) | 115.717 -> 114.393 G (-1.14 %) | inside the spread (one B outlier at 47.2 s) |
| Final Haunt x5, Far World ON, 1920x1080 | 15.125 [15.000 .. 15.281] -> 14.984 [14.844 .. 15.281] s (-0.93 %, 4/5) | 45.119 -> 44.999 G (-0.27 %) | inside the spread |

No gain is claimed: every range overlaps. Deterministic counters equal in every run of both arms (OFF state 6d9d956eec70 /
46e94ea3142c, ON state a19a7734a80a / 895a18932181). Peak working set, Far World ON 1080p: Westopolis 452.6-454.9 MiB
(step 14) vs 454.0-454.7 MiB (rv3), Final Haunt 453.0-454.4 vs 452.1-455.0 MiB: equal within the spread. The cost the
rule adds per frame: one 168-bit AND per split submesh, one test per co-located candidate per pass, one flag test per
glare submesh; at load, one placeless test per glare triangle on the worker threads.

### 6.6 Windowed 1920x1080, Far World ON: render thread, presentation stability, memory (MEASURED)

`perf_window.ps1` (exclusive coord reservation, after the user's live session ended; the run that overlapped the session
was stopped and discarded): the gate tapes played in a 1920x1080 window with `--far-world`, step 14 (A) vs rv3 (B),
interleaved A B / B A, 2 rounds per tape, `--perf-log` and `--telemetry`; summary `perf_summarize.ps1`
(`.build\ab\perf-window-rv3\summary_post.tsv`). Values per run, A | B:

| Tape | Metric | step 14 (A) | rv3 (B) |
|---|---|---|---|
| Westopolis | state (both arms equal) | 33bc733f6d75 | 33bc733f6d75 |
| | UI / render thread ("main-ui") cycles | 40.66, 44.10 G | 40.38, 39.54 G |
| | UI / render thread CPU | 13.75, 14.66 s | 13.66, 14.05 s |
| | process CPU | 70.6, 80.4 s | 73.6, 73.6 s |
| | present interval mean | 16.671, 16.667 ms | 16.686, 16.668 ms |
| | present interval sd | 0.374, 0.245 ms | 0.635, 0.244 ms |
| | present interval p99 | 17.15, 17.34 ms | 17.27, 17.16 ms |
| | intervals > 20 ms (of ~18,900) | 5, 0 | 22, 2 |
| | peak working set / peak private | 481.2, 478.0 / 373.2, 370.4 MiB | 478.8, 478.6 / 371.3, 363.4 MiB |
| Final Haunt | state (both arms equal) | 701b86d73c6c | 701b86d73c6c |
| | UI / render thread cycles | 16.20, 15.21 G | 14.97, 15.24 G |
| | UI / render thread CPU | 5.64, 5.94 s | 4.11, 5.27 s |
| | process CPU | 28.1, 30.1 s | 25.3, 27.1 s |
| | present interval mean | 16.681, 16.669 ms | 16.667, 16.671 ms |
| | present interval sd | 0.626, 0.286 ms | 0.138, 0.330 ms |
| | present interval p99 | 17.26, 17.29 ms | 17.04, 17.14 ms |
| | intervals > 20 ms (of ~7,200) | 8, 1 | 0, 2 |
| | peak working set / peak private | 474.0, 477.5 / 324.7, 323.5 MiB | 478.4, 481.1 / 322.6, 324.4 MiB |

Reading: every metric of B lies inside A's run-to-run spread or overlaps it; the presentation holds 60 Hz (mean 16.67
ms, p99 <= 17.3 ms) in both. Westopolis' rv3 r1 had 22 intervals over 20 ms against 5 / 0 / 2 in the other runs: one
run, not repeated in r2 (2), no claim either way with two rounds. No gain is claimed.

Not available from this build: the game-thread time of a windowed run (the windowed report lists no game thread; the
headless A/B of 6.5 measures it), the GPU frame time (the renderer leaves `gpu_frame_ms` empty in the telemetry; no GPU
timer queries), and retired instructions (no hardware-counter access without administrator rights). Cycles are
QueryThreadCycleTime.

## 7. V7, never nearer than the original (2026-12-01)

Design: `REGION_VIS.md` 4b. Branch `rewrite/ds-region-v7` from ds-integration aaf2ec5 (step 16). Exe
`.build\v7\ShadowTheHedgehog.exe`, md5 88e0067e5063bf915b0e1b5de4a7c762 (commit f3c1312; later commits change docs
only). Every run went through `.coord\coord.ps1 -Session ds-region-v7`; scripts in `.build\v7-scratch\`
(`v7_accept.ps1`, `recs.cmd`, `rep.cmd`, `d3.cmd`), runs in `.build\v7runs\`. Effective settings were read from each
run's own output (`result.json` env, the errata line, `[far-world] on: ... region rule on, V7 on|off`). MEASURED
unless marked.

### 7.1 Static (far_world_region_tests, every stage on the disc)

| Check | Result |
|---|---|
| Route oracle (r4-01 `route_oracle.py` ported): 26,567 layout points of 44 stages, the host's whole draw decision | **0 rows** on every stage (no triangle drawn nearer than its d_own) |
| The same oracle on step 16's drawing (`FAR_WORLD_ORACLE_NO_V7=1`, rows within 1,500 units) | 3,134 rows on 20 stages (Python r4-01: 2,866 on 19). Equal on 14 stages; the differences come from the host rules the Python re-statement leaves out or words differently (eye regions without backdrop-only blocks, local `_N_` / `_D_` details, backdrop layers only in the mask): stg0404 0 vs 177 (its rows are backdrop layers, never drawn outside the mask), 0501 927 vs 531, 0201 188 vs 100, 0401 141 vs 173, 0403 114 vs 117, 0202 134 vs 138 (INFERRED from the rule differences, not row by row) |
| Mad Matrix #312 (warp hole, raised 60) | all 16 triangles of block 90 `_O_` withheld (nearest 166, d_own 423) |
| Hub points farther than block 90's largest d_own (580 layout points) | nothing of block 90 withheld |
| Cosmic Fall + Westopolis, every layout point, triangles 5,000 units or more away | 0 withheld (24.2 million triangle-points drawn) |
| Near clusters | 92,382 triangles with d_own >= 1; each lies in a cluster whose bounds and d_own cover it; the pieces of every cut submesh hold exactly its triangles |
| Over-withholding (withheld with a cluster although farther than its own d_own) | 310,139 of 1,269,076 withheld triangle-points; worst 2.28 x d_own (cells of at least 128 units) |

### 7.2 Original compatibility and modern path

- Original compatibility (`-Env @('SHADOW_RETAIL_SHOE_JETS=1','SHADOW_ERRATA_E7=0')`, gate.ps1 in-process): **PASS 12 /
  12**, references untouched (`.build\gate\v7-original`); E7 constructed 0 in every run.
- Modern (`SHADOW_RETAIL_SHOE_JETS=1`): 10 / 12, the two differing checks are exactly step 16's state digests
  (Westopolis 3180204493e7, Final Haunt 4700079a19a9); every other check equal; E7 constructed 6 / 8 (> 0).

### 7.3 Far World ON = OFF (modern defaults)

| Recording | ON vs OFF | ON vs step 16 ON |
|---|---|---|
| Westopolis gate tape (`SHADOW_CHECK_LOG`) | 315 / 315 | 315 / 315 |
| Final Haunt gate tape | 119 / 119 | 119 / 119 |
| rec-west1, 3 jets / 4 jets | 239 / 239, 239 / 239 | equal |
| rec-play1 | every group but mission (84 lines differ in the mission pointer words only, as step 16) | equal |
| rec-madmatrix1 (the user's session) | 444 / 444 recorded checkpoints in both; ON = OFF on every line | - |

Westopolis and Final Haunt Far World ON captures (step 16's ten each): **byte-identical to step 16** (concatenated md5
02f4e31690e7 / cd1cde1c576b). V7 acts on Westopolis (rec-west1: 736 cut submesh draws, 11,041 pieces withheld) but
nothing it withholds is in view at those ten frames.

### 7.4 Mad Matrix pictures, 1920x1080 (`.build\v7runs\pics\`)

ON vs OFF mean picture difference (96x54, 0-255), every 60 frames from 11,400 (`on_vs_off_diff.tsv`):

| Frames | Before (V7 off, same exe) | After (V7) |
|---|---|---|
| 12,600 / 12,660 / 12,720 (the entrance) | 7.17 / 23.08 / 33.17 | **0.00 / 0.00 / 0.00** |
| 11,580 .. 13,020 | 1.55 .. 33.17 | 0.00 .. 0.03 |
| 11,520 | 0.23 | **0.13** (over the 0.1 limit) |
| 11,400 / 11,460 | 0.07 / 0.08 | 0.07 / 0.08 |

The panel is gone (`entrance_12600.png`, `entrance_12660.png`, `entrance_12720.png`: before / after / Far World OFF):
after = OFF. The one frame over 0.1 is 11,520 (0.13): small dark gaps beside the hub-side doorway (`g11520.png`). It is
not block 90: r4-01's run with block 90 skipped shows 0.20 there (`b3_s90_diff.tsv`); it is other cached land seen
through the doorway from the hub band, which V7 keeps (the eye is farther than its d_own).

**Bisect of frame 11,520** (V7 exe, `SHADOW_FAR_WORLD_SKIP_BLOCKS`, one run per group, ON vs OFF at 11,520;
`f11520*.cmd`, `pics\f11520.png`): skipping 1-30, 31-60 or 61-88: 0.13 (unchanged); 89-98: 0.00; 90: 0.11; 91: 0.13;
92-94: 0.13; 95-96: 0.13; 95-98: 0.02; **97-98: 0.02**. The residual is the red tower interior (blocks 97 / 98) seen
through the gaps beside the entrance doorway from the hub band, plus a trace (0.02) of block 90 beyond its d_own. It is
the D2 case (the interior and the hub see each other: separate spaces, V8, undecided), not a V7 case: the eye is
farther from those triangles than their d_own, so the original would show them from inside 97 / 98's own boxes at that
distance. The 0.1 limit at this frame therefore measures D2, not V7; the test was not weakened, the frame stays over the
limit until the user decides V8.

D2 (the interior and the hub see each other) is **not** changed by V7: 10.27 / 11.61 / 3.35 at 17,700 / 18,000 /
18,300, 7.25 / 8.87 at 21,900 / 22,800, 8.03 at 24,300 - the values r4-01 measured on step 16. r4-01's expectation that
V7 removes the near part of block 98's pillars from the lanes was INFERRED; with the interior's eye farther than the
hub towers' d_own nothing is withheld there. D2 stays a policy question (V8, undecided).

### 7.5 Speed (exclusive interleaved A/B against step 16 c6ad8117, `ab_summary.py`, median [min .. max])

| A/B | Game-thread CPU, step 16 -> V7 | Cycles | Verdict |
|---|---|---|---|
| Westopolis x10, Far World OFF | 20.656 [20.344 .. 20.797] -> 20.695 [20.562 .. 20.828] s (+0.19 %) | +0.28 % | inside the spread |
| Westopolis x5, Far World ON | 22.609 [22.391 .. 22.875] -> 22.750 [22.562 .. 22.922] s (+0.62 %, B lower 0/5) | +0.65 % | inside the spread |

Deterministic counters equal in every run of both arms. The first version (whole layer from a full split set while any
cluster was near) cost +10 % cache draws and +1.38 % game-thread CPU on Westopolis ON, **outside** the spread; the
piece version (only the cut submeshes) adds 0.6 % cache draws (4,801,563 -> 4,831,177). ON is still higher in every
round (0 / 5): no gain or parity claimed, inside the spread by the rule.

### 7.6 D3, the goal-side spiral (rec-madmatrix1 frame 24,300, `pics\d3_24300.png`)

One run per switch at frame 24,300 (Far World ON, V7 exe; settings read back from each run's `env.txt` / log; all runs
419 / 419 checkpoints). The current mask at the goal is {89, 97, 98} (r4-01), so the guest draws those and the cache
draws 90-96 among others.

| Run | Pink spiral | Red glow behind it |
|---|---|---|
| ON | yes | yes |
| `SKIP_LAYERS=0x6000` (`_G_`, `_GL_` off) | **yes** (bluish, without its bloom) | gone |
| `SKIP_BLOCKS=90..94` | yes | gone (the hub arch and its blue rig behind it appear) |
| `SKIP_BLOCKS=95,96` | **gone** (a small remnant at its foot) | yes |
| `SKIP_BLOCKS=89..98` | gone | gone |
| OFF | no (a small hook of guest land only) | no |

**Cause (MEASURED by the switches):** the spiral is land geometry (not glare) of the tube blocks 95 / 96, the red glow
is the glare of blocks 90-94; all are cached blocks outside the interior's mask, drawn by the host. It is not glare
alone, not an entity and not W-E. The tube lies outside the interior's boxes (V1 does not fire), is not co-located with
it (V5), its glare stands in its own region (V6), and the goal is farther from it than its d_own (V7 keeps it: the
original shows it from inside the tube's own boxes at that distance). It is the D2 case (separate spaces joined by the
tube, V8) plus beyond-far glare (V9); both are user decisions not taken, so **D3 is not fixed under V7** and nothing
was implemented for it.

## 8. V7 draw speed (2026-12-01, second pass; commit 9b87645)

Design: `REGION_VIS.md` 4b ("Draw cost"). Exe `.build\s2\ShadowTheHedgehog.exe`, md5 f4ad6f2358393c828031d09e0ee57dec.
Scripts `.build\v7-scratch\` (`build_w.cmd`, `ab.ps1`, `ab_env.ps1`, `accept.ps1`, `recs2.cmd`, `rep2.cmd`, `cmp.py`),
runs `.build\runs-s2\`, A/B `.build\ab\`. Every heavy job through `.coord\coord.ps1 -Session ds-region-v7`. MEASURED
unless marked.

### 8.1 What was tried, and what was kept (Westopolis tape, Far World ON, exclusive interleaved A/B, 5 rounds)

| Exe | Change | Game-thread CPU vs A | Cycles vs A | B lower in | Kept |
|---|---|---|---|---|---|
| f3c1312 (V7, previous agent) vs step 16 | - | +0.62 % | +0.65 % | 0 / 5 | - |
| s1 vs step 16 | two-level cluster test (`near_withheld`), tested point recorded by the build | +0.41 % | +0.75 % | 0 / 5 | yes |
| s1 V7 off vs s1 V7 on (same exe, `SHADOW_FAR_WORLD_V7=0` in A) | the rule's draw-time work alone | +0.00 % | +0.30 % | 3 / 5 | - |
| s2 vs step 16 | s1 + V7's resident data apart (`NearLayer`) + the per-submesh draw force-inlined | **+0.07 %** | +0.55 % | 3 / 5 | yes |

Reading (INFERRED from the table): the rule's own draw-time decisions cost nothing measurable (same exe, V7 off vs on:
+0.00 %); the remaining cycle difference to step 16 is in the noise of this machine (every A/B "inside the run-to-run
spread"; the audio thread's "native outside the mixer", which V7 never touches, moves +1.1 % to +2.9 % between the
same two exes). A control build of step 16's source in this tree was prepared but not run (the machine's memory was
held by another session for the time; cancelled, `.coord\log.jsonl` 214617-5c6bd2).

### 8.2 Static (far_world_region_tests)

| Check | Result |
|---|---|
| Route oracle (26,567 layout points, 44 stages) | **0 rows** (unchanged) |
| Grouped cluster test vs every cluster alone, every oracle point of every stage | **0 mismatches**; 23,031,839 single tests -> 9,634,558 (groups + their clusters) |
| Unit case: 40 x 40 clusters of mixed d_own, every point of a 83 x 90 lattice | equal; every cluster in exactly one group |
| Mad Matrix #312, hub points, Cosmic Fall / Westopolis from 5,000, near clusters, worst over-withholding | as section 7.1 (16 / 16, 0, 0, every triangle covered, 2.28 x d_own) |

### 8.3 Acceptance of 9b87645 (both validation paths, effective settings read from each run's output)

- Original compatibility (`SHADOW_RETAIL_SHOE_JETS=1`, `SHADOW_ERRATA_E7=0`, gate.ps1 in-process): **12 / 12**,
  references untouched; E7 constructed 0 in every run.
- Modern (`SHADOW_RETAIL_SHOE_JETS=1`): 10 / 12; the two differing checks are exactly step 16's digests (Westopolis
  3180204493e7, Final Haunt 4700079a19a9); E7 constructed 6 / 8.
- Far World ON = OFF: Westopolis tape 315 / 315, Final Haunt 119 / 119, rec-west1 239 / 239 (3 and 4 jets), rec-play1
  every group but mission (84 lines, the mission pointer words, as step 16), rec-madmatrix1 469 / 469 (this run's
  checkpoint count with budget 470 s).
- Same draws as f3c1312: Westopolis ON captures 10 / 10 byte-identical; Final Haunt 9 / 10 (f-1800: 1 pixel, 1 level);
  rec-madmatrix1 1080p ON 210 / 216 byte-identical, the other 6 differ in 3-8 pixels by 1 level. A control run of the
  f3c1312 exe itself now gives the same f-1800 as 9b87645 (`.build\runs-v7ctl`): the 1-level pixels are a property of
  the session's rendering, not of the code (INFERRED for the Mad Matrix six from the same pattern: <= 8 px, 1 level).
- Speed (exclusive interleaved, against step 16 c6ad8117): Westopolis x10 OFF **-0.08 % CPU** [20.539 -> 20.523 s]
  (cycles +0.01 %, B lower 4 / 10); Westopolis x5 ON **+0.07 %** (cycles +0.55 %, 3 / 5) and in a second run
  **-0.49 %** (cycles -0.18 %, 3 / 5). Every figure inside the spread: the goal (not slower than step 16 beyond the
  spread, ON and OFF) is met; no gain is claimed.

## 9. FW-T1, FW-T2, V10a (2026-12-01 / 02; commits 94fbe27, 88f4f54, 8ac5f45)

Exes: FW-T1 `.build\t1` (md5 94bf59103394d683e16938df7b3af461), FW-T2 `.build\t2` (071d158f1eaf63311939133310f7ac76),
V10a `.build\v10` (e03fcd2dfc8a316c95f1087a24bd5d4a). Runs `.build\runs-t1`, `runs-t2`, `runs-v10`, boot captures
`.build\boots`, picture sheets `.build\pics-t1`, `.build\pics-v10`, `.build\boots\sheet_dual`.

### 9.1 Acceptance of each commit (same procedure as 8.3)

| Commit | Original gate | Modern gate | Tapes ON = OFF | rec-west1 3 / 4 jets | rec-play1 | rec-madmatrix1 | Westopolis / Final Haunt ON captures vs step 16 |
|---|---|---|---|---|---|---|---|
| 94fbe27 FW-T1 | 12 / 12, E7 0 | step 16's digests, 10 / 12 | 315 / 315, 119 / 119 | 239 / 239, 239 / 239 | all but mission | 469 / 469 | 10 / 10; 9 / 10 (f-1800, 1 px, as 8.3) |
| 88f4f54 FW-T2 | 12 / 12, E7 0 | the same | the same | the same | the same | 469 / 469 | the same |
| 8ac5f45 V10a | 12 / 12, E7 0 | the same | the same | the same | the same | 469 / 469 | the same |

Far World OFF output is step 16's in every commit (the gate's screenshots, behaviour and audio equal the references).

| Speed vs step 16 (median, B lower in) | Westopolis x10 OFF CPU / cycles | Westopolis x5 ON CPU / cycles |
|---|---|---|
| FW-T1 | +0.11 % (4 / 10) / +0.26 % | +0.28 % (1 / 5) / +0.07 % |
| FW-T2 | +0.11 % (4 / 10) / -0.14 % | +0.14 % (2 / 5) / +0.46 % |
| V10a | +0.49 % (3 / 10) / +0.21 % | +0.07 % (2 / 5) / +0.01 % |

All inside the run-to-run spread.

### 9.2 FW-T1 (patterns)

- Static (`far_world_pattern_tests`): 42 stages with land patterns, 1,423 cached submeshes on a pattern, no world over the
  31-pair limit, every frame in texCM; Mad Matrix 178 submeshes (the census's count), all `s0403_knp*` on glare layers.
- Live: rec-madmatrix1 ON uses 16 ADBs (4 with every frame in the dictionary: the land ones), 1,977,330 submesh draws
  with a pattern frame. Pictures FW-T1 vs before (`pics-t1\mm_t1_vs_s2-0.png`): 61 of 216 frames differ, only in far
  cached land: 11,400 12,869 px (box y 39..172), 11,460 26,612 px (y 122..247) - the far data streams move frame to
  frame instead of standing still; 155 frames identical (no far pattern in view).

### 9.3 FW-T2 (dual)

- Static (`far_world_dual_tests`): land DUAL materials per stage equal the census (0402 51, 0301 38, 0201 20, 0503 17,
  0404 16, 0501 15, 0600 15, 0603 10, 0302 9, 0602 3, 0300 2); 205 MatFX sectors; 207 cached submeshes carry the pass;
  every layer's dual triangles equal the recount; blend pairs 5/6 x107, 5/2 x88, 1/2 x6, 1/5 x6; one second texture not
  in texCM (stg0603 `stg0603tn038`).
- Live, boot captures 1080p (`--boot-stage`, 80 s): the cache draws the pass (Sky Troops 189,508, Prison Island 42,014,
  Glyphic Canyon 37,873 dual draws), but at the boot views no cached dual land is in the picture: FW-T2 = before, byte
  for byte, on 0402 / 0301 / 0201 (10 frames each). The pass itself, with the cache drawing over the guest's own blocks
  (`SHADOW_FAR_WORLD_ALL=1`, Sky Troops frame 1,200, `boots\sheet_dual`): 397,236 px change, and the picture's mean
  difference to the guest's own drawing falls from 10.47 (before) to **1.83** (FW-T2): the cached land now looks like the
  guest's near land.

### 9.4 V10a (void zones)

- Static (`far_world_void_tests`): r4-02's table 7.3 reproduced (void 0403, 0610, 0611, 0614, 0617, 0618, 0800, 0802;
  every other fog-on entry a limit zone with r4-02's reason), with the 25 % bound (REGION_VIS.md 4e: Mad Matrix 20.6 %
  with block 68). `fog_contract_tests`: w = the lanes' easing (worst 7.6e-5 x 255), largest step 0.0099 per run across
  the zone sequence void -> both -> limit -> none -> void.
- Live: Mad Matrix classified void at the stage's first fog run (`[far-world] V10a stg0403: 1 void zone`), w 1.000;
  rec-madmatrix1 56,220 additive cache layer draws scaled beyond the guest far plane. Digital Circuit (limit, 69 / 87 %
  hidden) w 0.000: boot captures V10a = before byte for byte (10 / 10). Westopolis (limit, coloured): tape captures
  identical to FW-T2. Final Haunt: identical but the 1-px session pixel of 8.3.
- Pictures (`pics-v10\mm_v10_vs_t2-0.png`, 1080p): far land and glare darken toward black at the original far plane
  (17,760: 159,821 px change in the far band y 0..441; 24,300: 77,617 px, the far spires). rec-madmatrix1 ON vs OFF
  mean difference over 216 frames 1.40 -> 1.32; the remaining ON-OFF difference is D2 / D3 (the interior and the hub
  seeing each other; the spiral and the glow at the goal), which wait for V8 / V9.

## 10. V8b, separate spaces (2026-12-02; commit 0d3076c)

Design: `REGION_VIS.md` 4f. Branch `rewrite/ds-v8` from ds-integration 00254db (step 18 + presets). Exe
`.build\v8\ShadowTheHedgehog.exe`, md5 d9b0b185acd3838071c853765d3c7d50. Every heavy job through
`.coord\coord.ps1 -Session ds-v8`; scripts `.build\v8-scratch\` (`build.cmd`, `region.cmd`, `accept.ps1`, `recs.cmd`,
`recs_mm.cmd`, `compare.ps1`, `pixdiff.ps1`), runs `.build\runs-v8\`, route suite `.build\suite-v8\`, pictures
`.build\pics-v8\`. Effective settings read from each run's own output (`result.json` env, the errata line, `[far-world]
on: world cache ... V7 on, V8 on|off`, `[far-world] V8 <stage>: ...`). MEASURED unless marked.

### 10.1 Static (far_world_region_tests; ctest 34 / 34 of step 18's set)

Unit cases: the Mad Matrix shape (hub, puzzle room, free tube, interior, a warp pad with a box at each hole), the mouth /
portal assignment, the eye, block codes by nearest own box, a shortcut warp, no collision, the walkable test (own region
box only, never through a whole-stage box), triangle-box overlap, the layout reader. Census over every stage (787
archives, 26,567 layout points; rows of `FAR_WORLD_V8_CENSUS` in `.build\v8-scratch\v8_census_b2.tsv`):

| Stage | WARP_HOLE links | Walkable boxes / spaces / free | Separating pairs | Layout points that withhold | Withheld per point |
|---|---|---|---|---|---|
| stg0200 Digital Circuit | 12, 20 | 96 / 1 / 0 | none (both pairs in one space) | 0 | - |
| **stg0403 Mad Matrix** | 10, 12, 18 | 132 / 2 / 6 | **link 10** (#312 hub / #324 interior); 12, 18 in one space | 851 of 851 (816 hub-side points withhold 96-98, 35 interior points the hub's side) | 7,670-68,967 triangles (median 10,198) |
| stg0404 | 254 | 15 / 1 / 0 | none | 0 | - |
| stg0503 | 170, 255 | 52 / 1 / 0 | none | 0 | - |
| **stg0601 Black Comet** | 1, 2, 3 | 27 / 3 / 0 | **links 1, 2, 3** (its three areas are separate even in the plain box graph) | 1,264 of 1,264 | 17,022-38,317 triangles |
| stg0700 | 2 | 24 / 1 / 0 | none | 0 | - |
| every other stage | no warp hole | - | - | 0 | - |

Westopolis, Final Haunt, Cosmic Fall, Glyphic Canyon, Sky Troops: no warp hole; 0 triangles withheld at every layout
point (asserted by the test). Mad Matrix pinned by the test: hub blocks and 69 / 90 / 91 on the hub's side, 97 / 98 on
the interior's, 95 on none; #324 and terminal 4 (cmn #68) withhold the hub and none of 95-98; #312 and terminal 3 (cmn
#67) withhold 97 / 98. The V7 oracle with V8 in the draw decision: 0 rows on every stage. The three
`native_liveness_roots*` checks pass unchanged (host-only change; no regeneration needed).

How the criterion was decided (`FAR_WORLD_V8_DIAG=stg0403` prints, per BDT record, the collision touching it): with a
box counted walkable whenever any `_COLI` triangle touched it, Mad Matrix was one space (137 of 139 walkable); the only
collision touching the tube boxes 94-96 was block 89's single plane at y = -1,500 under the whole stage, active through
its whole-stage box. Counting a block's collision only where its own region box holds the point (03 section 6) gives
the two spaces above. No number was tuned.

### 10.2 Original compatibility and modern path

- Original (`-Env @('SHADOW_RETAIL_SHOE_JETS=1','SHADOW_ERRATA_E7=0','SHADOW_ERRATA_E8=0')`, gate.ps1 in-process):
  **12 / 12** (`.build\gate\v8-original`), every check equal to step 18's; every run's errata line E7 constructed 0, E8
  off.
- Modern (`SHADOW_RETAIL_SHOE_JETS=1`): 10 / 12, the two differing checks exactly the modern digests (Westopolis
  3180204493e7, Final Haunt 4700079a19a9); every other check equal to the references; E7 6 / 8, E8 on.

### 10.3 Far World ON = OFF (modern defaults)

| Recording | ON vs OFF | Same checkpoint file as step 18 |
|---|---|---|
| Westopolis gate tape | 315 / 315 | ON and OFF yes |
| Final Haunt gate tape | 119 / 119 | ON and OFF yes |
| rec-west1, 3 jets / 4 jets | 239 / 239, 239 / 239 | equal |
| rec-play1 (3 jets) | every group but mission (84 of 419 lines, the mission pointer words, as step 18) | equal |
| rec-madmatrix1, 3 jets (step 18's acceptance setting) | 469 / 469 | equal |
| rec-madmatrix1, 4 jets (the session's own setting) | 469 / 469: ON = OFF = ON with V8 off; **444 / 444 recorded checkpoints matched** in all three arms | - |

Westopolis and Final Haunt Far World ON captures: **10 / 10 and 10 / 10 byte-identical to step 18's**. Every ON run
printed `V8 on`; Westopolis and Final Haunt withheld 0 block-layer draws (no warp hole); rec-madmatrix1 538,902.

Finding (pre-existing, not V8): with 3 jets (`SHADOW_RETAIL_SHOE_JETS=1`, step 18's acceptance setting for this tape)
rec-madmatrix1 leaves the recording at checkpoint 11 (`[replay] checkpoints: 10 of 444 compared matched ... first
divergence: rng`, the same line in step 18's own `s18runs\mm-on-j3`), so that ON = OFF result compares two runs off the
user's route. With 4 jets (unset) it matches 444 / 444, as in V10a's runs. rec-west1 and rec-play1 leave their
recordings early in every arm, in step 18 too (rng); ON = OFF holds regardless.

### 10.4 Mad Matrix pictures, 1920x1080 (rec-madmatrix1, 4 jets; `.build\pics-v8\mm4\`)

Three arms of the same exe: before (`SHADOW_FAR_WORLD_V8=0`), after (V8), Far World OFF; every 60 frames from 8,700
(261 frames). Mean picture difference (96x54, 0-255) to OFF:

| Frames | Before - OFF | After - OFF |
|---|---|---|
| lanes 8,700-11,340 (the interior's pillar field above the lanes) | mean 0.75, max 2.90 (10,500) | mean 0.27, max 2.14 (8,700: hub glare, same space); 10,500 **0.06**, 10,800 **0.00** |
| entrance 11,400-13,020 (D1, V7) | max 0.12 (11,520) | **max 0.03**; 11,520 0.02 (V7's open frame) |
| puzzle rooms / tube 13,080-17,640 | max 10.98 | max 0.29 |
| interior 17,700-18,300 | mean 7.21, max 11.67 | mean 0.20, max 0.47 |
| interior 18,360-21,840 | max 7.98 | max 0.00 |
| interior 21,900-22,800 | mean 7.58, max 9.50 | mean 0.06, max 0.49 |
| the goal, 24,300 (D3) | 7.26 | 1.40 |
| whole series | mean 1.225 | **mean 0.068** |

Full size (pixels more than 8 levels apart, after vs OFF): 18,000 24,714 px (x 1147..1332, y 0..252: the tube's spiral
above the interior), 24,300 74,383 px (x 147..456, y 201..649: the spiral left of the goal), 10,800 436 px, 21,900 60
px. Grids before / after / OFF: `g10500.png`, `g10800.png`, `g11520.png`, `g12660.png`, `g17700.png`, `g18000.png`,
`g21900.png`, `g22800.png`, `g24300.png`: the hub's towers, the lane rigs and the hub's red glow are gone from the
interior's sky and from behind the goal; the interior's pillar field is gone from the lanes' sky.

D3 after V8b: the red glow (glare of 90-94, the hub's side) is gone; the pink spiral stays - it is the tube's own land
(95 = the portal, 96 = the interior's mouth; results 7.6), which V8b keeps by its definition (a passage belongs to
neither space, its mouth to the space it opens into). Whether the tube should also vanish from the interior is a
policy question beyond V8b (open).

### 10.5 Route suite (r4-01 `route_suite.py`; ON = V8, REF = step 18; `.build\suite-v8\`)

- Mad Matrix, 48 points (`points_0403_suite_v2.tsv`, the 30 Dark bombs last): **48 of 48 reached, FAIL 0**, guest ON =
  OFF for all 495 seconds; the Dark mission completes (the 30th bomb ends the stage). ON - REF (what V8 changes): 0 at
  11 points, 0.04-2.88 at 36 (the interior 96-98 withheld from hub-side points: bombs, sections, the entrance's sides
  1.29 / 1.55), **22.79 at the puzzle room** (979,536 px): step
  18 draws the interior's orange pillar field and data lines below the player there, V8 the black void the original
  shows (`v8_0403\sheet_on_ref-2.png`, frame 9,870); at the entrance's west side (1.55) the
  same field, top right, is gone.
  Terminal 3's room (cmn #67): ON - REF 0 - after V10a's black fog nothing of 97 / 98 is visible there on step 18 either
  (its ON - OFF 25.47 is the placement artefact: ONSKIP - OFF 0.06).
- Hero (`points_0403_hero.tsv`): HUD 0/4 -> 1/4 (capture 5,370) -> 2/4 (6,870) -> 3/4 (8,370), then the stage-end save
  dialog (9,870) in ON and REF with the same pictures (ON - REF 0-0.55); guest ON = OFF 165 / 165. As in V7's run (8.8)
  the fourth terminal counts between captures and the stage ends (INFERRED completed: the same sequence as 8.8); the
  suite marks the later points NOT-REACHED after the fall restart at the Espio talk point (8.4).
- Black Comet (`points_stg0601_snap.tsv`): 3 of 6 reached as on step 16 / V7; ON - REF 0 at every point (nothing V8
  withholds is in those views); the SECRETKEY point's ON - OFF 4.14 is r4-01's known far-content FAIL (8.1), unchanged.

### 10.6 Speed (exclusive interleaved A/B, ab_tape.ps1, A = step 18 83254e69, B = V8; game-thread CPU median [min .. max])

| A/B | A | B | B vs A | B lower in |
|---|---|---|---:|---:|
| Westopolis x10, Far World OFF (`SHADOW_RETAIL_SHOE_JETS=1`) | 20.508 [20.266 .. 20.563] | 20.500 [20.109 .. 20.844] | -0.04 % (cycles +0.11 %) | 3 / 10 |
| Westopolis x5, Far World ON | 22.344 [22.297 .. 22.656] | 22.453 [22.359 .. 22.547] | +0.49 % (cycles +0.33 %) | 1 / 5 |

Both inside the run-to-run spread (B's range lies inside A's); state digests equal in every round (3180204493e7 OFF,
c9f3c3058085 ON). Westopolis has no warp hole: V8b's draw-time work there is one ready-flag test per pass; on Mad Matrix
the space map took 3.3 ms on a worker (logged), and the draw adds one box test per pass and one AND per block layer.

### 10.7 V8c, passage blocks (commit a0afa74; REGION_VIS.md 4g)

Exe `.build\v8c\ShadowTheHedgehog.exe`, md5 3dcf08e353a6cd45e4a63bd1cf7ee215; runs `.build\runs-v8c\`, suite
`.build\suite-v8c\`, pictures `.build\pics-v8\v8c\`.

- Static: ctest 34 / 34. Passage blocks on the disc: stg0401 {40}, stg0403 {60, 94, 95, 96}, stg0906 {4}, stg0911 {6},
  stg9900 {2, 7-22} (stages whose collision acts only through a whole-stage box have none). Only Mad Matrix (and Black
  Comet's V8b) withhold anything at a layout point (asserted); Mad Matrix's 851 points now withhold 12,360-71,175
  triangles each (median 17,420), every one of them the tube 95 (and 94 / 96 where not in the mask). The goal (nrm #88)
  and #324 withhold 95 / 96, not 97 / 98. V7 oracle 0 rows. Deliberate test change: the V8b assertion "from #324 the
  tube's end 95 / 96 is not withheld" now expects them withheld (V8c's purpose).
- Original gate **12 / 12** (E7 0, E8 off, from the run output); modern 10 / 12 with 3180204493e7 / 4700079a19a9.
- Far World ON = OFF: Westopolis 315 / 315, Final Haunt 119 / 119 (files equal to step 18's), rec-west1 239 / 239 (3 and 4
  jets), rec-play1 all but mission (84), rec-madmatrix1 4 jets 469 / 469 (ON = OFF = V8 off; 444 / 444 recorded
  checkpoints matched in every arm; the 3-jet ON arm of this round was overwritten by the 4-jet one in the same folder,
  its OFF and V8-off arms equal step 18's). Westopolis ON captures 10 / 10 byte-identical to step 18; Final Haunt 9 / 10,
  f-1800 one pixel (125, 6) one level (5,5,6 vs 5,4,6): the known run-to-run capture variation of the step 18 record.
- Pictures (4 jets, after - OFF, 96x54): **24,300 (goal) 0.00** (V8b 1.40), **18,000 0.00** (V8b 0.47), 17,700 0.00,
  22,860 / 22,200 now equal OFF; whole 261-frame series mean 0.046 (V8b 0.068); entrance max 0.03 (11,520 0.02). Grids
  `pics-v8\v8c\g24300.png` and `g18000.png` (V8 off / V8b / V8b + V8c / OFF): the spiral left of the goal and above the
  interior is gone. The ride itself (`tube15045.png` .. `tube15270.png`, every 15 frames from 14,970 in
  `tube_on_vs_off-*.png`): the tube spiral is drawn while riding, ON = OFF (max 0.02), as the guest draws its mask.
- Route suite: Mad Matrix 48 / 48 reached, FAIL 0, guest ON = OFF 495 / 495, Dark mission completes; Hero as 10.5 (HUD to
  3/4, then the stage-end dialog, guest ON = OFF); Black Comet 3 of 6 reached, ON - REF 0 (SECRETKEY 4.14 known).
- Speed (exclusive, game-thread CPU median, B vs A; `.build\v8-scratch\ab_*v8c*.log`):

  | A/B | B vs A | B lower in |
  |---|---:|---:|
  | step 18 vs V8c, Westopolis x10, FW OFF | +0.65 %, repeat +0.53 % | 1 / 10, 2 / 10 |
  | step 18 vs V8c, Westopolis x5, FW ON | +1.20 %, repeat +0.84 % | 0 / 5, 0 / 5 |
  | same V8c exe, `SHADOW_FAR_WORLD_V8=0` vs `=1`, Westopolis x5 ON | **-0.14 %** (cycles -0.24 %) | 3 / 5 |

  The rule itself costs nothing measurable (same-binary control, which also switches the space job off). The ON A/B
  against step 18 is higher in every round (outside its spread); with Far World OFF no V8 code runs at all (no world
  cache), yet OFF is +0.5-0.65 % too. INFERRED: a difference between the two binaries (code layout), as the E8 record
  found between builds (VALIDATION_PATHS.md E8); not claimed inside the spread for ON.

## Open

- (First pass, resolved by V5 / V6 in section 6.) The arena's remaining cache picture: the hub's glow and underside
  around the corridor. Remaining after V5 / V6: 0.6-8.7 % of the arena picture (glare of hub blocks 26-35 inside their
  own regions, INFERRED) and 7.4 % at the corridor start (hub structure far ahead, INFERRED); see 6.2.
- V5's co-located areas in Air Fleet, Cryptic Castle, The Doom and Lost Impact, and V6's region light in Final Haunt,
  Black Comet, stg0700 and Prison Island are classified from the data, not from pictures along a route (no tapes there;
  boot views and Final Haunt's ten captures show no change).
- Air Fleet, Cryptic Castle, Cosmic Fall, Final Haunt withheld groups were classified from the geometry and the boxes,
  not from pictures along a route (no tapes).
- V3 (BlockChange) is exercised by no tape; the hook and its fallback are covered by code reading only.
- The symmetric case (corridor geometry seen from the hub) is handled by the same rule (97 / 98 inside the hub's lower
  boxes are withheld from hub eyes); not checked live (rec-play1 never stands in the hub).
- (Resolved by V8b, section 10.) V7's frame 11,520 (0.13 ON vs OFF) and D2: the interior and the hub no longer see
  each other; 11,520 is 0.02.
- (Resolved by V8c, 10.7.) D3: the hub's glow went with V8b, the tube's spiral with V8c; the ride still shows the tube.
- V8c build vs step 18: ON +0.8-1.2 % in every round although the same-binary control shows the rule at -0.14 %
  (10.7); INFERRED binary layout, not established.
- Black Comet: V8b withholds the other two areas from every layout point (10.1); no live route covers it beyond the
  suite's three reached points, where nothing in view changed.
- rec-madmatrix1 needs 4 jets to follow its recording (10.3); rec-west1 / rec-play1 leave theirs early in every build.
- V7 withholds a little more than the exact per-triangle rule (clusters; worst 2.28 x d_own); only Far World's own
  addition is affected, never the original's view.
