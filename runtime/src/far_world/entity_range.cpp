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
#include <map>
#include <span>
#include <string>
#include <unordered_map>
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
// The far range of a class (docs/far-world/ACTIVATION.md section 10): Authored = props_scale x the authored range (the
// first eight classes); Land = the land's own visibility (rule R3 of distance-streaming-re r4-03): the entry is within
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
constexpr ClassLife kClassLives[] = {
    {"ART GADGET", 0x800E4360u, 0x800E56ACu, 0x88u, 0x58, 1u, {{0x64u, kEmitterReset}, {0x40u, kParticlesReset}}, false},
    {"ART GADGET ZONE", 0x800E42D0u, 0x800E56ACu, 0x88u, 0x58, 1u, {{0x64u, kEmitterReset}, {0x40u, kParticlesReset}}, false},
    {"ART WORK", 0x800E5E70u, 0x800E6460u, 0x90u, 0x68, 1u, {{0x48u, kParticlesReset}, {0x6Cu, kEmitterReset}}, false},
    {"ART WORK ZONE", 0x800E5DE0u, 0x800E6460u, 0x90u, 0x68, 1u, {{0x48u, kParticlesReset}, {0x6Cu, kEmitterReset}}, false},
    {"STICK", 0x80121E94u, 0x80122DBCu, 0x88u, 0x4C, 1u, {{0x68u, kEmitterReset}, {0x50u, kParticlesReset}}, false},
    {"SAVEPOINT", 0x801177D8u, 0x801187E8u, 0x58u, 0x48, 2u, {{0x40u, kHolderPtrDtor, 0xFFFFFFFFu, true}, {}}, false},
    {"DASHPANEL", 0x800FF3D8u, 0x800FF894u, 0x50u, -1, 0u, {{}, {}}, true},
    {"JUMP_BOARD", 0x8010E8FCu, 0x8010ED38u, 0x58u, -1, 0u, {{}, {}}, true},
    {"ELEC_BARRIER", 0x80263BC0u, 0x80263F88u, 0x50u, 0x48, 0u, {{}, {}}, false, 0x3Cu, FarRange::Land, true, {}},
    {"ELEC_FIREWALL", 0x801F68ECu, 0x801F7268u, 0xB8u, 0x50, 3u, {{}, {}}, false, 0x4Cu, FarRange::Land, false,
     {0x801F6B00u, 0x801F6DD4u, 0u}},
    {"ELEC_BIGBLOCK", 0x80158A10u, 0x8015918Cu, 0x70u, 0x5C, 3u, {{}, {}}, false, 0x54u, FarRange::Land, false,
     {0x80158A94u, 0u, 0u}},
    {"ELEC_BOMB", 0x802642A8u, 0x80264794u, 0x60u, 0x40, 0u, {{}, {}}, false, 0x38u, FarRange::Land, false, {}},
};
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
    {"DOOR", Category::EnemyCoupled},
    {"BASE DOOR", Category::EnemyCoupled},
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
        activating_slot_ = 0u;
        const int index = slot_index(c, slot);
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
        activating_slot_ = 0u;
        if (!hooks_checked_) check_hooks(c);
        if (disabled_ || c.mem_read32(manager + kManagerFactories) == 0u || eye_count_ == 0u) return;
        if (!candidates_built_) build_candidates(c);
        adopt_pending(c);
        const u32 base = c.mem_read32(manager + kManagerSlots);
        for (const u32 index : candidates_) {
            Life& l = lives_[index];
            if (l.active) continue;  // the original game's object now
            const u32 slot = base + index * kSlotSize;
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
        for (u32 index = 0; index < kSlotCount; ++index) {
            if (lives_[index].object == 0u) continue;
            if (lives_[index].active) forget(index);
            else end_life(c, index, why);
        }
    }

    // A layout-state write of a construction (gekko/far_life_hook.h write_observed).
    void write_observed(u32 address, u32 r3, u32 r4, u32 r5, u32 r6, bool held) {
        // Only the writers an activation makes again; a far construction that kills / removes itself is refused.
        const bool replayed = address == 0x800CA298u || address == 0x800CA284u || address == 0x800C9D18u ||
                              address == 0x800CA150u;  // FlagsSet, FlagsClear, SetAux, WriteMisc
        if (held) {
            if (replayed && far_life_hook::constructing_slot != 0u) construction_.push_back(Event{Event::Write, address, r3, r4, r5, r6});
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
        if (clash) disabled_ = true;
        return true;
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
                     "constructor tasks linked at activations %llu, unlinked at deactivations %llu\n",
                     static_cast<unsigned long long>(g_stats.switch_ends),
                     static_cast<unsigned long long>(g_stats.region_ends),
                     static_cast<unsigned long long>(g_stats.replaced_poses),
                     static_cast<unsigned long long>(g_stats.orphans_linked),
                     static_cast<unsigned long long>(g_stats.orphans_unlinked));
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
        u32 parent = 0;           // the task parent its activation links it under
        std::vector<Event> events;            // made at every activation, in this order
        std::vector<u8> fresh;                // the object's own bytes [+0x2C, size) as its constructor left them
        std::array<u32, 5> holder_fresh{};    // holder +0x38..+0x48 (timers, bits, fade) likewise
        std::array<u8, 16> timers_fresh{};    // DASHPANEL / JUMP_BOARD cool-down timers likewise
        bool child_task = false;              // SAVEPOINT: its constructor's child task (0x801198A4)
        std::vector<std::pair<u32, u32>> orphans; // tasks it made under a live parent {task, parent} (made parentless)
    };

    static u32 frame(Cpu& c) { return c.mem_read32(kFrameCounter); }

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
        const u32 base = c.mem_read32(manager_ + kManagerSlots);
        for (u32 index = 0; index < kSlotCount; ++index) {
            const u32 slot = base + index * kSlotSize;
            const u32 entry = c.mem_read32(slot);
            if (!guest_pointer(entry)) continue;
            const u32 factory = factory_of(c, slot);
            const std::string name = class_name(c, factory);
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
        trace("{\"e\":\"candidates\",\"n\":%zu}", candidates_.size());
    }

    static float far_radius(Cpu& c, u32 entry) {
        return 100.0f * static_cast<float>(c.mem_read8(entry + kEntryRange)) * g_config.props_scale;
    }

    // Whether the entry may have an inactive entity now: the original does not have its object and would not build it
    // in this pass, nothing of the original's rules would keep an object of it away (disabled, held, data error, an
    // event's restriction, the global leave, a switch-aware class's open switch), and an eye is within the far range
    // (`alive`: within the far range plus the leave margin, the hysteresis of an entity that exists). `why_not_` names
    // the reason an existing entity ends.
    bool may_live(Cpu& c, u32 slot, bool alive) {
        why_not_ = "far_out";
        const u32 entry = c.mem_read32(slot);
        if (!guest_pointer(entry)) return false;
        const u32 flags = c.mem_read32(entry + kEntryFlags);
        namespace f = setobj::flag;
        if ((flags & f::kLive) != 0u) return false;
        if (!entry_may_live(c, flags)) return false;
        if (static_cast<s32>(c.mem_read32(slot + kSlotFactoryIndex)) < 0) return false;
        if (NativeSetManager::original_would_spawn(c, manager_, slot, eye_ptrs_.data(), eye_count_)) return false;
        const int index = slot_index(c, slot);
        const ClassLife* cls = index >= 0 ? class_of_[static_cast<u32>(index)] : nullptr;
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
        if (c.mem_read32(kTaskCount) != tasks) {
            c.mem_write32(kTaskCount, tasks);
            ++g_stats.task_count_restored;
        }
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
        // synced inside it, as a far construction's).
        for (const u32 place : l.cls->place) {
            if (place == 0u) continue;
            u32 ignored = 0;
            (void)run_far(c, place, kSchedulerDtorLink, {object}, ignored, "place", class_names_[index]);
            ++g_stats.replaced_poses;
        }
        l.active = false;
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
        for (const u32 index : candidates_) {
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

FarRangeRule far_range_rule(std::string_view name) noexcept {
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
