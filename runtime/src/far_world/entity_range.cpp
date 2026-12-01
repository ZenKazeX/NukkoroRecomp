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
#include "far_world/far_world.h"
#include "gekko/cpu.h"
#include "gekko/far_life_hook.h"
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
constexpr u32 kTaskCtor = 0x8004F014u;        // Task::Task(task, parent)
constexpr u32 kMalloc = 0x803A3E14u;          // MSL malloc(size) (operator new 0x803A1380 calls it)
constexpr u32 kFree = 0x803A3DA4u;            // MSL free(p) (operator delete 0x803A1334 calls it)
constexpr u32 kColliRegister = 0x800C4F74u;   // (world, shared_ptr<collider>*): push_front into the group's list
constexpr u32 kColliUnregister = 0x800C4AC4u; // (world, collider): erase it, expired entries and its contacts
// Counted inside a far life (nothing of the far classes is expected to reach them).
// The UV-animation registry (0x8010A840 -> the map at 0x80580B08, keyed by animation, with a use count): the model
// holder registers its model's animations when it instances the model (0x80162EB4 -> 0x801EB970) and releases them
// with the model (0x80162BE8 -> 0x801EB860). A first registration inserts a map node; a far life's must not, or the
// original's own registration later finds the node and allocates none (ACTIVATION.md "Shared registries").
constexpr u32 kRwFrameSyncHierarchy = 0x8048C258u;  // (root frame): sync its LTMs and objects, clear its dirty bits
constexpr u32 kUvAnimRegister = 0x801EB970u;
constexpr u32 kUvAnimRelease = 0x801EB860u;
constexpr u32 kEffectBaseCtor = 0x80426F8Cu;  // every effect's base constructor
constexpr u32 kRandomWrappers[] = {0x8040FAE0u, 0x8040FCD0u, 0x8040FD48u, 0x8040FEE0u};

// ---- return addresses, values only (never fetched): TrySpawn after its factory create; the scheduler walk 0x8004ECAC
// after its destructor call; inside malloc (the heap log's run of its body) --------------------------------------------------------------------------------------
constexpr u32 kTrySpawnCreateLink = 0x800CA950u;  // liveness-roots: value-only
constexpr u32 kSchedulerDtorLink = 0x8004ED5Cu;  // liveness-roots: value-only
constexpr u32 kMallocLink = 0x803A3E18u;  // liveness-roots: value-only
constexpr u32 kRwSyncDirtyLink = 0x8048C3D0u;  // liveness-roots: value-only

// ---- data ---------------------------------------------------------------------------------------------------------
// The game's fixed-block pools of list nodes (16-byte singletons {blocks, free head, capacity, used}, made at boot by
// their getters): std::list nodes of every list whose allocator is a pool come from them, and so do a far life's
// (its holder's model and collider lists). A far life gets pools of its own, built in the far arena by the pool's own
// constructor; around every far-life run each singleton holds the far pool's state (ACTIVATION.md "Pools").
struct PoolRow {
    u32 singleton;
    u32 ctor;      // (pool, capacity): the pool constructor its getter calls
    u32 capacity;  // the far pool's blocks (the game's: 0x200 / 0x80); past them the pool's own fallback, operator new
};
constexpr PoolRow kPools[] = {
    {0x80571D30u, 0x80050AD4u, 0x800u},  // 0x18-byte nodes (getter 0x8005AA44)
    {0x80571D9Cu, 0x80027284u, 0x400u},  // 0x24-byte nodes (getter 0x800264A8)
};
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
constexpr u32 kTaskFlags = 0x04u, kTaskFirstChild = 0x14u, kTaskVtable = 0x18u, kVtableDtor = 0x08u;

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

