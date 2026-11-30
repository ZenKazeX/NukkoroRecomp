# Fog: the stage fog, native (ds-fog, 2026-11-29)

Piece **fog** of the native rewrite of the distance and streaming systems (`distance-streaming-re\REWRITE_BRIEF.md`).
Branch `rewrite/ds-fog`, base `rewrite/far-world` 7fe994a. Evidence: `distance-streaming-re\05-fog\README.md`
(sections cited as "RE n"), `fog-colour-intel\NOTES.md`. Function list: `INVENTORY.md`.

## 1. What is native

`runtime/include/gekko/native_fog.h`, `runtime/src/gekko/native_fog.cpp` (namespace `gekko::fog`), 64-bit C++20, no
guest pointer arithmetic beyond the guest's own addresses.

**Pure rules** (no guest memory, usable by any caller):

| rule | original | what it is |
|---|---|---|
| `ease(entries, active, input)` | TFogSet exec 0x8016A9B8..0x8016AC0C | the per-frame ease, bit for bit: float32 `fadds` sums seeded with the current values in entry order, `fdivs` by `(float)(k + 1)`, `fmuls 0.02`, one-rounding `fmadds(0.98, x, p)` in FPSCR[NI] mode (or IEEE when NI is clear), the near clamp (NaN kept), the colour lanes as integers averaged with `divw` and truncated by `fctiwz` (NI: invalid -> 0x80000000), the first-ready substitution (1, 30000, 1) |
| `entry_active` | 0x8016A858..0x8016A864 | an entry is active iff a mask word meets the area set (areas 0..127) |
| `event_far_of(word)` | EventScr_Tick 0x80174254..0x80174288 | the far plane a command sets from +0x44 as the tick reads it: `(float)(s32)word` when `> 1` |
| `fog_path`, `event_path` | sprintf at 0x8016A5E4 / 0x80174528 | `stgNNNN/stgNNNN.fog`, `event/eventNNNN.scr` |
| `GxFogDevice` | RW GC driver 0x80498990 / 0x80498A80 / 0x80498AF8 / 0x80498B64, Get 0x804984E4.., 0x804986B8 | the driver's fog state block (0x805E42D0 +0x10..+0x30), each handler's result, and the GXSetFog parameters it issues (`GxFogCall`: type, startz, endz, nearz, farz, colour) - the latching rule of RE 5.3 and the hardware-fog leak (FOGCOLOR / FOGTYPE arm GX fog while the RW flag is off) |

**Guest owners** (`gekko::fog::install`, 12 hooked entries, each the whole function): TFogSet ctor / exec / dtor, the
selection, ClearOutputs, the fog manager (BuildPath, Release, RequestLoad; Get and Init run natively inside the owners
 and are not hooked: Init is an inlined leaf, Get's hook collided with PIXELTORGB's HLE slot), the .fog completion, the event .scr completion, Event_Start, Event_End. They work on guest memory and call the game's own callees in the original
order, as `bl` / `bctrl` call them (r1 unchanged, the original return addresses): RwCameraSetNear/FarClipPlane, the RW render
state Set / Get through RwGlobals +0x20 / +0x24 (so the lifted build's device-surface owners and the scaffold serve
them as before), Task::Task / ~Task, operator delete, RwFree, the file system getter and the TBGRead request. The
camera / land manager getters are read from their caches when set (they then do nothing else) and called otherwise.

**Far World seam**: `set_run_observer` - the native exec reports each run that passes its gates (twice per frame in 2P,
as the original), at the point of the original FOGCOLOR read-back, with the 24 flags it computed, the .fog data, the
task and the first-ready flag. The RW driver registers its E5 step there (`RwDriver::e5_run`); without the native owner
the driver keeps W-C's read-back path (r23 / sp + 0x10 at 0x8016A9B4). Either way E5 never writes guest memory.

## 2. What is proven

