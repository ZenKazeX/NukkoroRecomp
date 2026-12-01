#pragma once

// Original-game bugs fixed on purpose - DELIBERATE DEVIATIONS from the original, each chosen by the user and recorded
// in docs/GAME_ERRATA.md, kept apart from the exact-equivalence results (an A/B against the original measures them
// separately: SHADOW_ERRATA=0 restores the original behaviour for that comparison only).
//
// E1 (user 2026-11-02) EnemyBaseAI's state-machine lock byte is never initialised.
//   EnemyBaseAI::EnemyBaseAI (0x8019F1D4; base 0x8019B72C writes +0x0C..+0x18) zeroes its state machine at +0x28
//   (+0x28 owner, +0x2C current state, +0x30 previous state) but not the lock byte at +0x34, then sets the initial
//   state (0x8019F528 = StateMachine::Start, this + 0x28). Start makes no transition while the lock byte is nonzero
//   (it then only clears the byte, at 0x8019F5C8). A nonzero byte - heap memory is not cleared, the byte is whatever
//   an earlier user (a freed thread stack) left - makes that enemy's AI skip its initial state: it starts with no
//   state instead of EnemyAIState_EnemyBaseAI_None (whose enter, 0x801A0000, records the owner), until its first
//   ChangeState (0x8019FD00), which then runs without a None exit. The sibling state machine at +0x38 (init
//   0x8019FC18) zeroes its lock byte, and Start leaves it 0: 0 is the intended initial value. Westopolis replay,
//   original game: 17 of 30 AIs skip it (first two at 22.2 s and 23.5 s: 0x00, 0x21). Fix: the byte is 0 when the constructor starts (no
//   constructor in the chain writes it before Start reads it - checked for the base, EnemyBaseAI and its 10 derived
//   constructors).

//
// E2 (user 2026-11-03) Player::PlayerMotion's counter at +0x3EC is never initialised.
//   ShadowMotion::update sub0 (0x800B4B3C) increments +0x3EC whenever bit 0x18 of the motion's flag set (+0xA8,
//   fn_8006CEA0) is set, and the new value's parity selects ShadowMotion vf13 (0x800B54C8) or vf14 (0x800B541C): a
//   matched pair that sets / clears flag 3 and switches the player model's atomics with RpClumpForAllAtomics
//   (callbacks 0x80039298 / 0x800393A8) - a toggle of the model. The base constructor Player::PlayerMotion
//   (0x800AAE18) memsets +0xD0..+0x3DF and stores +0x3E0, +0x3E8, +0x3F0 but not +0x3EC; ShadowMotion's constructor
//   (0x800B5844) does not write it either; the increment is its only store. The object (0x868 bytes) is allocated over
//   a freed loader thread's stack, so the toggle's phase comes from that stack's leftover bytes (Westopolis:
//   0x810132E0, even) - and a native loader changes them: 9 of 40 stages start in the other phase with the native
//   background read (docs/NATIVE_WORKERS.md 5a, W0b). Fix: +0x3EC is 0 when the base constructor starts (its first
//   write is the increment). +0x3E4, also skipped by that constructor, is not proven to be read uninitialised and is
//   not touched.
//
// E3 (user 2026-11-05) The landscape's texture-pattern animations run one clock per streamed block.
//   Every land block's display layer (TObjLand slot layer, docs: spec_TBlockManage 3.4/3.5) gets its own
//   TTextureChange when its world finishes loading: the RG1 callback 0x80046438 calls 0x8004FBD0, which makes the set
//   (0x8004F6D0 -> constructor 0x8004F4A8 -> 0x8004F284 stores its clock +0x34 = 0) as a child of task group 3, and
//   stores the set's handle {u16, s16} in the slot layer (+0x0C + 12 k). The set's update (0x8004F3C4) adds 60 dt
//   to its own clock; the frame choice (0x8004F0FC) reads that clock (the event clock 0x805E4A60 only while a
//   cutscene sets it >= 0). So a pattern's phase is the time since ITS BLOCK finished streaming in: GUN Fortress's
//   corridor lights (s0600_zn055, period 64) blink out of step from block to block, by however long apart the blocks
//   loaded - an artefact of the console's block streaming, not of the authored pulse. Fix: when a land layer's set
//   has just been made (0x80038148, whose only caller is that callback, right after the handle was stored), every
//   live land set - a TTextureChange in group 3 whose handle a loaded TObjLand slot holds - takes the clock of the
//   oldest one (group 3 appends children at its tail, 0x8004F014). The blocks there since the stage started keep
//   their original clock; every later block joins it. Sets of objects (0x8004FA40) are untouched. Read from guest
//   memory only, so a savestate needs nothing extra.//
// E4 (user 2026-11-10) A dialogue line's subtitle window is shorter than its English voice.
//   MessageTask::update (0x801FB5AC) closes a line's window at record +0xC frames / 60 s (the tables fit the Japanese
//   clips: 4,084 of 9,138 voiced records are shorter than the English clip) and never looks at the voice. The voice is
//   then cut by the next queued part of the message (0x801FB8E8) or by an enqueue of equal or higher priority
//   (0x801FB210 -> reset 0x801FAEF4), even after the window had gone. Fix, voice language English only, in the native
//   MessageTask update (gekko/native_message_system.h): the game's interruptions stay. The manager's words stay the original
//   state machine; the subtitle stays on screen until its voice really ends (drawn natively, no game state), and the next
//   part with its own voice waits for that voice instead of cutting it. Details: docs/GAME_ERRATA.md E4.

