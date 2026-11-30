# Sky Troops without sound effects (Far World ON): the sound fix

Branch `rewrite/ds-fix-sound`, from `rewrite/ds-integration` 786729c (worktree `H:\NukkoroGit-ds-fix-sound`).
Brief: `H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\FIX_BRIEF.md`.

## The report

The user played the step-7 image (md5 7c28bef1) with `--far-world`. In Sky Troops the sound effects were missing;
only voices and music played. Recording: `H:\NukkoroGit-ds-int\.build\crash-exit\rec1` (it ends in the separate
stage-exit crash, which another branch fixes).

Stage 402 is Sky Troops: the stage table (`distance-streaming-re\06-stage-load-flow\stage_table.tsv`) names it
`canyon2`, and the stage's own text (`fonts/stg0402/stg0402_EN.fnt`) has the Sky Troops lines ("blow his ships out of
the sky", the Black Arms soldiers). Its sound bank is `B73_NAZCA.mlt`: the 8 uploads, 4.37 MiB, are exactly the
Westopolis set with `B71_CITY` replaced by `B73_NAZCA` (Westopolis: 4.55 MiB). The banks were right.

## Root cause

Not an I/O or stage-load problem: a Far World one, present in Far World's own image before the I/O rewrite.

1. Objects register looping sound emitters in a global list (0x805824DC) through four wrappers - 0x801D3FD8,
   0x801D4168, 0x801D41F8, 0x801D4290 (50 call sites) - each node holding an id, a position and an **owner word**,
   the registering object (`mr r6, r31`). The ART GADGET base update registers its emitter through 0x801D41F8
   (call at 0x800E5454).
2. Every frame the list's flush 0x801D4650 calls Play3D 0x801D5764 for every node with its owner (duration 2). With
   an owner, Play3D first looks for that owner's channel (FindOwned 0x801D5E04) and refreshes it (keep-alive); only
   when it has none does it start one through PlaySE 0x801D5F14 and the allocator 0x801D5A18, which steals the last
   lower-priority or the oldest equal-priority channel of the 32 normal ones and silences it.
3. Far World spawns props (ART GADGET and the other B1 classes) at 8 times their authored range. In Sky Troops that
   is hundreds of objects (the replay: 258 far spawns), many of them with looping emitters. With more looping owners
   than 32 channels, each frame's flush stole channels from the previous owners, who then found no channel and stole
   again: the loops restarted every frame, and every one-shot effect (shots, explosions, the player's sounds) was
   stolen before it was heard. Music (ADX streams) and voices (their own path) do not use these channels.
4. In the original game those props do not exist until the camera is inside their authored range, so their emitters
   neither exist nor compete.

Evidence (replay of rec1, up to tick 2,690,000,000, before the stage exit; `.build\fix-scratch\runs`):

| run | SE requests | started | kept alive | without a channel | one-shots finished | held (fix) | audio.pcm md5 |
|---|---|---|---|---|---|---|---|
| step 7, 7c28bef1, ON | 71,389 | 71,272 | 20,563 | 117 | **18** | - | 2944c901a93f |
| Far World's own exe 21794d94, ON | 71,389 | 71,272 | 20,563 | 117 | **18** | - | 2944c901a93f |
| step 7, OFF (the original behaviour) | 175 | 175 | 21,196 | 0 | 139 | - | 25aa701faa61 |
| **fix, ON** | 162 | 162 | 31,075 | 0 | **130** | 60,715 | 87467aa191e4 |
| fix, OFF | 175 | 175 | 21,196 | 0 | 139 | 0 | 25aa701faa61 |

(The OFF runs diverge from the ON recording at 35 s - the random sequence differs with Far World off - so they are
the reference for the kind of numbers, not for equality.)

Per caller (diagnostic counters by Play3D / PlayFlags / PlaySimple and their return address, not committed):

| caller | id | step 7 ON: requests / started / kept | OFF | fix ON |
|---|---|---|---|---|
| flush 0x801D46CC | 0x1024 | 51,179 / 40,948 / 10,231 | 13,130 / 18 / 13,112 | 13,578 / 14 / 13,564 |
| flush 0x801D46CC | 0x733D | 34,558 / 25,728 / 8,830 | 6,270 / 8 / 6,262 | 12,883 / 10 / 12,873 |
| flush 0x801D46CC | 0x7343 | 5,601 / 4,099 / 1,502 | 1,556 / 2 / 1,554 | 4,168 / 2 / 4,166 |
| one-shot PlayFlags 0x8019ADCC | 0x6018 | 30 / **0** / 0 | 43 / 43 / 0 | 30 / 30 / 0 |
| one-shot PlayFlags 0x8019AE30 | 0x6011 | 15 / **0** / 0 | 4 / 4 / 0 | 10 / 10 / 0 |

Every one-shot of the stage started 0 times on step 7 (no channel survived long enough), and all of them start with
the fix. The loops are kept alive as in the original (a handful of starts, the rest refreshes).

Loudness of the mixed output in 5-second windows (RMS of `audio.pcm`, `.build\fix-scratch\rms.py`; the stage starts
at about 32 s): the last four windows are 3570 / 3688 / 3299 / 2356 on step 7, 3730 / 5937 / 7257 / 4588 with the
fix, 3718 / 7712 / 7986 / 5813 with Far World off.

### Bisection

Every frozen image gives the same numbers and the same `audio.pcm` as Far World's own exe (results in
`.build\fix-scratch\run_bisect.log`): step 1 .. step 7 and the ds-asyncio image e81416bf. No integration step
introduced it; it came with Far World's W-B entity range (far props spawned with their full behaviour, which
`ARCHITECTURE.md` 2.2 meant to exclude for "sound volumes" but which also covers the objects' own emitters). It was not
visible on the gate tapes: Westopolis has far fewer looping emitters (Far World ON there: 2,501 requests, 2,500
started, 0 without a channel), and the gate runs Far World off.

