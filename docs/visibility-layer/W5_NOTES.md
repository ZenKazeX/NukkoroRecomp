# W5 (DX11) notes - r15 Visibility Layer, branch rewrite/vl-dx11

Plan: `distance-streaming-re\r15-redesign\PLAN.md` 4.5 / 5, `audit-current.md` 2. Base 05f9082 (Far World w3b).

## 1. What was ported (VERIFIED by git)

- Source: the uncommitted working tree of `H:\NukkoroGit-dx11` (feature/dx11 on 0484a09), read only. It was taken as a
  tree object through a private index (`git read-tree 0484a09; git add -A` with GIT_INDEX_FILE pointing outside that
  worktree): tree 8adf7c81, wrapped in the dangling commit 4db885a8 (parent 0484a09; no ref, the dx11 worktree, its
  index and its branch are untouched). 38 files, the 5 untracked ones included (renderer facade, renderer_types.h,
  binding.hlsli, render_d3d11/).
- Merged with `git merge --squash 4db885a8` (3-way against 0484a09, an ancestor of 05f9082).
- Conflicts and resolutions:
  - `runtime/lift/render/renderer.cpp`: dx11 made it the facade (the old D3D12 class moved to renderer_d3d12.cpp);
    Far World edited the old file (+46). Resolution: the facade as dx11 has it; Far World's renderer.cpp diff
    (0484a09..05f9082) re-applied to renderer_d3d12.cpp with `git apply --3way` (clean).
  - `runtime/src/shadow_main.cpp`: a whole-file conflict only because 05f9082 stores the file with CRLF and 0484a09 /
    dx11 with LF. Merged with LF on all three sides (`git merge-file`, no conflict), written back with CRLF (the
    branch's form; the diff against 05f9082 is the dx11 option work only, +36 / -1).
  - Shaders (mesh, particles, immediate), CMakeLists.txt, lifted_render.*, padconfig, settings: merged without conflict.
- D3D11 backend edits for Far World (`runtime/lift/render_d3d11/d3d11_record.cpp`), mirroring the D3D12 sites:
  infinite far on the view projection and on every perspective pass, the canvas depth scale on the canvas placements
  and the immediate region placements, the fog word + V10a void constants on the particle / immediate / mesh / HUD
  fills and the second-pass fog word (environment: toward black; dual: by its blend).
- Constant binding: DrawConstants is 272 bytes since V10a. D3D11.1 binds constant ranges in 16-constant (256-byte)
  units, so the draw block is bound as a 512-byte window; the ring now reserves that whole window
  (`Ring::write(..., span)`), so a window never reaches past the buffer end or into a block written later, and the mesh
  draw's reserve counts it.
- No Far World logic in a backend: the packet-to-constants mapping both backends need is shared in
  `render/frame_math.h`: `fill_fog` (fog word, curve, colour, void curve) and `far_world_projection` (infinite far,
  returns the canvas depth scale). Both backends call them; D3D12's behaviour is unchanged (same arithmetic, moved).

## 2. Checks done locally (light)

- `cl /Zs` (C++20) of d3d11_record.cpp, d3d11_renderer.cpp, renderer_d3d12.cpp, renderer.cpp, lifted_render.cpp,
  shadow_main.cpp: no diagnostics.
- FXC SM 5.0 `/WX /Gis /D SHADOW_D3D11=1` of the Far World-touched entries (mesh VS/PSBase/PSEnvironment/PSDual,
  particles VS/PS, immediate VS/PS, each with and without GLARE_TILES): all compile.
- DXC SM 6.6 DXIL of all 31 D3D12 shader entries, 05f9082's sources vs this branch's: 31 / 31 byte-identical.

## 3. Backend differences that remain, and why

| Difference | Why | Effect on output |
|---|---|---|
| Shader compiler: DXC SM 6.6 (DXIL) vs FXC SM 5.0 (DXBC), one source (binding.hlsli maps heap indices to fixed registers) | D3D11 has no SM 6 / bindless heaps | last-bit float differences in some pixels (dx11 gate 2026-12-06: screenshots only) |
| Draw block bound as a 512-byte window (D3D11.1 256-byte units) vs a 256-aligned root CBV | API binding granularity | none (same bytes read) |
| The frame plan is duplicated: d3d11_record.cpp is a straight port of D3D12 record, not a shared FramePlanner (dx11 ROADMAP R4) | not done in the dx11 tree | none now; drift risk: every future packet-to-GPU change must land in both (keep it in frame_math.h, as fill_fog / far_world_projection) |
| No GPU timestamp trace on D3D11 (GEKKO_GPU_TRACE is D3D12 gpu_timer) | not implemented in the dx11 tree | GPU frame time A/B has a DX12 column only until it lands |
| Resource memory (D3D12MA placed / pooled targets vs D3D11 driver-managed), pacing internals | native per API | none on pictures; memory / pacing figures differ by design |

## 4. Runs

All heavy runs: job `distance-streaming-re\r15-redesign\jobs\W5-accept.ps1` (summary
`.build\w5-scratch\SUMMARY.txt`). Window runs: `jobs\HELD_WINDOW_RUNS.md`. Results: section 5 (after the job).

## 5. Results of W5-accept (exe 4b3b1b8, md5 b3496e80; `.build\w5-scratch\SUMMARY.txt`)

- Build + ctest 38 / 38. Original gate (errata off, Far World OFF): default API (DX12) 12 / 12; `--graphics-api dx11`
  11 / 12, only the Westopolis screenshots md5 (b18ba54f1c5e vs 5ff173d70e8e): <= 0.0042 % of pixels > 1 step
  (`pix_gate_dx12_vs_dx11.tsv`); the worst (f-2500, 13 px up to 75 steps at 681..685, 274..279) is a ~4 x 5 px dark mark
  on a light far panel whose texels land differently (same draw, same place; sampling / rounding, not a draw).
- Far World ON, DX12 = DX11 = fcw3b: Westopolis tape state 8b4bfa465dcd, 315 / 315 checks; Final Haunt a8e7e3d88d33,
  119 / 119; rec-west1 239 / 239 checks, hand-over trace 37,390 lines equal; boot runs stg0100 / 0201 / 0600 / 0403 state
  and PCM equal; far entities > 0 everywhere.
- Pictures 1920x1080 DX12 vs DX11: stg0201 max 1 step; stg0100 max 37, <= 0.0012 % > 1 step; stg0600: one 27-px
  horizontal run at y 541 (x 1511..1537, the far horizon edge), DX11 9-10 steps darker - an edge row, not a draw;
  stg0403: 6 isolated pixels (one at 130,301 on a row of lights, 54 steps) - edge / sample pixels. Crops:
  `.build\w5-scratch\worst_*.png`.
- rec-west1 DX11 picture run: device lost after 2 captures (0x887A0005). The System log shows a GPU timeout (nvlddmkm 153,
  LiveKernelEvent 141) at 19:13:51 inside that run; an identical event at 18:22:41 fell inside another session's
  DX12-only run. Not yet known whether D3D11 causes it: 23e8d6e reports the removal reason; job `W5-rerun.ps1` repeats it.
- CPU A/B Westopolis x5 Far World ON, DX12 vs DX11: game thread +0.06 % (inside the spread; headless renders only
  capture / history frames, so this is no render-thread figure).

## 6. DX11 issues found after W5-accept (2026-12-07)

- **GPU hang (DEVICE_HUNG, 4 of 4 DX11 rec-west1 1080p runs, frames 1200-1800)** - root cause in the D3D11 constant ring
  (fb3055d): `reserve()` only flagged the rename, the generation moved at the next write; a mesh draw with a cached light
  set kept its binding, its own draw block then renamed the buffer (WRITE_DISCARD) and the draw read its light counts
  from undefined memory: an unbounded light loop. Fixed by moving the generation in `reserve()`. VERIFIED by W5-fix:
  20 / 20 shots, 0 GPU timeouts, state / audio / checks = DX12.
- **Pixel differences DX11 vs DX12** - not API state: samplers, mips, rasterizer, MSAA quality and the 4x sample pattern
  are equal (the pattern measured, `tools/render_op_parity`). Bisection (W5-fix, gate tape, 10 shots): whole 72,212
  differing pixels; without static meshes 3,250; without particles max step 17 (from 75). The probe (same GPU,
  1,048,576 inputs per op, DXBC via D3D11 vs DXIL via D3D12): division, sqrt, sin, cos, dot2/3/4, precise mul/add chains,
  mul(float4x4, v) bit-equal; length() 984,248 / 1,048,576 equal (DXC writes it out, FXC emits dp3); CSSkin's
  mul(float3x4, v) FXC dp4 vs DXC fmul/FMad. 5604470 writes both out in DXC's order on D3D11 (SLENGTH, SKIN_MUL); the
  D3D12 DXIL stays byte-identical (31 / 31). Result pending (job W5-parity).