// MSL malloc / free, hooked once for both users: a far life's allocations come from the far arena (Far World on), and
// the heap log records the game's own (SHADOW_HEAP_LOG). Returns the hooked addresses.
std::vector<u32> install_malloc_hooks(Cpu& cpu) {
    cpu.install_hle(kMalloc, [](Cpu& c) {
        if (far_life_hook::active) {
            c.gpr[3] = arena().alloc(c.gpr[3]);
            return true;
        }
        if (!g_heap_log.on() || g_malloc_passthrough) {
            g_malloc_passthrough = false;
            return false;
        }
        const u32 size = c.gpr[3];
        u32 result = 0;
        g_malloc_passthrough = true;
        const bool ran = guest_call(c, kMalloc, kMallocLink, {size}, result);
        g_malloc_passthrough = false;
        if (ran) g_heap_log.record(c, 'M', size, result);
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
    // The original admits the entry's spawn: its far life ends now, before the factory builds the original object.
    void spawn_admitted(Cpu& c, u32 manager, u32 slot) override {
        manager_ = manager;
        const int index = slot_index(c, slot);
        if (index < 0) return;
        Life& l = lives_[index];
        if (l.object == 0u) return;
        ++g_stats.orig_seen;
        trace("{\"e\":\"orig\",\"f\":%u,\"slot\":%d,\"since\":%u}", frame(c), index, l.spawn_frame);
        end_life(c, static_cast<u32>(index), "orig_seen");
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
    }

    // After the original pass: far lives begin and end by the far range (never interleaved with original creates).
    void extended_pass(u32 manager, std::span<const u32>) override {
        Cpu& c = *cpu_;
        manager_ = manager;
        if (!hooks_checked_) check_hooks(c);
        if (disabled_ || c.mem_read32(manager + kManagerFactories) == 0u || eye_count_ == 0u) return;
        if (!candidates_built_) build_candidates(c);
        const u32 base = c.mem_read32(manager + kManagerSlots);
        for (const u32 index : candidates_) {
            const u32 slot = base + index * kSlotSize;
            Life& l = lives_[index];
            const bool keep = may_live(c, slot, l.object != 0u);
            if (l.object != 0u && !keep) end_life(c, index, "far_out");
            else if (l.object == 0u && keep && !l.refused) begin_life(c, index, slot);
        }
    }

    // ---- far_life_hook callbacks ----------------------------------------------------------------------------------
    // An original object released its slot (orig_out, a kill, a removal ...): when the entry may live far now, its far
    // life begins in this moment, so no frame is drawn without the entity.
    void slot_released(Cpu& c, u32 slot, u32 flags_before) {
        if (disabled_ || teardown_ || far_life_hook::active || manager_ == 0u || eye_count_ == 0u) return;
        if ((flags_before & setobj::flag::kLeaveRequest) != 0u) return;  // asked to leave: the original's choice
        const int index = slot_index(c, slot);
        if (index < 0 || !candidate_[index]) return;
        Life& l = lives_[index];
        if (l.object != 0u || l.refused || !may_live(c, slot, false)) return;
        in_release_ = true;
        begin_life(c, static_cast<u32>(index), slot);
        in_release_ = false;
    }

    // The layout is reset (AllLeave, restart, full reset, unload) or the Scene layer torn down: every far life ends
    // first, while everything it uses still exists; none begins again before the next layout pass.
    void layout_reset(Cpu& c, const char* why) {
        if (far_life_hook::active) return;
        teardown_ = true;
        for (u32 index = 0; index < kSlotCount; ++index)
            if (lives_[index].object != 0u) end_life(c, index, why);
    }

    // ---- install ----------------------------------------------------------------------------------------------------
    bool install(Cpu& cpu, NativeObjectRange& range, NativeSetManager* set, const std::vector<u32>& malloc_hooks) {
        cpu_ = &cpu;
        if (set == nullptr) {
            std::fprintf(stderr, "far world: the native layout manager is not installed; far lives are off\n");
            return false;
        }
        if (!arena().open(cpu.guest_memory())) {
            std::fprintf(stderr, "far world: the far arena could not be mapped; far lives are off\n");
            return false;
        }
        far_life_hook::arena_base = FarArena::kBase;
        far_life_hook::arena_end = FarArena::kBase + FarArena::kSize;
        far_life_hook::alloc = &arena_alloc;
        far_life_hook::free = &arena_free;
        far_life_hook::slot_released = [](Cpu& c, u32 slot, u32 flags) { instance().slot_released(c, slot, flags); };
        far_life_hook::layout_reset = [](Cpu& c) { instance().layout_reset(c, "layout_reset"); };
        range.set_far_policy(this);
        set->set_extended_range(this);
        s1_core::set_enabled(false);  // its scan replaces the native pass, whose seams these are

        // Every hook below must be the only one at its address (install_hle replaces): a far life without one of
        // them would not be inert, so a clash turns far lives off (checked again at the first pass, after every later
        // installer ran).
        bool clash = false;
        const auto hook = [&](u32 address, auto&& handler, const char* name) {
            if (cpu.has_hle(address)) {
                std::fprintf(stderr, "far world: 0x%08X is already hooked (%s); far lives are off\n", address,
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
        }, "far world: a stage's layout (reset the far lives)");
        hook(kSceneReset, [this](Cpu& c) {
            layout_reset(c, "scene_reset");
            return false;
        }, "far world: Scene layer reset (end every far life first)");
        // A far life's model starts opaque: its fade-in would need the holder tick, which an inert object never gets.
        hook(kHolderFadeIn, [](Cpu&) { return far_life_hook::active; }, "far world: holder fade-in (none for a far life)");
        // Inside a far life, a task made under a live parent joins no part of the task tree either.
        hook(kTaskCtor, [this](Cpu& c) {
            if (far_life_hook::active && c.gpr[4] != 0u && !far_life_hook::in_arena(c.gpr[4])) {
                c.gpr[4] = 0u;
                orphans_.push_back(c.gpr[3]);
                ++g_stats.orphan_tasks;
            }
            return false;
        }, "far world: Task::Task (no live parent for a far life's task)");
        for (const u32 address : malloc_hooks) hooks_.push_back(address);  // install_malloc_hooks
        hook(kColliRegister, [](Cpu&) {
            if (!far_life_hook::active) return false;
            ++g_stats.colliders_held;
            return true;
        }, "far world: CharaColli registration (none for a far life)");
        hook(kColliUnregister, [](Cpu& c) { return far_life_hook::in_arena(c.gpr[4]); },
             "far world: CharaColli removal (a far life's collider was never registered)");
        hook(kUvAnimRegister, [](Cpu& c) {
            if (!far_life_hook::active) return false;
            ++g_stats.uv_registrations_held;
            c.gpr[3] = 0u;
            return true;
        }, "far world: UV-animation registration (none for a far life)");
        hook(kUvAnimRelease, [](Cpu&) { return far_life_hook::active; },
             "far world: UV-animation release (a far life registered none)");
        // Counted only: nothing of the far classes is expected to reach them inside a far life.
        hook(kEffectBaseCtor, [](Cpu&) {
            if (far_life_hook::active) ++g_stats.far_effects;
            return false;
        }, "far world: effect constructor (counted in a far life)");
        for (const u32 a : kRandomWrappers)
            hook(a, [](Cpu&) {
                if (far_life_hook::active) ++g_stats.far_random_draws;
                return false;
            }, "far world: random draw (counted in a far life)");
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
                     "far world: %llu far lives begun (%llu at the original's release), %llu ended at orig_seen, %llu by "
                     "the far range, %llu by a layout reset; %llu refused\n",
                     static_cast<unsigned long long>(g_stats.far_spawns),
                     static_cast<unsigned long long>(g_stats.rebuilt_at_release),
                     static_cast<unsigned long long>(g_stats.orig_seen),
                     static_cast<unsigned long long>(g_stats.far_leaves),
                     static_cast<unsigned long long>(g_stats.reset_ends), static_cast<unsigned long long>(g_stats.refused));
        std::fprintf(stderr,
                     "far world inert: colliders not registered %llu, UV registrations %llu, frames synced %llu, tasks unparented %llu; inside far lives: effects %llu, "
                     "random draws %llu (generator restored %llu), task count restored %llu\n",
                     static_cast<unsigned long long>(g_stats.colliders_held),
                     static_cast<unsigned long long>(g_stats.uv_registrations_held),
                     static_cast<unsigned long long>(g_stats.far_frames_synced),
                     static_cast<unsigned long long>(g_stats.orphan_tasks),
                     static_cast<unsigned long long>(g_stats.far_effects),
                     static_cast<unsigned long long>(g_stats.far_random_draws),
                     static_cast<unsigned long long>(g_stats.random_restored),
                     static_cast<unsigned long long>(g_stats.task_count_restored));
        std::fprintf(stderr,
                     "far world arena: %llu allocations, %llu frees, %llu failed, %llu foreign frees; live %u blocks / %u "
                     "bytes, peak %u bytes\n",
                     static_cast<unsigned long long>(a.allocs), static_cast<unsigned long long>(a.frees),
                     static_cast<unsigned long long>(a.failed), static_cast<unsigned long long>(a.foreign_frees),
                     a.live_blocks, a.live_bytes, a.peak_bytes);
    }

private:
    struct Life {
        u32 object = 0;           // the far life's object (in the far arena), 0 = none
        u32 spawn_frame = 0;
        bool refused = false;     // the constructor removed itself (data error): not again on this layout
        std::vector<u32> orphans; // tasks it made under a live parent (made parentless)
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

    // The far-class slots of the loaded layout (entries are bound to slots at the load).
    void build_candidates(Cpu& c) {
        candidates_built_ = true;
        candidates_.clear();
        candidate_.fill(false);
        const u32 base = c.mem_read32(manager_ + kManagerSlots);
        for (u32 index = 0; index < kSlotCount; ++index) {
            const u32 slot = base + index * kSlotSize;
            const u32 entry = c.mem_read32(slot);
            if (!guest_pointer(entry)) continue;
            const std::string name = class_name(c, factory_of(c, slot));
            if (!far_class(name)) continue;
            if (switch_driven(name) && c.mem_read8(entry + kEntryLink) != 0u) {
                ++g_stats.switch_driven_kept;
                continue;
            }
            candidates_.push_back(index);
            candidate_[index] = true;
            class_names_[index] = name;
        }
        trace("{\"e\":\"candidates\",\"n\":%zu}", candidates_.size());
    }

    static float far_radius(Cpu& c, u32 entry) {
        return 100.0f * static_cast<float>(c.mem_read8(entry + kEntryRange)) * g_config.props_scale;
    }

    // Whether the entry may have a far life now: the original does not have its object and would not build it in this
    // pass, nothing of the original's rules would keep an object of it away (disabled, held, data error, an event's
    // restriction, the global leave), and an eye is within the far range (`alive`: within the far range plus the leave
    // margin, the hysteresis of a life that exists).
    bool may_live(Cpu& c, u32 slot, bool alive) {
        const u32 entry = c.mem_read32(slot);
        if (!guest_pointer(entry)) return false;
        const u32 flags = c.mem_read32(entry + kEntryFlags);
        namespace f = setobj::flag;
        if ((flags & f::kEnabled) == 0u || (flags & f::kLive) != 0u || (flags & f::kHeld) != 0u) return false;
        if ((flags & 0x20000000u) != 0u) return false;  // data error
        if (static_cast<s32>(c.mem_read32(slot + kSlotFactoryIndex)) < 0) return false;
        const bool ds1 = (flags & f::kLayerDs1) != 0u;
        if (!ds1 && (c.mem_read32(manager_ + kManagerMode) & 1u) != 0u) return false;
        if (!ds1 && (c.mem_read32(c.gpr[13] + kSdaGlobalLeave) & 1u) != 0u) return false;
        if (NativeSetManager::original_would_spawn(c, manager_, slot, eye_ptrs_.data(), eye_count_)) return false;
        const setobj::Vec3 position = read_vec(c, entry);
        const float radius = far_radius(c, entry);
        const float limit = alive ? radius * (1.0f + g_config.leave_margin) + 50.0f : radius;
        for (u32 k = 0; k < eye_count_; ++k)
            if (setobj::distance_squared(position, eyes_[k]) <= limit * limit) return true;
        return false;
    }

    // ---- running guest code as a far life -------------------------------------------------------------------------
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
        c.set_msr(saved.msr & ~0x8000u);  // MSR[EE] off: no interrupt is taken inside a far life
        std::array<std::array<u32, 4>, std::size(kPools)> game_pools{};
        for (std::size_t k = 0; k < std::size(kPools); ++k)
            for (u32 w = 0; w < 4u; ++w) {
                game_pools[k][w] = c.mem_read32(kPools[k].singleton + 4u * w);
                c.mem_write32(kPools[k].singleton + 4u * w, c.mem_read32(far_pools_[k] + 4u * w));
            }
        far_life_hook::active = true;
        bool ran = guest_call(c, target, link, args, result);
        if (ran) ran = sync_far_frames(c);
        far_life_hook::active = false;
        for (std::size_t k = 0; k < std::size(kPools); ++k)
            for (u32 w = 0; w < 4u; ++w) {
                c.mem_write32(far_pools_[k] + 4u * w, c.mem_read32(kPools[k].singleton + 4u * w));
                c.mem_write32(kPools[k].singleton + 4u * w, game_pools[k][w]);
            }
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

    // RenderWare's dirty-frame list (the engine instance [r13+0x615C] + 0xBC: {next, prev}, a frame's link at +8): a
    // far life's constructor places its model (RwFrameTransform), which puts the model's root frame on the list. The
    // game syncs the list once a frame (0x8048C3A4) and the sync of an atomic in a world ties it to the world's
    // sectors (0x804620B4 -> 0x80461EC4, ties from RenderWare's free lists): done there, the far life's ties would come
    // from the game's heap, outside the far life. So the far frames are synced here, inside the far life, by the
    // game's own per-hierarchy sync 0x8048C258, and taken off the list; the original frames stay on it as they were.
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

    // The far pools, once (in the far arena, by the pools' own constructors, with the game's pools in place: the
    // constructors touch no pool). False while a game pool is not made yet: no far life before it is.
    bool far_pools_ready(Cpu& c) {
        if (far_pools_built_) return true;
        for (const PoolRow& p : kPools)
            if (c.mem_read32(p.singleton) == 0u) return false;
        for (std::size_t k = 0; k < std::size(kPools); ++k) {
            far_pools_[k] = arena().alloc(16u);
            for (u32 w = 0; w < 4u; ++w) c.mem_write32(far_pools_[k] + 4u * w, 0u);
            CpuState saved;
            saved.save(c);
            c.gpr[1] = arena().stack_top();
            c.mem_write32(c.gpr[1], 0u);
            c.set_msr(saved.msr & ~0x8000u);
            far_life_hook::active = true;
            u32 ignored = 0;
            const bool ran = guest_call(c, kPools[k].ctor, kTrySpawnCreateLink, {far_pools_[k], kPools[k].capacity}, ignored);
            far_life_hook::active = false;
            saved.restore(c);
            if (!ran || !far_life_hook::in_arena(c.mem_read32(far_pools_[k]))) {
                std::fprintf(stderr, "far world: the far pool for 0x%08X could not be made; far lives are off\n",
                             kPools[k].singleton);
                disabled_ = true;
                return false;
            }
        }
        far_pools_built_ = true;
        return true;
    }

    void begin_life(Cpu& c, u32 index, u32 slot) {
        if (!far_pools_ready(c)) return;
        Life& l = lives_[index];
        const u32 factory = factory_of(c, slot);
        if (!guest_pointer(factory)) return;
        const u32 create = c.mem_read32(factory + kFactoryCreate);
        const u32 entry = c.mem_read32(slot);
        const u32 flags = c.mem_read32(entry + kEntryFlags);
        far_life_hook::constructing_slot = slot;
        far_life_hook::constructed_object = 0u;
        orphans_.clear();
        u32 ignored = 0;
        const bool ran =
            run_far(c, create, kTrySpawnCreateLink, {slot, factory, eye_ptrs_[0], flags}, ignored, "ctor", class_names_[index]);
        const u32 object = far_life_hook::constructed_object;
        far_life_hook::constructing_slot = 0u;
        far_life_hook::constructed_object = 0u;
        if (!ran) return;
        l.object = object;
        l.orphans = orphans_;
        l.spawn_frame = frame(c);
        if (object == 0u || (c.mem_read16(object + kTaskFlags) & 1u) != 0u) {
            // No object, or it asked for its own removal (a missing model: data error): the original does the same at
            // its spawn. No far life for this entry on this layout.
            if (object != 0u) end_life(c, index, "refused");
            l.object = 0u;
            l.refused = true;
            ++g_stats.refused;
            trace("{\"e\":\"refused\",\"f\":%u,\"slot\":%u,\"cls\":\"%s\"}", frame(c), index, class_names_[index].c_str());
            return;
        }
        ++g_stats.far_spawns;
        if (in_release_) ++g_stats.rebuilt_at_release;
        trace("{\"e\":\"far\",\"f\":%u,\"slot\":%u,\"cls\":\"%s\",\"obj\":%u}", l.spawn_frame, index,
              class_names_[index].c_str(), object);
    }

    // Destroys a task and its subtree as the scheduler does (children first, each with its deleting destructor).
    void destroy_task(Cpu& c, u32 task, int depth, const std::string& cls) {
        if (depth > 16 || !far_life_hook::in_arena(task)) return;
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

    void end_life(Cpu& c, u32 index, const char* why) {
        Life& l = lives_[index];
        if (l.object == 0u) return;
        const u32 object = l.object;
        l.object = 0u;
        destroy_task(c, object, 0, class_names_[index]);
        for (const u32 orphan : l.orphans)
            if (arena_holds(orphan)) destroy_task(c, orphan, 0, class_names_[index]);
        l.orphans.clear();
        if (std::strcmp(why, "far_out") == 0) ++g_stats.far_leaves;
        else if (std::strcmp(why, "orig_seen") != 0 && std::strcmp(why, "refused") != 0) ++g_stats.reset_ends;
        trace("{\"e\":\"end\",\"f\":%u,\"slot\":%u,\"why\":\"%s\"}", frame(c), index, why);
    }

    static bool arena_holds(u32 data) { return far_life_hook::in_arena(data); }

    // Every hook installed at install() is still this module's (a later installer could have replaced one).
    void check_hooks(Cpu& c) {
        hooks_checked_ = true;
        for (const u32 address : hooks_) {
            const std::string* name = c.hle_name(address);
            if (name != nullptr && name->rfind("far world:", 0) == 0) continue;
            std::fprintf(stderr, "far world: the hook at 0x%08X was replaced (%s); far lives are off\n", address,
                         name != nullptr ? name->c_str() : "none");
            disabled_ = true;
        }
    }

    void reset(Cpu& c, u32 stage) {
        // Every far life should have ended at the previous stage's teardown (Scene reset, unload).
        for (u32 index = 0; index < kSlotCount; ++index) {
            if (lives_[index].object == 0u) continue;
            ++g_stats.left_at_load;
            lives_[index] = Life{};
        }
        for (Life& l : lives_) l = Life{};
        candidates_built_ = false;
        candidates_.clear();
        candidate_.fill(false);
        manager_ = 0u;
        eye_count_ = 0u;
        teardown_ = false;
        (void)c;
        if (arena().stats().live_blocks == 0u) arena().open(c.guest_memory());
        trace("{\"e\":\"stage\",\"stage\":%u}", stage);
    }


    Cpu* cpu_ = nullptr;
    u32 manager_ = 0;
    std::array<Life, kSlotCount> lives_{};
    std::array<bool, kSlotCount> candidate_{};
    std::array<std::string, kSlotCount> class_names_{};
    std::vector<u32> candidates_;
    bool candidates_built_ = false;
    std::array<u32, 2> eye_ptrs_{};
    std::array<setobj::Vec3, 2> eyes_{};
    u32 eye_count_ = 0;
    bool teardown_ = false;
    bool in_release_ = false;
    bool disabled_ = false;        // a hook clash: no far life is ever begun
    bool far_pools_built_ = false;
    std::array<u32, std::size(kPools)> far_pools_{};
    bool hooks_checked_ = false;
    std::vector<u32> hooks_;
    std::vector<u32> orphans_;
    Audit audit_;
};

void at_exit() {
    g_heap_log.close();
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
    const char* heap_log = std::getenv("SHADOW_HEAP_LOG");
    const bool log = heap_log != nullptr && heap_log[0] != '\0';
    if (!enabled() && !log) return;
    // The function-local statics at_exit uses are made first, so they are destroyed after it runs.
    (void)EntityRange::instance();
    (void)arena();
    std::atexit(at_exit);
    if (log) {
        const char* full = std::getenv("SHADOW_HEAP_LOG_FULL");
        g_heap_log.open(heap_log, full != nullptr && full[0] == '1');
        far_life_hook::heap_observer = [](Cpu& c, char kind, u32 size, u32 pointer) {
            g_heap_log.record(c, kind, size, pointer);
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
    (void)EntityRange::instance().install(cpu, range, set, malloc_hooks);
}

}  // namespace gekko::far_world
