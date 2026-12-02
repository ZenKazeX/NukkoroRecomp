// Stage-loading debug switches: the registry, parsing and the trace sink (stage_switches.h).
#include "stageload/stage_switches.h"

#include <cctype>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace stageload::sw {

State g_state;

namespace {

using u32 = std::uint32_t;
constexpr Mechanism H = Mechanism::Hook, N = Mechanism::Native, G = Mechanism::Global;
constexpr std::uint8_t T = kTrace, O = kOff, A = kAlt, V = kValue;

// Caller ranges (the owners' original bodies): the build, the teardown.
constexpr u32 kBuildLo = 0x801783D4u;  // liveness-roots: value-only
constexpr u32 kBuildHi = 0x80178A2Cu;  // liveness-roots: value-only
constexpr u32 kTeardownLo = 0x801781B8u;  // liveness-roots: value-only
constexpr u32 kTeardownHi = 0x8017837Cu;  // liveness-roots: value-only

// Address lists (null-terminated). Stage hooks from r7 _scratch/stage_hooks.tsv (the rows' +0x0C..+0x18 code slots).
constexpr u32 kManagers[] = {
    0x801D2204u,  // liveness-roots: value-only
    0x801E79ACu,  // liveness-roots: value-only
    0x80058B2Cu,  // liveness-roots: value-only
    0x80297B30u,  // liveness-roots: value-only
    0x801DA140u,  // liveness-roots: value-only
    0x800C9518u,  // liveness-roots: value-only
    0};
constexpr u32 kBuildHooks[] = {
    0x8016AE14u,  // liveness-roots: value-only
    0x80287284u,  // liveness-roots: value-only
    0x80320024u,  // liveness-roots: value-only
    0x802871FCu,  // liveness-roots: value-only
    0x80255280u,  // liveness-roots: value-only
    0x80273824u,  // liveness-roots: value-only
    0x80302224u,  // liveness-roots: value-only
    0x80287184u,  // liveness-roots: value-only
    0};
constexpr u32 kTeardownHooks[] = {
    0x8016ADC4u,  // liveness-roots: value-only
    0x80287240u,  // liveness-roots: value-only
    0x8031FFB8u,  // liveness-roots: value-only
    0x802871B8u,  // liveness-roots: value-only
    0x80255214u,  // liveness-roots: value-only
    0x802737B8u,  // liveness-roots: value-only
    0x803021B8u,  // liveness-roots: value-only
    0x80287140u,  // liveness-roots: value-only
    0};
constexpr u32 kStage0[] = {
    0x8016AE14u,  // liveness-roots: value-only
    0x8016ADC4u,  // liveness-roots: value-only
    0};
constexpr u32 kStage200_403[] = {
    0x80287284u,  // liveness-roots: value-only
    0x80287240u,  // liveness-roots: value-only
    0x802871FCu,  // liveness-roots: value-only
    0x802871B8u,  // liveness-roots: value-only
    0};
constexpr u32 kStage202[] = {
    0x80320024u,  // liveness-roots: value-only
    0x80320000u,  // liveness-roots: value-only
    0x8031FFDCu,  // liveness-roots: value-only
    0x8031FFB8u,  // liveness-roots: value-only
    0};
constexpr u32 kStage501[] = {
    0x80255280u,  // liveness-roots: value-only
    0x8025525Cu,  // liveness-roots: value-only
    0x80255238u,  // liveness-roots: value-only
    0x80255214u,  // liveness-roots: value-only
    0};
constexpr u32 kStage502[] = {
    0x80273824u,  // liveness-roots: value-only
    0x80273800u,  // liveness-roots: value-only
    0x802737DCu,  // liveness-roots: value-only
    0x802737B8u,  // liveness-roots: value-only
    0};
constexpr u32 kStage604[] = {
    0x80302224u,  // liveness-roots: value-only
    0x80302200u,  // liveness-roots: value-only
    0x803021DCu,  // liveness-roots: value-only
    0x803021B8u,  // liveness-roots: value-only
    0};
constexpr u32 kStage710[] = {
    0x80287184u,  // liveness-roots: value-only
    0x80287140u,  // liveness-roots: value-only
    0};
constexpr u32 kTeardownEntry[] = {
    0x801781B8u,  // liveness-roots: value-only
    0};
constexpr u32 kTbgRequest[] = {
    0x8004506Cu,  // liveness-roots: value-only
    0};
constexpr u32 kSetBdt[] = {
    0x8003AB90u,  // liveness-roots: value-only
    0};
// Layout loads: LoadFile (cmn) and LoadLayer (nrm / hrd, ds1), guest code in the game (native_set_manager.cpp).
constexpr u32 kLayouts[] = {
    0x800CB1A4u,  // liveness-roots: value-only
    0x800CB0ECu,  // liveness-roots: value-only
    0};
constexpr u32 kMissionPath[] = {
    0x8007420Cu,  // liveness-roots: value-only
    0x80074060u,  // liveness-roots: value-only
    0x802B4660u,  // liveness-roots: value-only
    0};

const GimmickCreate kGimmicks[] = {
#include "stageload/gimmick_create_data.inc"
};

// clang-format off
const Def kDefs[kCount] = {
// id     name                    phase   owner        mech accept value skip addresses lr range  behaviour / effect
{"B01", "boot_refs",            "P0",   0x801E258Cu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "boot takes the never-released refs (CommonEffect slot 0, shadow.one char slot 12, system bank)",
 "trace: one line when the boot function runs"},
{"B02", "manager_ctor",         "P1",   0x80178C2Cu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "StageManager ctor: state 0, holders, NowLoading open, TBlockManage globals reset, fade reset",
 "trace: each StageManager built (r4 stage id, r5 mode)"},
{"B03", "read_pause",           "P1",   0x80045320u, H, T|O,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "read pause byte 0x805EF1DC: ON at the ctor, OFF in the 30th init update",  // liveness-roots: value-only
 "off: a request to turn the pause ON is ignored (background reads run during the build); trace: every set with its value and caller"},
{"B04", "stage_record",         "P1",   0x80203BC4u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "stage record: id, index, flag spread, five byte clears",
 "trace: the id each record set receives"},
{"B05", "manager_state",        "P1-P12", 0x80178A48u, H, T,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "StageManager state machine 0 build / 1 retry dat.one / 2 run / 3 teardown",
 "trace: one line per state change (+8)"},
{"B06", "start_data_reset",     "P2",   0x80179008u, H, T|O,   0, 0, nullptr, kBuildLo, kBuildHi,  // liveness-roots: value-only
 "start / checkpoint data reset for 2 players (called by the build)",
 "off: the build's reset is skipped (the previous stage's start data stays)"},
{"B07", "set_manager_task",     "P2",   0x800CB820u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "SetManagerTask created (group 6)", "trace"},
{"B08", "init_task",            "P2",   0x80177684u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "TStageInitalizeTask created (flags 1 at the build, 2 at restart / continue), countdown 30",
 "trace: group and flags"},
{"B09", "effect_slots",         "P2",   0x801D3188u, H, T|O,   0, 0, nullptr, kBuildLo, kBuildHi,  // liveness-roots: value-only
 "effect slot 0 refcount and slot 3 boss effect archive by stage index 28..44",
 "off: the build's slot acquisition is skipped (boss effects missing)"},
{"B10", "bgm_controller",       "P2",   0x801D3D20u, H, T|O,   0, 0, nullptr, kBuildLo, kBuildHi,  // liveness-roots: value-only
 "ActStageController / BGM name (mode 0, no 2P, no flag 0x8057E886)",  // liveness-roots: value-only
 "off: no stage BGM controller (silence)"},
{"B11", "effect_heap",          "P2",   0x801D2498u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "EffectManageTask with the 1 MiB stage effect heap and its 13 effect tasks", "trace"},
{"B12", "key_no_input",         "P2",   0x801771ECu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "TStageKeyNoInput for game modes 4 / 5", "trace"},
{"B13", "score_data",           "P2",   0x80206868u, H, T|O,   0, 0, nullptr, kBuildLo, kBuildHi,  // liveness-roots: value-only
 "ScoreData.bin sync read", "off: the build does not read ScoreData.bin (the previous table stays)"},
{"B14", "land_stage_init",      "P2",   0x800460C0u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "land stage init: unfreeze, 15 LandDispManager tasks, +0x180C stage float", "trace"},
{"B15", "stage_managers",       "P2",   0x801783D4u, H, T,     0, 0, kManagers, kBuildLo, kBuildHi,  // liveness-roots: value-only
 "generic per-stage managers: shimmer, Target, Bullet, PlayerPost, 0x801DA140"  // liveness-roots: value-only
  ", 0x800C9518",  // liveness-roots: value-only
 "trace: each manager the build creates"},
{"B16", "missions",             "P2",   0x8016E4ECu, H, T|O,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "mission objects from row +0x20/+0x2C/+0x38 or Expert +0x40",
 "off: no mission objects are built (free play; the timer counts up)"},
{"B17", "mission_timer",        "P2",   0x8016E4ECu, N, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "mission time limit drives the stage timer (countdown vs count-up, 0x8057E8AA)",  // liveness-roots: value-only
 "trace: the timer mode byte 0x8057E8AA at the end of the build"},  // liveness-roots: value-only
{"B18", "forced_path",          "P2/P10", 0x8016E454u, H, T,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "a kind-0x1C mission forces its path as the selected path", "trace"},
{"B19", "stage_banks",          "P2",   0x801D66E0u, H, T|O,   0, 0, nullptr, kBuildLo, kBuildHi,  // liveness-roots: value-only
 "7 stage banks re-read every build (order 3,5,4,6,2,1,7) + AudioDataStage",
 "off: the build loads no stage bank (stage sounds missing)"},
{"B20", "slot7_bank",           "P2",   0x801F2A80u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "slot-7 bank from the stage pair list 0x8053F2C0; a miss keeps the previous stage's bank", "trace"},  // liveness-roots: value-only
{"B21", "audio_event_mode",     "P2/P11", 0x801D5218u, H, T,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "audio event mode (mode 1 / 0x8057E886 / EndAction)", "trace: each mode set with its caller"},  // liveness-roots: value-only
{"B22", "stage_font",           "P2",   0x8004ABF8u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "stage font (fnt, txd, met pages) sync", "trace"},
{"B23", "setid_read",           "P2",   0x800CB044u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "setid.bin read (no read-result check)", "trace: each SetId_Load call (manager, name)"},
{"B24", "used_type_marks",      "P2",   0x800CA7F0u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "used-type marks by stage index, first descriptor per id", "trace: each call (manager, table, stage index)"},
{"B25", "layouts",              "P2",   0x800CB1A4u, H, T,     0, 0, kLayouts, 0, 0,  // liveness-roots: value-only
 "layouts: cmn, then nrm or hrd (Expert), then ds1, with layer flag stamps", "trace: each LoadFile / LoadLayer call (manager, path)"},
{"B26", "preload",              "P2",   0x800CA780u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "preload: stageLoad of every marked type in table order", "trace"},
{"B27", "request_batch_reset",  "P2",   0x8006B6C8u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "request-list 0x80576FA4 batch reset at each batch Start marker (R1)", "trace"},  // liveness-roots: value-only
{"B28", "request_dedupe",       "P2",   0x80069CC4u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "request dedupe on append (R2)", "trace: each append"},
{"B29", "request_list_end",     "P2",   0x8006B3CCu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "End markers turn the list into a ResourceOneFileReq (keys 0, 2, 1, 3) (R3)", "trace"},
{"B30", "gdt_fx_exists",        "P2",   0x80169248u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "stage gdt and _fx.one loaded only if the file exists", "trace"},
{"B31", "enemy_resources",      "P2",   0x801A238Cu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "whole-archive enemy resources: EnemyPath key 6, enemy keys 7..0x15, bosses key 0x16", "trace"},
{"B32", "char_slots",           "P2/P7", 0x8027B1B4u, H, T,    0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "character archive slots acquired (partners 0..7, players, hooks) under dynamic keys", "trace"},
{"B33", "factory_index",        "P2",   0x800CA6B4u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "factory index per layout entry (ignores the used bit)", "trace"},
{"B34", "cameras",              "P2",   0x801CEC6Cu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "StageCameraManager: 1 or 2 cameras, cam.dat records (exists check)", "trace"},
{"B35", "light",                "P2",   0x80177798u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "light: 17 default groups, light.bin copy, group 4 applied", "trace"},
{"B36", "player_setup",         "P2",   0x801782ECu, H, T,     0, 0, nullptr, kBuildLo, kBuildHi,  // liveness-roots: value-only
 "per-player setup (1 or 2)", "trace"},
{"B37", "stage_action_holder",  "P2",   0x801747A0u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "stage-action holder / event-action container task (group 3)", "trace"},
{"B38", "hud",                  "P2",   0x800C0794u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "HUD TGameInfomation and its CSD reads (not on event stages)", "trace"},
{"B39", "row_build_hook",       "P2",   0x801783D4u, H, T|O,   0, 1, kBuildHooks, kBuildLo, kBuildHi,  // liveness-roots: value-only
 "row build hook +0x0C (call at 0x80178780); code on stages 0, 200, 202, 403, 501, 502, 604, 710",  // liveness-roots: value-only
 "off: the build skips every stage's build hook (returns 1)"},
{"B40", "colour_words",         "P2",   0x80345228u, H, T|O,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "per-stage colour words (table 0x80560048"  // liveness-roots: value-only
  " -> entry 14 of 0x80522900)", "off: the colour words keep the previous values"},  // liveness-roots: value-only
{"B41", "fog_file",             "P2",   0x8016AD3Cu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "TFogSet queues the .fog (exists check)", "trace"},
{"B42", "dat_request",          "P2",   0x80177868u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "dat.one async open (state 1 retries every update, leaking a 0x58 object per refusal)", "trace: each request"},
{"B43", "resource_pass",        "P3",   0x80012A30u, N, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "resource pass: load every resource not in state 3 in ascending key order, pending recount",
 "trace: each resource the pass loads (key node, object, state before)"},
{"B44", "failed_retry",         "P3",   0x80012A30u, N, T|O,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "a failed resource (state 4) is retried every pass and keeps pending > 0",
 "off: a resource in state 4 is not loaded again (pending can reach 0; the spawn gate opens)"},
{"B45", "dynamic_keys",         "P2/P3", 0x800128D8u, H, T,    0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "dynamic resource keys: first free from 0x17, 100 tries", "trace"},
{"B46", "req_bins",             "P3",   0x8006A23Cu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "Req pass 1: requested BINs, dependency expansion", "trace"},
{"B47", "req_txd_purge",        "P3",   0x8006A3C0u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "Req pass 2: first TXD, requested members, unused-texture purge", "trace"},
{"B48", "effect_bank_publish",  "P3",   0x8030569Cu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "effect launcher publishes its bank one pass after the resource loads", "trace"},
{"B49", "read_pause_countdown", "P4",   0x80177510u, N, T|V,  30, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "read pause lifts in the 30th init update (countdown set by the init ctor)",
 "value: the countdown the init task starts with (1..); trace: the update that lifts the pause"},
{"B50", "start_point_flip",     "P6",   0x80177510u, N, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "init waits for TBlockManage, then aims the start position and forces a flip (once)", "trace: the point"},
{"B51", "dat_complete",         "P5",   0x80177964u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "dat.one completion: PATH.PTP path data, BDT, texCM, ADB", "trace"},
{"B52", "bdt_set",              "P5",   0x80177964u, H, T,     0, 0, kSetBdt, 0, 0,  // liveness-roots: value-only
 "BDT -> TBlockManage (group 10) + SetBDT 0x8003AB90 (swap, clamp 168)", "trace: the BDT handed to SetBDT"},  // liveness-roots: value-only
{"B53", "texcm",                "P5",   0x80046BB4u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "texCM sync load inside the completion", "trace"},
{"B54", "adb",                  "P5",   0x8004FEE0u, H, T|O,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "ADB texture-change data", "off: no texture-change data (animated land textures stay)"},
{"B55", "blocks_ready",         "P7",   0x801773CCu, N, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "block readiness gate (+0x979 set, +0x978 and +0x40 clear)", "trace: the first ready update"},
{"B56", "player_create",        "P7",   0x800AD680u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "player creation (1P char 14; 2P G+0x13C/+0x140 clamped 14..19)", "trace: character and player"},
{"B57", "placement",            "P7/P10", 0x80177268u, H, T|O, 0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "player placement at start / checkpoint (skipped in mode 1 / flashback)", "off: the players stay where they were created"},
{"B58", "final_boss_attach",    "P7",   0x800B822Cu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "final-boss attach for row flag 0x8", "trace"},
{"B59", "point_release",        "P7",   0x8003ACD0u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "mask point set / released to player 0's live position (SetPoint)", "trace: the point pointer"},
{"B60", "init_settle",          "P8",   0x80177510u, N, T|V,   3, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "settle count 3, init done (+0x14), NowLoading close, 0x805F0CC8 = 1",  // liveness-roots: value-only
 "value: updates with nothing to wait for before init done; trace: init done"},
{"B61", "init_action",          "P8",   0x80205F80u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "InitAction: Play (3), Flashback (0xD) or Show (0xC)", "trace"},
{"B62", "spawn_gate",           "P8b/P9", 0x800CB97Cu, N, T|A, 0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "set-object spawn gate: enabled, init done, ResourceManager pending == 0",
 "alt: the pending count is ignored (objects spawn while resources load); trace: each change of the gate"},
{"B63", "build_mask",           "P9",   0x8003A8D4u, N, T|O,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "BuildMask: point vs BDT boxes, overrides, publish on change / forced flip",
 "off: the mask is frozen (no new mask is published; overrides stay queued); trace: each published mask"},
{"B64", "stream",               "P9",   0x8003A6DCu, N, T|A,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "Stream: request in either buffer, unload outside both, resident list, not-ready for the current buffer",
 "alt: resident blocks are never unloaded (keep everything loaded once); trace: each request and unload"},
{"B65", "ready_bug",            "P9",   0x8003A6DCu, N, A,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "readiness bug: a current-mask block with no slot counts as ready",
 "alt: a refused current block counts as not ready (the fixed rule)"},
{"B66", "slot_alloc",           "P9",   0x800462ECu, N, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "slot allocation: first free of 32, refused when frozen or full", "trace: slot or refusal per request"},
{"B67", "block_loader",         "P9",   0x800466B4u, N, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "block loader: archive read, _TEXnn sets, 15 layer worlds, _COLI", "trace: each loader state change"},
{"B68", "grace",                "P9",   0x8003AAE8u, N, T|A,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "grace counter +0x40 decrement", "alt: the grace counter is cleared at once; trace: each non-zero grace"},
{"B69", "block_change",         "P9",   0x800ED948u, H, T|O,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "BlockChange overrides (force in / out, player 0 only, one-shot per build)", "off: BlockChange objects do nothing"},
{"B70", "warp_hole",            "P9",   0x80129A28u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "warp hole: fade, teleport, grace 2, force flip, hold until ready, fade in", "trace"},
{"B71", "readiness_waits",      "P9",   0x801736C0u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "event-action manager / stage trigger / goal / 2P result wait for readiness", "trace"},
{"B72", "event_scene_load",     "P9",   0x80171BA0u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "event scene archive load (one in flight, buffer max(cur,next), 30 allocation retries)", "trace"},
{"B73", "fog_task",             "P9",   0x8016A904u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "fog task (file, easing, land fog flag)", "trace"},
{"B74", "restart",              "P10",  0x802062ACu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "RestartAction: AllLeave_B, FullReset, missions reset, new init task group 3, hook +0x14", "trace: state per update"},
{"B75", "continue",             "P10",  0x802046BCu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "ContinueAction: AllLeave_A, RestartFromCheckpoint, hook +0x10", "trace: state per update"},
{"B76", "continue_no_checkpoint", "P10", 0x802046BCu, N, T,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "continue without checkpoint data -> RestartFromCheckpoint + TryAgainAction (0xB)", "trace"},
{"B77", "hook_stage0",          "P2/P12", 0x8016AE14u, H, T|O, 0, 1, kStage0, 0, 0,  // liveness-roots: value-only
 "hook stage 0 Practice: char 14 + 13, effect slot 2; released at teardown", "off: stage 0's hooks return 1 without running"},
{"B78", "hook_stage200_403",    "P2/P12", 0x80287284u, H, T|O, 0, 1, kStage200_403, 0, 0,  // liveness-roots: value-only
 "hook stages 200 / 403: char 13 eshadow + table 0x80522900 entry 0; restored at teardown", "off: their hooks return 1"},  // liveness-roots: value-only
{"B79", "hook_stage202",        "P2/P10/P12", 0x80320024u, H, T|O, 0, 1, kStage202, 0, 0,  // liveness-roots: value-only
 "hook stage 202: BK tank + controller; rebuilt at restart; deleted at teardown", "off: its hooks return 1"},
{"B80", "hook_stage501",        "P2/P10/P12", 0x80255280u, H, T|O, 0, 1, kStage501, 0, 0,  // liveness-roots: value-only
 "hook stage 501: EscapePlane + controller; continue call; rebuilt at restart; deleted at teardown", "off: its hooks return 1"},
{"B81", "hook_stage502",        "P2/P10/P12", 0x80273824u, H, T|O, 0, 1, kStage502, 0, 0,  // liveness-roots: value-only
 "hook stage 502: EggBalloon + controller; continue call; rebuilt at restart; deleted at teardown", "off: its hooks return 1"},
{"B82", "hook_stage604",        "P2/P10/P12", 0x80302224u, H, T|O, 0, 1, kStage604, 0, 0,  // liveness-roots: value-only
 "hook stage 604: shield table reset; continue restores saved; restart / teardown reset", "off: its hooks return 1"},
{"B83", "hook_stage710",        "P2/P12", 0x80287184u, H, T|O, 0, 1, kStage710, 0, 0,  // liveness-roots: value-only
 "hook stage 710: char 14 supershadow + effect slot 2; released at teardown", "off: its hooks return 1"},
{"B84", "goal_dtor",            "P11",  0x80205E3Cu, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "GoalAction dtor: land UnloadAll + freeze", "trace"},
{"B85", "end_ctor",             "P11",  0x80204D90u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "EndAction ctor: land freeze, pause resume, audio event mode", "trace"},
{"B86", "end_drain",            "P11",  0x80204C60u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "EndAction drain: 10 updates with fade done, no TOneFileAsync job, waiter 0x805EF234 == 0", "trace"},  // liveness-roots: value-only
{"B87", "end_dtor",             "P11",  0x80204D20u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "EndAction dtor sets StageManager state 3 (only path to teardown)", "trace"},
{"B88", "request_end",          "P11",  0x80178B38u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "requestEnd: exit code 2, action 0x10 when the current action allows", "trace"},
{"B89", "teardown_hook",        "P12",  0x801781B8u, H, T|O,   0, 1, kTeardownHooks, kTeardownLo, kTeardownHi,  // liveness-roots: value-only
 "teardown hook +0x18, colour defaults, text / font / texture-change / HUD release",
 "off: the teardown skips every stage's teardown hook (returns 1)"},
{"B90", "bank_unload",          "P12",  0x801D64FCu, H, T|O,   0, 0, nullptr, kTeardownLo, kTeardownHi,  // liveness-roots: value-only
 "bank unload (stops aux only, frees nothing) + AudioDataStage free", "off: the teardown skips it"},
{"B91", "scene_reset",          "P12",  0x801EB624u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "Scene subtree reset: every Scene task deleted (effect heap freed), groups recreated", "trace: with its caller"},
{"B92", "effect_release",       "P12",  0x801D30B4u, H, T|O,   0, 0, nullptr, kTeardownLo, kTeardownHi,  // liveness-roots: value-only
 "effect slots 0 and 3 released (slot 0 back to the boot ref)", "off: the teardown keeps them (refs leak)"},
{"B93", "set_release",          "P12",  0x800CBC08u, N, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "set data release: stageRelease of marked types, manager clear, setid free", "trace"},
{"B94", "path_light_release",   "P12",  0x80177848u, H, T|O,   0, 0, nullptr, kTeardownLo, kTeardownHi,  // liveness-roots: value-only
 "PATH.PTP and light released", "off: the teardown keeps them (leak)"},
{"B95", "motion_purge",         "P12",  0x80412764u, H, T|O,   0, 0, nullptr, kTeardownLo, kTeardownHi,  // liveness-roots: value-only
 "motion PurgeAll (every ARAM clip node, refcount ignored; banks kept)", "off: the teardown keeps the clips"},
{"B96", "dat_delete",           "P12",  0x8004CF90u, H, T,     0, 0, nullptr, kTeardownLo, kTeardownHi,  // liveness-roots: value-only
 "dat.one ONE object deleted; action controller -> 1", "trace: the teardown's ONE deletes"},
{"B97", "tbgread_survive",      "P13",  0x8004506Cu, H, T,     0, 0, kTbgRequest, 0, 0,  // liveness-roots: value-only
 "TBGRead requests / completions survive teardown (no flush)", "trace: every TBGRead request with its caller"},
{"B98", "request_list_survive", "P13",  0x8006B6C8u, H, T,     0, 0, kTeardownEntry, 0, 0,  // liveness-roots: value-only
 "request list not cleared at teardown (next GadgetCommonDataStart clears it)",
 "trace: the list words 0x80576FA4..+0xC at each teardown"},  // liveness-roots: value-only
{"G1",  "trace",                "-",    0,           G, 0,     0, 0, nullptr, 0, 0,
 "global", "all | <id or name>,... : trace every listed switch (those that accept trace)"},
{"G2",  "trace_file",           "-",    0,           G, 0,     0, 0, nullptr, 0, 0,
 "global", "<path>: trace lines go to this file instead of stdout"},
{"G3",  "list",                 "-",    0,           G, 0,     0, 0, nullptr, 0, 0,
 "global", "1: print this registry at start (--sl-list prints it and exits)"},
{"G4",  "gimmick",              "P9",   0,           G, T,     0, 0, nullptr, 0, 0,
 "gimmick construction (Create of each class, r7-gimmick-catalogue gimmicks.tsv, 188 classes)",
 "<CLASS>,... | * : trace channel gimmick.<class>, one line per Create of the listed classes"},
{"G5",  "linksw",               "P9",   0x80169430u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "link-switch read 0x80169430 (pollers and inhibitors, catalogue section 5.3)", "1: trace every switch read with its caller"},  // liveness-roots: value-only
{"G6",  "charcmd",              "P9",   0x8015FAD0u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "item request CharCommand type 4 builder 0x8015FAD0", "1: trace every item request"},  // liveness-roots: value-only
{"G7",  "mission",              "P9",   0x8007420Cu, H, T,     0, 0, kMissionPath, 0, 0,  // liveness-roots: value-only
 "mission-target counter path 0x8007420C"  // liveness-roots: value-only
  " -> 0x80074060"  // liveness-roots: value-only
  ", marker 0x802B4660", "1: trace every mission counter call"},  // liveness-roots: value-only
{"G8",  "score",                "P9",   0x802067B0u, H, T,     0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "score 0x802067B0 (codes from rings, kills, awards)", "1: trace every score call"},  // liveness-roots: value-only
{"G9",  "stagedispatch",        "P1-P12", 0x801762D0u, H, T,   0, 0, nullptr, 0, 0,  // liveness-roots: value-only
 "stage sequence / action request 0x801762D0 (Init, Play, End, TryAgain, goal)", "1: trace every action request"},  // liveness-roots: value-only
};
// clang-format on

std::vector<std::string>& cli() {
    static std::vector<std::string> list;
    return list;
}
std::string g_trace_file;
bool g_list = false;
std::string g_gimmick;
std::FILE* g_out = nullptr;
std::uint64_t g_lines = 0;
std::mutex g_mutex;

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

int find(std::string_view name) {
    const std::string n = lower(name);
    for (int i = 0; i < kCount; ++i)
        if (n == kDefs[i].name || n == lower(kDefs[i].id)) return i;
    return -1;
}

bool parse_int(std::string_view s, std::int32_t& out) {
    if (s.empty()) return false;
    std::string text(s);
    char* end = nullptr;
    const long v = std::strtol(text.c_str(), &end, 0);
    if (end == nullptr || *end != '\0') return false;
    out = static_cast<std::int32_t>(v);
    return true;
}

bool trace_all(std::string_view list, std::string* error) {
    const std::string l = lower(list);
    if (l == "all" || l == "1") {
        for (int i = 0; i < kBehaviours; ++i)
            if (kDefs[i].accept & kTrace) g_state.mode[i] = Mode::Trace;
        return true;
    }
    if (l == "0" || l.empty()) return true;
    std::size_t start = 0;
    bool ok = true;
    while (start <= l.size()) {
        const std::size_t comma = l.find(',', start);
        const std::string item = l.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (!item.empty()) {
            const int i = find(item);
            if (i < 0 || i >= kBehaviours || !(kDefs[i].accept & kTrace)) {
                if (error) *error += "SHADOW_SL_TRACE: '" + item + "' is not a traceable switch; ";
                ok = false;
            } else {
                g_state.mode[i] = Mode::Trace;
            }
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return ok;
}

std::string upper(const char* s) {
    std::string out(s);
    for (char& ch : out) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return out;
}

std::string accept_text(std::uint8_t a) {
    std::string s = "orig";
    if (a & kTrace) s += "|trace";
    if (a & kOff) s += "|off";
    if (a & kAlt) s += "|alt";
    if (a & kValue) s += "|<int>";
    return s;
}

const char* env_default(const char* name) { return std::getenv(name); }

}  // namespace

const Def* defs() noexcept { return kDefs; }

void reset() noexcept {
    for (int i = 0; i < kCount; ++i) {
        g_state.mode[i] = Mode::Orig;
        g_state.value[i] = kDefs[i].value;
    }
    g_trace_file.clear();
    g_list = false;
    g_gimmick.clear();
}

std::string env_name(Id id) {
    switch (id) {
    case G_GIMMICK: return "SHADOW_GIMMICK_TRACE";
    case G_LINKSW: return "SHADOW_LINKSW_TRACE";
    case G_CHARCMD: return "SHADOW_CHARCMD_TRACE";
    case G_MISSION: return "SHADOW_MISSION_TRACE";
    case G_SCORE: return "SHADOW_SCORE_TRACE";
    case G_STAGEDISPATCH: return "SHADOW_STAGEDISPATCH_TRACE";
    default: return "SHADOW_SL_" + upper(kDefs[id].name);
    }
}

bool gimmick_traced(std::string_view cls) {
    if (g_gimmick.empty()) return false;
    if (g_gimmick == "*" || g_gimmick == "all") return true;
    const std::string c = lower(cls);
    std::size_t start = 0;
    while (start <= g_gimmick.size()) {
        const std::size_t comma = g_gimmick.find(',', start);
        if (g_gimmick.compare(start, comma == std::string::npos ? std::string::npos : comma - start, c) == 0) return true;
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return false;
}

const GimmickCreate* gimmick_creates(std::size_t& n) noexcept {
    n = sizeof(kGimmicks) / sizeof(kGimmicks[0]);
    return kGimmicks;
}

namespace {
struct Init {
    Init() { reset(); }
} g_init;
}  // namespace

bool set(std::string_view name, std::string_view value, std::string* error) {
    const int i = find(name);
    if (i < 0) {
        if (error) *error = "unknown stage-loading switch '" + std::string(name) + "'";
        return false;
    }
    const Def& d = kDefs[i];
    if (i == G_TRACE) return trace_all(value, error);
    if (i == G_TRACE_FILE) {
        g_trace_file = std::string(value);
        return true;
    }
    if (i == G_LIST) {
        g_list = !(value.empty() || value == "0");
        return true;
    }
    if (i == G_GIMMICK) {
        g_gimmick = lower(value);
        g_state.mode[i] = (g_gimmick.empty() || g_gimmick == "0" || g_gimmick == "orig") ? Mode::Orig : Mode::Trace;
        if (g_state.mode[i] == Mode::Orig) g_gimmick.clear();
        return true;
    }
    if (i > G_GIMMICK) {  // the catalogue's trace channels: 1 / trace, or 0 / orig
        const std::string v = lower(value);
        if (v == "1" || v == "trace" || v == "on") g_state.mode[i] = Mode::Trace;
        else if (v == "0" || v == "orig" || v.empty()) g_state.mode[i] = Mode::Orig;
        else {
            if (error) *error = std::string(d.name) + " accepts 1 or 0";
            return false;
        }
        return true;
    }
    const std::string v = lower(value);
    if (v == "orig" || v == "on" || v == "default" || v.empty() || (v == "1" && !(d.accept & kValue))) {
        g_state.mode[i] = Mode::Orig;
        g_state.value[i] = d.value;
        return true;
    }
    if (v == "trace" && (d.accept & kTrace)) {
        g_state.mode[i] = Mode::Trace;
        return true;
    }
    if ((v == "off" || (v == "0" && !(d.accept & kValue))) && (d.accept & kOff)) {
        g_state.mode[i] = Mode::Off;
        return true;
    }
    if (v == "alt" && (d.accept & kAlt)) {
        g_state.mode[i] = Mode::Alt;
        return true;
    }
    std::int32_t n = 0;
    if ((d.accept & kValue) && parse_int(v, n)) {
        if (n < 1) {
            if (error) *error = std::string(d.name) + ": value must be 1 or more";
            return false;
        }
        g_state.value[i] = n;
        g_state.mode[i] = n == d.value ? Mode::Orig : Mode::Alt;
        return true;
    }
    if (error) *error = std::string(d.name) + " does not accept '" + std::string(value) + "' (accepts " + accept_text(d.accept) + ")";
    return false;
}

void add_cli(std::string assignment) { cli().push_back(std::move(assignment)); }

std::vector<std::string> configure(const char* (*getenv_fn)(const char*)) {
    if (getenv_fn == nullptr) getenv_fn = env_default;
    reset();
    std::vector<std::string> errors;
    // The global trace list first, so a single switch's own variable can refine it.
    for (int i = kCount - 1; i >= 0; --i) {
        const std::string var = env_name(static_cast<Id>(i));
        const char* v = getenv_fn(var.c_str());
        if (v == nullptr) continue;
        std::string error;
        if (!set(kDefs[i].name, v, &error)) errors.push_back(var + ": " + error);
    }
    for (const std::string& a : cli()) {
        const std::size_t eq = a.find('=');
        std::string error;
        const bool ok = eq == std::string::npos ? set(a, "trace", &error) : set(a.substr(0, eq), a.substr(eq + 1), &error);
        if (!ok) errors.push_back("--sl " + a + ": " + error);
    }
    return errors;
}

bool any_set() noexcept {
    for (int i = 0; i < kCount; ++i)
        if (g_state.mode[i] != Mode::Orig) return true;
    return false;
}

std::string summary() {
    std::string s;
    for (int i = 0; i < kCount; ++i) {
        const Mode m = g_state.mode[i];
        if (m == Mode::Orig) continue;
        if (!s.empty()) s += ',';
        s += kDefs[i].name;
        s += '=';
        if (i == G_GIMMICK) s += g_gimmick;
        else if (m == Mode::Trace) s += "trace";
        else if (m == Mode::Off) s += "off";
        else if (kDefs[i].accept & kValue) s += std::to_string(g_state.value[i]);
        else s += "alt";
    }
    return s.empty() ? "none" : s;
}

void dump(std::FILE* out) {
    std::fprintf(out, "Stage-loading switches (%d behaviours + %d globals; docs/STAGE_LOADING_SWITCHES.md)\n",
                 static_cast<int>(kBehaviours), static_cast<int>(kCount - kBehaviours));
    std::fprintf(out, "id\tvariable\tdefault\taccepts\tmechanism\towner\tphase\tcurrent\tbehaviour\teffect\n");
    for (int i = 0; i < kCount; ++i) {
        const Def& d = kDefs[i];
        const char* mech = d.mechanism == Mechanism::Hook ? "hook" : d.mechanism == Mechanism::Native ? "native" : "global";
        std::string def = (d.accept & kValue) ? std::to_string(d.value) : (d.mechanism == Mechanism::Global ? "unset" : "orig");
        std::string cur;
        if (d.mechanism == Mechanism::Global) cur = "-";
        else if (g_state.mode[i] == Mode::Orig) cur = def;
        else if (g_state.mode[i] == Mode::Trace) cur = "trace";
        else if (g_state.mode[i] == Mode::Off) cur = "off";
        else cur = (d.accept & kValue) ? std::to_string(g_state.value[i]) : "alt";
        std::fprintf(out, "%s\t%s\t%s\t%s\t%s\t0x%08X\t%s\t%s\t%s\t%s\n", d.id, env_name(static_cast<Id>(i)).c_str(),
                     def.c_str(), d.mechanism == Mechanism::Global ? "-" : accept_text(d.accept).c_str(), mech,
                     static_cast<unsigned>(d.owner), d.phase, cur.c_str(), d.behaviour, d.effect);
    }
}

bool list_requested() noexcept { return g_list; }

void trace_line(Id id, const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_out == nullptr) {
        if (!g_trace_file.empty()) g_out = std::fopen(g_trace_file.c_str(), "w");
        if (g_out == nullptr) g_out = stdout;
    }
    char text[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    std::fprintf(g_out, "[sl] %s %s %s\n", kDefs[id].id, kDefs[id].name, text);
    if (g_out != stdout) std::fflush(g_out);
    ++g_lines;
}

std::uint64_t trace_lines() noexcept { return g_lines; }

}  // namespace stageload::sw
