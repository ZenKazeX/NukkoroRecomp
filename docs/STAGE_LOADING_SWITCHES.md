# Stage-loading debug switches

Every distinct behaviour of the original stage-loading sequence has a switch that traces it, turns it off or alters
it. The default of every switch is the original behaviour. A run with no switch set installs no hook and gives the
same guest memory, picture and sound as a build without the switches (gate results below).

- RE record of the sequence: `distance-streaming-re/r7-stage-loading/` in the workspace (README section 14 lists the
  behaviours B01..B98; the ids here are the same).
- Registry: `runtime/src/stageload/stage_switches.{h,cpp}` (one table, `kDefs`).
- Hooks of the switches that act at a function entry: `runtime/src/gekko/native_stage_switches.cpp`.
- Native checks inside the owners: `runtime/src/stageload/guest_owners_*.h` (B17, B43, B44, B49, B50, B55, B60, B76),
  `runtime/src/gekko/native_landstream.cpp` + `runtime/src/landstream/block_manage.*` (B63..B68),
  `runtime/src/gekko/native_set_manager.cpp` (B62, B93).
- Test: CTest `stage_switches_tests`.

## 1. How to set a switch

| Where | Form |
|---|---|
| Environment | `SHADOW_SL_<NAME>=<value>` (NAME upper case, e.g. `SHADOW_SL_BUILD_MASK=off`) |
| Command line | `--sl <name>=<value>` (repeatable; the command line wins over the environment); `--sl <name>` alone means `trace` |
| Several traces | `SHADOW_SL_TRACE=all` or `SHADOW_SL_TRACE=B43,stream,dat_request` (ids or names); a switch's own variable refines the list |
| Trace output | stdout, one line per occurrence: `[sl] <id> <name> <text>`; `SHADOW_SL_TRACE_FILE=<path>` sends it to a file |
| Registry | `--sl-list` prints the registry (tab-separated, with the current value of each switch) and exits; `SHADOW_SL_LIST=1` prints it at start and runs on |

Values (each switch lists what it accepts in the table):