`runtime/tests/fog_contract_tests.cpp` (CTest `fog_contract_tests`, labels `reference;native-contract;errata`): two
reference-interpreter machines load the PAL main.dol; the native one has the owners installed. Each case writes the
same scene into both, runs the function from its entry, and compares the game's statics [0x80500000, 0x80600000), the
test objects, the caller's stack from the entry r1 up (all of MEM1 outside the callee's own frame for the first cases),
r3 where the function has a result, f14..f31 (both paired-single halves), and the ordered calls to the stand-ins with
their arguments. Everything else runs the real game code (SetNear / SetFar, the TBlockManage area test, the getters,
memset, MSL sprintf, the word swap).

Input domains:
- **exec**: 2000 single runs with 1..24 random entries (masks over areas 0..167 incl. the designers' "all areas",
  near / far / start / end from plausible, extreme, negative and denormal values, `on` in {0, 1, 2, -1}, random
  lanes), random visibility in both TBlockManage buffers, random camera planes (near below 1), random FOGCOLOR words,
  first-ready flag, gates (state 0 / 1 / 2, event freeze), NULL TBlockManage, a FOGCOLOR Get that writes nothing,
  FPSCR[NI] on / off, random caller r31; plus 80 sequences of 300 consecutive frames from the first ready frame (the
  ease, the lane stall, convergence). The observer's flags are compared with the flags the original left at its
  sp + 0x10.
- **small owners**: 150 scenes x 14 functions: manager states 0 / 1 / 2, data present / absent, cache / guard bytes,
  request accepted / refused, stage ids -49..11999, random 960-byte .fog images (NaN, < 1 and >= 1 ends), NULL `this`
  and delete flags with any sign for the dtor, .scr images with 0..13 commands and a NULL buffer, event ids 0..9999,
  saved far planes incl. a signalling NaN.
- **GX fog device**: 300 sequences of 40 random state changes on the original RenderStateSet / Get / internal enable,
  with and without a current camera (FOGENABLE only: the other two dereference it untested), from random initial
  blocks (custom end flag set or not, types 0 / 1).
- **EventScr_Tick far rule**: 400 words (every +0x44 value on the disc, its byte-reversed forms, extremes, random)
  through the original tick with every other action off.

Negative controls (`gekko::fog::testing::Fault`, each must be caught): unfused ease, lanes rounded to nearest, no near
clamp, first frame ignored, clear colour in lane order, the .scr completion swapping +0x44, the driver decoding
FOGCOLOR as RGBA. Results: section 6.

E5 (`far_world::FogErratum`, W-C's code, unchanged): on Westopolis' entry the guest's +0x24 lane stalls at 51 (the
original's word), E5 reaches the authored (0, 50, 150) and the +0x20 end 3500; the haze policy defaults equal W-C's.

## 3. What is installed

**Installed by default** (system.cpp, after the shoe jets): the 12 owners. `SHADOW_NATIVE_FOG=0` leaves the original
guest code (the A/B baseline); then E5 steps from the read-back as in W-C. Default image: tape gate 12/12; not slower
(the game thread spends 27 % less on the fog than with the original code; section 6).

## 4. Errata and switches

| switch | what | default |
|---|---|---|
| `SHADOW_ERRATA_E5` | E5 (D1 channel order, D2 no stall, D3 the +0x20 end) renderer-only, from the active entries of each gated run | on with `--far-world`; `=1` alone; `=0` / `SHADOW_ERRATA=0` off (W-C, unchanged) |
| `SHADOW_ERRATA_E6` | E6 = D4: the authored event far planes (event8001 50000, event8004 15000) | on with `--far-world` (W-C's behaviour, kept), off otherwise; `=0` / `=1` override either way; `SHADOW_ERRATA=0` all off. It changes guest state (camera far -> frustum, on-screen tests), so it is never on in the default game. |
| `SHADOW_NATIVE_FOG` | the native owners | **on**; `=0` runs the original guest code |
| `SHADOW_FAR_HAZE_CAP`, `SHADOW_FAR_HAZE_BLACK_CAP`, `SHADOW_FAR_HAZE_START_MAX` | the haze policy hooks (`far_world/haze.h` HazePolicy): cap at the horizon (clamped to 0.95), the cap for black-fog stages, the latest start share | unset = W-C's values (0.35, 0.35, 0.9): no change |

E6 inside the native owner: the owner of 0x8017438C applies `errata::event_script_loaded_entry` before its swaps (one
owner per address; the declining hook is used only without the native owner).

## 5. Contracts that differ from the original on purpose

- **The stack is reproduced, not a contract.** The first gate run with the owners installed differed in one word of
  the game thread's stack (0x80F4E7F8: the owner had used `guest_call`, which builds an extra frame, and wrote no
  LR save word); the gate digests all memory, and dead stack words are read by later code. Every owner now leaves the
  original's frames word for word (prologue, saved registers, locals, conversion words, the frames of the getters
  and memset it reproduces) and calls the game's callees as `bl` / `bctrl` do; the oracle compares the whole stack.
