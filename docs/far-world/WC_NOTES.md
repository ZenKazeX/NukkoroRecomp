# Far World W-C: host render distance and fog as thin haze (as built, 2026-11-29)

Branch `rewrite/far-world-render`, worktree `H:\NukkoroGit-far-render`. Scope: ARCHITECTURE.md 2.4 (renderer side)
and 2.5. Evidence: `distance-streaming-re\INDEX.md`, areas 03 / 04 / 05, `fog-colour-intel\NOTES.md` (rounds 1-8,
decision of 2026-11-28). Scratch: `H:\ShadowTheHedgehogDiskGC_Extract\far-world-scratch\render`.

## 1. How to enable

- `--far-world` on the command line (one flag, `Options::far_world` in `shadow_main.cpp`; other packages add the same
  flag, merge = keep one). It calls `LiftedRender::set_far_world(true)` and turns erratum E6 on (ds-fog kept this;
  `SHADOW_ERRATA_E6` overrides, `docs/distance-streaming/fog/README.md` section 4).
- Switches: `SHADOW_ERRATA_E5=0` (the haze keeps the guest's colour, still capped), `SHADOW_ERRATA=0` (E5 off);
  `SHADOW_ERRATA_E5=1` turns E5 on without Far World; E6: on with `--far-world`, `SHADOW_ERRATA_E6=0` turns it off, `SHADOW_ERRATA_E6=1` turns it on without Far
  World, `SHADOW_ERRATA=0` all off.
  Haze look (ds-fog policy hooks, `far_world/haze.h` HazePolicy): `SHADOW_FAR_HAZE_CAP`, `SHADOW_FAR_HAZE_BLACK_CAP`,
  `SHADOW_FAR_HAZE_START_MAX` (unset: the values below).
- Off (default): every new path is behind `far_world_` / `e5_on_` / `fog_e5_` (driver) or `packet.far_world`
  (renderer); the only always-run additions are `fog_word()` (returns the old 0 / 1 for `fog_mode == kFogLinear`) and an
  atomic store of the output height in `LiftedRender::set_output_aspect`.

## 2. Design as built

### 2.1 Render distance and depth (ARCHITECTURE 2.4)

- **Infinite reverse-Z.** `frame_math.h projection_of`: a perspective camera with `far_plane = +inf` maps depth as
  `near / z` (m22 = 0, m23 = n), the limit of the existing reverse-Z mapping; the float depth buffer keeps its relative
  precision at any distance. `renderer.cpp`: with `packet.far_world` every perspective pass (and the view's
  `view_projection`) uses it. The guest near plane is kept.
- **Canvas depth.** Canvas (2D) draws carry the game's screen z of its own finite camera. On an infinite view their
  depth row is scaled by `(f - n) / f` (`canvas_depth_scale`), which maps a screen z exactly onto `n / d`, so the lens
  flare's glow quad still tests against the right depth. Applied to the scene pass's anchor and region placements
  (the HUD-only passes have no depth target).
- **Horizon (host far distance).** `RwDriver::far_world_view` (frames.cpp), at every in-stage camera bracket: the box
  around every record of the stage's BDT (TBlockManage `[0x8051DFA8]` +0x34; count +0x40, records +0x44, 0x20 each),
  read from guest memory; horizon = max(guest far, distance from the eye to that box's farthest corner)
  (`far_world::horizon_of`). It drives the haze end and the culling API. The guest camera +0x80 / +0x84 / +0x88 are
  only read, never written.
- The guest's own culling (RW sector walk, atomic spheres, the 13 game frustum tests) is untouched.

### 2.2 Host culling API (for W-A and W-B): `runtime/include/far_world/far_render.h`

```cpp
far_world::HostView v;                        // eye, right / up / forward, displayed window (Hor+), near,
if (far_world::view(viewport, &v)) {          // guest_far, horizon, pixels_high; published per in-stage bracket
    far_world::CullQuery q;                   // min_pixels (default 1), use_horizon (default true)
    far_world::Visibility s = far_world::classify_sphere(v, centre, radius, q);
    far_world::classify_box(v, min, max, q);  // Visible / OutsideFrustum / BeyondHorizon / TooSmall
    float px = far_world::projected_pixels(v, centre, radius);   // screen size for LOD selection
}
far_world::enabled(); far_world::stage_extent(); far_world::eye_distance(v, p); far_world::view_depth(v, p);
```

- Published by the driver (game thread) at each in-stage camera bracket, keyed by the view index (1P: 0; 2P: 0, 1);
  readable from any thread (copied under a mutex). `clear_views()` exists for a stage change.
- Conservative sphere-against-cone test on the displayed picture (the game's window widened to the output by
  `render::displayed_window`), the near plane, the horizon (optional) and a screen-size cut (optional).
- Pure host code in `shadow_runtime_common` (compiled in every tree), so callers in either tree link.
- Unit check (standalone, cl 19.52): `far-world-scratch\render\mathcheck\check.cpp`, all checks pass (frustum,
  horizon, box, screen size, E5 convergence, haze planes).

### 2.3 Fog errata and haze (ARCHITECTURE 2.5)

- **E5 (D1-D3), renderer only.** Step point (with the native fog owner, `SHADOW_NATIVE_FOG=1`: the owner's run
  observer at the same point, `gekko/native_fog.h`, with the flags it computed): the FOGCOLOR read-back
  `bctrl 0x8016A9B4` (lowered to
  `render_state_get`); its only caller is TFogSet's exec after its gates. r23 = the task (vtable 0x8052C84C checked),
  sp + 0x10 = the 24 active flags 0x8016A788 has just computed (the guest's own predicate, not re-implemented).
  Entries come from the fog manager 0x80581230 +4. `far_world::FogErratum::step`: float lanes R = +0x26, G = +0x25,
  B = +0x24 (D1), eased with the guest's 0.98 / 0.02 rule without truncation (D2), starting at the target on the
  stage's first ready frame (or its first fog-on frame); the +0x20 end eased like far from 30000 (D3). Twice per frame
  in 2P, like the guest. A new task pointer resets it; `e5_refresh` keeps it valid only while that TFogSet is alive in
  the same stage. The guest's FOGCOLOR word, easing, planes, +0x1809 and clear bytes are untouched (gate, section 4).
- **Haze** (`RwDriver::far_fog`, applied at the end of `recipe()` and `layer_recipe()`, idempotent): only where the
  guest fogs (FOGENABLE, the layer flags, +0x1809), so localized fog stays localized. Colour = E5's; planes =
  `[share * H, H]` with H the horizon and share = the authored fog start / E5's end (clamped to 0..0.9); density capped
  at 0.35 (`kHazeCap`, carried in the fog colour's alpha byte with `Recipe::fog_mode = kFogCapped`). Black-fog
  stages get at most 35 % black. Without E5 state for the stage (no .fog) the guest colour stays, still capped.
- **Additive draws** fog toward black: `fog_word(recipe, dst)` = 3 when the destination factor is One (One/One,
  SrcAlpha/One: the `_K_` layer, PTank lamps, environment passes); the shaders (mesh / particles / immediate.hlsl)
  scale the share by the cap and use black. Word 1 (GX) runs the old arithmetic unchanged.
- **Clear colour**: `camera_clear` with the colour pointer 0x8057E760 (RenderStart) takes E5's colour; the stalled
  guest bytes stay.
- **E6 (D4), guest state, on with `--far-world` (`SHADOW_ERRATA_E6=0` / `=1` override).** HLE (declines) at
  0x8017438C's entry (or, with the native fog owner `SHADOW_NATIVE_FOG=1`, inside that owner): each command's +0x44 whose
  little-endian value is >= 1000 is stored in the order the tick reads (event8001: 50000, event8004: 15000).
  Deliberate departure from a blanket swap: event1001's 1 / 48 / 516 / 0xDBDBCC are not far planes (a far of 48
  would make the guest cull the scene away) and stay as the GC reads them. New liveness root 0x8017438C (the three
  roots files regenerated with `liveness_roots.py --out`; the only change is that line; the guest-data literals
  are `// liveness-roots: value-only`). Recorded in `docs/GAME_ERRATA.md` (E5, E6).

## 3. Files

New: `runtime/include/far_world/far_render.h`, `runtime/include/far_world/haze.h`,
`runtime/src/far_world/far_render.cpp`, `runtime/src/far_world/haze.cpp`, this file.
Changed: `CMakeLists.txt` (2 sources), `runtime/lift/render/{frame.h, frame_math.h, renderer.cpp}`,
`runtime/lift/render/shaders/{mesh, particles, immediate}.hlsl`, `runtime/scaffold/rw_driver/{rw_driver.h,
render_states.cpp, pipelines.cpp, frames.cpp}`, `runtime/include/gekko/{game_errata.h, lifted_render.h, system.h}`,
`runtime/src/gekko/{game_errata.cpp, lifted_render.cpp}`, `runtime/src/shadow_main.cpp`,
`extract/liveness-roots{,-lifted,-game}.txt`, `docs/GAME_ERRATA.md`.

## 4. Gate with Far World OFF

Build: release preset (lifted renderer, shipping), cl 19.52, `.build\release`. A = HEAD 5d39d4d before any change
(`.build\exeA`, md5 6c4be6f0); B = this branch (`.build\exeB`, md5 4e45027e). Gate = `wt-fix-shoes\tools\native\gate.ps1`
(script and references identical to this tree's; this tree lacks `tools\behaviour_layout.txt` and
`tools\behaviour_diff.py`), through the coordinator. Logs: `H:\NukkoroGit-far-render\.build\gate_A.log`,
`gate_B.log`; results `.build\gate\A\result.json`, `.build\gate\B\result.json`.

| check | A (HEAD) | B (this branch, OFF) |
|---|---|---|
| Westopolis state.json | e0a60c4f3296 | e0a60c4f3296 |
| Westopolis audio.pcm | ac085fd173059dd6 | ac085fd173059dd6 |
| Westopolis behaviour.jsonl | 4d900f221003 | 4d900f221003 |
| behaviour_diff --exact vs gate-base | exit 1 | exit 1 |
| Westopolis 10 screenshots | 5594d30591cb | 5594d30591cb |
| Final Haunt state.json | f95128aae2d3 | f95128aae2d3 |
| Final Haunt audio.pcm | 09b284bc876c36ed | 09b284bc876c36ed |
| runs completed | 4 / 4 | 4 / 4 |

B equals A on all 12 checks. Both report "7 of 12 differ" against `gate_references.json`: those references (base
77bed6e0, recorded 2026-11-17 on the tests tree) do not match the unchanged HEAD release exe either. That is the
existing state of the NukkoroGit line (W1's gate logs show the same pattern), not caused by this branch. No reference
was edited. The GUN Fortress shots below also give identical PNGs for A and B without the flag (4 of 4).

## 5. Far World ON: screenshots

Script `far-world-scratch\render\shots\run_shots.ps1` (one coordinator reservation), 1280x720, headless, tape playback.
PNGs: `far-world-scratch\render\shots\<run>\png\f-<frame>.png` (runs `west-A`, `west-B-on`, `gf-A`, `gf-B`,
`gf-B-on`, `fh-A`, `fh-B-on`); pixel statistics by `shots\diff.py`. State hashes ON = OFF in all three stages
(Westopolis cd77ecd8cdb9, GUN Fortress e6a5be7a6617, Final Haunt f95128aae2d3): on these tapes the ON changes are
presentation only (E6 is not reached by them).

| stage / frames | A (original) -> B --far-world | what changes |
|---|---|---|
| Westopolis (host-a tape) 1000 / 4000 / 7000 / 10000 | 25-73 % of pixels change, at most 1-9 levels; mean blue +0.2 to +0.8 | the GC's black fog (the lane stalled at 84, in the alpha byte) becomes the authored blue (0, 50, 150) haze, thin at street distances |
| GUN Fortress stg0600 (pause-restart tape, start area, entry 2) 500 / 2200 / 3900 / 5600 | 90-95 % change, at most 44-79 levels, mean +2 to +5 | the cold-boot black concealment fog at far 2000 becomes 35 % of the authored brown (96, 64, 0): the hangar ceiling and far walls show |
| Final Haunt stg0604 (black fog) 1000 / 2500 / 4000 / 5500 | 56-95 % change, at most 9-56 levels, mean +0.4 to +3 | the corridors beyond the doors are lit instead of fading to black; the black haze is capped at 35 % |

E5's first-step lines in the ON runs' stderr: `E5 stage 100: fog colour (0.0, 50.0, 150.0)`, `stage 600:
(96.0, 64.0, 0.0)`, `stage 604: (0.0, 0.0, 0.0)`, each with the guest word still 00000000.

The green corridor itself (stg0600 blocks 23-24, entry 1, authored (32, 0, 0)) is on no recorded tape; the start
area (entry 2) uses the same mechanism. On the GC the green appears only when earlier stages left bright lanes in the
word (swap + carry-over); E5 computes the colour from the entries in authored order, so it cannot appear.

## 6. Speed

Westopolis tape (316 s budget, headless), `wt-fix-shoes\tools\native\run_tape.ps1 -Exclusive` (nothing else ran),
two rounds A / B OFF / B ON, two runs each (`far-world-scratch\render\speed.ps1`, log `speed\speed.log`).
Game-thread cycles per run:

| exe | runs (G cycles) | mean | vs A |
|---|---|---|---|
| A (HEAD) | 59.67, 58.93, 59.31, 58.90 | 59.20 G | - |
| B, Far World OFF | 58.85, 58.84, 59.91, 58.99 | 59.15 G | -0.1 % (within the run spread of ~1.7 %) |
| B, `--far-world` | 59.29, 59.40, 59.43, 59.39 | 59.38 G | +0.3 % |

OFF is not slower. ON costs about 0.3 % of the game thread (the BDT extent loop per in-stage bracket and E5's 24-entry
read per TFogSet run). All 12 runs ended in the same state (e0a60c4f3296). GPU cost of ON was not measured (headless);
the shader change is one branch on the fog word.

## 7. Open items and decisions

- **Guest content still ends at the guest far plane.** The host projection no longer clips, but the guest's RW
  sector walk and atomic tests still cull at the guest far (GUN Fortress: 2000). With the haze capped, that edge is
  now visible where black fog hid it. Drawing beyond it is the world cache's job (W-A: native blocks, including the
  parts of guest-resident blocks beyond the guest far - the "host band" of area 04 REWRITE SPEC (d) 2) and W-B's
  (entities); both should use `far_world::view()` / `classify_*`. W-D has to decide whether W-A also draws the band of
  guest-resident blocks; W-C did not add a band pass for guest worlds.
- The Vulkan backend (`render_vk`, Android) is not updated: it ignores `packet.far_world` and the capped fog modes
  (its shaders are separate). D3D12 only.
- `packet_stream` raw dumps: `Recipe` grew a byte (`fog_mode`), so frame streams recorded by older builds no longer
  load (the stream checks struct sizes).
- The haze start share, the 0.35 cap and the clear-colour choice are first values; per-stage tuning (black stages)
  is a look decision for the user.
- GUN Fortress lamp PTanks look dimmer ON than in A: additive draws are faded toward black by the haze share; not
  examined further.
- E6 is not exercised by the tapes (events 8001 / 8004 are not on them).
- No launcher / display.cfg setting yet (CLI only, kept minimal for the merge).