| Value | Meaning |
|---|---|
| `orig`, `on`, `default` (also `1` for non-value switches) | the original behaviour (default) |
| `trace` | log every occurrence, behaviour unchanged |
| `off` (also `0` for non-value switches) | turn the behaviour off |
| `alt` | the switch's alternative behaviour (column "effect") |
| `<integer>` | value switches only: the replacement value (1 or more; the original's value is the default) |

A value a switch does not accept is reported on stderr (`[stage-switches] ... (left at its default)`) and the switch
stays at its default.

**Every run prints its effective settings** in its own output, before the game starts:

```
[stage-switches] 107 switches; non-default: none
```

and, when switches that act at function entries are set, `[stage-switches] N entry hooks installed`. Acceptance
scripts read this line (as they read the errata line) to prove which settings a run had.

## 2. Mechanisms and cost

| Mechanism | How it acts | Cost when the switch is at its default |
|---|---|---|
| hook | an entry hook at the owning function (or the listed entries), installed only when the switch is set, chained in front of whatever owner or hook is already there; `off` returns at once with the listed r3, `trace` logs and lets the original (or its native owner) run; an LR range limits a switch to one caller (the build, the teardown) | none: no hook is installed |
| native | a check inside a native owner, reading the switch's mode byte (`stageload::sw::g_state`) | one byte load and a not-taken branch at that point |
| global | the trace list, the trace file, the registry dump, the gimmick channels | none |

Limits:

- A hook acts only when the call goes through the dispatcher (a guest call, a native owner's guest call, a
  `bctrl`). Functions that a native owner computes inline are covered by native checks instead (the set manager's
  holder load, the landstream pass, the spawn gate).
- Value switches B49 and B60 and the native checks act in the native owners; a build with
  `SHADOW_NATIVE_STAGELOAD=OFF` or `SHADOW_NATIVE_LANDSTREAM=OFF` (the A/B baselines with the guest bodies) ignores
  them.
- `off` / `alt` are debugging tools. Several leave the game in states the original never reaches (missing resources,
  leaks, a frozen block mask); they are not errata and are never on in a release configuration.

## 3. Registry

107 switches: 98 behaviours (B01..B98) and 9 globals (G1..G9). Columns: id, variable, default, accepted values,
mechanism, owning function (r7 section 14), r7 phase, behaviour, effect of the switch.

| Id | Variable | Default | Accepts | Mechanism | Owner | Phase | Behaviour (original) | Effect of the switch |
|---|---|---|---|---|---|---|---|---|
| B01 | `SHADOW_SL_BOOT_REFS` | orig | orig, trace | hook | 0x801E258C | P0 | boot takes the never-released refs (CommonEffect slot 0, shadow.one char slot 12, system bank) | trace: one line when the boot function runs |
| B02 | `SHADOW_SL_MANAGER_CTOR` | orig | orig, trace | hook | 0x80178C2C | P1 | StageManager ctor: state 0, holders, NowLoading open, TBlockManage globals reset, fade reset | trace: each StageManager built (r4 stage id, r5 mode) |
| B03 | `SHADOW_SL_READ_PAUSE` | orig | orig, trace, off | hook | 0x80045320 | P1 | read pause byte 0x805EF1DC: ON at the ctor, OFF in the 30th init update | off: a request to turn the pause ON is ignored (background reads run during the build); trace: every set with its value and caller |
| B04 | `SHADOW_SL_STAGE_RECORD` | orig | orig, trace | hook | 0x80203BC4 | P1 | stage record: id, index, flag spread, five byte clears | trace: the id each record set receives |
| B05 | `SHADOW_SL_MANAGER_STATE` | orig | orig, trace | hook | 0x80178A48 | P1-P12 | StageManager state machine 0 build / 1 retry dat.one / 2 run / 3 teardown | trace: one line per state change (+8) |
| B06 | `SHADOW_SL_START_DATA_RESET` | orig | orig, trace, off | hook | 0x80179008 | P2 | start / checkpoint data reset for 2 players (called by the build) | off: the build's reset is skipped (the previous stage's start data stays) |
| B07 | `SHADOW_SL_SET_MANAGER_TASK` | orig | orig, trace | hook | 0x800CB820 | P2 | SetManagerTask created (group 6) | trace |
| B08 | `SHADOW_SL_INIT_TASK` | orig | orig, trace | hook | 0x80177684 | P2 | TStageInitalizeTask created (flags 1 at the build, 2 at restart / continue), countdown 30 | trace: group and flags |
| B09 | `SHADOW_SL_EFFECT_SLOTS` | orig | orig, trace, off | hook | 0x801D3188 | P2 | effect slot 0 refcount and slot 3 boss effect archive by stage index 28..44 | off: the build's slot acquisition is skipped (boss effects missing) |
| B10 | `SHADOW_SL_BGM_CONTROLLER` | orig | orig, trace, off | hook | 0x801D3D20 | P2 | ActStageController / BGM name (mode 0, no 2P, no flag 0x8057E886) | off: no stage BGM controller (silence) |
| B11 | `SHADOW_SL_EFFECT_HEAP` | orig | orig, trace | hook | 0x801D2498 | P2 | EffectManageTask with the 1 MiB stage effect heap and its 13 effect tasks | trace |
| B12 | `SHADOW_SL_KEY_NO_INPUT` | orig | orig, trace | hook | 0x801771EC | P2 | TStageKeyNoInput for game modes 4 / 5 | trace |
| B13 | `SHADOW_SL_SCORE_DATA` | orig | orig, trace, off | hook | 0x80206868 | P2 | ScoreData.bin sync read | off: the build does not read ScoreData.bin (the previous table stays) |
| B14 | `SHADOW_SL_LAND_STAGE_INIT` | orig | orig, trace | hook | 0x800460C0 | P2 | land stage init: unfreeze, 15 LandDispManager tasks, +0x180C stage float | trace |
| B15 | `SHADOW_SL_STAGE_MANAGERS` | orig | orig, trace | hook | 0x801783D4 | P2 | generic per-stage managers: shimmer, Target, Bullet, PlayerPost, 0x801DA140, 0x800C9518 | trace: each manager the build creates |
| B16 | `SHADOW_SL_MISSIONS` | orig | orig, trace, off | hook | 0x8016E4EC | P2 | mission objects from row +0x20/+0x2C/+0x38 or Expert +0x40 | off: no mission objects are built (free play; the timer counts up) |
| B17 | `SHADOW_SL_MISSION_TIMER` | orig | orig, trace | native | 0x8016E4EC | P2 | mission time limit drives the stage timer (countdown vs count-up, 0x8057E8AA) | trace: the timer mode byte 0x8057E8AA at the end of the build |
| B18 | `SHADOW_SL_FORCED_PATH` | orig | orig, trace | hook | 0x8016E454 | P2/P10 | a kind-0x1C mission forces its path as the selected path | trace |
| B19 | `SHADOW_SL_STAGE_BANKS` | orig | orig, trace, off | hook | 0x801D66E0 | P2 | 7 stage banks re-read every build (order 3,5,4,6,2,1,7) + AudioDataStage | off: the build loads no stage bank (stage sounds missing) |
| B20 | `SHADOW_SL_SLOT7_BANK` | orig | orig, trace | hook | 0x801F2A80 | P2 | slot-7 bank from the stage pair list 0x8053F2C0; a miss keeps the previous stage's bank | trace |
| B21 | `SHADOW_SL_AUDIO_EVENT_MODE` | orig | orig, trace | hook | 0x801D5218 | P2/P11 | audio event mode (mode 1 / 0x8057E886 / EndAction) | trace: each mode set with its caller |
| B22 | `SHADOW_SL_STAGE_FONT` | orig | orig, trace | hook | 0x8004ABF8 | P2 | stage font (fnt, txd, met pages) sync | trace |
| B23 | `SHADOW_SL_SETID_READ` | orig | orig, trace | hook | 0x800CB044 | P2 | setid.bin read (no read-result check) | trace: each SetId_Load call (manager, name) |
| B24 | `SHADOW_SL_USED_TYPE_MARKS` | orig | orig, trace | hook | 0x800CA7F0 | P2 | used-type marks by stage index, first descriptor per id | trace: each call (manager, table, stage index) |
| B25 | `SHADOW_SL_LAYOUTS` | orig | orig, trace | hook | 0x800CB1A4 | P2 | layouts: cmn, then nrm or hrd (Expert), then ds1, with layer flag stamps | trace: each LoadFile / LoadLayer call (manager, path) |
| B26 | `SHADOW_SL_PRELOAD` | orig | orig, trace | hook | 0x800CA780 | P2 | preload: stageLoad of every marked type in table order | trace |
| B27 | `SHADOW_SL_REQUEST_BATCH_RESET` | orig | orig, trace | hook | 0x8006B6C8 | P2 | request-list 0x80576FA4 batch reset at each batch Start marker (R1) | trace |
| B28 | `SHADOW_SL_REQUEST_DEDUPE` | orig | orig, trace | hook | 0x80069CC4 | P2 | request dedupe on append (R2) | trace: each append |
| B29 | `SHADOW_SL_REQUEST_LIST_END` | orig | orig, trace | hook | 0x8006B3CC | P2 | End markers turn the list into a ResourceOneFileReq (keys 0, 2, 1, 3) (R3) | trace |
| B30 | `SHADOW_SL_GDT_FX_EXISTS` | orig | orig, trace | hook | 0x80169248 | P2 | stage gdt and _fx.one loaded only if the file exists | trace |
| B31 | `SHADOW_SL_ENEMY_RESOURCES` | orig | orig, trace | hook | 0x801A238C | P2 | whole-archive enemy resources: EnemyPath key 6, enemy keys 7..0x15, bosses key 0x16 | trace |
| B32 | `SHADOW_SL_CHAR_SLOTS` | orig | orig, trace | hook | 0x8027B1B4 | P2/P7 | character archive slots acquired (partners 0..7, players, hooks) under dynamic keys | trace |
| B33 | `SHADOW_SL_FACTORY_INDEX` | orig | orig, trace | hook | 0x800CA6B4 | P2 | factory index per layout entry (ignores the used bit) | trace |
| B34 | `SHADOW_SL_CAMERAS` | orig | orig, trace | hook | 0x801CEC6C | P2 | StageCameraManager: 1 or 2 cameras, cam.dat records (exists check) | trace |
| B35 | `SHADOW_SL_LIGHT` | orig | orig, trace | hook | 0x80177798 | P2 | light: 17 default groups, light.bin copy, group 4 applied | trace |
| B36 | `SHADOW_SL_PLAYER_SETUP` | orig | orig, trace | hook | 0x801782EC | P2 | per-player setup (1 or 2) | trace |
| B37 | `SHADOW_SL_STAGE_ACTION_HOLDER` | orig | orig, trace | hook | 0x801747A0 | P2 | stage-action holder / event-action container task (group 3) | trace |
| B38 | `SHADOW_SL_HUD` | orig | orig, trace | hook | 0x800C0794 | P2 | HUD TGameInfomation and its CSD reads (not on event stages) | trace |
| B39 | `SHADOW_SL_ROW_BUILD_HOOK` | orig | orig, trace, off | hook | 0x801783D4 | P2 | row build hook +0x0C (call at 0x80178780); code on stages 0, 200, 202, 403, 501, 502, 604, 710 | off: the build skips every stage's build hook (returns 1) |
| B40 | `SHADOW_SL_COLOUR_WORDS` | orig | orig, trace, off | hook | 0x80345228 | P2 | per-stage colour words (table 0x80560048 -> entry 14 of 0x80522900) | off: the colour words keep the previous values |
| B41 | `SHADOW_SL_FOG_FILE` | orig | orig, trace | hook | 0x8016AD3C | P2 | TFogSet queues the .fog (exists check) | trace |
| B42 | `SHADOW_SL_DAT_REQUEST` | orig | orig, trace | hook | 0x80177868 | P2 | dat.one async open (state 1 retries every update, leaking a 0x58 object per refusal) | trace: each request |
| B43 | `SHADOW_SL_RESOURCE_PASS` | orig | orig, trace | native | 0x80012A30 | P3 | resource pass: load every resource not in state 3 in ascending key order, pending recount | trace: each resource the pass loads (key node, object, state before) |
| B44 | `SHADOW_SL_FAILED_RETRY` | orig | orig, trace, off | native | 0x80012A30 | P3 | a failed resource (state 4) is retried every pass and keeps pending > 0 | off: a resource in state 4 is not loaded again (pending can reach 0; the spawn gate opens) |
| B45 | `SHADOW_SL_DYNAMIC_KEYS` | orig | orig, trace | hook | 0x800128D8 | P2/P3 | dynamic resource keys: first free from 0x17, 100 tries | trace |
| B46 | `SHADOW_SL_REQ_BINS` | orig | orig, trace | hook | 0x8006A23C | P3 | Req pass 1: requested BINs, dependency expansion | trace |
| B47 | `SHADOW_SL_REQ_TXD_PURGE` | orig | orig, trace | hook | 0x8006A3C0 | P3 | Req pass 2: first TXD, requested members, unused-texture purge | trace |
| B48 | `SHADOW_SL_EFFECT_BANK_PUBLISH` | orig | orig, trace | hook | 0x8030569C | P3 | effect launcher publishes its bank one pass after the resource loads | trace |
| B49 | `SHADOW_SL_READ_PAUSE_COUNTDOWN` | 30 | orig, trace, <int> | native | 0x80177510 | P4 | read pause lifts in the 30th init update (countdown set by the init ctor) | value: the countdown the init task starts with (1..); trace: the update that lifts the pause |
| B50 | `SHADOW_SL_START_POINT_FLIP` | orig | orig, trace | native | 0x80177510 | P6 | init waits for TBlockManage, then aims the start position and forces a flip (once) | trace: the point |
| B51 | `SHADOW_SL_DAT_COMPLETE` | orig | orig, trace | hook | 0x80177964 | P5 | dat.one completion: PATH.PTP path data, BDT, texCM, ADB | trace |
| B52 | `SHADOW_SL_BDT_SET` | orig | orig, trace | hook | 0x80177964 | P5 | BDT -> TBlockManage (group 10) + SetBDT 0x8003AB90 (swap, clamp 168) | trace: the BDT handed to SetBDT |
| B53 | `SHADOW_SL_TEXCM` | orig | orig, trace | hook | 0x80046BB4 | P5 | texCM sync load inside the completion | trace |
| B54 | `SHADOW_SL_ADB` | orig | orig, trace, off | hook | 0x8004FEE0 | P5 | ADB texture-change data | off: no texture-change data (animated land textures stay) |
| B55 | `SHADOW_SL_BLOCKS_READY` | orig | orig, trace | native | 0x801773CC | P7 | block readiness gate (+0x979 set, +0x978 and +0x40 clear) | trace: the first ready update |
| B56 | `SHADOW_SL_PLAYER_CREATE` | orig | orig, trace | hook | 0x800AD680 | P7 | player creation (1P char 14; 2P G+0x13C/+0x140 clamped 14..19) | trace: character and player |
| B57 | `SHADOW_SL_PLACEMENT` | orig | orig, trace, off | hook | 0x80177268 | P7/P10 | player placement at start / checkpoint (skipped in mode 1 / flashback) | off: the players stay where they were created |
| B58 | `SHADOW_SL_FINAL_BOSS_ATTACH` | orig | orig, trace | hook | 0x800B822C | P7 | final-boss attach for row flag 0x8 | trace |
| B59 | `SHADOW_SL_POINT_RELEASE` | orig | orig, trace | hook | 0x8003ACD0 | P7 | mask point set / released to player 0's live position (SetPoint) | trace: the point pointer |
| B60 | `SHADOW_SL_INIT_SETTLE` | 3 | orig, trace, <int> | native | 0x80177510 | P8 | settle count 3, init done (+0x14), NowLoading close, 0x805F0CC8 = 1 | value: updates with nothing to wait for before init done; trace: init done |
| B61 | `SHADOW_SL_INIT_ACTION` | orig | orig, trace | hook | 0x80205F80 | P8 | InitAction: Play (3), Flashback (0xD) or Show (0xC) | trace |
| B62 | `SHADOW_SL_SPAWN_GATE` | orig | orig, trace, alt | native | 0x800CB97C | P8b/P9 | set-object spawn gate: enabled, init done, ResourceManager pending == 0 | alt: the pending count is ignored (objects spawn while resources load); trace: each change of the gate |
| B63 | `SHADOW_SL_BUILD_MASK` | orig | orig, trace, off | native | 0x8003A8D4 | P9 | BuildMask: point vs BDT boxes, overrides, publish on change / forced flip | off: the mask is frozen (no new mask is published; overrides stay queued); trace: each published mask |
| B64 | `SHADOW_SL_STREAM` | orig | orig, trace, alt | native | 0x8003A6DC | P9 | Stream: request in either buffer, unload outside both, resident list, not-ready for the current buffer | alt: resident blocks are never unloaded (keep everything loaded once); trace: each request and unload |
| B65 | `SHADOW_SL_READY_BUG` | orig | orig, alt | native | 0x8003A6DC | P9 | readiness bug: a current-mask block with no slot counts as ready | alt: a refused current block counts as not ready (the fixed rule) |
| B66 | `SHADOW_SL_SLOT_ALLOC` | orig | orig, trace | native | 0x800462EC | P9 | slot allocation: first free of 32, refused when frozen or full | trace: slot or refusal per request |
| B67 | `SHADOW_SL_BLOCK_LOADER` | orig | orig, trace | native | 0x800466B4 | P9 | block loader: archive read, _TEXnn sets, 15 layer worlds, _COLI | trace: each loader state change |
| B68 | `SHADOW_SL_GRACE` | orig | orig, trace, alt | native | 0x8003AAE8 | P9 | grace counter +0x40 decrement | alt: the grace counter is cleared at once; trace: each non-zero grace |
| B69 | `SHADOW_SL_BLOCK_CHANGE` | orig | orig, trace, off | hook | 0x800ED948 | P9 | BlockChange overrides (force in / out, player 0 only, one-shot per build) | off: BlockChange objects do nothing |
| B70 | `SHADOW_SL_WARP_HOLE` | orig | orig, trace | hook | 0x80129A28 | P9 | warp hole: fade, teleport, grace 2, force flip, hold until ready, fade in | trace |
| B71 | `SHADOW_SL_READINESS_WAITS` | orig | orig, trace | hook | 0x801736C0 | P9 | event-action manager / stage trigger / goal / 2P result wait for readiness | trace |
| B72 | `SHADOW_SL_EVENT_SCENE_LOAD` | orig | orig, trace | hook | 0x80171BA0 | P9 | event scene archive load (one in flight, buffer max(cur,next), 30 allocation retries) | trace |
| B73 | `SHADOW_SL_FOG_TASK` | orig | orig, trace | hook | 0x8016A904 | P9 | fog task (file, easing, land fog flag) | trace |
| B74 | `SHADOW_SL_RESTART` | orig | orig, trace | hook | 0x802062AC | P10 | RestartAction: AllLeave_B, FullReset, missions reset, new init task group 3, hook +0x14 | trace: state per update |
| B75 | `SHADOW_SL_CONTINUE` | orig | orig, trace | hook | 0x802046BC | P10 | ContinueAction: AllLeave_A, RestartFromCheckpoint, hook +0x10 | trace: state per update |
| B76 | `SHADOW_SL_CONTINUE_NO_CHECKPOINT` | orig | orig, trace | native | 0x802046BC | P10 | continue without checkpoint data -> RestartFromCheckpoint + TryAgainAction (0xB) | trace |
| B77 | `SHADOW_SL_HOOK_STAGE0` | orig | orig, trace, off | hook | 0x8016AE14 | P2/P12 | hook stage 0 Practice: char 14 + 13, effect slot 2; released at teardown | off: stage 0's hooks return 1 without running |
| B78 | `SHADOW_SL_HOOK_STAGE200_403` | orig | orig, trace, off | hook | 0x80287284 | P2/P12 | hook stages 200 / 403: char 13 eshadow + table 0x80522900 entry 0; restored at teardown | off: their hooks return 1 |
| B79 | `SHADOW_SL_HOOK_STAGE202` | orig | orig, trace, off | hook | 0x80320024 | P2/P10/P12 | hook stage 202: BK tank + controller; rebuilt at restart; deleted at teardown | off: its hooks return 1 |
| B80 | `SHADOW_SL_HOOK_STAGE501` | orig | orig, trace, off | hook | 0x80255280 | P2/P10/P12 | hook stage 501: EscapePlane + controller; continue call; rebuilt at restart; deleted at teardown | off: its hooks return 1 |
| B81 | `SHADOW_SL_HOOK_STAGE502` | orig | orig, trace, off | hook | 0x80273824 | P2/P10/P12 | hook stage 502: EggBalloon + controller; continue call; rebuilt at restart; deleted at teardown | off: its hooks return 1 |
| B82 | `SHADOW_SL_HOOK_STAGE604` | orig | orig, trace, off | hook | 0x80302224 | P2/P10/P12 | hook stage 604: shield table reset; continue restores saved; restart / teardown reset | off: its hooks return 1 |
| B83 | `SHADOW_SL_HOOK_STAGE710` | orig | orig, trace, off | hook | 0x80287184 | P2/P12 | hook stage 710: char 14 supershadow + effect slot 2; released at teardown | off: its hooks return 1 |
| B84 | `SHADOW_SL_GOAL_DTOR` | orig | orig, trace | hook | 0x80205E3C | P11 | GoalAction dtor: land UnloadAll + freeze | trace |
| B85 | `SHADOW_SL_END_CTOR` | orig | orig, trace | hook | 0x80204D90 | P11 | EndAction ctor: land freeze, pause resume, audio event mode | trace |
| B86 | `SHADOW_SL_END_DRAIN` | orig | orig, trace | hook | 0x80204C60 | P11 | EndAction drain: 10 updates with fade done, no TOneFileAsync job, waiter 0x805EF234 == 0 | trace |
| B87 | `SHADOW_SL_END_DTOR` | orig | orig, trace | hook | 0x80204D20 | P11 | EndAction dtor sets StageManager state 3 (only path to teardown) | trace |
| B88 | `SHADOW_SL_REQUEST_END` | orig | orig, trace | hook | 0x80178B38 | P11 | requestEnd: exit code 2, action 0x10 when the current action allows | trace |
| B89 | `SHADOW_SL_TEARDOWN_HOOK` | orig | orig, trace, off | hook | 0x801781B8 | P12 | teardown hook +0x18, colour defaults, text / font / texture-change / HUD release | off: the teardown skips every stage's teardown hook (returns 1) |
| B90 | `SHADOW_SL_BANK_UNLOAD` | orig | orig, trace, off | hook | 0x801D64FC | P12 | bank unload (stops aux only, frees nothing) + AudioDataStage free | off: the teardown skips it |
| B91 | `SHADOW_SL_SCENE_RESET` | orig | orig, trace | hook | 0x801EB624 | P12 | Scene subtree reset: every Scene task deleted (effect heap freed), groups recreated | trace: with its caller |
| B92 | `SHADOW_SL_EFFECT_RELEASE` | orig | orig, trace, off | hook | 0x801D30B4 | P12 | effect slots 0 and 3 released (slot 0 back to the boot ref) | off: the teardown keeps them (refs leak) |
| B93 | `SHADOW_SL_SET_RELEASE` | orig | orig, trace | native | 0x800CBC08 | P12 | set data release: stageRelease of marked types, manager clear, setid free | trace |
| B94 | `SHADOW_SL_PATH_LIGHT_RELEASE` | orig | orig, trace, off | hook | 0x80177848 | P12 | PATH.PTP and light released | off: the teardown keeps them (leak) |
| B95 | `SHADOW_SL_MOTION_PURGE` | orig | orig, trace, off | hook | 0x80412764 | P12 | motion PurgeAll (every ARAM clip node, refcount ignored; banks kept) | off: the teardown keeps the clips |
| B96 | `SHADOW_SL_DAT_DELETE` | orig | orig, trace | hook | 0x8004CF90 | P12 | dat.one ONE object deleted; action controller -> 1 | trace: the teardown's ONE deletes |
| B97 | `SHADOW_SL_TBGREAD_SURVIVE` | orig | orig, trace | hook | 0x8004506C | P13 | TBGRead requests / completions survive teardown (no flush) | trace: every TBGRead request with its caller |
| B98 | `SHADOW_SL_REQUEST_LIST_SURVIVE` | orig | orig, trace | hook | 0x8006B6C8 | P13 | request list not cleared at teardown (next GadgetCommonDataStart clears it) | trace: the list words 0x80576FA4..+0xC at each teardown |
| G1 | `SHADOW_SL_TRACE` | unset | - | global | - | - | global | all \| <id or name>,... : trace every listed switch (those that accept trace) |
| G2 | `SHADOW_SL_TRACE_FILE` | unset | - | global | - | - | global | <path>: trace lines go to this file instead of stdout |
| G3 | `SHADOW_SL_LIST` | unset | - | global | - | - | global | 1: print this registry at start (--sl-list prints it and exits) |
| G4 | `SHADOW_GIMMICK_TRACE` | unset | - | global | - | P9 | gimmick construction (Create of each class, r7-gimmick-catalogue gimmicks.tsv, 188 classes) | <CLASS>,... \| * : trace channel gimmick.<class>, one line per Create of the listed classes |
| G5 | `SHADOW_LINKSW_TRACE` | orig | orig, trace | hook | 0x80169430 | P9 | link-switch read 0x80169430 (pollers and inhibitors, catalogue section 5.3) | 1: trace every switch read with its caller |
| G6 | `SHADOW_CHARCMD_TRACE` | orig | orig, trace | hook | 0x8015FAD0 | P9 | item request CharCommand type 4 builder 0x8015FAD0 | 1: trace every item request |
| G7 | `SHADOW_MISSION_TRACE` | orig | orig, trace | hook | 0x8007420C | P9 | mission-target counter path 0x8007420C -> 0x80074060, marker 0x802B4660 | 1: trace every mission counter call |
| G8 | `SHADOW_SCORE_TRACE` | orig | orig, trace | hook | 0x802067B0 | P9 | score 0x802067B0 (codes from rings, kills, awards) | 1: trace every score call |
| G9 | `SHADOW_STAGEDISPATCH_TRACE` | orig | orig, trace | hook | 0x801762D0 | P1-P12 | stage sequence / action request 0x801762D0 (Init, Play, End, TryAgain, goal) | 1: trace every action request |