## The fix (commit 8c1a913)

A far entity makes no sound request until the original game would have spawned it (`orig_seen`).

- `gekko/native_se_manager.h/.cpp`: `se_manager::far_request_filter`, asked first by the three request owners
  (PlaySimple 0x801D59AC, PlayFlags 0x801D5894, Play3D 0x801D5764). True = the request is held: result 0 and
  `Report::far_held` + 1, nothing else (no request count, gate, table lookup or channel). Null with Far World off (one
  load and compare per request), so OFF is the original, bit for bit.
- `far_world/entity_range.cpp`: the filter, installed with the other W-B hooks when Far World is on. A request is held
  when it belongs to a live far life before orig_seen, found by
  - the owner word: a gadget object (its slot at object +0x28, as the gadget base reads it - 0x8015ABFC - and that
    slot's live object at +0x0C is the owner itself) or an enemy core (the existing core -> slot map);
  - for owner 0 from the gadget base update 0x800E5280 .. 0x800E56AC (its motion-event sounds, PlayFlags at
    0x800E5504 / 0x800E5600), the object in r31;
  - otherwise the enemy extents of the guest call chain (spawn, start-up / AI update, set task), as the randomness
    classifier already attributes draws.
  At orig_seen the entity's next flush finds no channel for it and starts one - what the original does when it spawns
  the object. Counted as "far world sound: N requests of far lives before orig_seen held" at exit.
- The SE manager's exit line gains "N held from far entities (Far World)".

Recorded deviation B13 in `docs/far-world/DEVIATIONS.md` (Far World ON only): before orig_seen a far entity is
silent. At that distance its positional volume made it (nearly) inaudible anyway (the AX report counts most of those
voices as muted), but each one held a channel.

## Regression test

`runtime/tests/far_world_sound_tests.cpp` (ctest `far_world_sound_tests`, reference interpreter, no game data): the
real W-B hooks and the real SE manager owners over a hand-built ART GADGET entry, slot and object:
(A) a far prop's Play3D / PlayFlags / PlaySimple requests and its base update's motion-event sound are held (result 0,
not counted as requests, no channel touched); (B) after orig_seen the same requests reach the manager; (C) other owners
and owner-less requests are never held; (D) a prop the original range spawned is never held; (E) Far World off installs
no filter.

## Acceptance

Image: release tree, MSVC 19.52, md5 **9886d9cc** (`.build\fix-scratch\exe\final`). Logs in `.build\fix-scratch`.

| check | result |
|---|---|
| Gate (`wt-fix-shoes\tools\native\gate.ps1`, `SHADOW_RETAIL_SHOE_JETS=1`) | **PASS 12/12**: Westopolis state 6d9d956eec70, audio c64ee7883f980f73, behaviour 1c58e3df08dd + `behaviour_diff --exact` PASS, 10 screenshots 5ff173d70e8e; Final Haunt state 46e94ea3142c, audio fa2abc800651039e (`gate_f1.log`, `.build\gate\f1\result.json`) |
| A/B Westopolis x10, exclusive, A = 7c28bef1 (step 7), B = 9886d9cc | process CPU median 20.641 s (A, 20.563 .. 20.797) vs 20.718 s (B, 20.547 .. 21.016), +0.4 %, inside the spread; all 20 runs state 6d9d956eec70 (`ab_f1.log`). With Far World off the change is one null-pointer test per sound request (about 1,900 in the tape) |
| Far World ON, Final Haunt | state **7ff58c2bb33f** (= reference; no far life requests a sound there: 0 held); 10 screenshots byte-identical to the step-7 run `png-fh-step7-r2` (the int7 set differs from that rerun of the same exe in `f-1800.png` only - the known one-pixel nondeterminism) |
| Far World ON, Westopolis | state **ee8af097ae62** instead of 81e84c534c31 - **changed on purpose**: 184,286 requests of far lives held (they were 293,114 keep-alives and 2,501 requests before, now 109,126 and 2,203), so the SE channels and the sound tables' per-frame counters in guest memory differ. The 10 screenshots are **byte-identical** to the step-7 set (`png-wp-int7`): nothing visible or gameplay-related changed. Far World OFF stays bit for bit (gate above) |
| Recording rec1 (stage 402), Far World ON | checkpoints 66 of 66 matched with the fix (stage, rng, player, mission, camera): the held requests change no gameplay. SE numbers in the table above; two runs identical (state 6124e21e4351, audio 87467aa191e4) |
| Tests (tests tree) | `far_world_sound_tests` (new), `far_world_start_rule_tests`, `setobj_contract_tests`, `far_world_backdrop_tests`, `stageload_native_tests`, landstream / landdisp / fog / errata / nio / io-callers / CRI / file API / asyncio sets, `native_liveness_roots` (all three), `native_wait_points`, `native_wait_points_retired_reach`: pass (`ctest.log`, `ctest2.log`; the last needed the tests tree's generator run). `se_manager_contract_tests`: PASS, 6,231 calls identical to the original instructions on the Lethal Highway MEM1 image (run by hand with the private image from `source\test_data\se-manager`, which this worktree's `test_data` does not hold: `se_manager_contract.log`) |

Liveness roots: unchanged (no new code literal; the two gadget-update bounds are value-only).

## Not covered

- Far entities' sounds made through other paths (an effect the far entity spawns that plays its own sound, a sound
  whose owner word is neither the object nor an enemy core) are not attributed. None showed up in the Sky Troops
  recording: with the fix every one-shot request started and none was left without a channel.
