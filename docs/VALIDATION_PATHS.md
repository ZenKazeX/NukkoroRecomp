# Two validation paths (user, 2026-12-01)

The game ships with deliberate fixes of original-game bugs (errata, `docs/GAME_ERRATA.md`). Some of them change
guest memory. Validation therefore has two independent paths. Neither weakens the other.

| Path | Errata that change guest memory | References | Acceptance |
|---|---|---|---|
| Original compatibility | OFF (`SHADOW_ERRATA_E7=0`) | the original gate references, never re-stamped | gate 12/12, bit for bit |
| Modern PC (default play) | ON | the same references for behaviour, audio and screenshots | behaviour, audio and screenshots equal; deterministic; Far World ON = OFF on the recordings; memory differs only where an approved erratum explains it |

**Effective settings are checked on every run**, from the run's own output: the gate's `result.json` `env`, and the
errata stats line in `stdout.log` (`E7 BK_SOLDIER constructed N`; 0 when E7 is off, because its hook is not
installed). A comma-joined `-Env` once dropped `SHADOW_ERRATA_E7=1` silently and gave a false acceptance; the
acceptance script (`.build/int-scratch/step16_accept.ps1`) now prints the count beside every result.

## Step 16 (ds-integration 410eb3f, exe md5 c6ad8117)

Original compatibility (`SHADOW_RETAIL_SHOE_JETS=1`, `SHADOW_ERRATA_E7=0`): gate **12/12**; E7 constructed 0 in every
run.

Modern PC (`SHADOW_RETAIL_SHOE_JETS=1`, E7 on by default):
- Gate checks: 10 of 12 equal to the original references - behaviour (`behaviour_diff --exact`), audio PCM, 10
  screenshots, Final Haunt audio. The two differing checks are the state.json memory digests: Westopolis
  3180204493e7 (original 6d9d956eec70), Final Haunt 4700079a19a9 (original 46e94ea3142c). E7 ran (Westopolis 6
  soldiers, Final Haunt 8).
- Determinism: a second run gives the same digests (3180204493e7, 4700079a19a9), equal to the activation branch's
  act30 runs too.