- **FPSCR status bits** are not updated (no reader; docs/NATIVE_MSL_MATH.md census); volatile registers differ at
  return (ABI).
- **The area test** (0x8003AA58 mode 1) is read natively, areas 0..127 only (a pure read; 128..167 reach only the
  original's own frame). Seam with ds-landstream: `gekko::fog::area_visible` reads TBlockManage `+0x44` (current
  buffer index) and `int16 visible[area]` at `+0x48 + buffer * 0x150 + area * 2`; if landstream changes that layout
  this function must follow.
- **sprintf** is the game's MSL sprintf, called as the original calls it (`fog_path` / `event_path` are the same
  strings for host use).
- **The getters** are read from their caches when set (the original getter then has no other effect).

Kept on purpose (original bugs that reach guest state, RE 12 (e)): D1-D3 in the guest word (E5 fixes them renderer
side), D4 (E6, off), L1 (areas 128..167, NULL TBlockManage), L2 (clear alpha = caller's r31 low byte, the dtor's flag
byte), L3 (the hardware-fog leak in `GxFogDevice`), L4 (2P double ease, one fog state), L5 (first firing command per
tick: the tick is the original's), L6 (stale completion: the completion owner is the original's rule).

## 6. Results and open items

**Oracle** (`fog_contract_tests`, tests tree, cl 19.52, 2026-11-29): exec 2000 cases + 80 sequences of 300 frames,
0 mismatching; small owners 150 scenes x 14 functions, 0 mismatching; GX fog device 300 sequences x 40 states,
0 mismatching; tick far rule 400 words, 0 mismatching; E5: guest lane stalls at 51, E5 colour (0, 50, 150), end 3500.
Negative controls caught: UnfusedEase (65 mismatching), RoundedLanes (107), NoNearClamp (5), IgnoreFirstReady (38),
ClearInLaneOrder (131), SwapEventFar (20), DeviceColourRgba (50). `game_errata_tests`: 0 failures.

Found while proving: the exec saves f26..f31 with `stfd` + `psq_st` (GQR0) and restores them with `psq_l` + `lfd`,
so a ps1 half that is not a single comes back rounded. The native owner leaves FPRs untouched; the two agree for every
value the game keeps in a non-volatile FPR (singles - paired-single results and `lfs` loads). Domain of the test:
singles in both halves.

