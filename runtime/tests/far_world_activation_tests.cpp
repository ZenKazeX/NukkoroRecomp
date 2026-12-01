// liveness-roots: reference-interpreter-only
// Far World activation (docs/far-world/ACTIVATION.md): far lives are real objects that are visible but inert, and the
// original game's objects live exactly as without Far World.
//
// The real hooks (far_world/entity_range.cpp, the far arena, the native layout manager and range owner, the OS heap
// owners) run in the reference interpreter over a hand-built layout and hand-assembled guest functions: a factory
// create that allocates its object with malloc, constructs it with Gadget::Gadget (native), registers a collider
// (0x800C4F74) and sets its entry flag 0x200 (Slot_FlagsSet, native) - the shape of SAVEPOINT's constructor - and a
// deleting destructor through Gadget::~Gadget. Fake game functions outside the area mark what reaches them: malloc
// bumps a game-heap pointer, the collider registration and Task::Task write sentinels.
//   (A) classification: enemies and their couplings are never far, exactly the (a) / (b) classes are;
//   (B) Far World off installs nothing and leaves every seam empty;
//   (C) the far arena: first fit, coalescing, the OS-cell header, deterministic addresses;
//   (D) inert before orig_seen: a far life exists (in the far arena) but the slot is not bound, the entry's flags are
//       untouched (no live bit, no 0x200), no collider was registered, no task joined a live parent, the game's heap
//       was not used, and the random generator is unchanged;
//   (E) orig_seen: the far life ends before the factory builds the original object, which is bound, registered and
//       flagged as without Far World; the whole image and game heap then equal an OFF run byte for byte (heap
//       addresses included: the original object is at the same game-heap address);
//   (F) orig_out: when the original object releases its slot, the far life is built again at once;
//   (G) an enemy entry and a SPRING entry beyond their authored range get no far life.
#include "far_world/entity_range.h"
#include "far_world/far_arena.h"
#include "far_world/far_world.h"
#include "gekko/cpu.h"
#include "gekko/far_life_hook.h"
#include "gekko/guest_memory.h"
#include "gekko/native_guest_call.h"
#include "gekko/native_object_range.h"
#include "gekko/native_set_manager.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace gekko;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

// ---- guest addresses --------------------------------------------------------------------------------------------
constexpr u32 kSpawnPass = 0x800CAC08u, kLayoutLoad = 0x800CBC54u, kHolderFadeIn = 0x80160004u;
constexpr u32 kMalloc = 0x803A3E14u, kFree = 0x803A3DA4u, kDelete = 0x803A1334u;
constexpr u32 kTaskCtor = 0x8004F014u, kTaskDtor = 0x8004EF18u, kWeakReset = 0x8008D78Cu;
constexpr u32 kColliRegister = 0x800C4F74u, kColliUnregister = 0x800C4AC4u;
constexpr u32 kGadgetCtor = 0x8015AE00u, kGadgetDtor = 0x8015AD8Cu, kFlagsSet = 0x800CA298u;
constexpr u32 kFrameCounter = 0x8057E7F0u, kRandomGenerator = 0x805E1894u;
constexpr u32 kR13 = 0x805EC500u;

// Test objects (image and game heap ranges of the test memory).
constexpr u32 kCreate = 0x80100000u, kDtor = 0x80100100u, kVtable = 0x80100200u;
constexpr u32 kManager = 0x81000000u, kSlots = 0x81001000u, kFactoryTable = 0x81020200u, kFactories = 0x81020300u;
constexpr u32 kNames = 0x81020400u, kEye = 0x81020500u, kParent = 0x81020600u, kSentinel = 0x81020700u;
constexpr u32 kBump = 0x81020710u, kGameHeap = 0x81200000u, kStack = 0x817E0000u, kLink = 0x81050100u;
constexpr const char* kClassNames[] = {"SAVEPOINT", "BK_SOLDIER", "SPRING"};
enum ClassIndex : u32 { kSavepoint = 0, kSoldier = 1, kSpring = 2 };

