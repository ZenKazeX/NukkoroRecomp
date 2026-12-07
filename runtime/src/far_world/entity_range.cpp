// Far World entity range: inert far lives. Contract: include/far_world/entity_range.h; design and rules:
// docs/far-world/ACTIVATION.md; classification: docs/far-world/ENEMY_SPLIT.md.
//
// The original game decides every original object's life alone: the original range, the original pass, the original
// order. Beside it, an entry of a far class gets a FAR LIFE while the camera is within its far range and the original
// does not have the object: the class's own factory and constructor build the real object from the entry, but
// - in the far arena (far_world/far_arena.h), never on the game's heap, and on the arena's private stack;
// - with the task under no parent (never executed), the slot not bound, no collider registered, no layout-state write,
//   no sound request (gekko/far_life_hook.h and the owners that test it);
// - with the registers, the random generator and the task counter as they were before.
// So it is drawn (its holder put its model into the layer world and placed it from the entry) and is otherwise inert.
// It ends when the original admits the entry's spawn (orig_seen: TrySpawn, at the slot's position in the pass, right
// before the factory builds the ORIGINAL object exactly as without Far World), when the camera leaves the far range, or
// when the layout is reset. When the original object leaves by its own range test (orig_out), the far life is built
// again in that moment.

#include "far_world/entity_range.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "far_world/far_arena.h"
#include "far_world/far_render.h"
#include "far_world/far_world.h"
#include "gekko/cpu.h"
#include "gekko/far_life_hook.h"
#include "gekko/far_world_hook.h"
#include "gekko/game_memory_end.h"
#include "gekko/guest_memory.h"
#include "gekko/native_guest_call.h"
#include "gekko/native_object_range.h"
#include "gekko/native_s1_core.h"
#include "gekko/native_set_manager.h"
#include "setobj/set_objects.h"