The trace channels G4..G9 keep the names the gimmick catalogue
(`distance-streaming-re/r7-gimmick-catalogue/`, column `debug_switch` / `trace_name`) proposed:
`SHADOW_GIMMICK_TRACE=<CLASS>,...|*` hooks the Create function of each listed class (188 classes with a Create
address, generated into `runtime/src/stageload/gimmick_create_data.inc` from `gimmicks.tsv`; trace channel
`gimmick.<class>`), and `SHADOW_LINKSW_TRACE`, `SHADOW_CHARCMD_TRACE`, `SHADOW_MISSION_TRACE`, `SHADOW_SCORE_TRACE`,
`SHADOW_STAGEDISPATCH_TRACE` take `1` / `0`.

## 4. Tests and acceptance

Scripts and logs: `.build/sw-scratch/` (`build_all.cmd`, `accept.ps1`, `accept2.ps1`, `accept3.ps1`, their logs and the
trace censuses). Base for every comparison: rewrite/ds-integration 9b8c62b (step 19, exe md5 3a0a3303).

**CTest** (tests tree, Release): `stage_switches_tests` plus every suite the change touches - `stageload_oracle_tests`
with its 5 negative controls, `stageload_native_tests`, `landstream_owner_contract_tests`, `landstream_native_tests`,
`landstream_reference_tests`, `setobj_contract_tests`, `native_file_api_tests`, `game_errata_tests`, `gekko_core_tests`,
the three `native_liveness_roots*`: 18/18 pass. `stage_switches_tests` checks: 98 behaviours in r7 order, unique names
and ids, every behaviour accepts trace or an alteration; for every behaviour every value it accepts parses to its mode
and every value it refuses is refused and leaves the default; `orig` / `on` / `default` return to the default;
defaults = the original's values (30, 3); the environment, the global trace list, the channels and the command line
(which wins) as documented; `--sl-list` has one row per switch.