// ---- a small assembler --------------------------------------------------------------------------------------------
u32 addi(u32 d, u32 a, s32 v) { return (14u << 26) | (d << 21) | (a << 16) | (static_cast<u32>(v) & 0xFFFFu); }
u32 addis(u32 d, u32 a, u32 v) { return (15u << 26) | (d << 21) | (a << 16) | (v & 0xFFFFu); }
u32 ori(u32 a, u32 s, u32 v) { return (24u << 26) | (s << 21) | (a << 16) | (v & 0xFFFFu); }
u32 mr(u32 a, u32 s) { return (31u << 26) | (s << 21) | (a << 16) | (s << 11) | (444u << 1); }
u32 stw(u32 s, s32 d, u32 a) { return (36u << 26) | (s << 21) | (a << 16) | (static_cast<u32>(d) & 0xFFFFu); }
u32 lwz(u32 d, s32 o, u32 a) { return (32u << 26) | (d << 21) | (a << 16) | (static_cast<u32>(o) & 0xFFFFu); }
u32 stwu(u32 s, s32 d, u32 a) { return (37u << 26) | (s << 21) | (a << 16) | (static_cast<u32>(d) & 0xFFFFu); }
constexpr u32 kMflrR0 = 0x7C0802A6u, kMtlrR0 = 0x7C0803A6u, kBlr = 0x4E800020u, kBeqlr = 0x4D820020u;
u32 cmpwi0(u32 a) { return (11u << 26) | (a << 16); }
u32 branch(u32 from, u32 to, bool link) { return (18u << 26) | ((to - from) & 0x03FFFFFCu) | (link ? 1u : 0u); }

class Code {
public:
    Code(GuestMemory& m, u32 at) : m_(m), at_(at) {}
    Code& op(u32 word) {
        m_.write32(at_, word);
        at_ += 4u;
        return *this;
    }
    Code& bl(u32 to) { return op(branch(at_, to, true)); }
    Code& b(u32 to) { return op(branch(at_, to, false)); }
    Code& li32(u32 r, u32 v) { return op(addis(r, 0, v >> 16)).op(ori(r, r, v & 0xFFFFu)); }

private:
    GuestMemory& m_;
    u32 at_;
};

void put_f32(GuestMemory& m, u32 at, float v) {
    u32 bits;
    std::memcpy(&bits, &v, sizeof bits);
    m.write32(at, bits);
}

