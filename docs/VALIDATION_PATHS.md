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