- The stage-exit crash at the end of the recording is another branch's (stageload-exit); all comparisons stop at tick
  2,690,000,000, before it.

## Part 2: the mute after Eggman's arrival (commit a37ab91)

### The second report

The user played step 11 (md5 85d5c0d6, ds-integration 81d1428, which contains d24413d) with `--far-world` for about
317 s of game time. In Sky Troops the sound effects went silent shortly after Eggman greeted them: a few homing
attacks were audible, then nothing. That session was not recorded.

### What the recording shows

rec1 reaches Eggman's arrival. Dialogue voice starts (AFS reads) are at stage frames 236, 1097, 1447 and 1709. At frame
1097 a burst of looping emitters (id 0x1024) starts at the same moment. On rec1, step 11 gives exactly the numbers and
`audio.pcm` (87467aa191e4) of the d24413d image, so nothing merged after d24413d changes the sound here. The full tape
to the stage end on step 11: 2,299 requests, 192 started, 0 without a channel; the 2,107 gated requests are the
stage-clear gate. Every one-shot starts. The mute does not happen within the 34 s of stage play the recording holds,
but the cause shows up as a trend in the channel occupancy.

Diagnostic SE trace (env-gated, not committed): every 50 frames the occupied channels and their priority. Looping
emitters run at priority 2 and one-shots at priority 1, and the allocator 0x801D5A18 steals only lower- or
equal-priority channels. Once priority-2 loops hold all 32 normal channels, **no one-shot can get a channel**: no
error and no thrash, just silence. Music and voices are unaffected.

Priority-2 loops on the 32 normal channels, rec1, stage frames:

| frame | 429 | 829 | 1029 | 1229 | 1429 | 1629 | 1829 | 2029 |
|---|---|---|---|---|---|---|---|---|
| d24413d (= step 11), ON | 5 | 10 | 15 | 22 | 22 | 20 | 23 | 25 |
| Far World OFF | 5 | 5 | 9 | 16 | 12 | 15 | 15 | 18 |
| a37ab91, ON | 5 | 5 | 9 | 16 | 14 | 14 | 17 | 17 |