// One machine: memory, CPU, the range owner, the native layout manager and (ON) Far World.
class World {
public:
    explicit World(bool far) : cpu_{memory_}, range_{cpu_}, set_{cpu_} {
        GuestMemory& m = memory_;
        m.write32(kManager + 0x14u, kFactoryTable);
        m.write32(kManager + 0x18u, kSlots);
        m.write32(kManager + 0x428u, 0u);
        for (u32 k = 0; k < 3u; ++k) {
            const u32 factory = kFactories + k * 0x20u, name = kNames + k * 0x20u;
            m.write32(kFactoryTable + k * 4u, factory);
            m.write32(factory, name);
            m.write32(factory + 0x0Cu, kCreate);
            const std::string_view text = kClassNames[k];
            for (u32 i = 0; i < text.size(); ++i) m.write8(name + i, static_cast<u8>(text[i]));
            m.write8(name + static_cast<u32>(text.size()), 0u);
        }
        m.write32(kFrameCounter, 1u);
        m.write32(kBump, kGameHeap);
        for (u32 i = 0; i < 626u; ++i) m.write32(kRandomGenerator + 4u * i, 0x1000u + i);
        // malloc: a bump pointer on the game heap (0x100 bytes per object).
        Code(m, kMalloc).li32(4, kBump).op(lwz(5, 0, 4)).op(addi(6, 5, 0x100)).op(stw(6, 0, 4)).op(mr(3, 5)).op(kBlr);
        Code(m, kFree).op(kBlr);
        Code(m, kDelete).b(kFree);
        // Task::Task(task, parent): +0x10 parent, +0x14 no child; a live parent gets the task as its child (marker).
        Code(m, kTaskCtor)
            .op(stw(4, 0x10, 3)).op(addi(0, 0, 0)).op(stw(0, 0x14, 3)).op(cmpwi0(4)).op(kBeqlr).op(stw(3, 0x14, 4)).op(kBlr);
        Code(m, kTaskDtor).op(kBlr);
        Code(m, kWeakReset).op(kBlr);
        Code(m, kColliRegister).li32(5, kSentinel).op(addi(6, 0, 1)).op(stw(6, 0, 5)).op(kBlr);
        Code(m, kColliUnregister).op(kBlr);
        Code(m, kHolderFadeIn).op(kBlr);
        // The two list-node pools (made at boot in the game): the singletons hold a block pointer; their constructors
        // (pool r3) take one block from malloc - for the far pools, from the far arena.
        for (const auto& [singleton, ctor] : {std::pair{0x80571D30u, 0x80050AD4u}, std::pair{0x80571D9Cu, 0x80027284u}}) {
            m.write32(singleton, kGameHeap + 0x100000u);
            Code(m, ctor)
                .op(stwu(1, -16, 1)).op(kMflrR0).op(stw(0, 20, 1)).op(stw(31, 12, 1)).op(mr(31, 3))
                .op(addi(3, 0, 0x40)).bl(kMalloc).op(stw(3, 0, 31))
                .op(lwz(31, 12, 1)).op(lwz(0, 20, 1)).op(kMtlrR0).op(addi(1, 1, 16)).op(kBlr);
        }
        // The factory create (slot r3): object = malloc(0x60); Gadget::Gadget(object, parent, slot); collider; flag 0x200.
        Code(m, kCreate)
            .op(stwu(1, -32, 1)).op(kMflrR0).op(stw(0, 36, 1)).op(stw(31, 28, 1)).op(stw(30, 24, 1))
            .op(mr(30, 3)).op(addi(3, 0, 0x60)).bl(kMalloc).op(mr(31, 3))
            .op(mr(3, 31)).li32(4, kParent).op(mr(5, 30)).bl(kGadgetCtor)
            .li32(3, 0x80571D50u).op(addi(4, 31, 0x30)).bl(kColliRegister)
            .op(mr(3, 30)).op(addi(4, 0, 0x200)).bl(kFlagsSet)
            .li32(0, kVtable).op(stw(0, 0x18, 31)).op(mr(3, 31))
            .op(lwz(30, 24, 1)).op(lwz(31, 28, 1)).op(lwz(0, 36, 1)).op(kMtlrR0).op(addi(1, 1, 32)).op(kBlr);
        // The deleting destructor (object, how): Gadget::~Gadget.
        Code(m, kDtor)
            .op(kMflrR0).op(stw(0, 4, 1)).op(stwu(1, -16, 1)).bl(kGadgetDtor)
            .op(lwz(0, 20, 1)).op(addi(1, 1, 16)).op(kMtlrR0).op(kBlr);
        m.write32(kVtable + 8u, kDtor);
        cpu_.reset();
        cpu_.gpr[13] = kR13;
        range_.install();
        set_.set_object_range(&range_);
        set_.install();
        far_world::g_enabled = far;
        far_world::install(cpu_, range_, &set_);
    }

    GuestMemory& memory() { return memory_; }
    Cpu& cpu() { return cpu_; }

    // One layout entry at (0, 0, 0), authored range 5 (spawn 500, far 4000).
    void entry(u32 index, ClassIndex cls) {
        const u32 entry = 0x81060000u + index * 0x100u, slot = kSlots + index * 0x20u;
        memory_.write32(slot, entry);
        memory_.write32(slot + 0x10u, cls);
        for (u32 k = 0; k < 3u; ++k) put_f32(memory_, entry + 4u * k, 0.0f);
        memory_.write32(entry + 0x18u, 1u);  // enabled, not live
        memory_.write8(entry + 0x23u, 5u);
    }
    u32 slot(u32 index) const { return kSlots + index * 0x20u; }
    u32 flags(u32 index) { return memory_.read32(memory_.read32(slot(index)) + 0x18u); }

    // The layout manager's pass 0x800CAC08 (manager, eye) with the eye at (x, 0, 0).
    void pass(float x) {
        put_f32(memory_, kEye, x);
        put_f32(memory_, kEye + 4u, 0.0f);
        put_f32(memory_, kEye + 8u, 0.0f);
        Cpu& c = cpu_;
        c.gpr[1] = kStack;
        c.gpr[13] = kR13;
        c.gpr[3] = kManager;
        c.gpr[4] = kEye;
        c.lr = kLink;
        require(c.try_hle(kSpawnPass), "the native pass did not serve 0x800CAC08");
        memory_.write32(kFrameCounter, memory_.read32(kFrameCounter) + 1u);
    }