**Original-compatibility gate** (`SHADOW_RETAIL_SHOE_JETS=1`, `SHADOW_ERRATA_E7=0`, `SHADOW_ERRATA_E8=0`, `gate.ps1`
called in-process with an array `-Env`; the effective settings read from each run's own `stdout.log`):

| Exe | Switches | Result | Each run's own lines |
|---|---|---|---|
| bbae5b3c (first build) | defaults | **12/12** (`.build/gate/sw-original`) | `non-default: none`, no hook installed, E7 0, E8 off |
| 4bc9b7f6 (inlined-leaf guard, set-data switches as hooks) | defaults | **12/12** (`.build/gate/sw2-original`) | same |
| 4bc9b7f6 | `SHADOW_SL_TRACE=all` (98 behaviours traced, 119 entry hooks) | **12/12** (`.build/gate/sw2-original-traceall`) | the full trace list, 119 hooks, E7 0, E8 off; 38,653 trace lines in each Westopolis run |
| 002bb6a3 (final: registry texts; this commit) | defaults | **12/12** (`.build/gate/sw3-original`) | same; CTest 18/18 again |

The trace-all gate is the proof that every trace observes only: guest memory, behaviour, audio and the screenshots are
bit for bit the original's with every trace on.

**Speed** (`ab_tape.ps1`, Westopolis x10, exclusive, game-thread CPU; A = step 19, B = this branch, defaults):

| B exe | A median (range) | B median (range) | Difference |
|---|---|---|---|
| bbae5b3c | 20.430 s (20.34..22.23) | 20.422 s (20.27..20.70) | -0.04 % |
| 4bc9b7f6 | 20.391 s (20.25..20.50) | 20.469 s (20.28..21.94) | +0.38 % (cycles 61.10 / 61.28 G, +0.29 %) |

Both inside the run-to-run spread; every run's state digest is the modern path's 3180204493e7 (A and B equal).

**Reach** (trace census of the trace-all gate, `.build/sw-scratch/census2_traceall.tsv`): 67 of the 98 behaviours wrote
trace lines in the gate tapes (Westopolis, Final Haunt from load to the tape's end). The 31 without a line are not
reached by those tapes: B12 (game modes 4 / 5), B21 (audio event mode: set by EndAction / 2P), B44 (no resource
fails), B58 (final boss), B65 (alt only), B68 (no warp: grace stays 0), B69..B72 (no BlockChange, warp hole, event
scene in the tapes), B74, B76 (restart, continue without checkpoint), B77..B81, B83 (stage hooks of other stages),
B84..B90, B92..B96, B98 (end of stage and teardown: the tapes never leave the stage). Their hooks are installed (the
119 of the trace-all run), so a run that reaches them traces them; confirming each needs a recording that leaves a
stage (rec-west1 to the goal) and one per hooked stage.

**Channels** (`SHADOW_GIMMICK_TRACE=*` and the five others, Westopolis tape, `.build/sw-scratch/census2_channels.tsv`):
195 hooks; Create lines for 25 classes (ART 236, CityLaser 85, LIGHT_COLI 42, PARTICLE 35, RING 21, STICK 20, ...),
CharCommand 33, mission path 115,247 (a per-frame counter query: use it with a trace file), score 41, stage dispatch 8.
`SHADOW_LINKSW_TRACE` is not hooked in this image: 0x80169430 is an inlined leaf (the run says so; section 5).

**Smoke** (Westopolis tape, `READ_PAUSE_COUNTDOWN=5`, `INIT_SETTLE=6`, `FAILED_RETRY=off`, `STREAM=alt`, `READY_BUG=alt`,
`GRACE=alt`, `SPAWN_GATE=alt` and traces of B50, B55, B63, B66, B67): runs to the tape's end; state 88c4e5cb1df4
(differs from the original, as the alterations must); 71 trace lines (start point, masks, slots, loader states,
readiness). An earlier smoke with `SCORE_DATA=off` and `ROW_BUILD_HOOK=off` stopped at frame 39 on the motion
owner's precondition check: `off` switches can leave states the native owners refuse (section 2).

## 5. Open

1. Behaviours not reached by the gate tapes (31, listed in section 4) are installed but their trace lines are not
   confirmed live; run the standing replay test (rec-west1 to the goal) with `SHADOW_SL_TRACE=all` and a trace file,
   and one recording per hooked stage (0, 200, 202, 403, 501, 502, 604, 710).
2. `SHADOW_LINKSW_TRACE`: the link-switch read 0x80169430 is inlined by the generator; hooking it needs the address
   as a liveness root (changes the image, so not done here).
3. A hook acts only on calls through the dispatcher. Inside the native owners only the listed native checks act;
   B03 (read pause) off does not stop the init task's own pause-off call, by design.
4. `off` / `alt` combinations are not validated for gameplay; they are diagnostics. The smoke above shows that some
   leave states the native owners stop on.
5. 0x801E258C (B01): the RE record calls it the boot function, `extract/native-owners.txt` calls it CARDInit in a
   comment; one of the two is wrong (r7 PROGRESS open item).
6. The values B49 / B60 and the landstream / set-manager checks exist only in the native owners; the A/B baseline
   builds with the guest bodies (`SHADOW_NATIVE_STAGELOAD=OFF`, `SHADOW_NATIVE_LANDSTREAM=OFF`) ignore them.