Loops by id at frame 2079: on d24413d, 12 x 0x1024, 10 x 0x733D, 2 x 0x7343, 1 x 0x7346 (32 of 32 channels used);
with Far World OFF, 13 x 0x1024, 4 x 0x733D, 1 x 0x7346.

### Root cause

Who owns these loops (owner word -> layout slot -> class, diagnostic run): 0x1024 comes from **ART GADGET** and
**STICK** props, 0x733D / 0x7343 from **ART WORK** props. All are W-B-eligible props.

Far World's leave test replaces the original's out-of-range test 0x800C9D54 for every eligible entry, near and far
spawns alike: a prop stays alive until the player is 8 x its range (x 1.1, + 50) away. The original releases it at
100 x range + 50. The d24413d hold covered only far lives **before** orig_seen. A prop that has reached orig_seen, or
was spawned near, keeps its looping emitter running behind the player for the rest of its far life. Each one holds a
priority-2 channel (positionally silent, but holding it).

Sky Troops is full of these props (the Egg Fleet's ships around Eggman), so the count rises with every stretch of the
stage the player passes. In the original only those still in range count. The user's run went on far longer than
rec1, past the 32-channel ceiling, and from then on no priority-1 effect could start.

**Far enemies are not involved.** Every looping owner is a prop; the only enemy request seen from a far life was one
BK_SOLDIER one-shot, which was held before orig_seen. The fix is therefore independent of the `rewrite/ds-enemy-split`
work, which removes far life for enemies. That work touches `entity_range.cpp`; this branch changes only
`sound_held` and the new `beyond_original` there.

**Bisection:** this is Far World's W-B leave rule. Far World's own exe (21794d94) and step 1 already behave as step 7
on rec1 (part 1). Their channel thrash from far lives before orig_seen hides this second effect, so it can only be
seen once the first hold is in.

### The fix

`sound_held` (`far_world/entity_range.cpp`) also holds a request of an eligible live entity while **no player is
within the original's out-of-range radius**: 100 x range + the margin at r13 + 0x3270 (50), with
`NativeObjectRange::out_of_range_radius` and `every_player_outside`. It is never applied to an entry flagged
never-out-of-range (0x800). The original would have released such an entity, so it makes no sound request either.
Counted as "N of lives kept past the original's release held" in the exit line.

rec1 with a37ab91 (exe 51eeda89), Far World ON: 163 requests, 163 started, 20,486 kept alive (Far World OFF: 21,196),
0 without a channel, 133 one-shots finished. 60,715 requests held before orig_seen and 10,588 past the release.
Checkpoints 66/66. Two runs identical (state d3f124200650, audio 9f596a5c3ae2). The loop occupancy follows the
original (table above).

Regression test `far_world_sound_tests` (F): a prop spawned by the original range and a far prop after orig_seen are
held with the player at 1060 (outside 1000 + 50) and pass again at 1040.

Deviation B13 (`docs/far-world/DEVIATIONS.md`) now also covers this case.

### Not verified

The mute itself was not reproduced: rec1 ends at 66 s and peaked at 25 of 32 channels on the d24413d image. A
recording of the user's route past the point where the sound died would confirm it: Sky Troops, the same mission, from
the stage start until at least 30 s after the effects go silent, recorded with `--record` on step 11 or later.

### Acceptance (a37ab91, exe md5 51eeda89)

| check | result |
|---|---|
| Gate, `SHADOW_RETAIL_SHOE_JETS=1` | **PASS 12/12**, the same references as part 1 (`gate_f2.log`) |
| A/B Westopolis x10, exclusive, A = 7c28bef1, B = 51eeda89 | CPU median 20.555 s (20.500 .. 20.703) vs 20.492 s (20.375 .. 20.641), -0.3 %; all 20 runs state 6d9d956eec70 (`ab_f2.log`) |
| Far World ON, Final Haunt | state **7ff58c2bb33f** (the reference; nothing held there), 10 screenshots identical to `png-fh-step7-r2` |
| Far World ON, Westopolis | state **40bbebafa398** (d24413d: ee8af097ae62; reference 81e84c534c31), **changed on purpose**: 80,990 more requests held past the original's release; keep-alives 28,523 (Far World OFF, the gate tape: 34,623; d24413d: 109,126). 10 screenshots identical to `png-wp-int7` |
| Tests | `far_world_sound_tests` (with F) and the part-1 set pass (`ctest3.log`); `se_manager_contract_tests` PASS by hand with the private image (`se_manager_contract2.log`) |