    // The original object's deleting destructor, as the scheduler calls it.
    void destroy(u32 object) {
        Cpu& c = cpu_;
        c.gpr[1] = kStack;
        c.gpr[13] = kR13;
        u32 ignored = 0;
        const bool ran = guest_call(c, kDtor, kLink, {object, 1u}, ignored);
        char why[256];
        std::snprintf(why, sizeof why, "the destructor did not run (stop at 0x%08X: %s)", c.stop().address,
                      c.stop().detail.c_str());
        require(ran, why);
    }

    std::vector<u8> snapshot() {
        std::vector<u8> bytes(0x81800000u - 0x80000000u);
        const u32 split = GuestMemory::kImageEnd;
        std::memcpy(bytes.data(), memory_.peek_pointer(0x80000000u, split - 0x80000000u), split - 0x80000000u);
        std::memcpy(bytes.data() + (split - 0x80000000u), memory_.peek_pointer(split, 0x81800000u - split),
                    0x81800000u - split);
        return bytes;
    }

private:
    GuestMemory memory_;
    Cpu cpu_;
    NativeObjectRange range_;
    NativeSetManager set_;
};

void arena_tests() {
    GuestMemory memory;
    far_world::FarArena arena;
    require(arena.open(memory), "(C) the arena did not map");
    const u32 a = arena.alloc(0x10), b = arena.alloc(0x50), c = arena.alloc(0x10);
    require(a == far_world::FarArena::kBase + far_world::FarArena::kStackBytes + 0x20u, "(C) the first block");
    require(b == a + 0x40u && c == b + 0x80u, "(C) blocks are 32-aligned behind a 0x20 header");
    require(memory.read32(a - 0x20u + 8u) == 0x40u, "(C) the header holds the cell size like an OS heap cell");
    arena.free(b);
    require(arena.alloc(0x20) == b, "(C) first fit reuses a freed block");
    arena.free(a);
    arena.free(b);
    require(arena.alloc(0x60) == a, "(C) neighbouring free blocks coalesce");
    arena.free(0x80001234u);
    require(arena.stats().foreign_frees == 1u, "(C) a foreign pointer is ignored");
    require(arena.owns(far_world::FarArena::kBase) && !arena.owns(0x81000000u), "(C) the range");
}

}  // namespace