//
// E5 (Far World, 2026-11-29) The stage fog's colour, stall and end (D1-D3 of distance-streaming-re\05-fog): renderer
//   only, in the RenderWare driver layer (far_world/haze.h, scaffold/rw_driver render_states.cpp); on with --far-world.
//
// E6 (2026-11-29) An event script's far plane is read byte-reversed (D4).
//   The .scr loader's completion 0x8017438C byte-swaps every field of each 0x80-byte command it uses except the far
//   plane +0x44, which EventScr_Tick 0x801740B8 then reads big-endian: event8001 sets far 1.3549568e9 instead of 50000
//   and event8004 never sets its 15000 (distance-streaming-re\05-fog section 6). Fix (with --far-world only, it changes
//   the guest camera's far plane during those scenes): at the completion's entry, before its own swaps, the field is
//   stored in the order the tick reads - for every command whose authored (little-endian) value is a far plane
//   (>= kEventFarPlausible: the smallest far plane any .fog authors is 1500). event1001's +0x44 values 1, 48, 516 and
//   0xDBDBCC are not far planes (a far of 48 would cull the scene away) and stay as the original reads them.
//   On with --far-world (W-C), off otherwise; SHADOW_ERRATA_E6=1 / =0 overrides either way; SHADOW_ERRATA=0 keeps it
//   off.
//
// E7 (user 2026-12-01, both modes) BK_SOLDIER's look-at flag +0x359 is never initialised.
//   BK_SOLDIER's constructor (create 0x8018CAD0 -> 0x8018CCEC -> base 0x8018CDB0) does not write the byte at +0x359;
//   only its AI states store it (0 / 1: 0x8017F5EC, 0x8017FA80 and siblings, through the AI's owner). Its head-bone
//   callback 0x8018F9E4 (registered on node 0x15 by 0x8018E3BC) reads it every frame: nonzero, and the target in sight
//   (0x8018D4D4), it turns the head toward the target. Before the first state stores it the byte is whatever the
//   0x438-byte block's earlier user left in the heap - so the soldier's aim (and what follows from it) depends on the
//   game heap's history: on the user's Westopolis recording rec-west1 the original's result there changes with the
//   shoe-jet count alone (3 or 4 jets allocate differently), and Far World changes the history too (found by bisection:
//   allocation 992900, byte 0x359 alone; docs/far-world/ACTIVATION.md section 9). Fix, in both modes like E1 / E2
//   (the user's decision): the byte is 0 - the value the states store when the soldier does not aim - when the base
//   constructor starts (no constructor in the chain writes it). SHADOW_ERRATA_E7=0 leaves it out; SHADOW_ERRATA=0
//   keeps every erratum off.
//
// E8 (2026-12-01) GUN Fortress's plasma lamps ("torches") go dark one frame in five.
//   The lamps' glow is the Particle3D template "plasmalight" (id 72) of the stage bank stg0600_fx (STG0600_FX.EFD):
//   one particle at a time (max particles 1), emission rate 1.0 per frame, particle life 4.0 frames. The element
//   update (0x804341D0 -> 0x80427E2C) emits first (0x80428338: nothing while count == max) and steps after
//   (0x80428044: age += dt, the unit is removed when age > life + 0.0001). So on the frame the particle reaches age 5
//   nothing is emitted and the particle is removed: the draw (0x80433DA8) finds an empty list and the lamp is dark for
//   that frame; the next frame emits again. Period 5 at 60 Hz: 4 lit frames (ages 1..4) and 1 dark one, a 12 Hz
//   flicker. Fix, in the draw only (guest state after the draw is the original's bit for bit, the emission - which
//   draws the gameplay random generator - keeps its frames): on the dark frame the element's quad record 0, which
//   still holds the age-4 quad the update wrote on the previous frame, is drawn again; on every frame of such an
//   element the quad's vertex colours are scaled by kTorchScale so the lamp's light averaged over the cycle stays the
//   original's (4 lit frames + 1 dark = 5 lit frames at the scale; Talbot-Plateau). Only elements whose template is
//   exactly that one are touched (name, type, id, the stage bank named by its texture block, and the parameters the
//   flicker comes from); the other banks' copies of the template (stg0501, stg0610, stg0611, stg0800, stg0801) and
//   every other effect are left alone. SHADOW_ERRATA_E8=0 leaves it out; SHADOW_ERRATA=0 keeps every erratum off.