namespace gekko::far_world {

namespace {

// ---- guest functions whose entries are hooked (Far World on) ------------------------------------------------------
constexpr u32 kLayoutLoad = 0x800CBC54u;      // (holder, stage number, stage index): a stage's layout is loaded
constexpr u32 kSceneReset = 0x801EB624u;      // marks, walks and rebuilds the Scene layer (stage teardown)
constexpr u32 kHolderFadeIn = 0x80160004u;    // (holder, f1 step): the ART GADGET spawn fade-in
constexpr u32 kHolderAlphaApply = 0x801601BCu;  // (f1 alpha, holder): parts to _AL_ (first call), alpha into the parts
constexpr u32 kTaskCtor = 0x8004F014u;        // Task::Task(task, parent)
constexpr u32 kAdbTaskCtorLink = 0x8004F4CCu;  // liveness-roots: value-only (Task::Task's return inside the ADB task ctor 0x8004F4A8)
constexpr u32 kMalloc = 0x803A3E14u;          // MSL malloc(size) (operator new 0x803A1380 calls it)
constexpr u32 kFree = 0x803A3DA4u;            // MSL free(p) (operator delete 0x803A1334 calls it)
constexpr u32 kColliRegister = 0x800C4F74u;   // (world, shared_ptr<collider>*): a weak entry into the group's list
constexpr u32 kColliUnregister = 0x800C4AC4u; // (world, collider): erase it, expired entries and its contacts
constexpr u32 kRwFrameSyncHierarchy = 0x8048C258u;  // (root frame): sync its LTMs and objects, clear its dirty bits
constexpr u32 kEffectBaseCtor = 0x80426F8Cu;  // every effect's base constructor
constexpr u32 kRandomWrappers[] = {0x8040FAE0u, 0x8040FCD0u, 0x8040FD48u, 0x8040FEE0u};
// Called, not hooked: the layout manager's slot bind / release (native owners), the holder's
// show-all.
constexpr u32 kSlotBind = 0x800CA0B8u;        // (slot, object): slot +0x0C, entry flags | 2, & ~4
constexpr u32 kSlotRelease = 0x800C9FD0u;     // (slot): what Gadget::~Gadget releases
constexpr u32 kHolderShowAll = 0x80162B00u;   // (holder): atomics drawn, colliders enabled, bit 2 cleared

// ---- return addresses, values only (never fetched): TrySpawn after its factory create; the scheduler walk 0x8004ECAC
// after its destructor call; inside malloc (the heap log's run of its body) --------------------------------------------------------------------------------------
constexpr u32 kTrySpawnCreateLink = 0x800CA950u;  // liveness-roots: value-only
constexpr u32 kSchedulerDtorLink = 0x8004ED5Cu;  // liveness-roots: value-only
constexpr u32 kMallocLink = 0x803A3E18u;  // liveness-roots: value-only
constexpr u32 kRwSyncDirtyLink = 0x8048C3D0u;  // liveness-roots: value-only

// ---- data ---------------------------------------------------------------------------------------------------------
constexpr u32 kFrameCounter = 0x8057E7F0u;
constexpr u32 kRandomGenerator = 0x805E1894u;  // MT19937: 624 state words, the index, (2504 bytes)
constexpr u32 kRandomGeneratorBytes = 2504u;
constexpr u32 kRwEngineInstance = 0x805F265Cu;  // r13 + 0x615C: RenderWare's engine instance
constexpr u32 kRwDirtyFrames = 0xBCu, kRwFrameDirtyLink = 8u;
constexpr u32 kTaskCount = 0x805EF278u;        // Task::Task ++ / Task::~Task -- (no other reader or writer)
constexpr u32 kGuestBase = 0x80000000u;

constexpr u32 kManagerFactories = 0x14u;
constexpr u32 kManagerSlots = 0x18u;
constexpr u32 kManagerMode = 0x428u;          // bit 0: restricted (an event runs)
constexpr u32 kSlotCount = 0x800u;
constexpr u32 kSlotSize = 0x20u;
constexpr u32 kSlotFactoryIndex = 0x10u;
constexpr u32 kFactoryCreate = 0x0Cu;
constexpr u32 kEntryFlags = 0x18u;
constexpr u32 kEntryLink = 0x22u;
constexpr u32 kEntryRange = 0x23u;
constexpr u32 kSdaGlobalLeave = 0x3274u;
// Task (0x8004F014 / 0x8004EF18): +4 flags, +8 previous sibling (the first child's is the last), +0xC next sibling,
// +0x10 parent, +0x14 first child, +0x18 vtable.
constexpr u32 kTaskFlags = 0x04u, kTaskPrev = 0x08u, kTaskNext = 0x0Cu, kTaskParent = 0x10u, kTaskFirstChild = 0x14u,
              kTaskVtable = 0x18u, kVtableDtor = 0x08u;
constexpr u32 kSlotObject = 0x0Cu;  // the slot's live object (0x800CA0B8)
constexpr u32 kObjectSlot = 0x28u;  // Gadget +0x28: its slot
constexpr u32 kObjectFresh = 0x2Cu; // the class's own members start here (0x8015AE00 writes up to +0x28)

// ---- the model holder (GadgetModelInfo): object +0x38 in the first eight far classes (each constructor assigns it
// there, 0x800CE7D8(this + 0x38)), elsewhere in the ELEC classes - ClassLife::holder ------------------------------------
constexpr u32 kHolderTimers = 0x38u;      // +0x38 timer, +0x3C bits, +0x40 blink timer, +0x44 fade alpha, +0x48 step
constexpr u32 kHolderBits = 0x3Cu;        // bit 2 hidden, 4/5 blink, 6 parts in _AL_, 7 fading, 8 out, 9 in, 10 faded
constexpr u32 kHolderAlpha = 0x44u;
constexpr u32 kHolderParts = 0x4Cu;       // std::list of parts: the sentinel at +4 (+0x50), its first at +0x54
constexpr u32 kHolderHidden = 1u << 2, kHolderFadeOut = 1u << 8;
constexpr u32 kPartNext = 0x04u, kPartClump = 0x08u;  // a part node: its clump
constexpr u32 kClumpAtomics = 0x08u, kAtomicInClump = 0x40u;  // RpClump's atomic list, RpAtomic's link in it

// ---- the far classes' lives (ACTIVATION.md section 2) ---------------------------------------------------------------
// Per class: its deleting destructor (vtable +8: where the entity range deactivates instead of destroying), the
// object's size (its create's operator new), the state word whose values up to `state_max` are an intact object (a
// broken one is destroyed and its entry built afresh, as the original game builds it afresh), and what its update makes
// that its destructor releases (member offset, the release function, its second argument) - released at the
// deactivation, which then puts the object's own bytes back as its constructor left them. DASHPANEL / JUMP_BOARD keep
// two cool-down timers in a block behind +0x40 (0x80169DF8), put back too. Decompiles: ghidra\decomp.
struct Release {
    u32 offset = 0, function = 0, arg2 = 0;
    bool with_arg2 = false;
};
// The far range of a class (docs/far-world/ACTIVATION.md section 10): Authored = props_scale x the authored range (no
// class since section 10.6: a finite multiple of the authored range still pops in under a land drawn to the horizon);
// Land = the land's own visibility (rule R3 of distance-streaming-re r4-03): the entry is within
// the host horizon (far_world/far_render.h: the stage's farthest corner from the eye, so every point of the stage) and
// the land around it is drawn from the current eye region (far_world_hook::point_land_shown: region rules V3 / V5).
// Without a published host view (the legacy renderer of the DEV exe) Land falls back to Authored.
enum class FarRange : u8 { Authored, Land };
struct ClassLife {
    std::string_view name;
    u32 create, dtor, size;   // the factory create (its activation point), the deleting destructor, the object size
    s32 state;          // offset of the state word, -1 none
    u32 state_max;
    Release release[2];
    bool timers;        // DASHPANEL / JUMP_BOARD: 16 bytes at **(object + 0x40)
    u32 holder = 0x38u; // the object's GadgetModelInfo pointer (the eight first classes: +0x38)
    FarRange range = FarRange::Authored;
    bool switch_link = false;  // R2: no entity while switch[entry link] == 1 (the constructor's own "done at once")
    u32 place[3] = {0u, 0u, 0u};  // (object): re-placed after a deactivation put the state back (pose, colliders, look)
};
constexpr u32 kEmitterReset = 0x801D48FCu;    // (emitter): stop and clear a sound emitter member
constexpr u32 kParticlesReset = 0x800CCB80u;  // (shared_ptr<particle set>*): reset to empty
constexpr u32 kWeakCharInfoReset = 0x8008D78Cu;  // (weak_ptr<CharInfo>*): reset (FIRE_RING's toucher)
constexpr u32 kHolderPtrDtor = 0x800CDB44u;   // (shared_ptr<GadgetModelInfo>*, -1): release
// The ELEC classes of Mad Matrix (docs/far-world/ACTIVATION.md section 10; decompiles in ghidra\decomp):
//  ELEC_BARRIER  create 0x80263BC0 (new 0x50) ctor 0x8026401C, vtable 0x8054D094: dtor 0x80263F88, update 0x80263E58;
//                state +0x48 (0 closed; 1 opening, then Slot_Remove), holder +0x3C, link +0x40 (= entry +0x22);
//                its pose never changes (0x80263C44 every update from the entry's transform).
//  ELEC_FIREWALL create 0x801F68EC (0xB8) ctor 0x801F75F8, vtable 0x80543364: dtor 0x801F7268, update 0x801F7024;
//                state +0x50 (0 wait, 1 rise, 2 settle, 3 rest; 4 broken: fragments, Slot_Remove), holder +0x4C; pose
//                0x801F6B00 (holder matrix from +0x54), colliders 0x801F6DD4 (their scale / offset from +0x54). Its
//                look 0x801F6EEC (a material colour from +0x5C) is not re-made: it writes the model's material, which
//                the next update writes again.
//  ELEC_BIGBLOCK create 0x80158A10 (0x70) ctor 0x8015922C, vtable 0x8052BE24: dtor 0x8015918C, update 0x80158F58;
//                state +0x5C (0 wait, 1 move, 2 settle, 3 rest), holder +0x54; pose 0x80158A94 (from +0x60).
//  ELEC_BOMB     create 0x802642A8 (0x60) ctor 0x8026484C, vtable 0x8054D108: dtor 0x80264794, update 0x802645E4;
//                state +0x40 (0 armed; 1 defusing, 2 defused -> mission counter, entry killed), holder +0x38; its
//                constructor makes the entry's aux ElecBombData (SetAux 0x800C9D18: held, made at the activation) and a
//                mission marker (0x802B4660 -> 0x802B50C4) whose task 0x8004E65C goes under the HUD's task (an orphan:
//                linked at the activation, unlinked at the deactivation). Its pose never changes (0x80264388).
// BREAK_BLAST (the breakable blocks, Westopolis roadblocks; ACTIVATION.md section 10.6):
//  BREAK_BLAST   create 0x800ECD2C (new 0x48, task group 0xB) ctor 0x800ED378, vtable 0x80525B58: dtor 0x800ED020,
//                update 0x800ECFA0; state +0x40 (0 built; 1 armed by the first update; 2 hit by a class-0x10 attack in
//                the collider callback 0x800ECDB0 -> Slot_Remove 0x8015AB78), holder +0x38 (BLASTBREAK.BIN), transform
//                +0x30 from the entry (0x800ECF14). The constructor draws no random number, makes no effect, sound or
//                task; its collider and hit callback go through 0x801622EC like ELEC_FIREWALL / ELEC_BIGBLOCK. Its pose
//                never changes.
//  BRK_OBJ       create 0x800F1734 (new 0x48, task group 0xB) ctor 0x800F2298, vtable 0x80525FF4: dtor 0x800F2010,
//                update 0x800F1F88; kind +0x40 from the entry (0x800CA1A4), state +0x44 (0 built; 1 armed by the
//                first update; 2 hit by a qualifying attack in the callback 0x800F1910 -> break 0x800F17B8 and
//                Slot_Kill 0x800C9F1C), holder +0x3C (0x801641F4, BREAKOBJ.BIN, as ELEC_BARRIER), collider and hit
//                callback through 0x801623AC. No random draw, effect, sound or task in the constructor; pose fixed.
constexpr ClassLife kClassLives[] = {
    {"ART GADGET", 0x800E4360u, 0x800E56ACu, 0x88u, 0x58, 1u, {{0x64u, kEmitterReset}, {0x40u, kParticlesReset}}, false, 0x38u,
     FarRange::Land},
    {"ART GADGET ZONE", 0x800E42D0u, 0x800E56ACu, 0x88u, 0x58, 1u, {{0x64u, kEmitterReset}, {0x40u, kParticlesReset}}, false,
     0x38u, FarRange::Land},
    {"ART WORK", 0x800E5E70u, 0x800E6460u, 0x90u, 0x68, 1u, {{0x48u, kParticlesReset}, {0x6Cu, kEmitterReset}}, false, 0x38u,
     FarRange::Land},
    {"ART WORK ZONE", 0x800E5DE0u, 0x800E6460u, 0x90u, 0x68, 1u, {{0x48u, kParticlesReset}, {0x6Cu, kEmitterReset}}, false,
     0x38u, FarRange::Land},
    {"STICK", 0x80121E94u, 0x80122DBCu, 0x88u, 0x4C, 1u, {{0x68u, kEmitterReset}, {0x50u, kParticlesReset}}, false, 0x38u,
     FarRange::Land},
    {"SAVEPOINT", 0x801177D8u, 0x801187E8u, 0x58u, 0x48, 2u, {{0x40u, kHolderPtrDtor, 0xFFFFFFFFu, true}, {}}, false, 0x38u,
     FarRange::Land},
    {"DASHPANEL", 0x800FF3D8u, 0x800FF894u, 0x50u, -1, 0u, {{}, {}}, true, 0x38u, FarRange::Land},
    {"JUMP_BOARD", 0x8010E8FCu, 0x8010ED38u, 0x58u, -1, 0u, {{}, {}}, true, 0x38u, FarRange::Land},
    {"ELEC_BARRIER", 0x80263BC0u, 0x80263F88u, 0x50u, 0x48, 0u, {{}, {}}, false, 0x3Cu, FarRange::Land, true, {}},
    {"ELEC_FIREWALL", 0x801F68ECu, 0x801F7268u, 0xB8u, 0x50, 3u, {{}, {}}, false, 0x4Cu, FarRange::Land, false,
     {0x801F6B00u, 0x801F6DD4u, 0u}},
    {"ELEC_BIGBLOCK", 0x80158A10u, 0x8015918Cu, 0x70u, 0x5C, 3u, {{}, {}}, false, 0x54u, FarRange::Land, false,
     {0x80158A94u, 0u, 0u}},
    {"ELEC_BOMB", 0x802642A8u, 0x80264794u, 0x60u, 0x40, 0u, {{}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"BREAK_BLAST", 0x800ECD2Cu, 0x800ED020u, 0x48u, 0x40, 1u, {{}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"BRK_OBJ", 0x800F1734u, 0x800F2010u, 0x48u, 0x44, 1u, {{}, {}}, false, 0x3Cu, FarRange::Land, false, {}},
    // r10 triage (distance-streaming-re r10-unproven-far-triage, ACTIVATION.md 10.7): constructors that read only their
    // entry, BIN and stage resources, colliders through 0x800C4F74 (held); no random draw, effect, sound, target or switch
    // write within four calls.
    {"FOOTING", 0x801496ECu, 0x80149990u, 0x48u, -1, 0u, {{}, {}}, false, 0x3Cu, FarRange::Land, false, {}},
    {"SECRET DISK", 0x802FA360u, 0x802FA74Cu, 0x58u, 0x50, 1u, {{0x48u, kParticlesReset}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"FIRE_RING", 0x80135688u, 0x80135E04u, 0x70u, 0x60, 1u, {{0x58u, kParticlesReset}, {0x50u, kWeakCharInfoReset}}, false, 0x38u, FarRange::Land, false, {}},
    {"FALL_HIWAY", 0x8032B52Cu, 0x8032BE14u, 0x58u, 0x40, 0u, {{0x50u, kParticlesReset}, {}}, false, 0x3Cu, FarRange::Land, false, {}},
    {"FALL_LARGE", 0x8032AD30u, 0x8032B21Cu, 0x78u, 0x40, 3u, {{0x68u, kParticlesReset}, {}}, false, 0x3Cu, FarRange::Land, false, {0x8032ADB4u, 0u, 0u}},
    {"Fruit", 0x801056F4u, 0x80106098u, 0x50u, 0x48, 1u, {{0x40u, kParticlesReset}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"CAGE", 0x800F25B4u, 0x800F2CCCu, 0x60u, 0x50, 0u, {{}, {}}, false, 0x38u, FarRange::Land, true, {}},
    {"POP FOOTING", 0x8022BFACu, 0x8022C568u, 0x80u, 0x5C, 4u, {{}, {}}, false, 0x40u, FarRange::Land, false, {0x8022C034u, 0x8022C0E0u, 0u}},
    {"ELEC_PILLAR", 0x8021C930u, 0x8021CB18u, 0x40u, -1, 0u, {{}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"CATAPULT", 0x8014211Cu, 0x80142898u, 0x70u, 0x64, 0u, {{}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"MAGMA GUARD", 0x8022B0A0u, 0x8022B730u, 0x68u, 0x48, 1u, {{0x58u, kParticlesReset}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"CLOSE WALL", 0x80228D5Cu, 0x8022918Cu, 0x78u, 0x58, 1u, {{}, {}}, false, 0x40u, FarRange::Land, false, {}},
    {"ELEC_CIRCUIT", 0x801F7BC8u, 0x801F7E68u, 0x48u, 0x40, 1u, {{}, {}}, false, 0x38u, FarRange::Land, true, {}},
    // UNBRK_CONTAINER: its body (GameObject +0x30) is a separate allocation the put-back does not cover: re-placed from
    // the entry by 0x800FC2C8(object, slot), the holder by 0x800FC25C. ContainerBehavior +0x48 is made by the first update
    // (state 0 -> 1, ground settling): released with 0x800EF1D8(-1) as its destructor does.
    {"UNBRK_CONTAINER", 0x800FC17Cu, 0x800FC628u, 0x58u, 0x50, 1u, {{0x48u, 0x800EF1D8u, 0xFFFFFFFFu, true}, {}}, false, 0x38u,
     FarRange::Land, false, {0x800FC2C8u, 0x800FC25Cu, 0u}},
    // MOVE_FOOTING / FootingRoll / PLANE RAIL keep their pose in a char-info block outside the object's bytes: only the
    // unmoved state 0 is intact, a moved one is destroyed at the range leave and built afresh (the original's respawn
    // look; not one lifetime - DEVIATIONS A16). ROCKET: the rocket body is made by its first update (still appears late).
    {"DAMAGE BLOCK", 0x80143430u, 0x801436D4u, 0x48u, -1, 0u, {{}, {}}, false, 0x3Cu, FarRange::Land, false, {}},
    {"ELEC_SMALLPILLAR", 0x8023131Cu, 0x80231500u, 0x40u, -1, 0u, {{}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"CAPTURE_CAGE", 0x800F386Cu, 0x800F40A8u, 0x68u, 0x54, 1u, {{0x40u, 0x80051CFCu, 0xFFFFFFFFu, true}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"MAGMA", 0x8027BD00u, 0x8027C16Cu, 0x70u, 0x5C, 1u, {{0x40u, kParticlesReset}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"MOVE_FOOTING", 0x80149C40u, 0x8014B830u, 0x168u, 0x70, 0u, {{0x138u, kEmitterReset}, {0xDCu, kParticlesReset}}, false, 0x40u, FarRange::Land, false, {}},
    {"FootingRoll", 0x802619F4u, 0x80261A78u, 0x88u, 0x68, 0u, {{}, {}}, false, 0x60u, FarRange::Land, false, {}},
    {"PLANE RAIL", 0x802ABEA0u, 0x802AC14Cu, 0x60u, 0x48, 0u, {{}, {}}, false, 0x38u, FarRange::Land, false, {}},
    {"ROCKET", 0x80114CC4u, 0x80115584u, 0xA0u, -1, 0u, {{0x40u, 0x80114ED8u, 0xFFFFFFFFu, true}, {}}, false, 0x38u, FarRange::Land, false, {}},
};
// ---- holder adoption (design B, docs/far-world/HOLDER_ADOPTION.md) --------------------------------------------------
// The entry owns the model holder (GadgetModelInfo); the gameplay object keeps the original lifecycle. Per class: the
// factory create (the scaffold run and the candidate check), the deleting destructor of the object that owns the holder
// (where the holder is put back at the entry pose), where the holder sits in that owner, whether the owner keeps it in a
// shared_ptr {pointer, control block} (the builders 0x8015FBE4 / 0x8015FDBC) or as a raw pointer (new 0x74 + 0x801641F4 /
// 0x80164360; deleted with the owner), the placement run after the scaffold create when the constructor does not place
// the model itself, and whether the scaffold needs the homing-target manager to exist (0x80060180 makes it lazily).
//  SPACEGADGET  create 0x8026B500 (new 0x58) ctor 0x8026B5F8, vtable 0x8054D878: dtor 0x8026B584, update 0x8026B360.
//               Holder sp at +0x48 (0x8015FBE4(tmp, 1, "SPACEGADGET.BIN"), 0x800CE7D8); SetRecord 0x80162E4C(holder,
//               type +0x30, 0) and the collider 0x801623AC in 0x8026AF0C; the pose (char info +0x40, a separate
//               0x6C block from 0x8015D174) is applied only by the update (0x8026ABA8): run after the scaffold create.
//  CONTAINER    create 0x800F6A38: B = new 0x120 (0x800F8CF8, behaviour vtable 0x805265F0 at B+0x38), init B.vt+0x34 =
//               0x800F8660 -> 0x800F6FC8: holder sp at B+0x78 from 0x8015FDBC(tmp, 0, 0xCA), SetRecord(holder, misc
//               word, 1), collider 0x801622EC; the target insert 0x801E7438 -> 0x801E7E04; place B.vt+0x3C =
//               0x800F7B24 (holder placed by 0x800F7A80). S = new 0x38, task 0x80168AF4 (S+0x30 = K, the keeper,
//               K+0x28 = sp<B>). B's deleting dtor 0x800F8C4C releases the holder sp.
//  ELEC_WALL    create 0x801F8F94 (new 0x90) ctor 0x801F9CA4: holder RAW at +0x44 (new 0x74 + 0x801641F4(.., 1,
//               "WALL.BIN")), deleted by dtor 0x801F992C through its vtable (0x80163D58). Its constructor places the
//               model from +0x74..+0x7C, which nothing writes before its link switch fires (0x801F91EC): the early
//               holder has no defined pose. OFF by default (HOLDER_ADOPTION.md: the assumption that fails).
enum class HolderOwner : u8 { Object, PickupBase };
struct HolderClass {
    std::string_view name;
    u32 create, dtor;     // the factory create; the deleting destructor of the holder's owner (hooked)
    HolderOwner owner;    // Object: the slot's object owns it; PickupBase: S+0x30 = K, K+0x28 = B owns it
    u32 offsets[3];       // the holders in their owner, in the constructor's builder order (0 = none)
    bool shared;          // shared_ptr (builder hooked) or raw (GadgetModelInfo ctor hooked)
    u32 place;            // (object): placed after the scaffold create, 0 none
    bool needs_targets;   // no scaffold until the homing-target manager exists (word 0x805EF2A0)
    bool needs_switches;  // no scaffold until the link-switch table's holder exists (0x805EF7A0; 0x800CBA84 makes it)
    bool rebuild;         // at the original destruction: a new scaffold (the constructor reads state the object changes)
    bool on;              // enabled by default
};
constexpr HolderClass kHolderClasses[] = {
    // Spike (HOLDER_ADOPTION.md 1-6).
    {"SPACEGADGET", 0x8026B500u, 0x8026B584u, HolderOwner::Object, {0x48u, 0x0u, 0x0u}, true, 0x8026ABA8u, false, false, false, true},
    {"CONTAINER", 0x800F6A38u, 0x800F8C4Cu, HolderOwner::PickupBase, {0x78u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"ELEC_WALL", 0x801F8F94u, 0x801F992Cu, HolderOwner::Object, {0x44u, 0x0u, 0x0u}, false, 0x0u, false, false, false, false},
    // Wave 1 (HOLDER_ADOPTION.md 7): the pickup bases (S -> K -> B as CONTAINER; B's deleting dtor = its behaviour
    // vtable +8; holder from B's init vt+0x34, placed by vt+0x3C / +0x30).
    {"WEAPON_CONTAINER", 0x800FCE70u, 0x800FEF1Cu, HolderOwner::PickupBase, {0x78u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"HRD_CONTAINER", 0x800F9B28u, 0x800FBCBCu, HolderOwner::PickupBase, {0x78u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"SECRET CONTAINER", 0x8027850Cu, 0x8027A508u, HolderOwner::PickupBase, {0x78u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"BOMB", 0x800EE11Cu, 0x800F0E58u, HolderOwner::PickupBase, {0x78u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"HEALING_UNIT", 0x801077F4u, 0x80109720u, HolderOwner::PickupBase, {0x7Cu, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    // One holder, placed by the constructor (0x801637C0 reached from the ctor).
    {"SPRING", 0x80120554u, 0x80120AA4u, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"LONGSPRING", 0x8010F8F0u, 0x8010FF4Cu, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"BALLOON", 0x800E6E54u, 0x800E7738u, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"BA Mine", 0x80300554u, 0x80300B8Cu, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"ELEC_SPRING", 0x801593A4u, 0x80159958u, HolderOwner::Object, {0x44u, 0x0u, 0x0u}, false, 0x0u, true, false, false, true},
    {"Researcher", 0x8031A3ACu, 0x8031A430u, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"SUPER COMPUTER", 0x8022DD1Cu, 0x8022E68Cu, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"TARGETSWITCH", 0x80124984u, 0x8012509Cu, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"GravityChangeSwitch", 0x80247104u, 0x802471A8u, HolderOwner::Object, {0x3Cu, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"BombingWall", 0x803164E4u, 0x80316568u, HolderOwner::Object, {0x44u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"ELEC_CORE", 0x801F47A8u, 0x801F5738u, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, false, 0x0u, true, false, false, true},
    {"WEIGHT", 0x8012AFB0u, 0x8012BA7Cu, HolderOwner::Object, {0x30u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"ELEVATOR", 0x80147EBCu, 0x80148D78u, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"DEFENSE WALL", 0x80229A8Cu, 0x8022A7A0u, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"ELEC_WAKKA", 0x802316C4u, 0x802318C4u, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, false, 0x0u, true, false, false, true},
    {"ELEC_ROLLHEXA", 0x802674D4u, 0x80267910u, HolderOwner::Object, {0x3Cu, 0x0u, 0x0u}, false, 0x0u, true, false, false, true},
    {"BREAKWALL", 0x8014065Cu, 0x8014136Cu, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"TURNOVER", 0x801259A0u, 0x80126D64u, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"Coaster", 0x80132F4Cu, 0x80133018u, HolderOwner::Object, {0x48u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    // Constructors that read state their object changes (the entry's aux, link switches): rebuilt at the destruction.
    {"Cream", 0x80134BCCu, 0x80134C50u, HolderOwner::Object, {0x5Cu, 0x0u, 0x0u}, true, 0x0u, true, false, true, true},
    {"CITYGADGET", 0x802F74A8u, 0x802F752Cu, HolderOwner::Object, {0x50u, 0x0u, 0x0u}, true, 0x0u, true, false, true, true},
    {"GUN_BUILDING", 0x8032C3BCu, 0x8032C844u, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, false, 0x0u, true, true, true, true},
    // Several holders (one per state / part), in builder order.
    {"SWITCH", 0x801234E8u, 0x80123A94u, HolderOwner::Object, {0x38u, 0x40u, 0x48u}, true, 0x0u, true, true, true, true},
    {"FIRE_VINE", 0x8014F1ACu, 0x801502D0u, HolderOwner::Object, {0x44u, 0x4Cu, 0x0u}, true, 0x0u, true, false, false, true},
    {"BA Switch", 0x803024E4u, 0x80303378u, HolderOwner::Object, {0x38u, 0x40u, 0x48u}, true, 0x0u, true, true, true, false},  // off: its constructor makes an effect / emitter (wave 2)
    // Doors (r12 3-lethal-highway): holder-only constructors (DOOR init 0x80145248, BASE DOOR 0x80256C34: two holders,
    // the second the part + 1000); motions (first pose). B keeps the gameplay object on the original lifecycle, so the
    // ENEMY_SPLIT (c) coupling does not apply. MORPHDOOR makes a draw task (0x8004DFF4): wave 3.
    {"DOOR", 0x80144360u, 0x801455C8u, HolderOwner::Object, {0x38u, 0x0u, 0x0u}, true, 0x0u, true, false, false, true},
    {"BASE DOOR", 0x802569F4u, 0x802574C8u, HolderOwner::Object, {0x38u, 0x40u, 0x0u}, true, 0x0u, true, false, false, true},
};
constexpr u32 kHolderBuilder = 0x8015FBE4u;      // (sp*, type, name): new 0x74 + 0x801641F4, wrapped in a shared_ptr
constexpr u32 kHolderBuilderId = 0x8015FDBCu;    // (sp*, type, id): new 0x74 + 0x80164360, wrapped likewise
constexpr u32 kHolderCtor = 0x801641F4u;         // GadgetModelInfo(this, type, name) (the raw owners call it directly)
constexpr u32 kHolderCtorId = 0x80164360u;       // GadgetModelInfo(this, type, id)
constexpr u32 kHolderDtor = 0x80163D58u;         // GadgetModelInfo deleting destructor (vtable 0x8052C620 +8)
constexpr u32 kSetRecord = 0x80162EB4u;          // (holder, record index, flag): clones the parts, UVA, world add
constexpr u32 kHolderCollidersRemove = 0x80161C64u;  // (holder): every collider of the list +0x64 released, list cleared
constexpr u32 kHolderMotionsClear = 0x801608E0u;     // (holder): the motion list +0x58 cleared (as the holder's dtor)
constexpr u32 kHolderSpRelease = 0x800CDB44u;    // (shared_ptr<GadgetModelInfo>*, how): release
constexpr u32 kTargetInsert = 0x801E7E04u;       // (manager, sp<target>*): bit 0x800000, weak node into manager+8
constexpr u32 kTargetSweep = 0x801E7D30u;        // (manager): erase the expired nodes of manager+8 (the target deleter)
constexpr u32 kTargetManagerWord = 0x805EF2A0u;  // the manager 0x80060180 returns, 0 until made
constexpr u32 kEmitterPlay = 0x801D4598u;        // a sound emitter's request
constexpr u32 kSwitchWrite = 0x80169460u;        // (table*, link, value): a link-switch write
constexpr u32 kSwitchWrite2 = 0x801694B4u;       // (table*, link, value): the same without the changed bit
constexpr u32 kKeeperDtor = 0x80168CC0u;         // the pickup keeper K's deleting destructor
constexpr u32 kRwFrameUpdateObjects = 0x8048827Cu;  // (frame): the hierarchy marked dirty (synced in the far run)
constexpr u32 kOperatorDelete = 0x803A1334u;
// First pose of a motion-driven model (r12 1-central-city): the pose half of the holder tick 0x80163394 - per node of the
// motion list +0x58 without flag bits 1 / 2 (node +0x24) the motion apply 0x80416EF4(node +0xC), the time advance
// 0x800159AC(node +0x14) NOT run; then RwFrameUpdateObjects on every part whose record +0x38 bit 0 is set.
constexpr u32 kMotionApply = 0x80416EF4u;
constexpr u32 kMotionWriteOut = 0x800159ACu;  // (node +0x14): the hierarchy written to the part frames
constexpr u32 kMotionNodeHierarchy = 0x14u;
constexpr u32 kMotionNodeFlags = 0x24u, kMotionNodeMotion = 0x0Cu, kPartRecord = 0x18u, kRecordFlags = 0x38u;
// The pose guard: an atomic's geometry (+0x18), its morph target (+0x5C) bounding sphere {centre +4, radius +0x10}.
constexpr u32 kAtomicGeometryPtr = 0x18u, kGeometryMorphTargetPtr = 0x5Cu, kMorphSphere = 0x04u, kMorphRadius = 0x10u;
constexpr u32 kAtomicFlagsByte = 0x02u, kAtomicRender = 0x04u, kFrameLtm = 0x50u, kAtomicFrame = 0x04u;
constexpr float kPoseSlack = 500.0f;
// The layer worlds (0x80163C14: DAT_8051E338[layer * 6]); an RpWorld's clump list head +0x2C (RwObject type 7); a
// clump's inWorldLink +0x20 (RpWorldRemoveClump 0x8046343C).
constexpr u32 kLayerWorldTable = 0x8051E338u, kLayerWorldStride = 0x18u, kLayerWorlds = 16u;
constexpr u32 kWorldClumps = 0x2Cu, kClumpInWorld = 0x20u, kRpWorldRemoveClump = 0x8046343Cu;
constexpr u8 kRwWorldType = 7u;
constexpr u32 kHolderRecordIndex = 0x28u, kHolderColliders = 0x64u, kHolderMotions = 0x58u;
constexpr u32 kSpUseCount = 0x04u;               // a shared_ptr control block's use count (0x80009E4C / 0x8000945C)
constexpr u32 kFrameModelling = 0x10u, kFrameMatrices = 0x80u, kFrameChild = 0x98u, kFrameNext = 0x9Cu;
constexpr u32 kClumpFrame = 0x04u, kPartFrame = 0x0Cu;
// Pickup base (distance-streaming-re r10 pickup_REPORT.md): S+0x30 = K, K+0x28 = sp<B>.
constexpr u32 kPickupKeeper = 0x30u, kKeeperBehaviour = 0x28u;
const HolderClass* holder_class(std::string_view name) {
    for (const HolderClass& h : kHolderClasses)
        if (h.name == name) return &h;
    return nullptr;
}
// The holder classes enabled in this run (SHADOW_FAR_HOLDER_CLASSES=<name,name,...> replaces the table's defaults).
bool g_holder_on = true;
// SHADOW_FAR_POSE_GUARD=0: the pose guard off (measuring only).
bool g_pose_guard = true;
std::vector<std::string> g_holder_override;
bool g_holder_overridden = false;
bool holder_enabled(const HolderClass& h) {
    if (!g_holder_on) return false;
    if (!g_holder_overridden) return h.on;
    return std::find(g_holder_override.begin(), g_holder_override.end(), std::string(h.name)) != g_holder_override.end();
}
// A Land far range for the holder entries (within_far_range reads only `range`).
constexpr ClassLife kHolderRange{"(holder)", 0u, 0u, 0u, -1, 0u, {{}, {}}, false, 0u, FarRange::Land, false, {}};

// The link-switch table (0x800CBA84 -> the static 0x805EF79C, cached at 0x805EF7A0; 0x80169430: word [table + 8 x link]
// for a link in [0, 0x100)), read only.
constexpr u32 kSwitchHolderCache = 0x805EF7A0u;
const ClassLife* class_life(std::string_view name) {
    for (const ClassLife& c : kClassLives)
        if (c.name == name) return &c;
    return nullptr;
}

// ---- the classification (docs/far-world/ENEMY_SPLIT.md, re-checked in ACTIVATION.md) -------------------------------
struct ClassRow {
    std::string_view name;
    Category category;
};
constexpr ClassRow kClasses[] = {
    // (a) world content: a model and a collider from the entry.
    {"ART WORK", Category::World},
    {"ART WORK ZONE", Category::World},
    // (b) gadgets whose constructor reads only the entry, its saved flags, its link id and stage-resident resources.
    {"ART GADGET", Category::Gadget},
    {"ART GADGET ZONE", Category::Gadget},
    {"STICK", Category::Gadget},
    {"JUMP_BOARD", Category::Gadget},
    {"DASHPANEL", Category::Gadget},
    {"SAVEPOINT", Category::Gadget},
    // (b) the Mad Matrix ELEC gadgets (ACTIVATION.md section 10): constructors that read only the entry, its misc
    // words, the link switch (ELEC_BARRIER) and the class's BIN; colliders and nothing else registered.
    {"ELEC_BARRIER", Category::Gadget},
    {"ELEC_FIREWALL", Category::Gadget},
    {"ELEC_BIGBLOCK", Category::Gadget},
    {"ELEC_BOMB", Category::Gadget},
    // (b) BREAK_BLAST (ACTIVATION.md section 10.6): its constructor reads only the entry and its BIN; one collider.
    {"BREAK_BLAST", Category::Gadget},
    {"BRK_OBJ", Category::Gadget},
    {"FOOTING", Category::Gadget},
    {"SECRET DISK", Category::Gadget},
    {"FIRE_RING", Category::Gadget},
    {"FALL_HIWAY", Category::Gadget},
    {"FALL_LARGE", Category::Gadget},
    {"Fruit", Category::Gadget},
    {"CAGE", Category::Gadget},
    {"POP FOOTING", Category::Gadget},
    {"ELEC_PILLAR", Category::Gadget},
    {"CATAPULT", Category::Gadget},
    {"MAGMA GUARD", Category::Gadget},
    {"CLOSE WALL", Category::Gadget},
    {"ELEC_CIRCUIT", Category::Gadget},
    {"UNBRK_CONTAINER", Category::Gadget},
    {"DAMAGE BLOCK", Category::Gadget},
    {"ELEC_SMALLPILLAR", Category::Gadget},
    {"CAPTURE_CAGE", Category::Gadget},
    {"MAGMA", Category::Gadget},
    {"MOVE_FOOTING", Category::Gadget},
    {"FootingRoll", Category::Gadget},
    {"PLANE RAIL", Category::Gadget},
    {"ROCKET", Category::Gadget},
    // (c) enemies: the 14 core-based classes (core ctor 0x8018F80C) and the larva nest.
    {"GUN_SOLDIER", Category::EnemyCoupled},
    {"GUN_BEETLE", Category::EnemyCoupled},
    {"GUN_BIGFOOT", Category::EnemyCoupled},
    {"GUN_ROBOT", Category::EnemyCoupled},
    {"BK_GIANT", Category::EnemyCoupled},
    {"BK_SOLDIER", Category::EnemyCoupled},
    {"BK_WINGLARGE", Category::EnemyCoupled},
    {"BK_WINGSMALL", Category::EnemyCoupled},
    {"BK_WORM", Category::EnemyCoupled},
    {"BK_LARVA", Category::EnemyCoupled},
    {"BK_CHAOS", Category::EnemyCoupled},
    {"BK_NINJA", Category::EnemyCoupled},
    {"EGG_PAWN", Category::EnemyCoupled},
    {"EGG_PIERROT", Category::EnemyCoupled},
    {"EGG_SHADOWANDROID", Category::EnemyCoupled},
    // (c) bosses (own start-up, never leave by distance).
    {"BLACK_BULL_0210", Category::EnemyCoupled},
    {"BLACK_BULL_0412", Category::EnemyCoupled},
    {"HEAVY_DOG_0410", Category::EnemyCoupled},
    {"HEAVY_DOG_0510", Category::EnemyCoupled},
    {"BLACK_DOOM", Category::EnemyCoupled},
    {"EGG_MECA_0310", Category::EnemyCoupled},
    {"EGG_MECA_0411", Category::EnemyCoupled},
    {"EGG_MECA_0511", Category::EnemyCoupled},
    {"Diablon", Category::EnemyCoupled},
    {"EGG_LASTMECH", Category::EnemyCoupled},
    {"DEVIL_DOOM", Category::EnemyCoupled},
    // (c) spawners, turrets and armed gadgets, vehicles, combat partners, alarm and combat triggers, doors.
    {"SET GENERATOR", Category::EnemyCoupled},
    {"EggFleet", Category::EnemyCoupled},
    {"BA GUNSHIP", Category::EnemyCoupled},
    {"ARKCANNON", Category::EnemyCoupled},
    {"DEFENSE_SYSTEM", Category::EnemyCoupled},
    {"TANK", Category::EnemyCoupled},
    {"Helicopter", Category::EnemyCoupled},
    {"BK_TANK_COLI", Category::EnemyCoupled},
    {"SET_VEHICLE", Category::EnemyCoupled},
    {"SET_CHARACTOR", Category::EnemyCoupled},
    {"WATCH CAMERA", Category::EnemyCoupled},
    {"Monster", Category::EnemyCoupled},
    {"MonsterControl", Category::EnemyCoupled},
    {"SETCOLLISION", Category::EnemyCoupled},
    {"MORPHDOOR", Category::EnemyCoupled},
    // (d) local effect and trigger volumes: their authored range (PARTICLE 0x258A first).
    {"PARTICLE", Category::LocalVolume},
    {"SET_SE_LOOP", Category::LocalVolume},
    {"SET_SE_ONESHOT", Category::LocalVolume},
    {"LIGHT_COLI", Category::LocalVolume},
    {"HINT COLLISION", Category::LocalVolume},
    {"HINT CONTROLLER", Category::LocalVolume},
    {"BlockChange", Category::LocalVolume},
    {"MissionClearCollision", Category::LocalVolume},
    {"DebugDebugMissionClearCollision", Category::LocalVolume},
    {"DARKSPINENTRANCE", Category::LocalVolume},
    {"E_B_COLI", Category::LocalVolume},
    {"E_P_COLI", Category::LocalVolume},
    {"TORNADO_COLLI", Category::LocalVolume},
    {"ELEC_CIRCUITCOLLI", Category::LocalVolume},
    {"GravityChangeZone", Category::LocalVolume},
    {"GravityChangeCollision", Category::LocalVolume},
    {"RainEffect", Category::LocalVolume},
};

// ART GADGET (ZONE) shows or hides its model from its link switch in every update (0x800E5280 -> 0x80162B74 /
// 0x80162B00) when its entry has a link id: an inert far life cannot follow the switch, so such an entry keeps the
// original rule (ACTIVATION.md "Per class").
bool switch_driven(std::string_view name) { return name == "ART GADGET" || name == "ART GADGET ZONE"; }

Config g_config;
Stats g_stats;
FILE* g_trace = nullptr;

// Holder adoption counters (printed at exit; the trace has every event).
struct HolderStats {
    u64 scaffolds = 0;            // entry holders built by a scaffold far construction
    u64 scaffold_refused = 0;     // scaffolds whose constructor removed itself / had no holder (entry: no holder)
    u64 class_refused = 0;        // classes stopped for the run (an effect, emitter, switch / layout write in the scaffold)
    u64 targets_suppressed = 0;   // 0x801E7E04 inserts not made inside scaffolds
    u64 sweeps_suppressed = 0;    // 0x801E7D30 sweeps not made inside scaffolds
    u64 scaffold_effects = 0, scaffold_emitters = 0, scaffold_switch_writes = 0, scaffold_layout_writes = 0;
    u64 scaffold_random_runs = 0; // scaffolds that drew the random generator (put back by run_far)
    u64 scaffold_colliders = 0;   // colliders the scaffold made (removed from the holder before its object went)
    u64 pose_undefined_far = 0;   // far constructions / deactivations with a drawn part off the entry: ended, class stopped
    u64 pose_undefined_holder = 0;  // scaffolds / put-backs likewise: released, class stopped
    u64 first_poses = 0;          // holders whose motion list was applied once (no time advance)
    u64 state_loads = 0, salvaged_kept = 0, salvaged_removed = 0;  // savestate loads (HOLDER_ADOPTION.md 8.5)
    u64 orphaned = 0;             // owned holders the entry gave up (owner outlived a layout reset / busy at orig_seen)
    u64 scaffold_at_origin = 0;   // scaffolds with a holder root frame at the world origin (entry elsewhere)
    u64 markers_hidden = 0;       // particle-emitter marker atomics hidden on scaffold holders (hide_emitter_markers)
    u64 scaffold_ref_bad = 0;     // a shared holder whose use count was not 1 after the scaffold (expected 0)
    u64 adoptions = 0;            // orig_seen with an entry holder: handed to the original constructor
    u64 adopt_verified = 0;       // ... and the constructed object holds exactly the entry's holder
    u64 adopt_missed = 0;         // orig_seen with an entry holder but the constructor built none (expected 0)
    u64 adopt_mismatch = 0;       // the builder's arguments differ from the scaffold's (expected 0)
    u64 adopt_busy = 0;           // orig_seen while the holder still had an owner (expected 0)
    u64 adopt_wrong_holder = 0;   // the constructed object holds another holder (expected 0)
    u64 setrecord_skipped = 0;    // SetRecord made idempotent for an adopted holder
    u64 setrecord_mismatch = 0;   // SetRecord asked another record of an adopted holder (expected 0)
    u64 raw_kept = 0;             // raw owners' deletes of an entry holder not made
    u64 put_back = 0;             // original destructions after which the holder went back to the entry pose
    u64 colliders_removed = 0;    // ... colliders the destroyed object had in the holder
    u64 frames_changed = 0;       // the holder's frames were rebuilt meanwhile: released instead (expected 0)
    u64 released_dead = 0, released_range = 0, released_reset = 0, released_teardown = 0, released_rebuild = 0;
    u64 rebuilt = 0;              // holders rebuilt by a new scaffold at the original destruction (rebuild rows)
    u64 left_at_load = 0;
    u64 instance_checks = 0, instance_violations = 0;  // entry x pass: more than one drawn instance (expected 0)
};
HolderStats g_hstats;

bool guest_pointer(u32 p) noexcept { return p >= kGuestBase && p < game_memory_end() && (p & 3u) == 0u; }

float word_float(u32 w) noexcept {
    float f;
    std::memcpy(&f, &w, sizeof f);
    return f;
}

setobj::Vec3 read_vec(Cpu& c, u32 at) {
    return {word_float(c.mem_read32(at)), word_float(c.mem_read32(at + 4u)), word_float(c.mem_read32(at + 8u))};
}

void trace(const char* format, ...) {
    if (g_trace == nullptr) return;
    va_list args;
    va_start(args, format);
    std::vfprintf(g_trace, format, args);
    va_end(args);
    std::fputc('\n', g_trace);
}

FarArena& arena() {
    static FarArena a;
    return a;
}
u32 arena_alloc(u32 size) { return arena().alloc(size); }
void arena_free(u32 pointer) { arena().free(pointer); }

// SHADOW_HEAP_LOG=<file> (measurement, Far World on and off): the game's own allocations - MSL malloc / free (operator
// new / delete) and the OS heap (RenderWare, sound, MSL's pools) - with their sizes and addresses, in order, as one
// FNV-1a digest per game frame ("frame count digest"), so two runs compare line by line; a far life's allocations come
// from the far arena and are never in it. SHADOW_HEAP_LOG_FULL=1 writes every record instead ("frame kind size
// address"; M / F malloc and free, O / o OS heap). With the log on, malloc runs under a hook in both modes (its body
// through guest_call), so compare only logged runs with each other.
class HeapLog {
public:
    bool on() const noexcept { return out_ != nullptr; }
    void open(const char* path, bool full) {
        out_ = std::fopen(path, "wb");
        if (out_ != nullptr) std::setvbuf(out_, nullptr, _IOFBF, 1u << 20);
        full_ = full;
    }
    void record(Cpu& c, char kind, u32 size, u32 pointer) {
        if (out_ == nullptr) return;
        const u32 f = c.mem_read32(kFrameCounter);
        if (full_) {
            // The caller chain: LR, then the saved LRs of the next three frames.
            u32 chain[4] = {c.lr, 0u, 0u, 0u};
            u32 sp = c.gpr[1];
            for (int k = 1; k < 4 && guest_pointer(sp); ++k) {
                const u32 next = c.mem_read32(sp);
                if (next <= sp || !guest_pointer(next)) break;
                chain[k] = c.mem_read32(next + 4u);
                sp = next;
            }
            std::fprintf(out_, "%u %c %u %08X %08X,%08X,%08X,%08X\n", f, kind, size, pointer, chain[0], chain[1],
                         chain[2], chain[3]);
            return;
        }
        if (f != frame_ && count_ != 0u) flush();
        frame_ = f;
        ++count_;
        for (const u32 w : {static_cast<u32>(kind), size, pointer})
            for (int i = 0; i < 4; ++i) {
                digest_ ^= (w >> (8 * i)) & 0xFFu;
                digest_ *= 16777619u;
            }
    }
    void close() {
        if (out_ == nullptr) return;
        if (!full_ && count_ != 0u) flush();
        std::fclose(out_);
        out_ = nullptr;
    }

private:
    void flush() {
        std::fprintf(out_, "%u %u %08X\n", frame_, count_, digest_);
        count_ = 0u;
        digest_ = 2166136261u;
    }
    FILE* out_ = nullptr;
    bool full_ = false;
    u32 frame_ = 0, count_ = 0, digest_ = 2166136261u;
};
HeapLog g_heap_log;
bool g_malloc_passthrough = false;
// SHADOW_HEAP_FILL=<byte> (measuring, Far World on and off): every allocation the game makes from its heap (MSL malloc,
// the OS heap) is filled with this byte when it is handed out (-1: left with its stale bytes). Two runs whose allocation
// histories differ then read the same contents from memory they did not write.
int g_heap_fill = -1;
// Bisecting a reader of unwritten memory (docs/far-world/ACTIVATION.md, erratum E7): SHADOW_HEAP_FILL_RANGE=<a>-<b>
// fills only the allocations numbered [a, b) in the order they are made (MSL malloc and the OS heap together, from 0);
// SHADOW_HEAP_FILL_BYTES=<a>-<b> only the bytes [a, b) of each filled block.
u64 g_fill_ordinal = 0, g_fill_from = 0, g_fill_to = ~0ull;
u32 g_fill_byte_from = 0, g_fill_byte_to = ~0u;
void fill_block(Cpu& c, u32 pointer, u32 size) {
    if (g_heap_fill < 0 || pointer == 0u || size == 0u || size > (64u << 20)) return;
    const u64 ordinal = g_fill_ordinal++;
    if (ordinal < g_fill_from || ordinal >= g_fill_to) return;
    const u32 first = std::min(g_fill_byte_from, size), end = std::min(g_fill_byte_to, size);
    if (end <= first) return;
    std::vector<u8> bytes(end - first, static_cast<u8>(g_heap_fill));
    c.guest_memory().write_block(pointer + first, bytes.data(), bytes.size());
}

// MSL malloc / free, hooked once for both users: a far life's allocations come from the far arena (Far World on), and
// the heap log records the game's own (SHADOW_HEAP_LOG). Returns the hooked addresses.
std::vector<u32> install_malloc_hooks(Cpu& cpu) {
    cpu.install_hle(kMalloc, [](Cpu& c) {
        if (far_life_hook::active) {
            c.gpr[3] = arena().alloc(c.gpr[3]);
            return true;
        }
        if ((!g_heap_log.on() && g_heap_fill < 0) || g_malloc_passthrough) {
            g_malloc_passthrough = false;
            return false;
        }
        const u32 size = c.gpr[3];
        u32 result = 0;
        g_malloc_passthrough = true;
        const bool ran = guest_call(c, kMalloc, kMallocLink, {size}, result);
        g_malloc_passthrough = false;
        if (ran) {
            g_heap_log.record(c, 'M', size, result);
            fill_block(c, result, size);
        }
        return true;
    }, "far world: malloc (a far life's from the far arena; the heap log)");
    cpu.install_hle(kFree, [](Cpu& c) {
        if (far_life_hook::in_arena(c.gpr[3])) {
            arena().free(c.gpr[3]);
            return true;
        }
        if (g_heap_log.on() && c.gpr[3] != 0u) g_heap_log.record(c, 'F', 0u, c.gpr[3]);
        return false;
    }, "far world: free (a far arena block; the heap log)");
    return {kMalloc, kFree};
}

// The CPU state a far life's constructor or destructor may change and the original game must not see changed: every
// register the guest code can write, MSR (external interrupts stay off: no interrupt is taken inside a far life), the
// stack pointer (the far life runs on the arena's private stack).
struct CpuState {
    u32 gpr[32];
    FpReg fpr[32];
    u32 lr, pc, cr, xer, npc, fpscr, ctr, msr;
    std::array<u32, 8> gqr;
    void save(const Cpu& c) {
        std::memcpy(gpr, c.gpr, sizeof gpr);
        std::memcpy(fpr, c.fpr, sizeof fpr);
        lr = c.lr, pc = c.pc, cr = c.cr, xer = c.xer, npc = c.npc, fpscr = c.fpscr, ctr = c.ctr, msr = c.msr();
        for (u32 i = 0; i < 8u; ++i) gqr[i] = c.spr[912u + i];
    }
    void restore(Cpu& c) const {
        std::memcpy(c.gpr, gpr, sizeof gpr);
        std::memcpy(c.fpr, fpr, sizeof fpr);
        c.lr = lr, c.pc = pc, c.cr = cr, c.xer = xer, c.npc = npc, c.fpscr = fpscr, c.ctr = ctr;
        c.set_msr(msr);
        for (u32 i = 0; i < 8u; ++i) c.spr[912u + i] = gqr[i];
    }
};

// SHADOW_FAR_WORLD_AUDIT=<file>: every guest word of the image and the game's heap that a far life's constructor or
// destructor changed (snapshot before, compare after; measurement only, slow). The file lists them by address with the
// heap cell that holds them. An inert far life changes nothing but the layer world's lists of the model it draws.
class Audit {
public:
    bool on() const noexcept { return out_ != nullptr; }
    void open(const char* path) { out_ = std::fopen(path, "wb"); }
    void before(Cpu& c) {
        GuestMemory& m = c.guest_memory();
        const u32 end = game_memory_end();
        snapshot_.resize(end - kGuestBase);
        read_all(m, snapshot_);
    }
    void after(Cpu& c, const char* what, const std::string& cls) {
        GuestMemory& m = c.guest_memory();
        const u32 end = game_memory_end();
        current_.resize(end - kGuestBase);
        read_all(m, current_);
        ++ops_;
        for (std::size_t o = 0; o + 4u <= current_.size(); o += 4u) {
            if (std::memcmp(&current_[o], &snapshot_[o], 4u) == 0) continue;
            const u32 address = kGuestBase + static_cast<u32>(o);
            Word& w = words_[address];
            if (w.count == 0u) {
                w.first_what = what;
                w.cls = cls;
                std::memcpy(&w.before, &snapshot_[o], 4u);
                std::memcpy(&w.after, &current_[o], 4u);
                w.cell = cell_of(c, address, w.cell_size, w.cell_word);
            }
            ++w.count;
        }
    }
    void write() {
        if (out_ == nullptr) return;
        std::fprintf(out_, "far-life audit: %llu far-life operations; changed words outside the far arena: %zu\n",
                     static_cast<unsigned long long>(ops_), words_.size());
        std::fprintf(out_, "address\tcount\tfirst_op\tclass\tbefore\tafter\theap_cell\tcell_size\tcell_word0\n");
        for (const auto& [address, w] : words_)
            std::fprintf(out_, "%08X\t%llu\t%s\t%s\t%08X\t%08X\t%08X\t%u\t%08X\n", address,
                         static_cast<unsigned long long>(w.count), w.first_what.c_str(), w.cls.c_str(),
                         byteswap(w.before), byteswap(w.after), w.cell, w.cell_size, w.cell_word);
        std::fclose(out_);
        out_ = nullptr;
    }

private:
    struct Word {
        u64 count = 0;
        u32 before = 0, after = 0, cell = 0, cell_size = 0, cell_word = 0;
        std::string first_what, cls;
    };
    // The image and the game's heap (two regions), host-side.
    static void read_all(GuestMemory& m, std::vector<u8>& out) {
        const u32 split = GuestMemory::kImageEnd;
        const u8* image = m.peek_pointer(kGuestBase, split - kGuestBase);
        const u8* heap = m.peek_pointer(split, static_cast<u32>(out.size()) - (split - kGuestBase));
        if (image != nullptr) std::memcpy(out.data(), image, split - kGuestBase);
        if (heap != nullptr) std::memcpy(out.data() + (split - kGuestBase), heap, out.size() - (split - kGuestBase));
    }
    static u32 byteswap(u32 v) { return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24); }
    // The OS heap cell (current heap's allocated list) holding `address`, 0 when none.
    static u32 cell_of(Cpu& c, u32 address, u32& size, u32& word) {
        size = word = 0u;
        const u32 heaps = c.mem_read32(c.gpr[13] + 0x5A60u);
        const s32 current = static_cast<s32>(c.mem_read32(c.gpr[13] + 0x26E0u));
        if (!guest_pointer(heaps) || current < 0) return 0u;
        u32 cell = c.mem_read32(heaps + static_cast<u32>(current) * 12u + 8u);
        for (u32 steps = 0; cell != 0u && guest_pointer(cell) && steps < (1u << 20); ++steps) {
            const u32 bytes = c.mem_read32(cell + 8u);
            if (address >= cell && address < cell + bytes) {
                size = bytes;
                word = c.mem_read32(cell + 0x20u);
                return cell;
            }
            cell = c.mem_read32(cell + 4u);
        }
        return 0u;
    }

    FILE* out_ = nullptr;
    u64 ops_ = 0;
    std::vector<u8> snapshot_, current_;
    std::map<u32, Word> words_;
};

class EntityRange final : public NativeObjectRange::FarPolicy, public setobj::ExtendedRange {
public:
    // ---- NativeObjectRange::FarPolicy: orig_seen ------------------------------------------------------------------
    // The original admits the entry's spawn. With an inactive entity, the factory's create is about to run: the create
    // hook activates the entity instead (one lifetime). Without one, the original object is built as without Far
    // World; its construction is recorded (colliders, layout writes) so that it can be kept as the entry's entity.
    void spawn_admitted(Cpu& c, u32 manager, u32 slot) override {
        manager_ = manager;
        finish_recording();
        close_adoption(c);
        activating_slot_ = 0u;
        const int index = slot_index(c, slot);
        // Holder adoption: the original create runs now, as without Far World; its constructor gets the entry's holder.
        if (index >= 0 && holder_candidate_[index]) {
            Held& h = held_[index];
            if (h.holder != 0u && !h.owned) {
                adopt_open_ = true;
                adopt_next_ = 0u;
                adopt_index_ = static_cast<u32>(index);
            } else if (h.holder != 0u) {
                // The previous owner still lives (it outlived its range leave / a restart): the entry gives its holders
                // up to it (they die with it, as the original's), and the new object builds its own, as without Far
                // World. A new scaffold comes after that object's destruction.
                orphan_holders(c, static_cast<u32>(index), "busy");
                ++g_hstats.adopt_busy;
                trace("{\"e\":\"hb_busy\",\"f\":%u,\"slot\":%d}", frame(c), index);
            }
            return;
        }
        if (index < 0 || !candidate_[index]) return;
        Life& l = lives_[index];
        if (l.object != 0u && !l.active) {
            activating_slot_ = slot;
            activating_index_ = static_cast<u32>(index);
            return;
        }
        if (l.object == 0u) {
            recording_index_ = index;
            recording_.clear();
            far_life_hook::recording = true;
        }
    }

    // ---- setobj::ExtendedRange: the native layout pass ------------------------------------------------------------
    void pass_starting(u32 manager, std::span<const u32> eyes) override {
        Cpu& c = *cpu_;
        manager_ = manager;
        teardown_ = false;
        close_adoption(c);
        if (salvage_pending_) salvage(c);
        eye_count_ = 0;
        for (const u32 e : eyes) {
            if (eye_count_ == 2u || !guest_pointer(e)) break;
            eye_ptrs_[eye_count_] = e;
            eyes_[eye_count_++] = read_vec(c, e);
        }
        if (g_trace != nullptr && eye_count_ != 0u)
            trace("{\"e\":\"eye\",\"f\":%u,\"p\":[%.3f,%.3f,%.3f]}", frame(c), static_cast<double>(eyes_[0].x),
                  static_cast<double>(eyes_[0].y), static_cast<double>(eyes_[0].z));
        // The candidates before the layout's first pass, so that the originals it builds are recorded too.
        if (!candidates_built_ && !disabled_ && c.mem_read32(manager + kManagerFactories) != 0u) build_candidates(c);
    }

    // After the original pass: originals built in it become their entries' entities; inactive entities begin and end
    // by the far range (never interleaved with original creates).
    void extended_pass(u32 manager, std::span<const u32>) override {
        Cpu& c = *cpu_;
        manager_ = manager;
        finish_recording();
        close_adoption(c);
        activating_slot_ = 0u;
        if (!hooks_checked_) check_hooks(c);
        if (disabled_ || c.mem_read32(manager + kManagerFactories) == 0u || eye_count_ == 0u) return;
        if (!candidates_built_) build_candidates(c);
        adopt_pending(c);
        const u32 base = c.mem_read32(manager + kManagerSlots);
        // Holder adoption: an entry without an owner keeps its holder while it may have one, gets one when it may.
        for (const u32 index : holder_candidates_) {
            Held& h = held_[index];
            const u32 slot = base + index * kSlotSize;
            check_instances(c, index, slot);
            if (h.owned) continue;  // the original game's object uses it now
            const bool keep = may_live(c, slot, h.holder != 0u, &kHolderRange);
            if (h.holder != 0u && !keep) release_holder(c, index, why_not_);
            else if (h.holder == 0u && keep && !h.refused) begin_holder(c, index, slot);
        }
        for (const u32 index : candidates_) {
            Life& l = lives_[index];
            if (l.active) continue;  // the original game's object now
            const u32 slot = base + index * kSlotSize;
            if (l.object != 0u && l.pose_bad) {
                stop_far_class(c, index, "deactivation");
                continue;
            }
            const bool keep = may_live(c, slot, l.object != 0u);
            if (l.object != 0u && !keep) end_life(c, index, why_not_);
            else if (l.object == 0u && keep && !l.refused) begin_life(c, index, slot);
        }
    }

    // ---- far_life_hook callbacks ----------------------------------------------------------------------------------
    // An active object was destroyed for good (broken, removed, asked to leave, or a layout reset) and released its
    // slot: when the entry may have an entity now, it is built far at once.
    void slot_released(Cpu& c, u32 slot, u32 flags_before) {
        if (far_life_hook::active || manager_ == 0u) return;
        const int index = slot_index(c, slot);
        if (index >= 0 && lives_[index].active) forget(static_cast<u32>(index));  // (the dtor hook forgot it already)
        if (disabled_ || teardown_ || eye_count_ == 0u) return;
        if ((flags_before & setobj::flag::kLeaveRequest) != 0u) return;  // asked to leave: the original's choice
        if (index < 0 || !candidate_[index]) return;
        Life& l = lives_[index];
        if (l.object != 0u || l.refused || !may_live(c, slot, false)) return;
        in_release_ = true;
        begin_life(c, static_cast<u32>(index), slot);
        in_release_ = false;
    }

    // The layout is reset (AllLeave, restart, full reset, unload) or the Scene layer torn down: every inactive entity
    // ends first, while everything it uses still exists; an active one is the game's, which destroys it (its
    // destructor then runs for good); none begins again before the next layout pass.
    void layout_reset(Cpu& c, const char* why) {
        if (far_life_hook::active) return;
        teardown_ = true;
        finish_recording();
        close_adoption(c);
        for (u32 index = 0; index < kSlotCount; ++index) {
            if (lives_[index].object == 0u) continue;
            if (lives_[index].active) forget(index);
            else end_life(c, index, why);
        }
        // Entry holders without an owner are released now; an owned one when its owner goes (teardown_).
        for (const u32 index : holder_candidates_) {
            if (held_[index].holder == 0u) continue;
            if (held_[index].owned) orphan_holders(c, index, "reset");  // the owner decides when they go, as the original
            else release_holder(c, index, "reset");
        }
    }

    // ---- savestates (HOLDER_ADOPTION.md 8.5) ------------------------------------------------------------------------
    // A state was loaded: every record belongs to the replaced timeline. They are dropped (no guest call: their objects
    // are not in the restored memory as the records knew them), the arena's bookkeeping starts over above whatever the
    // restored region holds, and the next layout pass salvages the restored timeline's arena content.
    void state_loaded(Cpu& c) {
        for (Life& l : lives_) l = Life{};
        for (Held& h : held_) h = Held{};
        holder_index_.clear();
        candidates_built_ = false;
        candidates_.clear();
        candidate_.fill(false);
        class_of_.fill(nullptr);
        holder_candidates_.clear();
        holder_candidate_.fill(false);
        holder_cls_.fill(nullptr);
        adopt_open_ = false;
        adopt_next_ = 0u;
        activating_slot_ = 0u;
        recording_index_ = -1;
        recording_.clear();
        pending_adopt_.clear();
        orphans_.clear();
        construction_.clear();
        far_life_hook::recording = false;
        teardown_ = false;
        trace_atoms_.clear();
        for (TraceSlot& s : trace_slots_) s = TraceSlot{};
        salvage_pending_ = arena().after_load(c.guest_memory());
        ++g_hstats.state_loads;
        std::fprintf(stderr, "far world: savestate loaded; records restarted (arena content kept: %s)\n",
                     salvage_pending_ ? "yes, salvaged at the next pass" : "none");
        trace("{\"e\":\"state_loaded\",\"f\":%u,\"arena\":%d}", frame(c), salvage_pending_ ? 1 : 0);
    }

    // The restored timeline's arena content: objects the original game owns now (active far entities, adopted holders'
    // owners) stay as they are - they are the game's objects, destroyed for good by it (their arena blocks are never
    // reused); every other model of the arena (inactive entities, entry holders) leaves the layer worlds (it has no record
    // any more; the entries get new ones from this pass on). An adopted holder loses the entry's reference (it ends with
    // its owner, as the original's).
    void salvage(Cpu& c) {
        salvage_pending_ = false;
        std::unordered_set<u32> keep;
        const auto keep_holder = [&](u32 holder) {
            if (!far_life_hook::in_arena(holder)) return;
            for_each_part(c, holder, [&](u32, u32 clump) { keep.insert(clump); });
        };
        u32 kept_objects = 0, dropped_refs = 0, removed = 0;
        const u32 base = c.mem_read32(manager_ + kManagerSlots);
        const u32 table = c.mem_read32(manager_ + kManagerFactories);
        for (u32 index = 0; guest_pointer(base) && guest_pointer(table) && index < kSlotCount; ++index) {
            const u32 slot = base + index * kSlotSize;
            const u32 entry = c.mem_read32(slot);
            const u32 object = c.mem_read32(slot + kSlotObject);
            if (!guest_pointer(entry) || !object_pointer(object) || (c.mem_read32(entry + kEntryFlags) & setobj::flag::kLive) == 0u)
                continue;
            const std::string name = class_name(c, factory_of(c, slot));
            if (const ClassLife* life = class_life(name); life != nullptr && far_life_hook::in_arena(object)) {
                keep_holder(c.mem_read32(object + life->holder));
                for (const Release& r : life->release)
                    if (r.function == kHolderPtrDtor) keep_holder(c.mem_read32(object + r.offset));
                ++kept_objects;
            }
            if (const HolderClass* hc = holder_class(name); hc != nullptr) {
                for (u32 k = 0; k < holder_count(*hc); ++k) {
                    u32 ctrl = 0;
                    const u32 holder = holder_of(c, *hc, object, &ctrl, k);
                    if (!far_life_hook::in_arena(holder)) continue;
                    keep_holder(holder);
                    if (object_pointer(ctrl) && c.mem_read32(ctrl + kSpUseCount) >= 2u) {
                        c.mem_write32(ctrl + kSpUseCount, c.mem_read32(ctrl + kSpUseCount) - 1u);  // the entry's cell
                        ++dropped_refs;
                    }
                    ++kept_objects;
                }
            }
        }
        for (u32 layer = 0; layer < kLayerWorlds; ++layer) {
            const u32 world = c.mem_read32(kLayerWorldTable + layer * kLayerWorldStride);
            if (!guest_pointer(world) || c.mem_read8(world) != kRwWorldType) continue;
            const u32 head = world + kWorldClumps;
            std::vector<u32> stale;
            u32 link = c.mem_read32(head);
            for (u32 n = 0; link != head && (guest_pointer(link) || far_life_hook::in_arena(link)) && n < 100000u; ++n) {
                const u32 clump = link - kClumpInWorld;
                if (far_life_hook::in_arena(clump) && keep.count(clump) == 0u) stale.push_back(clump);
                link = c.mem_read32(link);
            }
            for (const u32 clump : stale) {
                call_game(c, kRpWorldRemoveClump, kSchedulerDtorLink, {world, clump});
                ++removed;
            }
        }
        g_hstats.salvaged_kept += kept_objects;
        g_hstats.salvaged_removed += removed;
        std::fprintf(stderr, "far world: savestate salvage: %u objects / holders the game owns kept (%u entry references "
                             "dropped), %u stale arena models removed from the layer worlds\n",
                     kept_objects, dropped_refs, removed);
        trace("{\"e\":\"salvage\",\"f\":%u,\"kept\":%u,\"refs\":%u,\"removed\":%u}", frame(c), kept_objects,
              dropped_refs, removed);
    }

    // A layout-state write of a construction (gekko/far_life_hook.h write_observed).
    void write_observed(u32 address, u32 r3, u32 r4, u32 r5, u32 r6, bool held) {
        // Only the writers an activation makes again; a far construction that kills / removes itself is refused.
        const bool replayed = address == 0x800CA298u || address == 0x800CA284u || address == 0x800C9D18u ||
                              address == 0x800CA150u;  // FlagsSet, FlagsClear, SetAux, WriteMisc
        if (held) {
            if (replayed && far_life_hook::constructing_slot != 0u) construction_.push_back(Event{Event::Write, address, r3, r4, r5, r6});
            // A holder scaffold's SetAux (CITYGADGET, Cream: the constructor reads the aux back at once): made for the
            // scaffold's own reads, undone after it (undo_scaffold_aux) - the real constructor makes it at orig_seen.
            if (scaffold_ && address == 0x800C9D18u && cpu_ != nullptr) {
                scaffold_aux_.push_back({r3, cpu_->mem_read32(r3 + 0x14u), r4});
                cpu_->mem_write32(r3 + 0x14u, r4);
            }
            return;
        }
        if (replayed && recording_index_ >= 0) recording_.push_back(Event{Event::Write, address, r3, r4, r5, r6});
    }

    // ---- install ----------------------------------------------------------------------------------------------------
    bool install(Cpu& cpu, NativeObjectRange& range, NativeSetManager* set, const std::vector<u32>& malloc_hooks) {
        cpu_ = &cpu;
        if (set == nullptr) {
            std::fprintf(stderr, "far world: the native layout manager is not installed; far entities are off\n");
            return false;
        }
        if (!arena().open(cpu.guest_memory())) {
            std::fprintf(stderr, "far world: the far arena could not be mapped; far entities are off\n");
            return false;
        }
        far_life_hook::arena_base = FarArena::kBase;
        far_life_hook::arena_end = FarArena::kBase + FarArena::kSize;
        far_life_hook::alloc = &arena_alloc;
        far_life_hook::free = &arena_free;
        far_life_hook::slot_released = [](Cpu& c, u32 slot, u32 flags) { instance().slot_released(c, slot, flags); };
        far_life_hook::layout_reset = [](Cpu& c) { instance().layout_reset(c, "layout_reset"); };
        far_life_hook::state_loaded = [](Cpu& c) { instance().state_loaded(c); };
        far_life_hook::write_observed = [](Cpu&, u32 address, u32 r3, u32 r4, u32 r5, u32 r6, bool held) {
            instance().write_observed(address, r3, r4, r5, r6, held);
        };
        range.set_far_policy(this);
        set->set_extended_range(this);
        s1_core::set_enabled(false);  // its scan replaces the native pass, whose seams these are

        // Every hook below must be the only one at its address (install_hle replaces): an entity without one of them
        // would not be inert or would not activate, so a clash turns far entities off (checked again at the first
        // pass, after every later installer ran).
        bool clash = false;
        const auto hook = [&](u32 address, auto&& handler, const char* name) {
            if (cpu.has_hle(address)) {
                std::fprintf(stderr, "far world: 0x%08X is already hooked (%s); far entities are off\n", address,
                             cpu.hle_name(address) != nullptr ? cpu.hle_name(address)->c_str() : "?");
                clash = true;
                return;
            }
            cpu.install_hle(address, std::forward<decltype(handler)>(handler), name);
            hooks_.push_back(address);
        };
        hook(kLayoutLoad, [this](Cpu& c) {
            reset(c, c.gpr[4]);
            return false;
        }, "far world: a stage's layout (reset the far entities)");
        hook(kSceneReset, [this](Cpu& c) {
            layout_reset(c, "scene_reset");
            return false;
        }, "far world: Scene layer reset (end every inactive entity first)");
        // A far-built entity's model starts opaque and stays so: its constructor's fade-in is not run (the holder fade
        // needs the tick only an update gives, and the entity is there all the time). Its activation builds nothing, so
        // nothing fades in at orig_seen either.
        hook(kHolderFadeIn, [](Cpu&) { return far_life_hook::active; }, "far world: holder fade-in (none for a far-built entity)");
        // The fade-out before the range leave of an entity that is then deactivated (it stays there): the alpha is not
        // applied - the holder's timing (alpha, bit 10) is the tick's own and runs as in the original.
        hook(kHolderAlphaApply, [this](Cpu& c) { return !far_life_hook::active && keeps_visible(c, c.gpr[3]); },
             "far world: holder alpha (an entity that stays is not faded out)");
        // Inside a far construction, a task made under a live parent joins no part of the task tree either.
        hook(kTaskCtor, [this](Cpu& c) {
            if (far_life_hook::active && c.lr == kAdbTaskCtorLink && c.gpr[4] != 0u && !far_life_hook::in_arena(c.gpr[4])) {
                // The TextureChangeMgr ADB task (0x8004F4A8, made by SetRecord 0x80162EB4 -> 0x8004FA40 once per source
                // clump: the manager 0x80571C00 keeps it, 0x8004FD20 de-duplicates, nothing prunes it) is stage-lifetime and
                // shared: it is not the entity's. It joins its live parent (the stage group) at once, as the original's
                // first SetRecord of that source makes it, and no far life ever destroys it (ACTIVATION.md 10.8).
                ++adb_kept_;
                ++g_stats.adb_tasks_kept;
                trace("{\"e\":\"adb_task\",\"f\":%u,\"task\":%u,\"parent\":%u,\"slot\":%u}", frame(c), c.gpr[3], c.gpr[4],
                      far_life_hook::constructing_slot);
                return false;
            }
            if (far_life_hook::active && c.gpr[4] != 0u && !far_life_hook::in_arena(c.gpr[4])) {
                // The parent is kept: the entity's activation links the task under it as Task::Task would have, its
                // deactivation takes it out again (ACTIVATION.md section 10.5).
                orphans_.push_back({c.gpr[3], c.gpr[4]});
                trace("{\"e\":\"orphan\",\"f\":%u,\"task\":%u,\"parent\":%u,\"lr\":%u,\"slot\":%u}", frame(c), c.gpr[3],
                      c.gpr[4], c.lr, far_life_hook::constructing_slot);
                c.gpr[4] = 0u;
                ++g_stats.orphan_tasks;
            }
            return false;
        }, "far world: Task::Task (no live parent for a far construction's task)");
        for (const u32 address : malloc_hooks) hooks_.push_back(address);  // install_malloc_hooks
        // CharaColli registration: held in a far construction (made at the activation); recorded in an original
        // construction (made again at every reactivation).
        hook(kColliRegister, [this](Cpu& c) {
            if (far_life_hook::active) {
                if (far_life_hook::constructing_slot != 0u) construction_.push_back(collider_event(c));
                ++g_stats.colliders_held;
                return true;
            }
            if (far_life_hook::recording && recording_index_ >= 0) recording_.push_back(collider_event(c));
            return false;
        }, "far world: CharaColli registration (held for the activation)");
        // An inactive entity's colliders are not registered: its destruction removes none (the removal would also
        // erase other colliders' expired entries early).
        hook(kColliUnregister, [](Cpu&) { return far_life_hook::active; },
             "far world: CharaColli removal (none for an inactive entity)");
        // Counted only: nothing of the far classes is expected to reach them inside a far run.
        hook(kEffectBaseCtor, [](Cpu&) {
            if (far_life_hook::active) ++g_stats.far_effects;
            return false;
        }, "far world: effect constructor (counted in a far run)");
        for (const u32 a : kRandomWrappers)
            hook(a, [](Cpu&) {
                if (far_life_hook::active) ++g_stats.far_random_draws;
                return false;
            }, "far world: random draw (counted in a far run)");
        // Activation: the far classes' factory creates (at orig_seen of an entry with an inactive entity, the entity is
        // activated in place of the create; TrySpawn 0x800CA8D8 has cleared the entry's 0x40 / 0x80000 bits and ignores
        // the result). Deactivation: their deleting destructors.
        for (const ClassLife& cls : kClassLives) {
            if (std::find(hooks_.begin(), hooks_.end(), cls.create) == hooks_.end())
                hook(cls.create, [this](Cpu& c) {
                    if (far_life_hook::active || activating_slot_ == 0u || c.gpr[3] != activating_slot_) return false;
                    activate(c, activating_index_, activating_slot_);
                    activating_slot_ = 0u;
                    return true;
                }, "far world: far-class create (activation at orig_seen)");
            if (std::find(hooks_.begin(), hooks_.end(), cls.dtor) == hooks_.end())
                hook(cls.dtor, [this](Cpu& c) { return !far_life_hook::active && deactivate(c, c.gpr[3]); },
                     "far world: far-class destructor (deactivation at the range leave)");
        }
        if (g_holder_on) install_holder_hooks(hook);
        if (clash) disabled_ = true;
        return true;
    }

    // Holder adoption's hooks (HOLDER_ADOPTION.md). Each tests one flag first; outside a scaffold or an adoption window
    // they run the original.
    template <class Hook>
    void install_holder_hooks(Hook& hook) {
        // The holder builders: a scaffold's calls are recorded (the call the adoption expects); inside an adoption window
        // the matching call hands back the entry's holder instead of building one.
        for (const u32 address : {kHolderBuilder, kHolderBuilderId, kHolderCtor, kHolderCtorId})
            hook(address, [this, address](Cpu& c) { return holder_builder(c, address); },
                 "far world: model holder builder (holder adoption)");
        hook(kSetRecord, [this](Cpu& c) { return set_record(c); },
             "far world: holder SetRecord (idempotent for an adopted holder)");
        // A raw owner's delete of an entry's holder (ELEC_WALL's destructor): not made, the entry keeps it.
        hook(kHolderDtor, [this](Cpu& c) {
            if (releasing_ || holder_index_.empty()) return false;
            if (holder_index_.find(c.gpr[3]) == holder_index_.end()) return false;
            ++g_hstats.raw_kept;
            return true;  // r3 stays the holder
        }, "far world: holder destructor (an entry's holder is kept)");
        // Inside a scaffold: the homing-target insert and the expired-node sweep are not made; emitters, link-switch writes
        // are counted (and refuse the class).
        hook(kTargetInsert, [this](Cpu&) {
            if (!far_life_hook::active || !scaffold_) return false;
            ++g_hstats.targets_suppressed;
            ++scaffold_targets_;
            return true;
        }, "far world: target-list insert (none in a holder scaffold)");
        hook(kTargetSweep, [this](Cpu&) {
            if (!far_life_hook::active || !scaffold_) return false;
            ++g_hstats.sweeps_suppressed;
            return true;
        }, "far world: target-list sweep (none in a holder scaffold)");
        hook(kEmitterPlay, [this](Cpu&) {
            if (far_life_hook::active && scaffold_) ++scaffold_emitters_;
            return false;
        }, "far world: sound emitter (counted in a holder scaffold)");
        for (const u32 address : {kSwitchWrite, kSwitchWrite2})
            hook(address, [this](Cpu&) {
                if (!far_life_hook::active || !scaffold_) return false;
                ++scaffold_switch_writes_;  // the real constructor writes it at orig_seen
                return true;
            }, "far world: link-switch write (none in a holder scaffold)");
        // The holder owners' deleting destructors: the original destruction, then the holder back at the entry pose.
        for (const HolderClass& h : kHolderClasses) {
            if (!holder_enabled(h)) continue;
            const HolderClass* hc = &h;
            hook(h.dtor, [this, hc](Cpu& c) { return holder_owner_dtor(c, *hc); },
                 "far world: holder owner destructor (holder back to the entry pose)");
        }
    }

    static EntityRange& instance() {
        static EntityRange range;
        return range;
    }

    Audit& audit() { return audit_; }

    void print_summary() const {
        const FarArena::Stats& a = arena().stats();
        std::fprintf(stderr,
                     "far world: %llu entities built far (%llu at the original's release), %llu activations, %llu "
                     "deactivations, %llu originals kept as entities, %llu destroyed for good while active, %llu ended "
                     "by the far range, %llu by a layout reset; %llu refused\n",
                     static_cast<unsigned long long>(g_stats.far_spawns),
                     static_cast<unsigned long long>(g_stats.rebuilt_at_release),
                     static_cast<unsigned long long>(g_stats.activations),
                     static_cast<unsigned long long>(g_stats.deactivations),
                     static_cast<unsigned long long>(g_stats.adopted),
                     static_cast<unsigned long long>(g_stats.destroyed_active),
                     static_cast<unsigned long long>(g_stats.far_leaves),
                     static_cast<unsigned long long>(g_stats.reset_ends), static_cast<unsigned long long>(g_stats.refused));
        std::fprintf(stderr,
                     "far world inert: colliders held %llu (made at activations %llu, removed at deactivations %llu), "
                     "layout writes made at activations %llu, fade-outs kept visible %llu, children rebuilt %llu, "
                     "children lost %llu, broken objects destroyed %llu; inside far runs: effects %llu, random draws %llu "
                     "(generator restored %llu), task count restored %llu, frames synced %llu, tasks unparented %llu\n",
                     static_cast<unsigned long long>(g_stats.colliders_held),
                     static_cast<unsigned long long>(g_stats.colliders_made),
                     static_cast<unsigned long long>(g_stats.colliders_removed),
                     static_cast<unsigned long long>(g_stats.writes_made),
                     static_cast<unsigned long long>(g_stats.fades_kept_visible),
                     static_cast<unsigned long long>(g_stats.children_rebuilt),
                     static_cast<unsigned long long>(g_stats.children_lost),
                     static_cast<unsigned long long>(g_stats.broken_destroyed),
                     static_cast<unsigned long long>(g_stats.far_effects),
                     static_cast<unsigned long long>(g_stats.far_random_draws),
                     static_cast<unsigned long long>(g_stats.random_restored),
                     static_cast<unsigned long long>(g_stats.task_count_restored),
                     static_cast<unsigned long long>(g_stats.far_frames_synced),
                     static_cast<unsigned long long>(g_stats.orphan_tasks));
        std::fprintf(stderr,
                     "far world ELEC classes: ended by their switch %llu, by their land region %llu; poses placed again %llu; "
                     "constructor tasks linked at activations %llu, unlinked at deactivations %llu; emitter markers hidden %llu; ADB tasks kept %llu\n",
                     static_cast<unsigned long long>(g_stats.switch_ends),
                     static_cast<unsigned long long>(g_stats.region_ends),
                     static_cast<unsigned long long>(g_stats.replaced_poses),
                     static_cast<unsigned long long>(g_stats.orphans_linked),
                     static_cast<unsigned long long>(g_stats.orphans_unlinked),
                     static_cast<unsigned long long>(g_stats.emitter_markers_hidden),
                     static_cast<unsigned long long>(g_stats.adb_tasks_kept));
        if (g_holder_on) {
            const HolderStats& h = g_hstats;
            const auto u = [](u64 v) { return static_cast<unsigned long long>(v); };
            std::fprintf(stderr,
                         "far world holders: %llu built by scaffolds (%llu refused, %llu classes stopped; inside: targets "
                         "suppressed %llu, sweeps %llu, effects %llu, emitters %llu, switch writes %llu, layout writes %llu, "
                         "random runs %llu, colliders %llu, at origin %llu, markers hidden %llu, bad refs %llu); adoptions %llu (verified %llu, missed %llu, "
                         "mismatched %llu, busy %llu, wrong holder %llu; SetRecord skipped %llu, mismatched %llu; raw deletes "
                         "kept %llu); put back %llu (colliders removed %llu, frames changed %llu); released: dead %llu, range "
                         "%llu, reset %llu, teardown %llu, rebuild %llu (rebuilt %llu), left at load %llu; instance checks %llu, violations %llu; "
                         "first poses %llu; pose undefined: far %llu, holders %llu; orphaned %llu\n",
                         u(h.scaffolds), u(h.scaffold_refused), u(h.class_refused), u(h.targets_suppressed),
                         u(h.sweeps_suppressed), u(h.scaffold_effects), u(h.scaffold_emitters), u(h.scaffold_switch_writes),
                         u(h.scaffold_layout_writes), u(h.scaffold_random_runs), u(h.scaffold_colliders), u(h.scaffold_at_origin), u(h.markers_hidden), u(h.scaffold_ref_bad),
                         u(h.adoptions), u(h.adopt_verified), u(h.adopt_missed), u(h.adopt_mismatch), u(h.adopt_busy),
                         u(h.adopt_wrong_holder), u(h.setrecord_skipped), u(h.setrecord_mismatch), u(h.raw_kept),
                         u(h.put_back), u(h.colliders_removed), u(h.frames_changed), u(h.released_dead),
                         u(h.released_range), u(h.released_reset), u(h.released_teardown), u(h.released_rebuild), u(h.rebuilt), u(h.left_at_load),
                         u(h.instance_checks), u(h.instance_violations), u(h.first_poses), u(h.pose_undefined_far),
                         u(h.pose_undefined_holder), u(h.orphaned));
            for (const auto& [cls, n] : pose_undefined_by_class_)
                std::fprintf(stderr, "far world pose undefined: %s %llu entries\n", cls.c_str(), u(n));
            if (h.state_loads != 0u)
                std::fprintf(stderr, "far world savestates: %llu loads; salvaged objects kept %llu, stale models removed %llu\n",
                             u(h.state_loads), u(h.salvaged_kept), u(h.salvaged_removed));
        }
        std::fprintf(stderr,
                     "far world arena: %llu allocations, %llu frees, %llu failed, %llu foreign frees; live %u blocks / %u "
                     "bytes, peak %u bytes\n",
                     static_cast<unsigned long long>(a.allocs), static_cast<unsigned long long>(a.frees),
                     static_cast<unsigned long long>(a.failed), static_cast<unsigned long long>(a.foreign_frees),
                     a.live_blocks, a.live_bytes, a.peak_bytes);
    }

    // ---- measuring the hand-over (SHADOW_FAR_WORLD_HANDOVER=<file>) ------------------------------------------------
    // Every model draw of a far-class entity, per entry and frame: how many parts it drew, the lowest alpha shown, and
    // how far each part's pose (by part order) and UV translation moved from the last frame the entry was drawn.
    // Written from 3 frames before to 30 frames after each activation and deactivation.
    void open_handover_trace(const char* path) {
        handover_out_ = std::fopen(path, "wb");
        if (handover_out_ != nullptr) std::setvbuf(handover_out_, nullptr, _IOFBF, 1u << 20);
    }
    void close_handover_trace() {
        if (handover_out_ == nullptr) return;
        std::fclose(handover_out_);
        handover_out_ = nullptr;
    }
    u32 trace_frame_start(Cpu& c) {
        if (handover_out_ != nullptr) trace_frame(c);
        return 0u;
    }
    void drawn(Cpu& c, const far_life_hook::DrawnModel& d) {
        const auto it = trace_atoms_.find(d.atomic);
        if (it == trace_atoms_.end()) return;
        TraceSlot& s = trace_slots_[it->second.index];
        if (s.now.empty()) {
            s.now_frame = frame(c);
            s.now_render = d.render_frame;
        }
        TraceDraw t;
        t.part = it->second.part;
        t.alpha = d.alpha;
        std::memcpy(t.world, d.world, sizeof t.world);
        t.uv[0] = d.uv[0];
        t.uv[1] = d.uv[1];
        s.now.push_back(t);
    }

private:
    // A construction's side effect that the entity's activation makes (again): a collider registration (world, the
    // address of an arena copy of the shared_ptr, the collider) or a layout-state write (writer, r3..r6).
    struct Event {
        enum Kind : u8 { Collider, Write } kind = Write;
        u32 a = 0, b = 0, c = 0, d = 0, e = 0;
    };
    struct Life {
        u32 object = 0;           // the entity (in the far arena when built far, on the game's heap when kept), 0 = none
        bool active = false;      // the original game's object now
        const ClassLife* cls = nullptr;
        u32 spawn_frame = 0;
        bool refused = false;     // the constructor removed itself (data error): not again on this layout
        bool pose_bad = false;    // the pose guard failed at the last deactivation: ended at the next pass
        u32 parent = 0;           // the task parent its activation links it under
        std::vector<Event> events;            // made at every activation, in this order
        std::vector<u8> fresh;                // the object's own bytes [+0x2C, size) as its constructor left them
        std::array<u32, 5> holder_fresh{};    // holder +0x38..+0x48 (timers, bits, fade) likewise
        std::array<u8, 16> timers_fresh{};    // DASHPANEL / JUMP_BOARD cool-down timers likewise
        bool child_task = false;              // SAVEPOINT: its constructor's child task (0x801198A4)
        std::vector<std::pair<u32, u32>> orphans; // tasks it made under a live parent {task, parent} (made parentless)
    };

    // Holder adoption: an entry's model holder(s) (HOLDER_ADOPTION.md). A class may keep several holders (SWITCH's three
    // states, FIRE_VINE's two): one reference per holder, matched to the constructor's builder calls in their order.
    struct SavedFrame {
        u32 frame = 0;
        std::array<u8, kFrameMatrices> matrices{};  // modelling + LTM
    };
    struct HolderRef {
        u32 holder = 0;           // GadgetModelInfo in the far arena
        u32 ctrl = 0;             // its shared_ptr control block (0: a raw owner)
        u32 cell = 0;             // the entry's strong reference {holder, ctrl} (an arena cell; shared only)
        u32 builder = 0, arg4 = 0, arg5 = 0;  // the scaffold's builder call for it: what the adoption expects
        std::vector<SavedFrame> frames;  // the entry pose: every frame of the parts' hierarchies
        std::vector<u32> roots;          // the parts' root frames
        std::array<u32, 5> timers{};     // holder +0x38..+0x48 as the scaffold left them
    };
    struct Held {
        u32 holder = 0;           // the first holder (refs[0]), 0 = none
        std::vector<HolderRef> refs;
        bool owned = false;       // an original object uses them now (handed at orig_seen, until its destruction)
        bool refused = false;     // the scaffold refused (data error / no holder): not again on this layout
        u32 built_frame = 0;
        bool motions = false;     // the scaffold had motions (first pose): rebuilt, not put back, at the destruction
    };
    struct BuilderCall {
        u32 address = 0, arg4 = 0, arg5 = 0;
    };

    static u32 frame(Cpu& c) { return c.mem_read32(kFrameCounter); }

    static u32 holder_count(const HolderClass& h) {
        u32 n = 0;
        while (n < 3u && h.offsets[n] != 0u) ++n;
        return n;
    }

    // Holder `k` a class's owner object keeps (`object` = the slot's object), 0 when the chain is broken. For a shared
    // owner `ctrl` gets the control block.
    static u32 holder_of(Cpu& c, const HolderClass& h, u32 object, u32* ctrl = nullptr, u32 k = 0u) {
        if (!object_pointer(object)) return 0u;
        u32 owner = object;
        if (h.owner == HolderOwner::PickupBase) {
            const u32 keeper = c.mem_read32(object + kPickupKeeper);
            if (!object_pointer(keeper)) return 0u;
            owner = c.mem_read32(keeper + kKeeperBehaviour);
            if (!object_pointer(owner)) return 0u;
        }
        const u32 holder = c.mem_read32(owner + h.offsets[k]);
        if (ctrl != nullptr) *ctrl = h.shared ? c.mem_read32(owner + h.offsets[k] + 4u) : 0u;
        return object_pointer(holder) ? holder : 0u;
    }

    // Every part of the holder (node +8 clump, +0xC frame): the frames of its hierarchy.
    void collect_frames(Cpu& c, u32 holder, std::vector<SavedFrame>* frames, std::vector<u32>* roots) {
        frames->clear();
        roots->clear();
        std::vector<u32> todo;
        const auto add_root = [&](u32 f) {
            if (!object_pointer(f) || std::find(roots->begin(), roots->end(), f) != roots->end()) return;
            roots->push_back(f);
            todo.push_back(f);
        };
        const u32 sentinel = holder + kHolderParts + 4u;
        u32 node = c.mem_read32(sentinel + kPartNext);
        for (u32 part = 0; node != sentinel && object_pointer(node) && part < 64u; ++part) {
            const u32 clump = c.mem_read32(node + kPartClump);
            if (object_pointer(clump)) add_root(c.mem_read32(clump + kClumpFrame));
            add_root(c.mem_read32(node + kPartFrame));
            node = c.mem_read32(node + kPartNext);
        }
        for (std::size_t k = 0; k < todo.size() && frames->size() < 512u; ++k) {
            const u32 f = todo[k];
            if (std::any_of(frames->begin(), frames->end(), [f](const SavedFrame& s) { return s.frame == f; })) continue;
            SavedFrame s;
            s.frame = f;
            c.guest_memory().read_block(f + kFrameModelling, s.matrices.data(), s.matrices.size());
            frames->push_back(s);
            for (u32 child = c.mem_read32(f + kFrameChild), n = 0; object_pointer(child) && n < 256u;
                 child = c.mem_read32(child + kFrameNext), ++n)
                todo.push_back(child);
        }
    }

    // ---- the scaffold: the entry's holders built early ---------------------------------------------------------------
    // The class's own create in a far run (as begin_life), then (when the constructor does not place the model) its
    // placement; the holders kept (a strong reference for a shared owner), their colliders and motions removed, the
    // entry pose noted, the scaffold object destroyed without the holders, every held event discarded. Link-switch writes
    // and layout writes inside the scaffold are not made (the real constructor makes them at orig_seen); an effect or an
    // emitter refuses the class.
    void undo_scaffold_aux(Cpu& c) {
        for (auto it = scaffold_aux_.rbegin(); it != scaffold_aux_.rend(); ++it) {
            c.mem_write32(it->slot + 0x14u, it->previous);
            if (arena().live(it->aux)) arena().free(it->aux);
        }
        scaffold_aux_.clear();
    }
    void begin_holder(Cpu& c, u32 index, u32 slot) {
        struct AuxUndo {
            EntityRange* self;
            Cpu& c;
            ~AuxUndo() { self->undo_scaffold_aux(c); }
        } aux_undo{this, c};
        Held& h = held_[index];
        const HolderClass& hc = *holder_cls_[index];
        if (class_refused_[static_cast<std::size_t>(&hc - kHolderClasses)]) return;
        if (hc.needs_targets && c.mem_read32(kTargetManagerWord) == 0u) return;  // 0x80060180 would make it in the run
        if (hc.needs_switches && !guest_pointer(c.mem_read32(kSwitchHolderCache))) return;  // 0x800CBA84 would make it
        const u32 factory = factory_of(c, slot);
        if (!guest_pointer(factory)) return;
        const u32 entry = c.mem_read32(slot);
        const u32 flags = c.mem_read32(entry + kEntryFlags);
        far_life_hook::constructing_slot = slot;
        far_life_hook::constructed_object = 0u;
        far_life_hook::constructed_parent = 0u;
        orphans_.clear();
        construction_.clear();
        builder_calls_.clear();
        scaffold_ = true;
        scaffold_shared_ = hc.shared;
        scaffold_targets_ = scaffold_emitters_ = scaffold_switch_writes_ = 0u;
        const u64 effects0 = g_stats.far_effects, random0 = g_stats.random_restored, colliders0 = g_stats.colliders_held;
        u32 ignored = 0;
        const bool ran = run_far(c, hc.create, kTrySpawnCreateLink, {slot, factory, eye_ptrs_[0], flags}, ignored, "hb_ctor",
                                 class_names_[index]);
        const u32 object = far_life_hook::constructed_object;
        far_life_hook::constructing_slot = 0u;
        far_life_hook::constructed_object = 0u;
        if (ran && object != 0u && hc.place != 0u)
            (void)run_far(c, hc.place, kTrySpawnCreateLink, {object, slot}, ignored, "hb_place", class_names_[index]);
        scaffold_ = false;
        const u64 effects = g_stats.far_effects - effects0;
        const bool drew = g_stats.random_restored != random0;
        u32 layout_writes = 0;
        for (const Event& e : construction_)
            if (e.kind == Event::Write) ++layout_writes;
        free_events(construction_);  // nothing of the scaffold is made again: the original builds its object
        g_hstats.scaffold_colliders += g_stats.colliders_held - colliders0;
        if (drew) ++g_hstats.scaffold_random_runs;
        g_hstats.scaffold_effects += effects;
        g_hstats.scaffold_emitters += scaffold_emitters_;
        g_hstats.scaffold_switch_writes += scaffold_switch_writes_;
        g_hstats.scaffold_layout_writes += layout_writes;
        if (!ran) return;
        const u32 count = holder_count(hc);
        std::vector<HolderRef> refs(count);
        bool holders_ok = builder_calls_.size() == count;
        for (u32 k = 0; k < count && holders_ok; ++k) {
            refs[k].holder = holder_of(c, hc, object, &refs[k].ctrl, k);
            holders_ok = refs[k].holder != 0u && far_life_hook::in_arena(refs[k].holder) &&
                         (!hc.shared || object_pointer(refs[k].ctrl));
            for (u32 j = 0; j < k && holders_ok; ++j) holders_ok = refs[j].holder != refs[k].holder;
        }
        const bool removed_itself = object != 0u && (c.mem_read16(object + kTaskFlags) & 1u) != 0u;
        const bool forbidden = effects != 0u || scaffold_emitters_ != 0u;
        if (object == 0u || removed_itself || !holders_ok || forbidden) {
            if (object != 0u) scaffold_teardown(c, hc, object, index);
            if (forbidden) {
                class_refused_[static_cast<std::size_t>(&hc - kHolderClasses)] = true;
                ++g_hstats.class_refused;
                std::fprintf(stderr, "far world: holder adoption stopped for %s (scaffold made effects %llu, emitters %u)\n",
                             class_names_[index].c_str(), static_cast<unsigned long long>(effects), scaffold_emitters_);
            }
            h = Held{};
            h.refused = true;
            ++g_hstats.scaffold_refused;
            trace("{\"e\":\"hb_refused\",\"f\":%u,\"slot\":%u,\"cls\":\"%s\",\"obj\":%u,\"builders\":%zu,\"forbidden\":%d}",
                  frame(c), index, class_names_[index].c_str(), object, builder_calls_.size(), forbidden ? 1 : 0);
            return;
        }
        h = Held{};
        h.built_frame = frame(c);
        u32 markers = 0;
        bool motions = false;
        for (u32 k = 0; k < count; ++k) {
            HolderRef& r = refs[k];
            r.builder = builder_calls_[k].address;
            r.arg4 = builder_calls_[k].arg4;
            r.arg5 = builder_calls_[k].arg5;
            // The entry's own reference: the holder outlives the scaffold object (a raw one is kept by the dtor hook).
            if (hc.shared) {
                r.cell = arena().alloc(8u);
                c.mem_write32(r.cell, r.holder);
                c.mem_write32(r.cell + 4u, r.ctrl);
                c.mem_write32(r.ctrl + kSpUseCount, c.mem_read32(r.ctrl + kSpUseCount) + 1u);
            }
            holder_index_[r.holder] = index;
            // No collider while no object owns the holder; no motion either (the constructor adds its own at orig_seen).
            first_pose(c, r.holder, class_names_[index]);
            const bool had_motions = list_nonempty(c, r.holder + kHolderMotions);
            motions = motions || had_motions;
            (void)run_far(c, kHolderCollidersRemove, kTrySpawnCreateLink, {r.holder}, ignored, "hb_colliders",
                          class_names_[index]);
            if (had_motions)
                (void)run_far(c, kHolderMotionsClear, kTrySpawnCreateLink, {r.holder}, ignored, "hb_motions",
                              class_names_[index]);
            // The marker atomics the first update hides (0x8015FE5C(holder, 0x8016A0E4) -> 0x80167D28): hidden now,
            // render bit only (the emitter stays the original object's first update's, at orig_seen).
            markers += hide_emitter_markers(c, r.holder);
            collect_frames(c, r.holder, &r.frames, &r.roots);
            for (u32 t = 0; t < 5u; ++t) r.timers[t] = c.mem_read32(r.holder + kHolderTimers + 4u * t);
        }
        g_hstats.markers_hidden += markers;
        // Pose check (r12 play-test: motion-driven parts are placed only by the update's motion apply): the farthest root
        // frame LTM position from the entry, and whether a root sits at the world origin while the entry does not.
        const setobj::Vec3 at = read_vec(c, entry);
        float far_from_entry = 0.0f;
        bool at_origin = false;
        // (drawn atomics only: a hidden part's frame may sit anywhere)
        for (const HolderRef& r : refs)
            for_each_part(c, r.holder, [&](u32, u32 clump) {
                for_each_atomic(c, clump, [&](u32 atomic) {
                    if ((c.mem_read8(atomic + kAtomicFlagsByte) & kAtomicRender) == 0u) return;
                    const u32 f = c.mem_read32(atomic + kAtomicFrame);
                    if (!object_pointer(f)) return;
                    const setobj::Vec3 p = read_vec(c, f + kFrameLtm + 0x30u);
                    far_from_entry = std::max(far_from_entry, std::sqrt(setobj::distance_squared(p, at)));
                    if (std::fabs(p.x) + std::fabs(p.y) + std::fabs(p.z) < 1.0f &&
                        std::fabs(at.x) + std::fabs(at.y) + std::fabs(at.z) > 100.0f)
                        at_origin = true;
                });
            });
        if (at_origin) ++g_hstats.scaffold_at_origin;
        h.holder = refs[0].holder;
        h.motions = motions;  // a motion-driven model: rebuilt at the owner's destruction (its motions go with the owner)
        h.refs = std::move(refs);
        scaffold_teardown(c, hc, object, index);
        bool defined = true;
        for (const HolderRef& r : h.refs) defined = defined && pose_defined(c, r.holder, at, hc.place != 0u);
        if (!defined) {
            stop_holder_class(c, index, "scaffold");
            return;
        }
        u32 bad = 0;
        for (const HolderRef& r : h.refs)
            if (hc.shared && c.mem_read32(r.ctrl + kSpUseCount) != 1u) ++bad;
        g_hstats.scaffold_ref_bad += bad;
        ++g_hstats.scaffolds;
        trace("{\"e\":\"hb_built\",\"f\":%u,\"slot\":%u,\"cls\":\"%s\",\"holder\":%u,\"holders\":%u,\"bad_refs\":%u,"
              "\"frames\":%zu,\"targets\":%u,\"random\":%d,\"motions\":%d,\"markers\":%u,\"switch_writes\":%u,"
              "\"layout_writes\":%u,\"pose_d\":%.1f,\"at_origin\":%d}",
              h.built_frame, index, class_names_[index].c_str(), h.holder, count, bad, h.refs[0].frames.size(),
              scaffold_targets_, drew ? 1 : 0, motions ? 1 : 0, markers, scaffold_switch_writes_, layout_writes,
              static_cast<double>(far_from_entry), at_origin ? 1 : 0);
    }

    // The scaffold object goes (far runs). A pickup base: the keeper K first (S+0x30 cleared so S's destructor does not
    // move K under a live group), which drops B; then S.
    void scaffold_teardown(Cpu& c, const HolderClass& hc, u32 object, u32 index) {
        if (hc.owner == HolderOwner::PickupBase) {
            const u32 keeper = c.mem_read32(object + kPickupKeeper);
            c.mem_write32(object + kPickupKeeper, 0u);
            if (object_pointer(keeper)) {
                u32 ignored = 0;
                (void)run_far(c, kKeeperDtor, kSchedulerDtorLink, {keeper, 1u}, ignored, "hb_dtor", class_names_[index]);
            }
        }
        destroy_task(c, object, 0, class_names_[index]);
        for (const auto& orphan : orphans_)
            if (orphan.first != object && arena().live(orphan.first) && c.mem_read32(orphan.first + kTaskParent) == 0u)
                destroy_task(c, orphan.first, 0, class_names_[index]);
        orphans_.clear();
    }

    static bool list_nonempty(Cpu& c, u32 list) {
        // std::list {size?, sentinel}: the holder's lists keep their sentinel node at +4 (next at sentinel +4)
        const u32 sentinel = list + 4u;
        const u32 first = c.mem_read32(sentinel + 4u);
        return first != 0u && first != sentinel;
    }

    // The entry's holders released (as the original holders die with their object): clumps out of the world, UV
    // registrations dropped, arena blocks freed.
    void release_holder(Cpu& c, u32 index, const char* why) {
        Held& h = held_[index];
        if (h.holder == 0u) return;
        u32 ignored = 0;
        releasing_ = true;
        for (const HolderRef& r : h.refs) {
            holder_index_.erase(r.holder);
            if (r.cell != 0u) {
                (void)run_far(c, kHolderSpRelease, kSchedulerDtorLink, {r.cell, 0u}, ignored, "hb_release", class_names_[index]);
                arena().free(r.cell);
            } else {
                (void)run_far(c, kHolderDtor, kSchedulerDtorLink, {r.holder, 1u}, ignored, "hb_release", class_names_[index]);
            }
        }
        releasing_ = false;
        const bool refused = h.refused;
        h = Held{};
        h.refused = refused;
        if (std::strcmp(why, "dead") == 0) ++g_hstats.released_dead;
        else if (std::strcmp(why, "reset") == 0 || std::strcmp(why, "layout_reset") == 0 || std::strcmp(why, "scene_reset") == 0)
            ++g_hstats.released_reset;
        else if (std::strcmp(why, "teardown") == 0) ++g_hstats.released_teardown;
        else if (std::strcmp(why, "rebuild") == 0) ++g_hstats.released_rebuild;
        else ++g_hstats.released_range;
        trace("{\"e\":\"hb_release\",\"f\":%u,\"slot\":%u,\"why\":\"%s\"}", frame(c), index, why);
    }

    // ---- orig_seen: the original constructor gets the entry's holders -------------------------------------------------
    bool holder_builder(Cpu& c, u32 address) {
        const bool shared_builder = address == kHolderBuilder || address == kHolderBuilderId;
        if (far_life_hook::active) {
            // Only the builders of the class's own kind (a shared builder calls the GadgetModelInfo ctor inside).
            if (scaffold_ && shared_builder == scaffold_shared_) builder_calls_.push_back({address, c.gpr[4], c.gpr[5]});
            return false;
        }
        if (!adopt_open_) return false;
        Held& h = held_[adopt_index_];
        if (h.holder == 0u || adopt_next_ >= h.refs.size()) return false;
        if (shared_builder != (h.refs[0].ctrl != 0u)) return false;
        HolderRef& r = h.refs[adopt_next_];
        if (address != r.builder || c.gpr[4] != r.arg4 || c.gpr[5] != r.arg5) {
            ++g_hstats.adopt_mismatch;
            trace("{\"e\":\"hb_mismatch\",\"f\":%u,\"slot\":%u,\"k\":%u,\"at\":%u,\"r4\":%u,\"r5\":%u}", frame(c), adopt_index_,
                  adopt_next_, address, c.gpr[4], c.gpr[5]);
            return false;
        }
        if (r.ctrl != 0u) {
            // As the builder leaves its out parameter: {holder, control block}, one more use.
            const u32 out = c.gpr[3];
            c.mem_write32(out, r.holder);
            c.mem_write32(out + 4u, r.ctrl);
            c.mem_write32(r.ctrl + kSpUseCount, c.mem_read32(r.ctrl + kSpUseCount) + 1u);
        } else {
            // A raw owner allocated the 0x74 block itself: it goes back, the owner gets the entry's holder.
            const u32 block = c.gpr[3];
            call_game(c, kOperatorDelete, kTrySpawnCreateLink, {block});
            c.gpr[3] = r.holder;
        }
        if (adopt_next_ == 0u) ++g_hstats.adoptions;
        ++adopt_next_;
        h.owned = true;
        return true;
    }

    bool set_record(Cpu& c) {
        if (far_life_hook::active || !adopt_open_ || adopt_next_ == 0u) return false;
        const Held& h = held_[adopt_index_];
        const auto it = std::find_if(h.refs.begin(), h.refs.begin() + adopt_next_,
                                     [&](const HolderRef& r) { return r.holder == c.gpr[3]; });
        if (it == h.refs.begin() + adopt_next_) return false;
        if (c.gpr[4] == c.mem_read32(it->holder + kHolderRecordIndex)) {
            c.gpr[3] = 1u;  // the parts are there: no second clone, UV registration or world add
            ++g_hstats.setrecord_skipped;
            return true;
        }
        ++g_hstats.setrecord_mismatch;
        trace("{\"e\":\"hb_record_mismatch\",\"f\":%u,\"slot\":%u,\"want\":%u,\"have\":%u}", frame(c), adopt_index_, c.gpr[4],
              c.mem_read32(it->holder + kHolderRecordIndex));
        return false;
    }

    // The adoption window closes (the next admission, the pass's end): the constructed object holds the entry's holders.
    void close_adoption(Cpu& c) {
        if (!adopt_open_) return;
        adopt_open_ = false;
        const u32 index = adopt_index_;
        Held& h = held_[index];
        const u32 handed = adopt_next_;
        adopt_next_ = 0u;
        if (handed == 0u) {
            ++g_hstats.adopt_missed;
            trace("{\"e\":\"hb_missed\",\"f\":%u,\"slot\":%u}", frame(c), index);
            return;
        }
        const u32 object = manager_ != 0u ? c.mem_read32(c.mem_read32(manager_ + kManagerSlots) + index * kSlotSize + kSlotObject) : 0u;
        bool ok = handed == h.refs.size();
        for (u32 k = 0; k < h.refs.size(); ++k) ok = ok && holder_of(c, *holder_cls_[index], object, nullptr, k) == h.refs[k].holder;
        if (ok) ++g_hstats.adopt_verified;
        else ++g_hstats.adopt_wrong_holder;
        trace("{\"e\":\"hb_adopt\",\"f\":%u,\"slot\":%u,\"obj\":%u,\"ok\":%d,\"handed\":%u,\"uses\":%u}", frame(c), index, object,
              ok ? 1 : 0, handed, h.refs[0].ctrl != 0u ? c.mem_read32(h.refs[0].ctrl + kSpUseCount) : 0u);
        if (handover_out_ != nullptr) handover_event(c, index, "hb_adopt");
    }

    // ---- the original destruction: the holders back at the entry pose --------------------------------------------------
    bool holder_owner_dtor(Cpu& c, const HolderClass& hc) {
        if (owner_passthrough_) {
            owner_passthrough_ = false;
            return false;
        }
        if (far_life_hook::active || holder_index_.empty()) return false;
        const u32 object = c.gpr[3], how = c.gpr[4];
        if (!object_pointer(object)) return false;
        const u32 holder = c.mem_read32(object + hc.offsets[0]);
        const auto it = holder_index_.find(holder);
        if (it == holder_index_.end()) return false;
        const u32 index = it->second;
        Held& h = held_[index];
        if (!h.owned) return false;
        // The object's colliders leave the holders first (the original's holder destructor releases them, 0x80161C64).
        bool had_colliders = false;
        for (const HolderRef& r : h.refs) {
            if (list_nonempty(c, r.holder + kHolderColliders)) {
                call_game(c, kHolderCollidersRemove, kSchedulerDtorLink, {r.holder});
                had_colliders = true;
            }
            if (list_nonempty(c, r.holder + kHolderMotions)) call_game(c, kHolderMotionsClear, kSchedulerDtorLink, {r.holder});
        }
        if (had_colliders) ++g_hstats.colliders_removed;
        // The original destructor (it drops its references; the entry keeps one).
        owner_passthrough_ = true;
        u32 result = object;
        call_game(c, hc.dtor, kSchedulerDtorLink, {object, how}, &result);
        owner_passthrough_ = false;
        h.owned = false;
        // Dead entry (removed, killed), teardown, out of the far range: released as the original's holder is.
        const u32 slot = c.mem_read32(manager_ + kManagerSlots) + index * kSlotSize;
        const u32 entry = c.mem_read32(slot);
        const u32 flags = guest_pointer(entry) ? c.mem_read32(entry + kEntryFlags) : 0u;
        const char* why = nullptr;
        if (teardown_) why = "teardown";
        else if (!guest_pointer(entry) || !entry_may_live(c, flags)) why = "dead";
        else if (!within_far_range(c, entry, true, &kHolderRange)) why = "far_out";
        if (why == nullptr && (hc.rebuild || h.motions)) {
            // A class whose constructor reads state its object can change (link switches, the entry's aux): the holders
            // as the original would respawn them now - a new scaffold in the same moment.
            release_holder(c, index, "rebuild");
            begin_holder(c, index, slot);
            ++g_hstats.rebuilt;
            trace("{\"e\":\"hb_rebuilt\",\"f\":%u,\"slot\":%u,\"ok\":%d}", frame(c), index, held_[index].holder != 0u ? 1 : 0);
            if (held_[index].holder != 0u && handover_out_ != nullptr) handover_event(c, index, "hb_back");
        } else {
            if (why == nullptr && !put_back(c, index)) why = "frames_changed";
            if (why == nullptr) {
                bool defined = true;
                for (const HolderRef& r : h.refs) defined = defined && pose_defined(c, r.holder, read_vec(c, entry), hc.place != 0u);
                if (!defined) {
                    stop_holder_class(c, index, "put_back");
                    c.gpr[3] = result;
                    return true;
                }
            }
            if (why != nullptr) release_holder(c, index, why);
            else {
                ++g_hstats.put_back;
                trace("{\"e\":\"hb_back\",\"f\":%u,\"slot\":%u,\"colliders\":%d}", frame(c), index, had_colliders ? 1 : 0);
                if (handover_out_ != nullptr) handover_event(c, index, "hb_back");
            }
        }
        c.gpr[3] = result;
        return true;
    }

    // The holders at the entry pose as the scaffold left them: frames, timers / bits / fade, shown. False when their
    // frames are not the noted ones any more (the parts were rebuilt).
    bool put_back(Cpu& c, u32 index) {
        Held& h = held_[index];
        for (const HolderRef& r : h.refs) {
            std::vector<SavedFrame> now;
            std::vector<u32> roots;
            collect_frames(c, r.holder, &now, &roots);
            bool same = now.size() == r.frames.size() && roots == r.roots;
            for (std::size_t k = 0; same && k < now.size(); ++k) same = now[k].frame == r.frames[k].frame;
            if (!same) {
                ++g_hstats.frames_changed;
                return false;
            }
        }
        u32 ignored = 0;
        for (const HolderRef& r : h.refs) {
            for (const SavedFrame& s : r.frames)
                c.guest_memory().write_block(s.frame + kFrameModelling, s.matrices.data(), s.matrices.size());
            if ((c.mem_read32(r.holder + kHolderBits) & kHolderHidden) != 0u && (r.timers[1] & kHolderHidden) == 0u)
                call_game(c, kHolderShowAll, kSchedulerDtorLink, {r.holder});
            for (u32 k = 0; k < 5u; ++k) c.mem_write32(r.holder + kHolderTimers + 4u * k, r.timers[k]);
            for (const u32 root : r.roots)
                (void)run_far(c, kRwFrameUpdateObjects, kSchedulerDtorLink, {root}, ignored, "hb_pose", class_names_[index]);
        }
        return true;
    }

    // The entry gives its holders up to the object that owns them now (its strong references dropped: the owner's keep
    // them alive; a raw owner deletes it itself): they end with that object, as without Far World.
    void orphan_holders(Cpu& c, u32 index, const char* why) {
        Held& h = held_[index];
        u32 ignored = 0;
        for (const HolderRef& r : h.refs) {
            holder_index_.erase(r.holder);
            if (r.cell != 0u) {
                releasing_ = true;
                (void)run_far(c, kHolderSpRelease, kSchedulerDtorLink, {r.cell, 0u}, ignored, "hb_orphan", class_names_[index]);
                releasing_ = false;
                arena().free(r.cell);
            }
        }
        const bool refused = h.refused;
        h = Held{};
        h.refused = refused;
        ++g_hstats.orphaned;
        trace("{\"e\":\"hb_orphan\",\"f\":%u,\"slot\":%u,\"why\":\"%s\"}", frame(c), index, why);
    }

    // The pose half of the holder tick 0x80163394 once, without advancing time: motion-driven parts get their first pose
    // (the update would give it at the first tick; a far-built model has no update until its activation).
    void first_pose(Cpu& c, u32 holder, const std::string& cls) {
        if (!object_pointer(holder) || !list_nonempty(c, holder + kHolderMotions)) return;
        u32 ignored = 0;
        const u32 motions = holder + kHolderMotions + 4u;
        u32 node = c.mem_read32(motions + 4u);
        for (u32 k = 0; node != motions && object_pointer(node) && k < 64u; ++k) {
            const u32 flags = c.mem_read32(node + kMotionNodeFlags);
            const u32 motion = c.mem_read32(node + kMotionNodeMotion);
            const u32 hierarchy = c.mem_read32(node + kMotionNodeHierarchy);
            if ((flags & 1u) == 0u) {
                if ((flags & 2u) == 0u && object_pointer(motion))
                    (void)run_far(c, kMotionApply, kTrySpawnCreateLink, {motion}, ignored, "first_pose", cls);
                // The write-out of the hierarchy to the part frames (0x800159AC -> 0x800158C4: its node list, the frame
                // hierarchy 0x8048857C, the clump's atomics) - not a time step: the motion's time is not touched.
                if (object_pointer(hierarchy))
                    (void)run_far(c, kMotionWriteOut, kTrySpawnCreateLink, {hierarchy}, ignored, "first_pose", cls);
            }
            node = c.mem_read32(node + 4u);
        }
        const u32 parts = holder + kHolderParts + 4u;
        node = c.mem_read32(parts + kPartNext);
        for (u32 k = 0; node != parts && object_pointer(node) && k < 64u; ++k) {
            const u32 record = c.mem_read32(node + kPartRecord);
            const u32 frame = c.mem_read32(node + kPartFrame);
            if (object_pointer(record) && (c.mem_read32(record + kRecordFlags) & 1u) != 0u && object_pointer(frame))
                (void)run_far(c, kRwFrameUpdateObjects, kTrySpawnCreateLink, {frame}, ignored, "first_pose", cls);
            node = c.mem_read32(node + kPartNext);
        }
        ++g_hstats.first_poses;
    }

    // The pose guard: every drawn atomic of the holder lies within its model's scaled bound of the entry position. A
    // class whose state places the model off its entry by authored data (a `place` function: ELEC_BIGBLOCK waits 1,000
    // units below its entry, FALL_LARGE, POP FOOTING, SPACEGADGET) fails only when a part sits at the world origin
    // instead (within its bound of (0,0,0)): the undefined pose the guard exists for.
    bool pose_defined(Cpu& c, u32 holder, const setobj::Vec3& at, bool placed_by_state) {
        if (!object_pointer(holder) || !g_pose_guard) return true;
        bool ok = true;
        for_each_part(c, holder, [&](u32, u32 clump) {
            for_each_atomic(c, clump, [&](u32 atomic) {
                if (!ok) return;  // every atomic: the glare layer draws atomics without their render bit too (r12 3)
                const u32 fr = c.mem_read32(atomic + kAtomicFrame);
                const u32 geometry = c.mem_read32(atomic + kAtomicGeometryPtr);
                if (!object_pointer(fr) || !object_pointer(geometry)) return;
                const u32 morph = c.mem_read32(geometry + kGeometryMorphTargetPtr);
                float extent = 0.0f;
                if (object_pointer(morph)) {
                    const setobj::Vec3 centre = read_vec(c, morph + kMorphSphere);
                    extent = std::sqrt(centre.x * centre.x + centre.y * centre.y + centre.z * centre.z) +
                             word_float(c.mem_read32(morph + kMorphRadius));
                }
                float scale = 0.0f;
                for (u32 row = 0; row < 3u; ++row) {
                    const setobj::Vec3 axis = read_vec(c, fr + kFrameLtm + 0x10u * row);
                    scale = std::max(scale, std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z));
                }
                const setobj::Vec3 pos = read_vec(c, fr + kFrameLtm + 0x30u);
                const float d = std::sqrt(setobj::distance_squared(pos, at));
                const float bound = extent * scale + kPoseSlack;
                const float from_origin = std::sqrt(pos.x * pos.x + pos.y * pos.y + pos.z * pos.z);
                if (!(d <= bound) && (!placed_by_state || !(from_origin > bound))) {  // (NaN: undefined too)
                    ok = false;
                    trace("{\"e\":\"pose_off\",\"f\":%u,\"atomic\":%u,\"d\":%.1f,\"allowed\":%.1f,\"pos\":[%.1f,%.1f,%.1f],"
                          "\"entry\":[%.1f,%.1f,%.1f]}",
                          frame(c), atomic, static_cast<double>(d), static_cast<double>(extent * scale + kPoseSlack),
                          static_cast<double>(pos.x), static_cast<double>(pos.y), static_cast<double>(pos.z),
                          static_cast<double>(at.x), static_cast<double>(at.y), static_cast<double>(at.z));
                }
            });
        });
        return ok;
    }

    // A far class / holder class whose model is drawn off its entry: that entity ends / those holders go, and the class
    // gets no far life / holder for the rest of the run (an inactive entity may only ever be drawn at its entry).
    // A model drawn off its entry (the pose guard): that ENTRY's entity ends / holders go, and the entry gets no far life
    // / holder until the next layout load; the other entries of the class keep theirs (an inactive entity may only ever
    // be drawn at its entry).
    void stop_far_class(Cpu& c, u32 index, const char* when) {
        std::fprintf(stderr, "far world: pose undefined for %s (%s, slot %u): this entry gets no far life on this layout\n",
                     class_names_[index].c_str(), when, index);
        ++g_hstats.pose_undefined_far;
        ++pose_undefined_by_class_[class_names_[index]];
        trace("{\"e\":\"pose_undefined\",\"f\":%u,\"slot\":%u,\"cls\":\"%s\",\"when\":\"%s\"}", frame(c), index,
              class_names_[index].c_str(), when);
        end_life(c, index, "pose");
        lives_[index].refused = true;
    }
    void stop_holder_class(Cpu& c, u32 index, const char* when) {
        std::fprintf(stderr, "far world: pose undefined for %s (%s, slot %u): this entry gets no holder on this layout\n",
                     class_names_[index].c_str(), when, index);
        ++g_hstats.pose_undefined_holder;
        ++pose_undefined_by_class_[class_names_[index]];
        trace("{\"e\":\"pose_undefined\",\"f\":%u,\"slot\":%u,\"cls\":\"%s\",\"when\":\"%s\"}", frame(c), index,
              class_names_[index].c_str(), when);
        release_holder(c, index, "pose");
        held_[index].refused = true;
    }

    // One drawn instance per entry: the entry's holders, plus the slot's live object when it holds other holders.
    void check_instances(Cpu& c, u32 index, u32 slot) {
        const Held& h = held_[index];
        const u32 entry = c.mem_read32(slot);
        if (!guest_pointer(entry)) return;
        u32 instances = h.holder != 0u ? 1u : 0u;
        if ((c.mem_read32(entry + kEntryFlags) & setobj::flag::kLive) != 0u) {
            const u32 held = holder_of(c, *holder_cls_[index], c.mem_read32(slot + kSlotObject));
            if (held != 0u && held != h.holder) ++instances;
        }
        ++g_hstats.instance_checks;
        if (instances > 1u) {
            ++g_hstats.instance_violations;
            trace("{\"e\":\"hb_two\",\"f\":%u,\"slot\":%u}", frame(c), index);
        }
    }

    int slot_index(Cpu& c, u32 slot) const {
        if (manager_ == 0u) return -1;
        const u32 base = c.mem_read32(manager_ + kManagerSlots);
        if (slot < base || slot >= base + kSlotCount * kSlotSize || ((slot - base) % kSlotSize) != 0u) return -1;
        return static_cast<int>((slot - base) / kSlotSize);
    }

    static std::string class_name(Cpu& c, u32 factory) {
        std::string name;
        if (!guest_pointer(factory)) return name;
        const u32 text = c.mem_read32(factory);
        if (!guest_pointer(text & ~3u)) return name;
        for (u32 i = 0; i < 40u; ++i) {
            const u8 ch = c.mem_read8(text + i);
            if (ch == 0u || ch < 0x20u || ch >= 0x7Fu || ch == '"' || ch == '\\') break;
            name.push_back(static_cast<char>(ch));
        }
        return name;
    }

    u32 factory_of(Cpu& c, u32 slot) const {
        const u32 table = c.mem_read32(manager_ + kManagerFactories);
        const s32 index = static_cast<s32>(c.mem_read32(slot + kSlotFactoryIndex));
        if (!guest_pointer(table) || index < 0) return 0u;
        return c.mem_read32(table + static_cast<u32>(index) * 4u);
    }

    // The far-class slots of the loaded layout (entries are bound to slots at the load), and the create hooks of their
    // classes (the activation point).
    void build_candidates(Cpu& c) {
        candidates_built_ = true;
        candidates_.clear();
        candidate_.fill(false);
        class_of_.fill(nullptr);
        holder_candidates_.clear();
        holder_candidate_.fill(false);
        holder_cls_.fill(nullptr);
        const u32 base = c.mem_read32(manager_ + kManagerSlots);
        for (u32 index = 0; index < kSlotCount; ++index) {
            const u32 slot = base + index * kSlotSize;
            const u32 entry = c.mem_read32(slot);
            if (!guest_pointer(entry)) continue;
            const u32 factory = factory_of(c, slot);
            const std::string name = class_name(c, factory);
            // Holder adoption: the class's create must be the table's (the scaffold runs it).
            if (const HolderClass* h = holder_class(name);
                h != nullptr && holder_enabled(*h) && c.mem_read32(factory + kFactoryCreate) == h->create) {
                holder_candidates_.push_back(index);
                holder_candidate_[index] = true;
                holder_cls_[index] = h;
                class_names_[index] = name;
                continue;
            }
            if (!far_class(name) || class_life(name) == nullptr) continue;
            if (switch_driven(name) && c.mem_read8(entry + kEntryLink) != 0u) {
                ++g_stats.switch_driven_kept;
                continue;
            }
            // Its create must be the class's (hooked at install: the activation point).
            if (c.mem_read32(factory + kFactoryCreate) != class_life(name)->create) continue;
            candidates_.push_back(index);
            candidate_[index] = true;
            class_names_[index] = name;
            class_of_[index] = class_life(name);
        }
        trace("{\"e\":\"candidates\",\"n\":%zu,\"holders\":%zu}", candidates_.size(), holder_candidates_.size());
    }

    static float far_radius(Cpu& c, u32 entry) {
        return 100.0f * static_cast<float>(c.mem_read8(entry + kEntryRange)) * g_config.props_scale;
    }

    // Whether the entry may have an inactive entity now: the original does not have its object and would not build it
    // in this pass, nothing of the original's rules would keep an object of it away (disabled, held, data error, an
    // event's restriction, the global leave, a switch-aware class's open switch), and an eye is within the far range
    // (`alive`: within the far range plus the leave margin, the hysteresis of an entity that exists). `why_not_` names
    // the reason an existing entity ends.
    bool may_live(Cpu& c, u32 slot, bool alive, const ClassLife* range_of = nullptr) {
        why_not_ = "far_out";
        const u32 entry = c.mem_read32(slot);
        if (!guest_pointer(entry)) return false;
        const u32 flags = c.mem_read32(entry + kEntryFlags);
        namespace f = setobj::flag;
        if ((flags & f::kLive) != 0u) return false;
        if (!entry_may_live(c, flags)) {
            if (range_of == &kHolderRange) why_not_ = "dead";  // (the far entities keep their counters as before)
            return false;
        }
        if (static_cast<s32>(c.mem_read32(slot + kSlotFactoryIndex)) < 0) return false;
        if (NativeSetManager::original_would_spawn(c, manager_, slot, eye_ptrs_.data(), eye_count_)) return false;
        const int index = slot_index(c, slot);
        const ClassLife* cls = range_of != nullptr ? range_of : index >= 0 ? class_of_[static_cast<u32>(index)] : nullptr;
        if (cls != nullptr && cls->switch_link && !switch_closed(c, entry)) {
            why_not_ = "switch";
            return false;
        }
        return within_far_range(c, entry, alive, cls);
    }

    // R2 (ELEC_BARRIER): its constructor ends the object at once when switch[link] == 1, and its update opens it when
    // the switch becomes 1; an entity exists only while the switch is not 1. Read only (the getter 0x800CBA84 makes the
    // table's holder on its first call: before that no entity is begun, so a far construction never makes it).
    static bool switch_closed(Cpu& c, u32 entry) {
        const u32 holder = c.mem_read32(kSwitchHolderCache);
        if (!guest_pointer(holder)) return false;
        const u32 table = c.mem_read32(holder);
        if (table == 0u) return true;  // 0x80169430 reads 0 then
        if (!guest_pointer(table)) return false;
        return c.mem_read32(table + 8u * c.mem_read8(entry + kEntryLink)) != 1u;
    }

    // Enabled, not held, not asked to leave, no data error, not restricted by an event or the global leave (non-ds1).
    bool entry_may_live(Cpu& c, u32 flags) const {
        namespace f = setobj::flag;
        if ((flags & f::kEnabled) == 0u || (flags & f::kHeld) != 0u || (flags & f::kLeaveRequest) != 0u) return false;
        if ((flags & 0x20000000u) != 0u) return false;  // data error
        const bool ds1 = (flags & f::kLayerDs1) != 0u;
        if (!ds1 && (c.mem_read32(manager_ + kManagerMode) & 1u) != 0u) return false;
        if (!ds1 && (c.mem_read32(c.gpr[13] + kSdaGlobalLeave) & 1u) != 0u) return false;
        return true;
    }

    bool within_far_range(Cpu& c, u32 entry, bool alive, const ClassLife* cls) {
        const setobj::Vec3 position = read_vec(c, entry);
        // R3: a Land class follows the land's visibility - within the host horizon of the published view (the stage's
        // farthest corner from the eye: every point of the stage) and its land shown from the current eye region.
        ::far_world::HostView view;
        if (cls != nullptr && cls->range == FarRange::Land && ::far_world::view(0, &view) && view.valid) {
            const float dx = position.x - view.eye.x, dy = position.y - view.eye.y, dz = position.z - view.eye.z;
            const float horizon = alive ? view.horizon * (1.0f + g_config.leave_margin) + 50.0f : view.horizon;
            if (dx * dx + dy * dy + dz * dz > horizon * horizon) return false;
            const float p[3] = {position.x, position.y, position.z};
            if (far_world_hook::point_land_shown != nullptr && !far_world_hook::point_land_shown(p)) {
                why_not_ = "region";
                return false;
            }
            return true;
        }
        const float radius = far_radius(c, entry);
        const float limit = alive ? radius * (1.0f + g_config.leave_margin) + 50.0f : radius;
        for (u32 k = 0; k < eye_count_; ++k)
            if (setobj::distance_squared(position, eyes_[k]) <= limit * limit) return true;
        return false;
    }

    // ---- running guest code as a far run ------------------------------------------------------------------------
    // `target` with `args`, on the arena's private stack, with far_life_hook::active set; every register, the random
    // generator and the task counter as they were before. False when the run is stopped.
    bool run_far(Cpu& c, u32 target, u32 link, std::initializer_list<u32> args, u32& result, const char* what,
                 const std::string& cls) {
        CpuState saved;
        saved.save(c);
        std::array<u8, kRandomGeneratorBytes> random;
        c.guest_memory().read_block(kRandomGenerator, random.data(), random.size());
        const u32 tasks = c.mem_read32(kTaskCount);
        if (audit_.on()) audit_.before(c);
        const u32 top = arena().stack_top();
        c.mem_write32(top, 0u);
        c.gpr[1] = top;
        c.set_msr(saved.msr & ~0x8000u);  // MSR[EE] off: no interrupt is taken inside a far run
        far_life_hook::active = true;
        bool ran = guest_call(c, target, link, args, result);
        if (ran) ran = sync_far_frames(c);
        far_life_hook::active = false;
        std::array<u8, kRandomGeneratorBytes> after;
        c.guest_memory().read_block(kRandomGenerator, after.data(), after.size());
        if (after != random) {
            c.guest_memory().write_block(kRandomGenerator, random.data(), random.size());
            ++g_stats.random_restored;
        }
        if (c.mem_read32(kTaskCount) != tasks + adb_kept_) {
            c.mem_write32(kTaskCount, tasks + adb_kept_);  // (a kept ADB task stays counted: it lives on in the tree)
            ++g_stats.task_count_restored;
        }
        adb_kept_ = 0u;
        if (audit_.on()) audit_.after(c, what, cls);
        saved.restore(c);
        return ran;
    }

    // A guest call made for the original game (activation, deactivation): its own stack, registers put back.
    bool call_game(Cpu& c, u32 target, u32 link, std::initializer_list<u32> args, u32* result = nullptr) {
        CpuState saved;
        saved.save(c);
        u32 r = 0;
        const bool ran = guest_call(c, target, link, args, r);
        saved.restore(c);
        if (result != nullptr) *result = r;
        return ran;
    }

    // RenderWare's dirty-frame list (the engine instance [r13+0x615C] + 0xBC: {next, prev}, a frame's link at +8): a
    // far construction places its model (RwFrameTransform), which puts the model's root frame on the list. The frames
    // are synced here, inside the far run, by the game's own per-hierarchy sync 0x8048C258, and taken off the list, so
    // that the game's per-frame sync never ties an inactive entity's atomics to the world from outside a far run.
    bool sync_far_frames(Cpu& c) {
        const u32 instance = c.mem_read32(kRwEngineInstance);
        if (!guest_pointer(instance)) return true;
        const u32 head = instance + kRwDirtyFrames;
        u32 link = c.mem_read32(head);
        for (u32 steps = 0; link != head && (guest_pointer(link) || far_life_hook::in_arena(link)) && steps < 100000u; ++steps) {
            const u32 next = c.mem_read32(link);
            const u32 frame = link - kRwFrameDirtyLink;
            if (far_life_hook::in_arena(frame)) {
                u32 ignored = 0;
                if (!guest_call(c, kRwFrameSyncHierarchy, kRwSyncDirtyLink, {frame}, ignored)) return false;
                const u32 prev = c.mem_read32(link + 4u);
                c.mem_write32(prev, next);
                c.mem_write32(next + 4u, prev);
                c.mem_write32(link, link);
                c.mem_write32(link + 4u, link);
                ++g_stats.far_frames_synced;
            }
            link = next;
        }
        return true;
    }

    // A collider registration's arguments, the shared_ptr copied into the arena (the registration keeps a weak entry
    // made from it; the holder keeps the collider alive for the entity's whole lifetime).
    Event collider_event(Cpu& c) {
        Event e;
        e.kind = Event::Collider;
        e.a = c.gpr[3];
        e.b = arena().alloc(8u);
        e.c = c.mem_read32(c.gpr[4]);
        if (e.b != 0u) {
            c.mem_write32(e.b, e.c);
            c.mem_write32(e.b + 4u, c.mem_read32(c.gpr[4] + 4u));
        }
        return e;
    }
    static void free_events(std::vector<Event>& events) {
        for (const Event& e : events)
            if (e.kind == Event::Collider && e.b != 0u) arena().free(e.b);
        events.clear();
    }

    // The object as its constructor left it: its own bytes, its holder's timers and fade, DASHPANEL / JUMP_BOARD's
    // cool-down timers, and whether it has a child task (SAVEPOINT's).
    void note_fresh(Cpu& c, Life& l) {
        const u32 o = l.object;
        l.fresh.resize(l.cls->size - kObjectFresh);
        c.guest_memory().read_block(o + kObjectFresh, l.fresh.data(), l.fresh.size());
        const u32 holder = c.mem_read32(o + l.cls->holder);
        for (u32 k = 0; k < 5u; ++k) l.holder_fresh[k] = object_pointer(holder) ? c.mem_read32(holder + kHolderTimers + 4u * k) : 0u;
        if (l.cls->timers) {
            const u32 block = timers_block(c, o);
            if (block != 0u) c.guest_memory().read_block(block, l.timers_fresh.data(), l.timers_fresh.size());
        }
        l.child_task = c.mem_read32(o + kTaskFirstChild) != 0u;
    }
    static u32 timers_block(Cpu& c, u32 object) {
        const u32 component = c.mem_read32(object + 0x40u);
        if (!object_pointer(component)) return 0u;
        const u32 block = c.mem_read32(component);
        return object_pointer(block) ? block : 0u;
    }

    void begin_life(Cpu& c, u32 index, u32 slot) {
        Life& l = lives_[index];
        if (far_stopped_.count(class_names_[index]) != 0u) return;  // the pose guard stopped the class for the run
        const u32 factory = factory_of(c, slot);
        if (!guest_pointer(factory)) return;
        const u32 create = c.mem_read32(factory + kFactoryCreate);
        const u32 entry = c.mem_read32(slot);
        const u32 flags = c.mem_read32(entry + kEntryFlags);
        far_life_hook::constructing_slot = slot;
        far_life_hook::constructed_object = 0u;
        far_life_hook::constructed_parent = 0u;
        orphans_.clear();
        construction_.clear();
        u32 ignored = 0;
        const bool ran =
            run_far(c, create, kTrySpawnCreateLink, {slot, factory, eye_ptrs_[0], flags}, ignored, "ctor", class_names_[index]);
        const u32 object = far_life_hook::constructed_object;
        far_life_hook::constructing_slot = 0u;
        far_life_hook::constructed_object = 0u;
        if (!ran) {
            free_events(construction_);
            return;
        }
        l = Life{};
        l.object = object;
        l.cls = class_life(class_names_[index]);
        l.parent = far_life_hook::constructed_parent;
        l.events.swap(construction_);
        l.orphans = orphans_;
        l.spawn_frame = frame(c);
        if (object == 0u || (c.mem_read16(object + kTaskFlags) & 1u) != 0u) {
            // No object, or it asked for its own removal (a missing model: data error): the original does the same at
            // its spawn. No entity for this entry on this layout.
            if (object != 0u) end_life(c, index, "refused");
            l = Life{};
            l.refused = true;
            ++g_stats.refused;
            trace("{\"e\":\"refused\",\"f\":%u,\"slot\":%u,\"cls\":\"%s\"}", frame(c), index, class_names_[index].c_str());
            return;
        }
        note_fresh(c, l);
        g_stats.emitter_markers_hidden += hide_emitter_markers(c, c.mem_read32(object + l.cls->holder));
        first_pose(c, c.mem_read32(object + l.cls->holder), class_names_[index]);
        if (!pose_defined(c, c.mem_read32(object + l.cls->holder), read_vec(c, entry), l.cls->place[0] != 0u)) {
            stop_far_class(c, index, "construction");
            return;
        }
        ++g_stats.far_spawns;
        if (in_release_) ++g_stats.rebuilt_at_release;
        trace("{\"e\":\"far\",\"f\":%u,\"slot\":%u,\"cls\":\"%s\",\"obj\":%u}", l.spawn_frame, index,
              class_names_[index].c_str(), object);
    }

    // The original construction recorded for the slot admitted last ends (the next admission, or the pass's end).
    void finish_recording() {
        if (recording_index_ >= 0) pending_adopt_.push_back({static_cast<u32>(recording_index_), std::move(recording_)});
        recording_.clear();
        recording_index_ = -1;
        far_life_hook::recording = false;
    }

    // After the pass: an original object built in it for an entry without an entity becomes the entry's entity
    // (active), with what its construction registered and wrote.
    void adopt_pending(Cpu& c) {
        const u32 base = c.mem_read32(manager_ + kManagerSlots);
        for (auto& [index, events] : pending_adopt_) {
            Life& l = lives_[index];
            const u32 object = c.mem_read32(base + index * kSlotSize + kSlotObject);
            if (l.object != 0u || !guest_pointer(object) || c.mem_read32(object + kObjectSlot) != base + index * kSlotSize) {
                free_events(events);
                continue;
            }
            l = Life{};
            l.object = object;
            l.active = true;
            l.cls = class_life(class_names_[index]);
            l.events = std::move(events);
            l.spawn_frame = frame(c);
            note_fresh(c, l);
            ++g_stats.adopted;
            trace("{\"e\":\"adopt\",\"f\":%u,\"slot\":%u,\"cls\":\"%s\"}", frame(c), index, class_names_[index].c_str());
        }
        pending_adopt_.clear();
    }

    // ---- activation (orig_seen) and deactivation (the original range leave) ----------------------------------------
    // What the original construction makes at orig_seen and the far construction held: the task linked under its
    // parent as Task::Task links it (the last child), the slot bound as Gadget::Gadget binds it, the colliders
    // registered and the layout-state writes made in the constructor's order.
    void activate(Cpu& c, u32 index, u32 slot) {
        Life& l = lives_[index];
        const u32 o = l.object;
        if (l.parent != 0u) link_task(c, o, l.parent);
        c.mem_write32(kTaskCount, c.mem_read32(kTaskCount) + 1u);
        // Tasks the constructor made under a live parent (ELEC_BOMB's mission marker under the HUD's task): linked now,
        // after the object, in the constructor's order - where Task::Task put them at the original's construction.
        for (const auto& [task, parent] : l.orphans) {
            if (!object_pointer(task) || c.mem_read32(task + kTaskParent) != 0u) continue;
            link_task(c, task, parent);
            c.mem_write32(kTaskCount, c.mem_read32(kTaskCount) + 1u);
            ++g_stats.orphans_linked;
        }
        c.mem_write32(o + kObjectSlot, slot);
        call_game(c, kSlotBind, kTrySpawnCreateLink, {slot, o});
        for (const Event& e : l.events) {
            if (e.kind == Event::Collider) {
                if (e.b == 0u) continue;
                call_game(c, kColliRegister, kTrySpawnCreateLink, {e.a, e.b});
                ++g_stats.colliders_made;
            } else {
                call_game(c, e.a, kTrySpawnCreateLink, {e.b, e.c, e.d, e.e});
                ++g_stats.writes_made;
            }
        }
        l.active = true;
        ++g_stats.activations;
        trace("{\"e\":\"act\",\"f\":%u,\"slot\":%u,\"since\":%u}", frame(c), index, l.spawn_frame);
        if (handover_out_ != nullptr) handover_event(c, index, "act");
    }

    // The scheduler destroys an active far-class object (its gate marked it done). When the original game destroys it
    // because every player left its range, and the entry would have an inactive entity then, it is deactivated instead:
    // its colliders removed, what its update made released (as its destructor releases it), its own bytes put back as
    // its constructor left them, its slot released (as Gadget::~Gadget releases it) and its task taken out of the tree
    // (as Task::~Task unlinks it; the scheduler destroyed its children already). Otherwise it is destroyed for good.
    bool deactivate(Cpu& c, u32 object) {
        if (disabled_ || manager_ == 0u || !object_pointer(object)) return false;
        const u32 slot = c.mem_read32(object + kObjectSlot);
        const int index = slot_index(c, slot);
        if (index < 0) return false;
        Life& l = lives_[index];
        if (l.object != object || !l.active) return false;
        const u32 entry = c.mem_read32(slot);
        const u32 flags = c.mem_read32(entry + kEntryFlags);
        const bool intact = l.cls->state < 0 || c.mem_read32(object + static_cast<u32>(l.cls->state)) <= l.cls->state_max;
        // Why the gate marked it done (0x8015AC7C, 0x800E43F0): asked to leave (entry flag 4, or the global leave of a
        // non-ds1 entry), removed / killed (Slot_Remove clears the enabled bit) - or every player out of its range, the
        // only reason left when the entry may still live.
        if (teardown_ || !intact || !entry_may_live(c, flags) || !within_far_range(c, entry, false, l.cls) ||
            (l.cls->switch_link && !switch_closed(c, entry))) {
            if (!intact) ++g_stats.broken_destroyed;
            ++g_stats.destroyed_active;
            forget(static_cast<u32>(index));  // destroyed for good; slot_released builds the entry afresh if it may
            return false;
        }
        // Colliders (reverse order of registration), then what the update made.
        for (auto it = l.events.rbegin(); it != l.events.rend(); ++it)
            if (it->kind == Event::Collider) {
                call_game(c, kColliUnregister, kSchedulerDtorLink, {it->a, it->c});
                ++g_stats.colliders_removed;
            }
        for (const Release& r : l.cls->release) {
            if (r.function == 0u) continue;
            if (r.with_arg2) call_game(c, r.function, kSchedulerDtorLink, {object + r.offset, r.arg2});
            else call_game(c, r.function, kSchedulerDtorLink, {object + r.offset});
        }
        const u32 holder = c.mem_read32(object + l.cls->holder);
        if (object_pointer(holder)) {
            if ((c.mem_read32(holder + kHolderBits) & kHolderHidden) != 0u && (l.holder_fresh[1] & kHolderHidden) == 0u)
                call_game(c, kHolderShowAll, kSchedulerDtorLink, {holder});
            for (u32 k = 0; k < 5u; ++k) c.mem_write32(holder + kHolderTimers + 4u * k, l.holder_fresh[k]);
        }
        c.guest_memory().write_block(object + kObjectFresh, l.fresh.data(), l.fresh.size());
        if (l.cls->timers) {
            const u32 block = timers_block(c, object);
            if (block != 0u) c.guest_memory().write_block(block, l.timers_fresh.data(), l.timers_fresh.size());
        }
        call_game(c, kSlotRelease, kSchedulerDtorLink, {slot});
        c.mem_write32(object + kObjectSlot, slot);  // an inactive entity still reads its entry through +0x28
        // Out of the task tree (Task::~Task's unlink), the parent kept for the next activation.
        const u32 parent = unlink_task(c, object);
        if (parent != 0u) l.parent = parent;
        c.mem_write32(kTaskCount, c.mem_read32(kTaskCount) - 1u);
        // The constructor's tasks under live parents: out again (the original's destructor destroys them with the
        // object's members), their parents kept in the record.
        for (auto& [task, task_parent] : l.orphans) {
            if (!object_pointer(task)) continue;
            const u32 p = unlink_task(c, task);
            if (p == 0u) continue;
            task_parent = p;
            c.mem_write32(kTaskCount, c.mem_read32(kTaskCount) - 1u);
            ++g_stats.orphans_unlinked;
        }
        // SAVEPOINT's constructor made a child task (0x801198A4 under the object); the scheduler destroyed it with the
        // object's other children: made again as the constructor makes it.
        if (l.child_task && c.mem_read32(object + kTaskFirstChild) == 0u) {
            if (l.cls->name == "SAVEPOINT") {
                u32 child = 0;
                call_game(c, 0x803A1380u, kSchedulerDtorLink, {0x30u}, &child);
                if (child != 0u) {
                    call_game(c, 0x801198A4u, kSchedulerDtorLink, {child, object, object + 0x50u});
                    ++g_stats.children_rebuilt;
                }
            } else {
                ++g_stats.children_lost;
            }
        }
        // A class whose update moves its model (ELEC_FIREWALL, ELEC_BIGBLOCK): its pose and its colliders' offsets
        // placed again from the state just put back, by the class's own placement functions, as a far run (its frames
        // synced inside it, as a far construction's). The second argument is the object's slot (+0x28): placements that
        // re-read the entry take (object, slot) (UNBRK_CONTAINER 0x800FC2C8); the (object) ones ignore r4.
        for (const u32 place : l.cls->place) {
            if (place == 0u) continue;
            u32 ignored = 0;
            (void)run_far(c, place, kSchedulerDtorLink, {object, c.mem_read32(object + kObjectSlot)}, ignored, "place",
                          class_names_[index]);
            ++g_stats.replaced_poses;
        }
        l.active = false;
        l.pose_bad = !pose_defined(c, c.mem_read32(object + l.cls->holder), read_vec(c, entry), l.cls->place[0] != 0u);
        ++g_stats.deactivations;
        trace("{\"e\":\"deact\",\"f\":%u,\"slot\":%d}", frame(c), index);
        if (handover_out_ != nullptr) handover_event(c, static_cast<u32>(index), "deact");
        c.gpr[3] = object;
        return true;
    }

    // The fade-out alpha of an active entity that will be deactivated (it stays where it is): not applied.
    bool keeps_visible(Cpu& c, u32 holder) {
        if (manager_ == 0u || !object_pointer(holder) || (c.mem_read32(holder + kHolderBits) & kHolderFadeOut) == 0u)
            return false;
        const u32 base = c.mem_read32(manager_ + kManagerSlots);
        for (const u32 index : candidates_) {
            const Life& l = lives_[index];
            if (!l.active || l.cls == nullptr || c.mem_read32(l.object + l.cls->holder) != holder) continue;
            const u32 slot = base + index * kSlotSize;
            const u32 entry = c.mem_read32(slot);
            if (!entry_may_live(c, c.mem_read32(entry + kEntryFlags)) || !within_far_range(c, entry, false, l.cls)) return false;
            ++g_stats.fades_kept_visible;
            return true;
        }
        return false;
    }

    // Destroys a task and its subtree as the scheduler does (children first, each with its deleting destructor).
    void destroy_task(Cpu& c, u32 task, int depth, const std::string& cls) {
        if (depth > 16 || !object_pointer(task)) return;
        for (int guard = 0; guard < 256; ++guard) {
            const u32 child = c.mem_read32(task + kTaskFirstChild);
            if (child == 0u) break;
            destroy_task(c, child, depth + 1, cls);
            if (c.mem_read32(task + kTaskFirstChild) == child) break;  // the child did not unlink itself
        }
        const u32 dtor = c.mem_read32(c.mem_read32(task + kTaskVtable) + kVtableDtor);
        u32 ignored = 0;
        (void)run_far(c, dtor, kSchedulerDtorLink, {task, 1u}, ignored, "dtor", cls);
    }

    // An inactive entity ends (the far range, a layout reset, a refused construction).
    void end_life(Cpu& c, u32 index, const char* why) {
        Life& l = lives_[index];
        if (l.object == 0u || l.active) return;
        const u32 object = l.object;
        l.object = 0u;
        destroy_task(c, object, 0, class_names_[index]);
        for (const auto& orphan : l.orphans)
            // (an orphan its owner's destructor destroyed already - a member's task - is gone: its block was freed)
            if (arena().live(orphan.first) && c.mem_read32(orphan.first + kTaskParent) == 0u)
                destroy_task(c, orphan.first, 0, class_names_[index]);
        free_events(l.events);
        const bool refused = l.refused;
        l = Life{};
        l.refused = refused;
        if (std::strcmp(why, "far_out") == 0) ++g_stats.far_leaves;
        else if (std::strcmp(why, "switch") == 0) ++g_stats.switch_ends;
        else if (std::strcmp(why, "region") == 0) ++g_stats.region_ends;
        else if (std::strcmp(why, "refused") != 0) ++g_stats.reset_ends;
        trace("{\"e\":\"end\",\"f\":%u,\"slot\":%u,\"why\":\"%s\"}", frame(c), index, why);
    }

    // An active entity is the game's to destroy (for good): its record goes.
    void forget(u32 index) {
        free_events(lives_[index].events);
        lives_[index] = Life{};
    }

    static bool object_pointer(u32 p) { return guest_pointer(p) || (far_life_hook::in_arena(p) && (p & 3u) == 0u); }

    // Task::Task's link: `task` becomes `parent`'s last child (+8 previous sibling, the first child's is the last;
    // +0xC next; +0x10 parent; +0x14 first child).
    static void link_task(Cpu& c, u32 task, u32 parent) {
        const u32 first = c.mem_read32(parent + kTaskFirstChild);
        if (first == 0u) {
            c.mem_write32(task + kTaskPrev, task);
            c.mem_write32(parent + kTaskFirstChild, task);
        } else {
            const u32 last = c.mem_read32(first + kTaskPrev);
            c.mem_write32(task + kTaskPrev, last);
            c.mem_write32(last + kTaskNext, task);
            c.mem_write32(first + kTaskPrev, task);
        }
        c.mem_write32(task + kTaskNext, 0u);
        c.mem_write32(task + kTaskParent, parent);
    }

    // Task::~Task's unlink; returns the parent it had (0: none, nothing done).
    static u32 unlink_task(Cpu& c, u32 task) {
        const u32 parent = c.mem_read32(task + kTaskParent);
        if (parent != 0u) {
            const u32 prev = c.mem_read32(task + kTaskPrev), next = c.mem_read32(task + kTaskNext);
            if (prev == task) {
                c.mem_write32(parent + kTaskFirstChild, 0u);
            } else if (c.mem_read32(parent + kTaskFirstChild) == task) {
                c.mem_write32(parent + kTaskFirstChild, next);
                c.mem_write32(prev + kTaskNext, 0u);
                if (next != 0u) c.mem_write32(next + kTaskPrev, prev);
            } else {
                c.mem_write32(prev + kTaskNext, next);
                if (next == 0u) c.mem_write32(c.mem_read32(parent + kTaskFirstChild) + kTaskPrev, prev);
                else c.mem_write32(next + kTaskPrev, prev);
            }
        }
        c.mem_write32(task + kTaskParent, 0u);
        c.mem_write32(task + kTaskPrev, task);
        c.mem_write32(task + kTaskNext, 0u);
        return parent;
    }

    // Every part of a holder's list (node: next +4, clump +8), in list order: f(part, clump).
    template <class F>
    static void for_each_part(Cpu& c, u32 holder, F&& f) {
        const u32 sentinel = holder + kHolderParts + 4u;
        u32 node = c.mem_read32(sentinel + kPartNext);
        for (u32 part = 0; node != sentinel && object_pointer(node) && part < 64u; ++part) {
            const u32 clump = c.mem_read32(node + kPartClump);
            if (object_pointer(clump)) f(part, clump);
            node = c.mem_read32(node + kPartNext);
        }
    }

    // Every atomic of a clump (its list at +8, an atomic's link at +0x40).
    template <class F>
    static void for_each_atomic(Cpu& c, u32 clump, F&& f) {
        const u32 head = clump + kClumpAtomics;
        u32 link = c.mem_read32(head);
        for (u32 k = 0; link != head && object_pointer(link) && k < 64u; ++k) {
            f(link - kAtomicInClump);
            link = c.mem_read32(link);
        }
    }

    // Particle-emitter marker atomics (ACTIVATION.md 10.7): a model's FIRST UPDATE runs 0x8015FE5C(holder, 0x8016A0E4)
    // -> 0x801673C0 -> RpClumpForAllAtomics with 0x80167D28, which, for every atomic whose geometry carries the int user
    // data ATTR_PTCL_PTCLCATEGORY, ATTR_PTCL_PTCLID and ATTR_PTCL_PTCLFLAG (none -1) with flag bit 2 clear, attaches a
    // particle emitter and sets the atomic's render bit (flags byte +2, bit 0x04) to the static byte 0x805F2B28 (hidden).
    // The original object is built and updated at orig_seen, so the marker geometry is never seen; an inactive far
    // object never updates, so it drew the marker until its activation (ART GADGET, Fruit: "parts lost" in the
    // hand-over traces). The same render bit is applied here after a far construction - no emitter is attached (that
    // stays the first update's, at the activation, as the original). Read-only RW user-data layout as 0x80453BE0 /
    // 0x80453C28 / 0x80453CD0 / 0x80453CC8 / 0x80453CD8: plugin offset word 0x805F2500, {count, arrays}, 0x10-byte
    // arrays {name, format, elements, data}.
    u32 hide_emitter_markers(Cpu& c, u32 holder) {
        if (!object_pointer(holder)) return 0u;
        static constexpr u32 kUserDataOffset = 0x805F2500u, kNameCategory = 0x805F5BE0u, kNameId = 0x805F5BE4u,
                             kNameFlag = 0x805F5BE8u, kHiddenBit = 0x805F2B28u;
        const u32 offset = c.mem_read32(kUserDataOffset);
        const std::string category = guest_string(c, c.mem_read32(kNameCategory)), id = guest_string(c, c.mem_read32(kNameId)),
                          flag_name = guest_string(c, c.mem_read32(kNameFlag));
        if (category.empty() || id.empty() || flag_name.empty() || offset > 0x1000u) return 0u;
        u32 hidden = 0;
        for_each_part(c, holder, [&](u32, u32 clump) {
            for_each_atomic(c, clump, [&](u32 atomic) {
                const u32 geometry = c.mem_read32(atomic + 0x18u);
                if (!guest_pointer(geometry)) return;
                const s32 raw = static_cast<s32>(c.mem_read32(geometry + offset));
                const u32 arrays = c.mem_read32(geometry + offset + 4u);
                if (raw <= 0 || raw > 64 || !guest_pointer(arrays)) return;
                s32 n = 0;  // 0x80453BE0: the arrays that hold data
                for (s32 k = 0; k < raw; ++k) n += c.mem_read32(arrays + 0x10u * static_cast<u32>(k) + 0xCu) != 0u ? 1 : 0;
                s32 cat = -1, pid = -1;
                u32 pflag = 0xFFFFFFFFu;
                for (s32 k = 0; k < n; ++k) {
                    const u32 a = arrays + 0x10u * static_cast<u32>(k);
                    if (c.mem_read32(a + 4u) != 1u) continue;  // rpINTUSERDATA
                    const std::string name = guest_string(c, c.mem_read32(a));
                    const u32 data = c.mem_read32(a + 0xCu);
                    if (!guest_pointer(data)) continue;
                    if (name == category) cat = static_cast<s32>(c.mem_read32(data));
                    else if (name == id) pid = static_cast<s32>(c.mem_read32(data));
                    else if (name == flag_name) pflag = c.mem_read32(data);
                }
                if (cat == -1 || pid == -1 || pflag == 0xFFFFFFFFu || (pflag & 2u) != 0u) return;
                const u8 bits = c.mem_read8(atomic + 2u);
                c.mem_write8(atomic + 2u, static_cast<u8>((bits & 0xFBu) | c.mem_read8(kHiddenBit)));
                ++hidden;
            });
        });
        return hidden;
    }
    static std::string guest_string(Cpu& c, u32 text) {
        std::string s;
        if (!guest_pointer(text)) return s;
        for (u32 i = 0; i < 64u; ++i) {
            const u8 ch = c.mem_read8(text + i);
            if (ch == 0u) break;
            s.push_back(static_cast<char>(ch));
        }
        return s;
    }

    // Every hook installed at install() is still this module's (a later installer could have replaced one).
    void check_hooks(Cpu& c) {
        hooks_checked_ = true;
        for (const u32 address : hooks_) {
            const std::string* name = c.hle_name(address);
            if (name != nullptr && name->rfind("far world:", 0) == 0) continue;
            std::fprintf(stderr, "far world: the hook at 0x%08X was replaced (%s); far entities are off\n", address,
                         name != nullptr ? name->c_str() : "none");
            disabled_ = true;
        }
    }

    void reset(Cpu& c, u32 stage) {
        // Every entity should have ended at the previous stage's teardown (Scene reset, unload).
        for (u32 index = 0; index < kSlotCount; ++index) {
            if (lives_[index].object == 0u) continue;
            ++g_stats.left_at_load;
            free_events(lives_[index].events);
        }
        for (Life& l : lives_) l = Life{};
        // Holders: every one should have been released at the previous stage's teardown.
        for (Held& h : held_) {
            if (h.holder != 0u) ++g_hstats.left_at_load;
            h = Held{};
        }
        holder_index_.clear();
        holder_candidates_.clear();
        holder_candidate_.fill(false);
        holder_cls_.fill(nullptr);
        adopt_open_ = false;
        adopt_next_ = 0u;
        candidates_built_ = false;
        candidates_.clear();
        candidate_.fill(false);
        class_of_.fill(nullptr);
        manager_ = 0u;
        eye_count_ = 0u;
        teardown_ = false;
        activating_slot_ = 0u;
        recording_index_ = -1;
        recording_.clear();
        for (auto& p : pending_adopt_) free_events(p.second);
        pending_adopt_.clear();
        far_life_hook::recording = false;
        trace_atoms_.clear();
        for (TraceSlot& s : trace_slots_) s = TraceSlot{};
        if (arena().stats().live_blocks == 0u) arena().open(c.guest_memory());
        trace("{\"e\":\"stage\",\"stage\":%u}", stage);
    }

    // ---- the hand-over trace ----------------------------------------------------------------------------------------
    struct TraceDraw {
        u32 part = 0;
        float alpha = 1.0f, world[12] = {}, uv[2] = {};
    };
    struct TraceSlot {
        std::vector<TraceDraw> now, last;
        u32 now_frame = 0;
        u64 now_render = 0;
        bool active = false;  // the entity was active when the frame began
        int watch = 0;        // frames still to write
        std::array<std::string, 3> before;  // the last lines before an event (ring)
        u32 before_count = 0;
    };
    struct TraceAtom {
        u32 index = 0, part = 0;
    };

    void handover_event(Cpu& c, u32 index, const char* dir) {
        TraceSlot& s = trace_slots_[index];
        for (u32 k = s.before_count > 3u ? s.before_count - 3u : 0u; k < s.before_count; ++k)
            std::fprintf(handover_out_, "%s\n", s.before[k % 3u].c_str());
        s.before_count = 0;
        std::fprintf(handover_out_, "{\"e\":\"ho\",\"f\":%u,\"slot\":%u,\"cls\":\"%s\",\"dir\":\"%s\"}\n", frame(c), index,
                     class_names_[index].c_str(), dir);
        s.watch = 30;
    }

    // The previous frame's lines, then this frame's map of the entities' atomics.
    void trace_frame(Cpu& c) {
        std::vector<u32> traced = candidates_;
        traced.insert(traced.end(), holder_candidates_.begin(), holder_candidates_.end());
        for (const u32 index : traced) {
            TraceSlot& s = trace_slots_[index];
            if (s.now.empty() && s.watch == 0) continue;
            float alpha_min = 1.0f, dpos = -1.0f, drot = -1.0f, duv = -1.0f;
            for (const TraceDraw& t : s.now) {
                alpha_min = std::min(alpha_min, t.alpha);
                for (const TraceDraw& p : s.last) {
                    if (p.part != t.part) continue;
                    float dp = 0.0f, dr = 0.0f;
                    for (int r = 0; r < 3; ++r) {
                        dp = std::max(dp, std::fabs(t.world[r * 4 + 3] - p.world[r * 4 + 3]));
                        for (int k = 0; k < 3; ++k) dr = std::max(dr, std::fabs(t.world[r * 4 + k] - p.world[r * 4 + k]));
                    }
                    dpos = std::max(dpos, dp);
                    drot = std::max(drot, dr);
                    duv = std::max(duv, std::max(std::fabs(t.uv[0] - p.uv[0]), std::fabs(t.uv[1] - p.uv[1])));
                    break;
                }
            }
            char line[320];
            std::snprintf(line, sizeof line,
                          "{\"e\":\"hf\",\"f\":%u,\"r\":%llu,\"slot\":%u,\"drawn\":%zu,\"act\":%d,\"amin\":%.3f,"
                          "\"dpos\":%.4f,\"drot\":%.5f,\"duv\":%.5f}",
                          s.now.empty() ? frame(c) : s.now_frame, static_cast<unsigned long long>(s.now_render), index,
                          s.now.size(), s.active ? 1 : 0, static_cast<double>(alpha_min), static_cast<double>(dpos),
                          static_cast<double>(drot), static_cast<double>(duv));
            if (s.watch > 0) {
                std::fprintf(handover_out_, "%s\n", line);
                --s.watch;
            } else {
                s.before[s.before_count++ % 3u] = line;
            }
            if (!s.now.empty()) s.last.swap(s.now);
            s.now.clear();
        }
        trace_atoms_.clear();
        if (manager_ == 0u || !candidates_built_) return;
        for (const u32 index : candidates_) {
            const Life& l = lives_[index];
            trace_slots_[index].active = l.active;
            if (l.object == 0u) continue;
            const u32 holder = l.cls != nullptr ? c.mem_read32(l.object + l.cls->holder) : 0u;
            if (!object_pointer(holder)) continue;
            u32 n = 0;
            for_each_part(c, holder, [&](u32, u32 clump) {
                for_each_atomic(c, clump, [&](u32 atomic) { trace_atoms_[atomic] = TraceAtom{index, n++}; });
            });
        }
        // Holder entries: the entry's holder; while no entry holder exists, a live original's own holder (so a frame
        // with two holders drawn for one entry shows as more parts than before).
        const u32 base = c.mem_read32(manager_ + kManagerSlots);
        for (const u32 index : holder_candidates_) {
            const Held& h = held_[index];
            trace_slots_[index].active = h.owned;
            u32 n = 0;
            const auto map = [&](u32 holder) {
                for_each_part(c, holder, [&](u32, u32 clump) {
                    for_each_atomic(c, clump, [&](u32 atomic) { trace_atoms_[atomic] = TraceAtom{index, n++}; });
                });
            };
            for (const HolderRef& r : h.refs) map(r.holder);
            const u32 slot = base + index * kSlotSize;
            const u32 entry = c.mem_read32(slot);
            if (guest_pointer(entry) && (c.mem_read32(entry + kEntryFlags) & setobj::flag::kLive) != 0u)
                for (u32 k = 0; k < holder_count(*holder_cls_[index]); ++k) {
                    const u32 own = holder_of(c, *holder_cls_[index], c.mem_read32(slot + kSlotObject), nullptr, k);
                    if (own != 0u && holder_index_.find(own) == holder_index_.end()) map(own);
                }
        }
    }

    Cpu* cpu_ = nullptr;
    u32 manager_ = 0;
    std::array<Life, kSlotCount> lives_{};
    std::array<bool, kSlotCount> candidate_{};
    std::array<std::string, kSlotCount> class_names_{};
    std::array<const ClassLife*, kSlotCount> class_of_{};
    const char* why_not_ = "far_out";  // why may_live said no (an existing entity's end)
    std::vector<u32> candidates_;
    bool candidates_built_ = false;
    std::array<u32, 2> eye_ptrs_{};
    std::array<setobj::Vec3, 2> eyes_{};
    u32 eye_count_ = 0;
    bool teardown_ = false;
    bool in_release_ = false;
    bool disabled_ = false;        // a hook clash: no entity is ever begun
    bool hooks_checked_ = false;
    std::vector<u32> hooks_;
    std::vector<std::pair<u32, u32>> orphans_;
    std::vector<Event> construction_;  // the far construction running now: what it held
    u32 activating_slot_ = 0, activating_index_ = 0;  // TrySpawn's create is about to run for this slot
    int recording_index_ = -1;     // the original construction being recorded
    std::vector<Event> recording_;
    std::vector<std::pair<u32, std::vector<Event>>> pending_adopt_;
    // Holder adoption (HOLDER_ADOPTION.md).
    std::array<Held, kSlotCount> held_{};
    std::array<bool, kSlotCount> holder_candidate_{};
    std::array<const HolderClass*, kSlotCount> holder_cls_{};
    std::vector<u32> holder_candidates_;
    std::unordered_map<u32, u32> holder_index_;  // entry holder -> slot index
    std::array<bool, std::size(kHolderClasses)> class_refused_{};
    bool adopt_open_ = false;
    u32 adopt_next_ = 0;             // holders handed in the open adoption window
    u32 adopt_index_ = 0;
    bool scaffold_ = false;          // a holder scaffold's far run
    bool scaffold_shared_ = false;   // ... of a shared-holder class (which builder calls it records)
    u32 scaffold_targets_ = 0, scaffold_emitters_ = 0, scaffold_switch_writes_ = 0;
    std::vector<BuilderCall> builder_calls_;
    std::set<std::string> far_stopped_;
    std::map<std::string, u64> pose_undefined_by_class_;  // pose-guard failures per class (entries refused)  // far classes the pose guard stopped for the run
    struct ScaffoldAux {
        u32 slot = 0, previous = 0, aux = 0;
    };
    std::vector<ScaffoldAux> scaffold_aux_;  // SetAux made inside the running scaffold
    u32 adb_kept_ = 0;               // ADB tasks the running far run made under their live parent (kept)
    bool salvage_pending_ = false;  // a restored arena's content is salvaged at the next pass
    bool releasing_ = false;         // an entry's holder is being released (its destructor runs)
    bool owner_passthrough_ = false; // the hooked owner destructor runs its original body
    Audit audit_;
    FILE* handover_out_ = nullptr;                 // SHADOW_FAR_WORLD_HANDOVER
    std::array<TraceSlot, kSlotCount> trace_slots_{};
    std::unordered_map<u32, TraceAtom> trace_atoms_;
};

void at_exit() {
    g_heap_log.close();
    far_life_hook::handover_drawn = nullptr;
    EntityRange::instance().close_handover_trace();
    if (enabled()) EntityRange::instance().print_summary();
    EntityRange::instance().audit().write();
    if (g_trace != nullptr) {
        std::fclose(g_trace);
        g_trace = nullptr;
    }
}

}  // namespace

Category class_category(std::string_view name) noexcept {
    for (const ClassRow& row : kClasses)
        if (row.name == name) return row.category;
    return Category::Original;
}

bool far_class(std::string_view name) noexcept {
    const Category category = class_category(name);
    return category == Category::World || category == Category::Gadget;
}

bool holder_adoption_class(std::string_view name) noexcept {
    const HolderClass* h = holder_class(name);
    return h != nullptr && h->on;
}

FarRangeRule far_range_rule(std::string_view name) noexcept {
    // Holder adoption (design B): the entry's model is drawn from the land's visibility like a far class's.
    if (holder_adoption_class(name)) return FarRangeRule::Land;
    const ClassLife* life = far_class(name) ? class_life(name) : nullptr;
    if (life == nullptr) return FarRangeRule::None;
    return life->range == FarRange::Land ? FarRangeRule::Land : FarRangeRule::Authored;
}

void set_config(const Config& config) noexcept { g_config = config; }
const Config& config() noexcept { return g_config; }
const Stats& stats() noexcept { return g_stats; }

void install(Cpu& cpu, NativeObjectRange& range, NativeSetManager* set) {
    // Off: nothing installed, the original game (the far_life_hook seams stay empty).
    far_life_hook::active = false;
    far_life_hook::arena_base = far_life_hook::arena_end = 0u;
    far_life_hook::alloc = nullptr;
    far_life_hook::free = nullptr;
    far_life_hook::slot_released = nullptr;
    far_life_hook::layout_reset = nullptr;
    far_life_hook::state_loaded = nullptr;
    far_life_hook::heap_observer = nullptr;
    far_life_hook::handover_frame = nullptr;
    far_life_hook::handover_drawn = nullptr;
    far_life_hook::write_observed = nullptr;
    far_life_hook::recording = false;
    const char* heap_log = std::getenv("SHADOW_HEAP_LOG");
    const bool log = heap_log != nullptr && heap_log[0] != '\0';
    if (const char* f = std::getenv("SHADOW_HEAP_FILL"); f != nullptr && f[0] != '\0')
        g_heap_fill = static_cast<int>(std::strtol(f, nullptr, 0) & 0xFF);
    if (const char* r = std::getenv("SHADOW_HEAP_FILL_RANGE"); r != nullptr) {
        unsigned long long a = 0, b = 0;
        if (std::sscanf(r, "%llu-%llu", &a, &b) == 2) {
            g_fill_from = a;
            g_fill_to = b;
        }
    }
    if (const char* r = std::getenv("SHADOW_HEAP_FILL_BYTES"); r != nullptr) {
        unsigned a = 0, b = 0;
        if (std::sscanf(r, "%u-%u", &a, &b) == 2) {
            g_fill_byte_from = a;
            g_fill_byte_to = b;
        }
    }
    if (!enabled() && !log && g_heap_fill < 0) return;
    // The function-local statics at_exit uses are made first, so they are destroyed after it runs.
    (void)EntityRange::instance();
    (void)arena();
    std::atexit(at_exit);
    if (log || g_heap_fill >= 0) {
        const char* full = std::getenv("SHADOW_HEAP_LOG_FULL");
        if (log) g_heap_log.open(heap_log, full != nullptr && full[0] == '1');
        far_life_hook::heap_observer = [](Cpu& c, char kind, u32 size, u32 pointer) {
            g_heap_log.record(c, kind, size, pointer);
            if (kind == 'O') fill_block(c, pointer, size);
        };
    }
    const std::vector<u32> malloc_hooks = install_malloc_hooks(cpu);
    if (!enabled()) return;
    // Measurement aids (Far World on only): SHADOW_FAR_WORLD_RANGE=<far range in multiples of the authored range,
    // 1..64>; SHADOW_FAR_WORLD_TRACE=<file> (far life events); SHADOW_FAR_WORLD_AUDIT=<file> (every guest word a far
    // life changed outside the far arena).
    if (const char* r = std::getenv("SHADOW_FAR_WORLD_RANGE"); r != nullptr) {
        float props = 0.0f;
        if (std::sscanf(r, "%f", &props) == 1 && props >= 1.0f && props <= 64.0f) g_config.props_scale = props;
    }
    if (const char* t = std::getenv("SHADOW_FAR_WORLD_TRACE"); t != nullptr && t[0] != '\0') {
        g_trace = std::fopen(t, "wb");
        if (g_trace != nullptr) std::setvbuf(g_trace, nullptr, _IOFBF, 1u << 20);
    }
    if (const char* a = std::getenv("SHADOW_FAR_WORLD_AUDIT"); a != nullptr && a[0] != '\0')
        EntityRange::instance().audit().open(a);
    // Holder adoption (docs/far-world/HOLDER_ADOPTION.md): SHADOW_FAR_HOLDER=0 turns it off (nothing of it installed);
    // SHADOW_FAR_HOLDER_CLASSES=<name,name,...> replaces the table's default classes.
    if (const char* h = std::getenv("SHADOW_FAR_HOLDER"); h != nullptr && h[0] == '0') g_holder_on = false;
    if (const char* g = std::getenv("SHADOW_FAR_POSE_GUARD"); g != nullptr && g[0] == '0') g_pose_guard = false;
    if (const char* list = std::getenv("SHADOW_FAR_HOLDER_CLASSES"); list != nullptr) {
        g_holder_overridden = true;
        std::string item;
        for (const char* p = list;; ++p) {
            if (*p == ',' || *p == '\0') {
                if (!item.empty()) g_holder_override.push_back(item);
                item.clear();
                if (*p == '\0') break;
            } else {
                item.push_back(*p);
            }
        }
    }
    // SHADOW_FAR_ARENA_FILL=<byte, 0..255>: fill every arena block when it is handed out (far_world/far_arena.h).
    if (const char* f = std::getenv("SHADOW_FAR_ARENA_FILL"); f != nullptr && f[0] != '\0')
        arena().fill = static_cast<int>(std::strtol(f, nullptr, 0) & 0xFF);
    // SHADOW_FAR_WORLD_HANDOVER=<file>: the hand-over measured per frame (ACTIVATION.md section 7).
    if (const char* h = std::getenv("SHADOW_FAR_WORLD_HANDOVER"); h != nullptr && h[0] != '\0') {
        EntityRange::instance().open_handover_trace(h);
        far_life_hook::handover_frame = [](Cpu& c) { return EntityRange::instance().trace_frame_start(c); };
        far_life_hook::handover_drawn = [](Cpu& c, const far_life_hook::DrawnModel& d) {
            EntityRange::instance().drawn(c, d);
        };
    }
    (void)EntityRange::instance().install(cpu, range, set, malloc_hooks);
}

}  // namespace gekko::far_world
