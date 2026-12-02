# GUN Fortress torch lights: the dark frame in five (erratum E8)

User report 2026-11-18: "torch-like light having some issues in Gun Fortress. They are flickering". User request
2026-12-01: find the torch light sources in the original stage data and their controllers, remove the cause of the
flicker so the torches give steady light, keep colour, average brightness, attenuation and flame animation, touch no
other light or effect, verify in game at 1080p.

Evidence levels: VERIFIED = measured in a run or read from the data / code at the cited address; INFERRED = reasoned,
not measured. Branch `fix/gf-torch` (from ds-integration aaf2ec5 = step 16).

## 1. The torch light sources (VERIFIED)

**Template.** The torches' light is the Particle3D effect template `plasmalight` of GUN Fortress's stage effect bank
(`stg0600/stg0600_fx.one` member `STG0600_FX.EFD`, bank name `stg0600_fx`, file md5 9ce5663b...), at file offset
0x4710: type 5 (Particle3D), id 72, texture `bs0000spark01` of archive `stg0600_fx`, blend 1 (additive), colour ARGB
FF FF FF FF, common flags 0x800 (local space), particle life 4.0, speed 0, size 1.0, block flags 0x1 (the element never
dies of age), max particles 1, element life 60, emission rate 1.0. Particle program (template +0x48): op 1 texture
flip-book (2 x 2 cells, start cell 0, 3 frames, interval 1 + 1 x random), then op 6 (size). The same template exists,
byte for byte at the same parameters, in the banks of stg0501 (Air Fleet), stg0610, stg0611, stg0800 and stg0801;
those copies name their own archive (`stg0501_fx`, ...) in the texture block. No other Particle3D template on the
disc has max particles 1 with a particle life below 8 except `energywall` (life 0, a different template).