- Far World ON = OFF: Westopolis tape 315/315, Final Haunt tape 119/119, rec-west1 239/239 with 3 jets and with 4
  jets, rec-play1 every group but mission (the mission manager's pointer words, unchanged from step 15).
- Speed vs step 15 (gate settings): Westopolis x10 -0.76 % CPU, Final Haunt x5 -0.39 % (inside the spread).

## E8 (fix/gf-torch 00c90e0, exe gf1 md5 164d1f7e)

E8 (GUN Fortress torches, `docs/GUN_FORTRESS_TORCHES.md`) acts in the Particle3D draw and leaves guest memory as the
original's; it touches only stg0600_fx's `plasmalight` elements, which the gate stages do not have. Its switch for the
original path is `SHADOW_ERRATA_E8=0`; the errata line counts `E8 on|off, plasma-lamp draws N`.
- Original compatibility (`SHADOW_RETAIL_SHOE_JETS=1`, `SHADOW_ERRATA_E7=0`, `SHADOW_ERRATA_E8=0`, `gate.ps1` called
  in-process with an array `-Env`): **12/12** (`.build/gate/gf1-original`); every run's line: `E7 BK_SOLDIER
  constructed 0`, `E8 off, plasma-lamp draws 0`.
- Modern (`SHADOW_RETAIL_SHOE_JETS=1`, E7 and E8 on): 10/12, the two differing checks exactly step 16's modern digests
  (Westopolis 3180204493e7, Final Haunt 4700079a19a9); behaviour, audio and the 10 screenshots equal the original
  references; lines `E7 BK_SOLDIER constructed 6 / 8`, `E8 on, plasma-lamp draws 0` (no torch in the gate stages).
- Speed, Westopolis x10, exclusive: the same exe with E8 off vs on (single `-Env` values): median CPU 20.508 s vs
  20.414 s (E8 on -0.5 %, inside the spread 20.34-20.77). Step 16 (c6ad8117) vs gf1, gate settings, two runs: medians
  20.492 / 20.813 s and 20.492 / 20.688 s, with 4 + 2 rounds of gf1 near 22.3 s; since E8 itself costs nothing in the
  same binary, that difference is between two builds (INFERRED: code layout / machine noise), not the hook.
- Tooling note: `ab_tape.ps1` passes `-Env` to `run_tape.ps1` comma-joined through `powershell -File`, and run_tape
  then reads `A=1,B=2` as one variable `A` with value `1,B=2`: a two-value `-Env` loses the second variable. Seen live
  (an "E8 off" arm ran with E8 on); caught from the errata line.

## Step 18 (ds-integration bdb2665 = step 17 e0760f4 + fix/gf-torch be1f4ab, exe md5 83254e69)

Merge: no textual conflicts; the three `extract/liveness-roots*.txt` hold both 0x80426680 (E8) and 0x80571C00
(step 17), LF kept. Build + CTest (step 17's set, 34 tests): 34 pass, including `game_errata_tests` (with the E8 block)
and the three `native_liveness_roots*`. Script and logs: `.build/int-scratch/step18_accept.ps1`, `step18_accept.log`,
`step18_compare.ps1`, `step18_extra.ps1`.

Original compatibility (`SHADOW_RETAIL_SHOE_JETS=1`, `SHADOW_ERRATA_E7=0`, `SHADOW_ERRATA_E8=0`; result.json env shows
all three): gate **12/12** (`.build/gate/int18-original`); every run's errata line `E7 BK_SOLDIER constructed 0`,
`E8 off, plasma-lamp draws 0`.

Modern PC (`SHADOW_RETAIL_SHOE_JETS=1`, E7 and E8 on; every run's line `E8 on`):
- Gate 10/12; the two differing checks are step 17's modern digests (Westopolis 3180204493e7, Final Haunt
  4700079a19a9); every other check equals the original references. E7 6 / 8 soldiers; E8 0 lamp draws (no torch in
  the gate stages).
- Determinism: a second run gives the same digests (3180204493e7, 4700079a19a9), equal to step 17's.
- Far World ON = OFF: Westopolis tape 315/315, Final Haunt tape 119/119, rec-west1 239/239 with 3 and with 4 jets,
  rec-madmatrix1 469/469, rec-play1 every group but mission (84 of 419 lines, as in step 17). Every checkpoint file
  and every recording's state.json is byte-equal to step 17's.
- Far World ON screenshots: Westopolis 10/10 equal to step 17's. Final Haunt: f-1800 differs from step 17's stored
  capture in one pixel by one level (125, 6); a repeat of step 17's own exe now gives the same file as step 18
  (`png-fh-int18-r2-s17` = `png-fh-int18-r2-s18` = `png-fh-int18`), so it is run-to-run capture variation, not the
  merge (the same kind as `docs/far-world/WA_NOTES.md`'s one-pixel case).
- Torches: the user's GUN Fortress savestate loads in step 18. 80 consecutive 1080p frames from frame 20, E8 off vs on
  (lines `E8 off, plasma-lamp draws 0` / `E8 on, plasma-lamp draws 2700, dark frames held 540`): 41,060 changed
  pixels, all in the glow box x 1088..1284, y 88..328; glow mean luma 37.43 off / 37.48 on, per frame 25.41-41.51 off,
  36.95-38.15 on. All 160 captures are byte-equal to the gf-torch gf1 captures.

Speed (exclusive, `ab_tape.ps1`, game-thread CPU medians; all inside the run-to-run spread):

| A/B | A | B | B vs A | B lower in |
|---|---|---|---:|---:|
| step 17 vs 18, Westopolis x10, FW OFF, gate settings | 20.453 [20.250 .. 20.703] | 20.477 [20.375 .. 20.938] | +0.11 % | 1/10 |
| step 17 vs 18, Final Haunt x5, FW OFF, gate settings | 7.641 [7.594 .. 7.672] | 7.625 [7.453 .. 7.750] | -0.20 % | 2/5 |
| step 17 vs 18, Westopolis x5, FW ON | 22.500 [22.438 .. 23.031] | 22.906 [22.344 .. 23.234] | +1.81 % | 2/5 |
| the same, repeated | 22.875 [22.375 .. 22.953] | 22.781 [22.562 .. 22.828] | -0.41 % | 3/5 |
| step 18 E8 off vs on, Westopolis x10 (one `-Env` per arm, 4 jets) | 20.734 [20.516 .. 20.953] | 20.688 [20.641 .. 20.938] | -0.23 % | 4/10 |

The gf-torch tree's 1.0-1.6 % against step 16 does not reappear: step 18 vs step 17 is inside the spread, and E8 off
vs on in one binary is -0.23 % (every arm's E8 state read from its own errata line). So that gap was between two
builds (INFERRED: layout / noise), not the hook.

## E7's memory differences (MEASURED, step 16)

Method: the same exe, tape and settings with E7 on and off (`SHADOW_ERRATA_E7=1/0`), the differing 64 KiB blocks
dumped (`--dump`), and the full heap log (`SHADOW_HEAP_LOG_FULL=1`) to name the allocation that last owned each
differing byte. E7 is the only variable and both runs are deterministic, so every difference is caused by E7. The
differing blocks are the same ones the gate runs show.

- **Westopolis:** 18 bytes, all inside 2 BK_SOLDIER objects (allocated by `BK_SOLDIER__create` 0x8018CAD0): the
  look-at byte +0x359 (0 instead of a stale value) and +0x370..+0x377 beside it, 0 with E7 and stale bytes without.
  INFERRED: the head look-at state the byte gates (not traced). No other memory differs.
- **Final Haunt:** 210 bytes. 3 are inside soldiers (+0x359 and its neighbours). The other 207 are float data in
  memory allocated by fn_80037690 (72 bytes), the RpWorld update buffer of TOneFileAsync (67), fn_80487b38 /
  fn_80487cac (34, 180-byte blocks), fn_80059510 (17), fn_800c8a90 (10) and the PJS effect task (7).
  INFERRED: downstream of the soldiers' head orientation (bone and frame matrices, effect positions); not traced
  one by one. None of it reaches behaviour, audio or the gate screenshots.

Scripts and data: `.build/int-scratch/step16_accept.ps1`, `.build/s16runs/mem-*` (dumps in `stdout.log`, heap logs
`*.heap.txt`).

## V8b (rewrite/ds-v8 0d3076c, exe md5 d9b0b185; docs/far-world/REGION_VIS_RESULTS.md section 10)

- Original compatibility (`SHADOW_RETAIL_SHOE_JETS=1`, `SHADOW_ERRATA_E7=0`, `SHADOW_ERRATA_E8=0`, gate.ps1 in-process):
  **12 / 12**, every check equal to step 18's; errata lines E7 constructed 0, E8 off.
- Modern: 10 / 12, the two differing checks exactly the modern digests (Westopolis 3180204493e7, Final Haunt
  4700079a19a9).
- Far World ON = OFF: Westopolis tape 315 / 315, Final Haunt 119 / 119 (both files equal to step 18's), rec-west1 239 /
  239 with 3 and 4 jets, rec-play1 every group but mission (84 lines), rec-madmatrix1 469 / 469 (3 jets, as step 18; and
  4 jets, where the replay matches the recording 444 / 444). Westopolis / Final Haunt Far World ON captures 10 / 10 and
  10 / 10 byte-identical to step 18.
- Note: with 3 jets rec-madmatrix1 leaves its recording at checkpoint 11 (also on step 18); use 4 jets (unset) to follow
  the user's route.
- Speed vs step 18 (exclusive): Westopolis x10 OFF -0.04 %, x5 ON +0.49 %, both inside the spread.