**Tape gate** (release tree `.build\release`, lifted, cl 19.52; `wt-fix-shoes\tools\native\gate.ps1` - this
repository's copy lacks `tools\behaviour_layout.txt` - with `-Env SHADOW_RETAIL_SHOE_JETS=1`):

| run | result |
|---|---|
| owners off (`SHADOW_NATIVE_FOG=0` today; the default then) | PASS 12/12 (`.build\gate\fog-off`) |
| owners on, first build (Init hooked) | FAIL: startup refuses a hook on 0x8016A734, an inlined leaf -> Init carried by the getter |
| owners on, `guest_call` version | 10/12: behaviour, audio, screenshots equal; both state digests differ in ONE word, 0x80F4E7F8 (the game thread's stack: no LR save word, guest_call's extra frame) -> every frame word reproduced |
| owners on, frames reproduced, calls through s1 `call_guest` | FAIL: execution fault at 1.3 s (no production entry rearm) -> `guest_bl` |
| **owners on, final (`eedd119`)** | **PASS 12/12** (`.build\gate\fog-on4`): Westopolis state 6d9d956eec70, audio c64ee7883f980f73, behaviour 1c58e3df08dd + exact diff, screenshots 5ff173d70e8e, Final Haunt state 46e94ea3142c, audio fa2abc800651039e |

**A/B timing** (`ab_tape.ps1`, exclusive, interleaved ABBA; the same exe, A `SHADOW_NATIVE_FOG=0`, B `=1`; shoe jets
default). ON and OFF produce the same state in every run (Westopolis e0a60c4f3296, Final Haunt f95128aae2d3).
Medians, B vs A:

| image | tape, rounds | CPU s | cycles | wall |
|---|---|---|---|---|
| eedd119 (getter hooked) | Westopolis x5 | +0.55 % (B higher 5/5) | -0.03 % (2/5) | 0.00 % |
| eedd119 (getter hooked) | Westopolis x10 | -0.31 % (3/10) | +0.00 % (6/10) | -0.05 % (4/10) |
| eedd119 (getter hooked) | Final Haunt x10 | -0.30 % (3/10) | +0.26 % (5/10) | +0.32 % (6/10) |
| **e3e9f39 (final)** | Westopolis x10 | +0.39 % (6/10) | +0.15 % (7/10) | +0.32 % (7/10) |
| **e3e9f39 (final)** | Final Haunt x10 | -1.42 % (5/10) | -0.20 % (5/10) | -0.25 % (5/10) |

The sign flips between runs of the same code: the scatter is the machine's (about +-0.4 %), not the fog. The first
run's one-sided +0.55 % did not repeat.

**Game-thread profile** (GEKKO_SELF_SAMPLE, 100 us, Westopolis, one exclusive run per arm, final image; a sample counts
when any frame of its stack is a `gekko::fog` function or one of the original fog functions `fn_8016A4EC .. 8016AD3C`,
`fn_8017438C / 80174480 / 80174500`, callees included): **ON 87 of 40,479 samples (0.215 %), OFF 120 of 40,520
(0.296 %)**. The owners cost the game thread about 27 % less than the code they replace (fewer calls: the area test,
the getters and memset are native; the stack writes are a few dozen stores).

One cost was found and removed on the way. Hooking FogMgr_Get 0x8016A8AC put it into the same HLE filter slot as
PIXELTORGB 0x80492F10 (`Cpu::hle_slot_of`; the run's "HLE filter: 22 of 827 hooked slots shared" line). A shared slot
sends every call that hashes there to the slow lookup. Get is no longer hooked (every owner runs it natively), and the
final image has the baseline's 21 shared slots.

**Decision: installed by default** (`e3e9f39`). Gate of the default image: **PASS 12/12** (`.build\gate\fog-default`),
with the same reference hashes as above.

Open:
- The RW driver scaffold's fog cases are a transcription reviewed equal to `GxFogDevice`, not wired to it (R5 deletes
  the scaffold; the model is the native state it should take).
- The device-start fog defaults (0x804981E8) are read from the words but not run as an oracle.
- EventScr_Tick stays guest code (its other actions belong to the event manager, ds-stageload); its far rule is
  proven as a library function.
- E6 is not exercised by the gate tapes (events 8001 / 8004 are not on them).
- Clear-colour E5 substitution and the haze per-stage look (black stages) are W-C's / user decisions; the policy hooks
  only make them settable.