**Elements in the game (trace `SHADOW_E8_TRACE`, user's savestate `gun-fortress-torch-flicker.gekkostate`, 224.36 s,
180 frames).** The Particle3D draw 0x80433DA8 runs 44 times every frame: 26 `energywall` (id 36) elements and 18
`plasmalight` elements. Each torch is 3 `plasmalight` elements (three crossed quads, emitter axes
(0.139, 0.844, 0.518), (0, 0.139, -0.990), (-0.122, -0.917, 0.380)); vtable 0x8053DAB0, bucket 5 (the glare
bucket), flags 0x3. World positions (centre of record 0's quad):

| torch | elements | position (x, y, z) | dark-frame phase (frame index mod 5) |
|---|---|---|---|
| A | 80B21320 80B216B0 80B21A40 | (-10101, -486, -5552) | 0 |
| B | 80B27050 80B276F0 80B27890 | (-10104, -486, -5353) | 1 |
| B' | 80B27B00 80B27E60 80B281F0 | (-10104, -486, -5353) | 1 (a second instance at the same place) |
| C | 80B26530 80B26A50 80B283C0 | (-10275, -486, -5656) | 3 |
| D | 80B29160 80B29910 80B29CA0 | (-10444, -486, -5355) | 4 |
| E | 80B2A480 80B2BEB0 80B2C240 | (-10450, -486, -5555) | 2 |

So 5 torch places, 6 effect instances, 18 elements; the three elements of a torch share their phase, the torches are
staggered over the five phases (B and B' together). On screen (picture below) a torch is the cyan fork-shaped lamp
post; its glow is the glare pass of these additive quads.

**Controllers.** Element update 0x804341D0 (Particle3D: calls the base update 0x80427E2C, then writes one 0x98-byte
quad record per live particle at element +0x13C: 4 RwIm3DVertex of 0x24 bytes, xyz + RGBA + uv) -> base update
0x80427E2C (emission 0x80428338, then the particle step 0x80428044, natively owned and proven equal to the original),
draw 0x80433DA8 (Im3D branch: one RwIm3DTransform + RenderPrimitive per list node, record i for node i, i < max
particles). The launching object was not traced (the savestate starts after the launch; the 20 s of the user's tape
that replays launch no id 72): OPEN.

**Age curve (VERIFIED, 3,240 lamp draws).** Size 15 x 3 x 15 at every age, unit colour and record colour FF FF FF FF
at every age: the light does not fade or grow over the particle's life. The flame animation is the texture cell: age
1 and 2 cell 0 (uv 0..0.5, 0..0.5), age 3 cell 1, age 4 cell 2 (342 draws) or cell 1 (306 draws: the random
interval).

## 2. The cause (VERIFIED in the run; same on the console: INFERRED)

The base update emits first (0x80428338: nothing while count == max particles) and steps after (0x80428044:
age += dt, removed when age > life + 0.0001). With max 1, rate 1.0, life 4.0 and dt 1.0 per 60 Hz frame:

| frame | emit | ages after the step | drawn |
|---|---|---|---|
| n | 1 particle | 1 | quad (cell 0) |
| n+1 | none (full) | 2 | quad (cell 0) |
| n+2 | none | 3 | quad (cell 1) |
| n+3 | none | 4 | quad (cell 2 or 1) |
| n+4 | none (still full at emit time) | 5 > 4.0001: removed | **nothing** |
| n+5 | 1 particle | 1 | quad |

Trace: every lamp element has `count 0` on exactly one frame in five (36 of 180 frames, every gap 5 frames). On
screen: the torch's glow region (41,060 pixels at 1080p) has mean luma 39.6-41.5 on lit frames and 25.4-25.8 on the
dark frame, period 5 (series in section 4). A 12 Hz flicker.

The console: the order emit-then-step is inside one function of the game (0x80427E2C), the parameters are the
template's, and the effect clock is dt = (60 / hz) x frames elapsed (EffectTask 0x801D2318), 1.0 per frame at 60 Hz.
So the original game on a console at 60 Hz has the same dark frame (INFERRED: not checked against console footage).
At 50 Hz (PAL, dt 1.2) the ages are 1.2, 2.4, 3.6 and the particle dies at 4.8: 3 lit + 1 dark, period 4 (INFERRED from
the same code). The user plays at 60 Hz.

## 3. The fix: E8, in the draw only

Rejected first idea (emit after the step, so the dying particle is replaced in the same frame): a new particle draws
the gameplay random generator (MT19937 0x805E1894, shared with enemies and every other effect; docs/effects/particles.md
1.5 / 1.7: the emission's speed and the flip-book's random interval, which the trace shows taking both values -
INFERRED that every emission calls it). Emitting every 4 frames instead of every 5 would shift
GUN Fortress's whole random stream: gameplay changes. Rejected.

E8 (`runtime/src/gekko/game_errata.cpp`, `particle3d_draw_entry`; constants in `game_errata.h`), a hook at the
Particle3D draw 0x80433DA8:
- **Identity (data, not the stage):** the element's template (element +0x124 - 0x2C) must be named `plasmalight`,
  type 5, id 72, texture block `bs0000spark01` / `stg0600_fx`, particle life 4.0, max particles 1, rate 1.0, and
  element +0x120 must be that template's particle block. Anything else declines at once (the original draw runs).
- **Dark frame:** count 0, list head 0, element alive and not guarded: quad record 0 still holds the age-4 quad the
  update wrote on the previous frame (the update writes records only for live particles), so E8 sets the list head to
  a non-zero word for the call and the original draw draws record 0 once. Held, not invented: the last flame cell.
- **Average brightness:** the torch is now lit on 5 frames of 5 instead of 4; E8 scales the quad's vertex R, G, B by
  4/5 (alpha untouched) on every frame of a torch, so the light averaged over a cycle is the original's (the eye
  integrates a 12 Hz flicker: Talbot-Plateau). The four ages have the same size and colour (section 1), so 4/5 is the
  exact ratio. The fixed glare chain is not linear in principle; measured, the cycle mean moved by +0.14 % (below).
- **Guest state:** the original draw runs nested in the caller's own frame (`guest_call_in_frame`, return address the
  caller's), so the stack words it writes are the original's; after it E8 restores the list head and the 12 colour
  bytes. Guest memory after the draw is the original's bit for bit (unit test below); the emission and the random
  stream are untouched. Only the extra Im3D transform / render on the dark frame reaches the renderer (RwIm3DEnd
  clears its slot as on every frame).
- **Kept:** colour (uniform R, G, B scale: chromaticity unchanged), attenuation (same quad, same size, same additive
  blend, same glare pass), flame animation (the same cells at the same ages; the dark frame shows the age-4 cell).
- Switches: `SHADOW_ERRATA_E8=0` leaves it out, `SHADOW_ERRATA=0` leaves every erratum out. Exit report:
  `E8 on, plasma-lamp draws N, dark frames held N`. Diagnostics (non-shipping image only): `SHADOW_E8_TRACE=<file>`
  (every Particle3D draw and every effect launch), `SHADOW_ERRATA_E8_SCALE=<num>/<den>`.

## 4. In game at 1080p (VERIFIED)

Same savestate, the gate image (gf1, shipping build), `--native-output 1920x1080 --native-screenshot-stride 1
--native-screenshot-count 80` from frame 20, `SHADOW_ERRATA_E8=0` (before) and default (after). Effective settings
from each run's own exit line: before `E8 off, plasma-lamp draws 0, dark frames held 0`; after `E8 on, plasma-lamp
draws 2700, dark frames held 540` (18 elements x 150 frames, one in five held). Measured by
`.build/gf-scratch/measure.py`.

**Nothing else changed:** across all 80 frames, the pixels that differ between before and after are 41,060 of
2,073,600 (1.98 %), all in one box x 1088..1284, y 88..328 - the torch's glow. Every other pixel of every frame is
identical: the red corridor wall lights, the ceiling lamps, the HUD, Shadow (standing; his shoe jets were not lit in
this window), the subtitles.

![changed pixels](assets/gun-fortress-torches/changed_pixels_mask.png)

Glow region, mean luma (Rec. 709) of the changed pixels per frame (frames 20..99; the first 30):

    before 40 40 41 41 26 40 40 42 41 26 40 40 41 40 25 40 40 41 40 26 40 40 41 41 25 40 40 41 41 26
    after  37 37 38 37 37 37 37 38 38 38 37 37 38 38 37 37 37 38 37 37 37 37 38 38 38 37 37 38 37 37

| | before (E8 off) | after (E8 on) |
|---|---|---|
| mean over 80 frames (16 full cycles) | 37.43 | 37.48 (+0.14 %) |
| min / max per frame | 25.41 / 41.51 | 36.95 / 38.15 |
| mean R, G, B | 22.63, 41.40, 41.67 | 22.63, 41.48, 41.64 |

The remaining 1.2-luma ripple after the fix is the flame animation (the texture cells), as in the lit frames before.

![10 frames, before (top) and after (bottom)](assets/gun-fortress-torches/strip_before_after.png)

The dark frame (frame 29) before and after:

![before](assets/gun-fortress-torches/frame_dark_before_half.png)
![after](assets/gun-fortress-torches/frame_dark_after_half.png)

## 5. Tests and validation

- `game_errata_tests` (E8 part): the real draw 0x80433DA8 on its original DOL words in the reference interpreter,
  with stand-ins for the render-state and Im3D calls. Original: the lit frame draws the quad, the dark frame draws
  nothing (the bug reproduces). E8: both draw it, R, G, B scaled 4/5, alpha kept, the dark frame from record 0; the
  element, its record and the stack bytes after the draw equal the original draw's. Air Fleet's copy (archive
  `stg0501_fx`), `energywall`, another name and another id: drawn exactly as the original (no scale, no hold).
  `SHADOW_ERRATA_E8=0` installs no hook. Passed.
- Gate on both paths and the speed A/B (`docs/VALIDATION_PATHS.md`, E8 section): original path 12/12 with
  `SHADOW_ERRATA_E7=0 SHADOW_ERRATA_E8=0`; modern path 10/12 with exactly step 16's modern digests; E8 off vs on in
  the same exe, Westopolis x10: no cost (median -0.5 %).
- CTest (step 16's set, 31 tests): 30 pass, including `game_errata_tests` and the three `native_liveness_roots*`;
  `native_wait_points_retired_reach` cannot run in this fresh tests tree (it reads
  `.build/tests/generated/recomp_pruned.csv`, which this tree has not generated); not related to E8.

## 6. Open

- The object that launches the torches (the set-layout class) is not traced.
- The scale assumes the 60 Hz effect step; at 50 Hz the hold still removes the dark frame but the cycle mean would rise
  by 1/15 (3 lit + 1 held at 4/5 instead of 3 lit + 1 dark).
- Merge seams: `game_errata.h/.cpp` (E8 block after E7), `shadow_main.cpp` errata line (E8 appended), the three
  `extract/liveness-roots*.txt` (0x80426680 added), `game_errata_tests.cpp` (E8 block).
