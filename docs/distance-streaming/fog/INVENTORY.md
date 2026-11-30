# Fog: guest function inventory (ds-fog)

Every guest function of area 05 (`distance-streaming-re\05-fog\README.md` section 3, 42 functions / cases) and where
it went. Status: **PROVEN** (native, bit-exact against the original instructions in the reference interpreter, with a
negative control: `fog_contract_tests`), **NATIVE-UNPROVEN**, **REPLACED-BY-DESIGN** (not reproduced on purpose; the
reason is not observable), **NOT DONE** (stays guest code / another piece's), **OTHER AREA** (owned elsewhere;
listed because the record lists it).

Native code: `runtime/include/gekko/native_fog.h`, `runtime/src/gekko/native_fog.cpp` (namespace `gekko::fog`).

## TFogSet and the fog manager (11)

| guest | name | native | status |
|---|---|---|---|
| 0x8016A4EC | FogFile_OnLoaded (.fog completion) | `serve_on_loaded` | PROVEN (random 960-byte images, NaN / < 1 / >= 1 ends) |
| 0x8016A5E4 | FogMgr_BuildPath | `build_path` / `fog_path` (r3 = sprintf's count) | PROVEN (stage ids -49..11999 against MSL sprintf) |
| 0x8016A624 | FogMgr_Release | `release` | PROVEN |
| 0x8016A66C | FogMgr_RequestLoad | `request_load` (request at the original's stack address) | PROVEN (states 0/1/2, data / none, request ok / refused) |
| 0x8016A734 | FogMgr_Init | inside `manager_get_value` (the getter owner) | PROVEN through the getter (guard 0 cases); not hooked: the generator inlines this leaf into the getter, a hook would never run (found at the first gate: startup refuses it) |
| 0x8016A740 | FogSet_ClearOutputs | `clear_outputs` (byte 3 = the caller's r31) | PROVEN |
| 0x8016A788 | FogSet_SelectEntries | `select_body` / `select_entries` + `area_visible` | PROVEN (incl. NULL TBlockManage: flags untouched) |
| 0x8016A8AC | FogMgr_Get | `manager_get` inside every owner | PROVEN through the owners (cache / guard combinations); not hooked: its hook shared an HLE filter slot with PIXELTORGB 0x80492F10 (the +0.5 % CPU of the first A/B); its other guest caller 0x801E5CD4 runs the identical original |
| 0x8016A904 | TFogSet::Exec | `serve_exec` + `ease` | PROVEN (2000 single runs, 80 sequences of 300 frames, gates, first frame, stall, NI on / off; controls: unfused ease, rounded lanes, no near clamp, ignored first frame, clear in lane order) |
| 0x8016ACD0 | TFogSet::~TFogSet | `serve_destructor` | PROVEN (NULL this, delete flag signs) |
| 0x8016AD3C | TFogSet::TFogSet | `serve_constructor` | PROVEN |

## RW GameCube driver fog (15 functions / cases)

The running game's driver is the R2 scaffold (`runtime/scaffold/rw_driver/render_states.cpp`, `RwDriver`), a
transcription of these cases. `GxFogDevice` is the proven model of the same cases (state block, results, every
GXSetFog parameter); the scaffold's fog cases were reviewed equal to it (same tests, same stored values; the GX side is
`gx_fog` / `gx_fog_start` / `gx_fog_end` instead of a GXSetFog call). The scaffold itself is not wired to the model
(the scaffold is deleted by R5; the model is what R5's renderer-side state takes).

| guest | name | native | status |
|---|---|---|---|
| 0x804981E8 (fog part) | device start: fog defaults | `GxFogDevice{}` / `RenderStates{}` defaults | NATIVE-UNPROVEN (constants read from the words: 5.0 / 10.0 / 0.05 / 10.0, type 1; not run as an oracle) |
| 0x80498954 | RenderStateSet dispatcher | scaffold `render_state_set` | OTHER AREA (driver scaffold; fog cases below) |
| 0x80498990 | case 0xE FOGENABLE | `GxFogDevice::set` / `enable` | PROVEN (model) |
| 0x80498A80 | case 0xF FOGCOLOR | `GxFogDevice::set` | PROVEN (model; control: RGBA decode) |
| 0x80498AF8 | case 0x10 FOGTYPE | `GxFogDevice::set` | PROVEN (model; types 0, 1, 2, 3, -1) |
| 0x80498B64 | case 0x11 FOGDENSITY | `GxFogDevice::set` -> 0 | PROVEN (model) |
| 0x80498F58 | dispatcher epilogue | - | REPLACED-BY-DESIGN (a return) |
| 0x804984C4 | RenderStateGet dispatcher | scaffold `render_state_get` | OTHER AREA (driver scaffold) |
| 0x804984E4 / 0x80498514 / 0x804984FC / 0x8049852C | Get 0xE / 0xF / 0x10 / 0x11 | `GxFogDevice::get` | PROVEN (model; 0x11 writes nothing) |
| 0x804986B8 | _rwGCFogEnable (internal) | `GxFogDevice::enable` | PROVEN (model) |
| 0x80499E58 | camera clear (fog off / re-arm) | scaffold `camera_clear` (frames.cpp) | OTHER AREA (driver / ds-landdisp camera); uses the same enable rule |
| 0x80499394 | raster render (fog save / restore) | scaffold raster path | OTHER AREA (driver) |

## GX SDK (2)

| guest | name | status |
|---|---|---|
| 0x80399A0C | GXSetFog | REPLACED-BY-DESIGN: the native renderer evaluates per-pixel linear eye-depth fog from the recipe (`Recipe::fog_start/end/colour`); GX perspective-linear fog is the same function of eye depth. `GxFogCall` records the parameters the original would pass. |
| 0x80399C20 | GXSetFogRangeAdj | REPLACED-BY-DESIGN: only GXInit calls it, disabled; no range adjustment exists natively. |

## Events (4)

| guest | name | native | status |
|---|---|---|---|
| 0x80174500 | Event_Start | `serve_event_start` | PROVEN (freeze set even when the request fails; saved far; far 30000) |
| 0x8017438C | EventScr_OnLoaded | `serve_event_script_loaded` (+ E6 when on) | PROVEN (0..13 commands, NULL buffer; control: swapping +0x44) |
| 0x801740B8 | EventScr_Tick | far rule `event_far_of` | far rule PROVEN against the original tick (400 words incl. every value on the disc); the tick itself NOT DONE: its other actions (camera, sound, objects: 0x80174054, 0x801D5540, 0x801D59AC, 0x801D54D8, 0x8017103C, 0x8032A434) belong to the event manager (ds-stageload / area 06) |
| 0x80174480 | Event_End | `serve_event_end` | PROVEN (incl. a signalling-NaN saved far) |

## Render / task plumbing (5) and FOGENABLE drawers (5)

| guest | name | status |
|---|---|---|
| 0x801E4EF0 | RenderGroup::Exec (2P double run) | OTHER AREA (render tree). The owner is called twice per frame like the original exec; proven by the sequences (each run is one exec). |
| 0x80046D80 | LandLayer_SetRenderStates (FOGENABLE = +0x1809 for layers with flag 4) | OTHER AREA (ds-landdisp) |
| 0x801D0554 / 0x801D04D4 | CameraRender | OTHER AREA (ds-landdisp) |
| 0x801D032C | RenderStart::Exec (clears with 0x8057E760) | OTHER AREA (ds-landdisp / driver); E5's clear substitution is the driver's (frames.cpp) |
| 0x8004ECAC | task walker (pause byte freezes TFogSet) | OTHER AREA (task tree); unchanged |
| 0x80039948, 0x800620D4, 0x8015390C, 0x802DE4BC, 0x802DF140 | FOGENABLE save / 0 / restore drawers | OTHER AREA (effects); untouched |

## Counts

Owned natively and hooked: 12 guest entries (9 TFogSet family + 3 event); Get and Init run natively inside them.
PROVEN: 11 TFogSet + 3 event owners + the tick's far rule + 8 driver fog cases (model) = 23.
NATIVE-UNPROVEN: 1 (device-start fog defaults). REPLACED-BY-DESIGN: 3 (dispatcher epilogue, GXSetFog, GXSetFogRangeAdj).
NOT DONE: 1 (EventScr_Tick body, other systems' actions). OTHER AREA: 14 (dispatchers, camera clear, raster render,
render group, layer setup, CameraRender x2, RenderStart, task walker, five drawers counted as one row each in the
record).