#include "gekko/types.h"

namespace gekko {

class Cpu;

namespace errata {

constexpr u32 kEnemyBaseAiConstructor = 0x8019F1D4u;
constexpr u32 kEnemyBaseAiLockOffset = 0x34u;  // the state machine at +0x28, its lock byte at +0xC

constexpr u32 kPlayerMotionConstructor = 0x800AAE18u;
constexpr u32 kPlayerMotionToggleOffset = 0x3ECu;  // ShadowMotion::update sub0's counter

// E3.
constexpr u32 kLandLayerReady = 0x80038148u;      // (world): called only by the RG1 callback 0x80046438
constexpr u32 kTaskGroups = 0x80571C6Cu;          // the task manager (getter 0x8001C4F8); group k = [+4 + 4 k]
constexpr u32 kPatternGroup = 3u;                 // 0x8004F6D0's parent for a set made without one (0x801EB614)
constexpr u32 kTaskNext = 0x0Cu;                  // next sibling, 0-terminated (0x8004F014)
constexpr u32 kTaskFirstChild = 0x14u;
constexpr u32 kTaskVtable = 0x18u;
constexpr u32 kTextureChangeVtable = 0x8051E78Cu;
constexpr u32 kTextureChangeHandle = 0x2Cu;       // {u16 id, s16 gen}: its +0x28 task part's +4 (0x80039EFC)
constexpr u32 kTextureChangeClock = 0x34u;        // f32 frames: 0 at 0x8004F284, += 60 dt at 0x8004F3C4
constexpr u32 kObjLand = 0x80572560u;             // TObjLand (getter 0x8003A868)
constexpr u32 kObjLandSlots = 32u;
constexpr u32 kObjLandSlotSize = 0xC0u;           // +0 state (0 free)
constexpr u32 kObjLandLayers = 15u;
constexpr u32 kObjLandLayerHandle = 0x0Cu;        // + 12 k: the layer's set handle (0x80046438)
constexpr u32 kObjLandLayerStride = 0x0Cu;

// E7.
constexpr u32 kBkSoldierConstructor = 0x8018CDB0u;  // BK_SOLDIER's base constructor (r3 = this)
constexpr u32 kBkSoldierLookOffset = 0x359u;         // the look-at flag the head-bone callback 0x8018F9E4 reads

// E8.
constexpr u32 kParticle3DDraw = 0x80433DA8u;      // EffectParticle3DPJS draw (r3 = the element)
constexpr u32 kEffectLaunch = 0x80426680u;        // EffectManagerPJS Launch (trace only)
constexpr u32 kElementFlags = 0x18u;              // bit 0 alive, bit 3 drawing guard
constexpr u32 kElementListHead = 0xFCu;           // the first live particle (unit), 0 when none
constexpr u32 kElementCapacity = 0x10Cu;          // s32 max particles (the draw's loop bound)
constexpr u32 kElementCount = 0x110u;             // live particles
constexpr u32 kElementBlock = 0x120u;             // -> the template's particle block (template + 0x60)
constexpr u32 kElementCommon = 0x124u;            // -> the template's common block (template + 0x2C)
constexpr u32 kElementRecords = 0x13Cu;           // quad records, 0x98 bytes per particle: 4 RwIm3DVertex of 0x24
constexpr u32 kElementAtomicMode = 0x140u;        // nonzero: one RpAtomic per particle (not this template)
constexpr u32 kQuadVertexStride = 0x24u;
constexpr u32 kQuadVertexColour = 0x18u;          // R, G, B, A bytes
constexpr u32 kTemplateFromCommon = 0x2Cu;
constexpr u32 kTemplateType = 0x20u;              // s16: 5 Particle3D
constexpr u32 kTemplateId = 0x24u;                // the Launch key
constexpr u32 kTemplateTexture = 0x58u;           // -> {char texture[0x20], char archive[0x20]}
constexpr u32 kTorchTemplateId = 72u;
constexpr char kTorchTemplateName[] = "plasmalight";
constexpr char kTorchTexture[] = "bs0000spark01";
constexpr char kTorchArchive[] = "stg0600_fx";    // GUN Fortress's stage effect archive
constexpr u32 kTorchParticleLife = 0x40800000u;   // 4.0f (common + 0x0C)
constexpr u32 kTorchRate = 0x3F800000u;           // 1.0f (block + 0x10)
// The vertex colour scale: the lamp lit on 5 frames of 5 instead of 4 keeps its cycle-averaged light at the original's.
constexpr u32 kTorchScaleNum = 4u, kTorchScaleDen = 5u;

// E6.
constexpr u32 kEventScriptLoaded = 0x8017438Cu;   // the .scr read's completion (r3 = the request: +4 the buffer)
constexpr u32 kEventRequestBuffer = 0x04u;
constexpr u32 kEventScriptCount = 0x04u;          // header +4: the command count (little-endian until the swap)
constexpr u32 kEventScriptCommands = 0x188u;      // commands from +0x188, 0x80 bytes each
constexpr u32 kEventCommandStride = 0x80u;
constexpr u32 kEventCommandFar = 0x44u;
constexpr u32 kEventScriptMaxCommands = 4096u;    // a sanity bound (the largest script on the disc has 12)
constexpr s32 kEventFarPlausible = 1000;

struct Stats {
    u64 ai_constructed = 0;   // EnemyBaseAI constructors entered
    u64 ai_lock_cleared = 0;  // ... whose lock byte held garbage (nonzero) and was cleared
    u64 motion_constructed = 0;      // Player::PlayerMotion constructors entered (E2)
    u64 motion_counter_cleared = 0;  // ... whose +0x3EC held garbage (nonzero) and was cleared
    u64 land_layers_ready = 0;       // land layers loaded (0x80038148 entered, E3)
    u64 land_pattern_sets = 0;       // ... live land pattern sets seen there, summed
    u64 land_clocks_aligned = 0;     // ... whose clock differed from the oldest set's and was set to it
    u64 event_scripts = 0;           // event scripts loaded (0x8017438C entered, E6)
    u64 event_far_fixed = 0;         // ... far-plane fields stored in the order the tick reads
    u64 soldiers_constructed = 0;    // BK_SOLDIER base constructors entered (E7)
    u64 soldier_look_cleared = 0;    // ... whose +0x359 held garbage (nonzero) and was cleared
    u64 torch_draws = 0;             // E8: draws of GUN Fortress plasma-lamp elements served (scaled)
    u64 torch_dark_filled = 0;       // ... of which dark frames drawn with the held age-4 quad
};

// The fix's effect at the constructor's entry (r3 = this): the lock byte becomes 0. Declines (false): the
// constructor's own body runs.
bool enemy_base_ai_constructor_entry(Cpu& c, Stats& stats);

// E2 at Player::PlayerMotion's constructor entry (r3 = this): +0x3EC becomes 0. Declines.
bool player_motion_constructor_entry(Cpu& c, Stats& stats);

// E3 at 0x80038148's entry: every live land pattern set's clock becomes the oldest one's. Declines.
bool land_layer_ready_entry(Cpu& c, Stats& stats);

// Installs every fix unless SHADOW_ERRATA=0 (an A/B against the original only). Returns whether they are installed.
bool install(Cpu& cpu, Stats& stats);

// E6 at 0x8017438C's entry (r3 = the read request): the far-plane fields made readable. Declines.
bool event_script_loaded_entry(Cpu& c, Stats& stats);
// E6: on with --far-world (W-C's behaviour, kept), off without it. SHADOW_ERRATA_E6=1 / =0 is an explicit override
// either way; SHADOW_ERRATA=0 keeps every erratum off. With the native fog owner installed (gekko/native_fog.h) the
// owner of 0x8017438C applies it; otherwise a declining hook does. Returns whether E6 is on.
bool e6_requested(bool far_world) noexcept;
bool install_event_far_erratum(Cpu& cpu, Stats& stats, bool far_world);
// E7 at BK_SOLDIER's base constructor entry (r3 = this): +0x359 becomes 0. Declines. Installed by install()
// (SHADOW_ERRATA_E7=0 leaves it out).
bool bk_soldier_constructor_entry(Cpu& c, Stats& stats);
// E8: whether `element` (a Particle3D element) is a GUN Fortress plasma lamp: its template is exactly
// stg0600_fx's "plasmalight" (name, type 5, id 72, texture bs0000spark01 of archive stg0600_fx, particle life 4.0,
// max particles 1, rate 1.0). Reads guest memory only.
bool torch_element(Cpu& c, u32 element) noexcept;
// E8 at the Particle3D draw's entry (r3 = the element). Any other element, or one E8 does not apply to (not alive,
// guarded, atomic mode, neither one live particle nor the dark frame): declines. A lamp: draws it through the original
// draw (nested, in the caller's own frame) with its quad colours scaled and, on the dark frame, record 0 held, then
// restores every word it changed, and serves the call.
bool particle3d_draw_entry(Cpu& c, Stats& stats);
// E8 on unless SHADOW_ERRATA_E8=0 or SHADOW_ERRATA=0.
bool e8_requested() noexcept;
// E4 is installed with the native message system (native_message_voice_owner.cpp), not here: it needs the owner.

}  // namespace errata
}  // namespace gekko
