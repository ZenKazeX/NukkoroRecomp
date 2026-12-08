# Performance HUD (2026-11-25; both renderers 2026-12-07)

The performance HUD is drawn by the UI thread over the presented picture, the same on Direct3D 12 and Direct3D 11.
Code: runtime/src/gekko/perf_stats.h (stores and statistics), perf_hud.cpp (feeds, text, graphs, perf_hud.cfg),
effect_layer_overlay.h/.cpp (the overlay it lives in), runtime/lift/render/gpu_time.h (the GPU-time rules both
backends share), render/hud_gpu_timer.h/.cpp (Direct3D 12 timestamps), render_d3d11/d3d11_hud_gpu_timer.h/.cpp
(Direct3D 11 timestamps + disjoint query), render/perf_probe.h (the game thread's stamp); hooks in lifted_render.cpp
(both presentation modes and headless) and in both backends' render / render_to_image. Tests:
runtime/tests/perf_stats_tests.cpp (statistics and GPU-time rules, made-up values) and perf_hud_backend_tests.cpp
(both backends on WARP). Tags: MEASURED, VERIFIED, READ, INFERRED.

## Modes and switches

| mode | shows |
|---|---|
| off | nothing; no store exists, no probe runs |
| basic | one line: average FPS over the window, the newest frame time |
| detailed | FPS now / avg / min / max, 1 % and 0.1 % low, frame time now / avg / p95 / p99 / p99.9, simulation rate and game-thread CPU per tick, render-thread CPU per frame, GPU time per frame and GPU busy, process and system CPU, RAM, VRAM, render size, aspect, V-Sync, cap, coupled / independent / headless, the API (DX12 / DX11); five scrolling graphs |
| engine | the above plus: simulation ticks, pictures, GPU-completed frames and presents per second, GPU spans refused; frames between two game frames, repeated, dropped; interpolation alpha, snapshot age, publication rate; pairing and packet-build cost; backlog and late hand-overs; queue depth; fence (DX12 only; "--" on DX11), present and swap-chain-credit waits; timeline breaks and cuts |

- `--perf-hud off|basic|detailed|engine` at start; Num * steps through the modes while playing.
- display.cfg `perf_hud = true` (the Settings program's Frame rate page, "Performance HUD"): the HUD in
  perf_hud.cfg's mode, or detailed. A change applied to the display settings service while the game runs is picked up
  by the UI thread with the FPS counter's (kDisplayOverlayChange; READ). Off is written as no line (a build without
  the key would stop on it). `--perf-hud` wins over it.
- `--fps-counter` / display.cfg `fps_counter` (the Frame counter switch): on = basic when the HUD is off, off = off
  when it is basic.
- `perf_hud.cfg` beside display.cfg, every key optional: `mode`, `position` (top-left - the default and the user's
  place, top-right, bottom-left, bottom-right), `opacity` 0.2-1, `text_size` 0.6-2.5 (default 0.8), `graph_width`
  120-900 (default 240) and `graph_height` 20-200 (default 32) in 720ths of the picture's height, `history` 1-120 s
  across a graph, `window` 1-60 s behind the statistics, `text_rate` 1-60 Hz, `graph_rate` 5-240 Hz,
  `frame_time_scale` auto or a top in ms, `reference_lines` a list of 60,120,144,240,360,480,1000 or none. A line
  that cannot be read stops the start with its line number.
- Far World's telemetry line (Far World on) sits on the left under the HUD's panel while the HUD is on; the effect
  layer list (F6) starts under the panel too.

## Both renderers

READ (the code): everything the HUD shows is computed and laid out in shared code. It reaches the renderer only
through render::Renderer (the facade): `set_frame_costs(bool)`, `frame_cost()` (render::FrameCost, one struct for both
backends) and `video_memory()`. It is drawn as canvas-space immediate draws (panels and glyphs as triangles, graph
strokes as a line list) appended to the presented packet, which both backends draw by the same frame plan. Per
backend there is only the GPU timer and the timing of its own waits:

| | Direct3D 12 | Direct3D 11 |
|---|---|---|
| GPU time | two timestamps per frame in a query heap, resolved into a readback buffer; read when the frame slot comes round (after FrameLoop's own fence wait), a capture right after its own wait | a ring of 4 query sets (TIMESTAMP_DISJOINT around two TIMESTAMPs); read with GetData(DONOTFLUSH) when ready, in order; a frame whose set is still in flight is not timed (counted), never waited for |
| refused spans | end before begin, no frequency, longer than 10 s | the same, plus a disjoint clock |
| fence wait | FrameLoop::begin | none ("--") |
| credit / present waits | steady clock around them | the same |
| VRAM | IDXGIAdapter3 of the device's adapter | IDXGIAdapter3 through IDXGIDevice |

The rules a timestamp pair is taken by are one function for both (render/gpu_time.h `gpu_span`), tested with valid,
disjoint, reversed, frequency-less and too-long pairs and the query ring's no-wait order (perf_stats_tests).

## What each figure is

| figure | source | note |
|---|---|---|
| frame time, FPS | steady clock, Present's return to Present's return, one sample per picture | the UI thread's pace, not the display's refresh. Headless: one sample per game frame |
| avg / min / max, p95 / p99 / p99.9 | the samples of the last `window` seconds (10 by default; at most the newest 32,768) | nearest rank; with too few samples a high percentile is the maximum |
| 1 % low, 0.1 % low | 1000 / p99 and 1000 / p99.9 frame time | the frame rate OF the percentile frame |
| simulation Hz | hand-overs of game frames per second | |
| game CPU per tick | the game thread's own cycle count (QueryThreadCycleTime) between the hand-overs of two consecutive game frames, over the TSC rate measured against the steady clock | one value per GAME FRAME |
| render CPU per frame | the drawing thread's cycle count across one picture: packet build, HUD, record, submit, Present | includes the HUD's own drawing |
| GPU time per frame | the backend's two timestamps of a frame (above) | "not measured" when the device gives no timestamp queries |
| GPU busy % (this app) | sum of those GPU times per second | this process's frames only |
| CPU % app / all, RAM, VRAM | GetProcessTimes / GetSystemTimes, private bytes, QueryVideoMemoryInfo | at the text rate |
| backlog, late | a hand-over's distance from its place on the game clock's grid: late = more than 1 ms after it | |

## Off means off

- The game thread: one relaxed atomic load per game frame where the packet is handed over (perf_probe.h; the stamp
  is 0 while the HUD is below detailed). Nothing else: headless, the frame observer without the HUD's feeds is
  installed when the HUD is off at start, so the headless path runs the code it ran before.
- The UI thread: one branch on the HUD's mode per picture.
- The backends: `costs_on_` false - no timestamp query is issued, no wait is timed.
- The HUD never reads guest memory: its inputs are host clocks, cycle counts, the packet queue's counters and the
  renderer's FrameCost. `FramePacket::game_cpu_cycles` is host-only.

## Captures

Captures are taken before the overlay is appended: no capture contains the HUD, except
- `SHADOW_PERF_HUD_CAPTURES=1` (the HUD's own headless look check: the HUD is drawn into every capture while on);
- Far World's telemetry line, which captures carry while the HUD is on (its evidence captures).
The overlay's font texture takes a renderer handle slot when first shown; the 2026-11-25 record measured that this
shifts handle values the driver keeps in RenderWare's words (one memory block of the state report), with the old FPS
counter as with the HUD. Reference runs and benchmarks therefore keep the HUD off.