int main() {
    try {
        // (A) The classification.
        for (const char* name : {"GUN_SOLDIER", "BK_SOLDIER", "BK_WORM", "BK_LARVA", "EGG_PAWN", "BLACK_DOOM",
                                 "SET GENERATOR", "BA GUNSHIP", "EggFleet", "SET_VEHICLE", "WATCH CAMERA"}) {
            require(far_world::class_category(name) == far_world::Category::EnemyCoupled && !far_world::far_class(name),
                    std::string("(A) an enemy-coupled class is far: ") + name);
        }
        for (const char* name : {"ART WORK", "ART WORK ZONE", "ART GADGET", "ART GADGET ZONE", "STICK", "JUMP_BOARD",
                                 "DASHPANEL", "SAVEPOINT"})
            require(far_world::far_class(name), std::string("(A) a world / gadget class is not far: ") + name);
        for (const char* name : {"SPRING", "HINTRING", "RING", "CONTAINER", "ELEC_WALL", "PARTICLE", "an unknown name"})
            require(!far_world::far_class(name), std::string("(A) far: ") + name);

        arena_tests();

        // (B) + the OFF reference run: Far World off installs nothing; the original spawns at 500.
        std::vector<u8> off_memory;
        {
            World off(false);
            require(!off.cpu().has_hle(kLayoutLoad) && !off.cpu().has_hle(kMalloc) && !off.cpu().has_hle(kColliRegister),
                    "(B) Far World off installed a hook");
            require(far_life_hook::arena_end == far_life_hook::arena_base && far_life_hook::slot_released == nullptr &&
                        far_life_hook::layout_reset == nullptr && !far_life_hook::active,
                    "(B) Far World off left a seam set");
            off.entry(3u, kSavepoint);
            off.entry(5u, kSoldier);
            off.entry(6u, kSpring);
            off.pass(2000.0f);
            require(off.memory().read32(off.slot(3u) + 0x0Cu) == 0u, "(B) OFF spawned at 2000");
            off.pass(1500.0f);
            off.pass(400.0f);
            require(off.memory().read32(off.slot(3u) + 0x0Cu) == kGameHeap, "(B) OFF did not spawn at 400");
            off_memory = off.snapshot();
        }

        World on(true);
        GuestMemory& m = on.memory();
        on.entry(3u, kSavepoint);
        on.entry(5u, kSoldier);
        on.entry(6u, kSpring);
        const std::vector<u8> random_before = [&] {
            std::vector<u8> r(2504);
            m.read_block(kRandomGenerator, r.data(), r.size());
            return r;
        }();

        // (D) Beyond the original range, inside the far range: an inert far life.
        on.pass(2000.0f);
        require(far_world::stats().far_spawns == 1u, "(D) not exactly one far life (the SAVEPOINT) began at 2000");
        // (G) No far life for an enemy or a SPRING: neither spawned beyond its authored range.
        require(m.read32(on.slot(5u) + 0x0Cu) == 0u && m.read32(on.slot(6u) + 0x0Cu) == 0u && on.flags(5u) == 1u &&
                    on.flags(6u) == 1u,
                "(G) an enemy or SPRING spawned beyond its authored range");
        require(m.read32(on.slot(3u) + 0x0Cu) == 0u, "(D) the far life bound the slot");
        require(on.flags(3u) == 1u, "(D) the far life wrote its entry's flags (live / 0x200)");
        require(m.read32(kSentinel) == 0u, "(D) the far life registered a collider");
        require(far_world::stats().colliders_held == 1u, "(D) the collider registration was not held");
        require(m.read32(kParent + 0x14u) == 0u, "(D) the far life's task joined a live parent");
        require(m.read32(kBump) == kGameHeap, "(D) the far life allocated from the game's heap");
        std::vector<u8> random_now(2504);
        m.read_block(kRandomGenerator, random_now.data(), random_now.size());
        require(random_now == random_before, "(D) the random generator changed");
        require(far_life_hook::in_arena(far_life_hook::arena_base + far_world::FarArena::kStackBytes + 0x20u),
                "(D) the far arena");

        // Still beyond: the life stays, nothing more happens.
        on.pass(1500.0f);
        require(far_world::stats().far_spawns == 1u && far_world::stats().orig_seen == 0u, "(D) the life did not stay");

        // (E) orig_seen: the far life ends, the original object is built as without Far World (the enemy and the SPRING
        // spawn too, as in the OFF run).
        on.pass(400.0f);
        require(far_world::stats().orig_seen == 1u, "(E) orig_seen did not end the far life");
        require(m.read32(on.slot(3u) + 0x0Cu) == kGameHeap, "(E) the original object is not at the OFF address");
        require((on.flags(3u) & 0x202u) == 0x202u, "(E) the original did not bind / flag its entry");
        require(m.read32(kSentinel) == 1u, "(E) the original did not register its collider");
        require(on.snapshot() == off_memory, "(E) image and game heap differ from the OFF run after orig_seen");

        // (F) orig_out: the original releases its slot beyond the original range; the far life is back at once.
        on.pass(2000.0f);  // the original object stays (its own leave is the original's): no far life meanwhile
        require(far_world::stats().far_spawns == 1u, "(F) a far life began beside the original object");
        on.destroy(kGameHeap);
        require((on.flags(3u) & 2u) == 0u, "(F) the slot was not released");
        require(far_world::stats().far_spawns == 2u && far_world::stats().rebuilt_at_release == 1u,
                "(F) the far life was not rebuilt when the original released its slot");

        std::printf("far world activation: far lives are inert (no bind, flag, collider, task parent, game-heap "
                    "allocation or random draw) until orig_seen, the original object then equals the OFF run byte for "
                    "byte (heap address included), the far life returns at orig_out; enemies and SPRING never far\n");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
}
