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
//   (E) orig_seen: the same object is activated in place of the factory's create - bound, linked under its task
//       parent, its collider registered, its 0x200 written - and nothing is constructed;
//   (F) the original range leave: the game's destruction deactivates it instead (collider removed, slot released,
//       task unlinked); it stays, inactive, and nothing replaces it;
//   (G) an enemy entry and a SPRING entry beyond their authored range get no far life;
//   (H) back in range: the same object is activated again, with the construction's side effects made again;
//   (I) a switch-aware Land class (ELEC_BARRIER, ACTIVATION.md section 10): without a host view its far range is the
//       authored one; with a host view it is the horizon (an entry far beyond 8x its range gets an entity); no entity
//       before the switch table exists or while switch[link] == 1, an inactive entity ends when the switch becomes 1
//       and is built again when it is not; the land gate (far_world_hook::point_land_shown) ends it too.
// Expectation changed on purpose (user, 2026-12-01: one continuous lifetime; heap equality with OFF is no longer a
// requirement): (E) used to compare the image and game heap with an OFF run byte for byte after a destroy-and-rebuild,
// (F) used to expect a new far life at the release.
#include "far_world/entity_range.h"
#include "far_world/far_arena.h"
#include "far_world/far_world.h"
#include "gekko/cpu.h"
#include "far_world/far_render.h"
#include "gekko/far_life_hook.h"
#include "gekko/far_world_hook.h"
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
#include <tuple>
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
// The fake class sits at SAVEPOINT's create and deleting destructor (the entity range hooks the real far classes'
// creates and destructors: its activation and deactivation points).
constexpr u32 kCreate = 0x801177D8u, kDtor = 0x801187E8u, kVtable = 0x80100200u, kHolderPtrDtor = 0x800CDB44u;
constexpr u32 kManager = 0x81000000u, kSlots = 0x81001000u, kFactoryTable = 0x81020200u, kFactories = 0x81020300u;
constexpr u32 kNames = 0x81020400u, kEye = 0x81020500u, kParent = 0x81020600u, kSentinel = 0x81020700u;
constexpr u32 kBump = 0x81020710u, kGameHeap = 0x81200000u, kStack = 0x817E0000u, kLink = 0x81050100u;
// ELEC_BARRIER's fake sits at its real create and destructor (a second copy of the same code).
constexpr u32 kBarrierCreate = 0x80263BC0u, kBarrierDtor = 0x80263F88u, kBarrierVtable = 0x80100300u;
constexpr u32 kSwitchHolderCache = 0x805EF7A0u, kSwitchHolder = 0x805EF79Cu, kSwitchTable = 0x81030000u;
constexpr const char* kClassNames[] = {"SAVEPOINT", "BK_SOLDIER", "SPRING", "ELEC_BARRIER"};
enum ClassIndex : u32 { kSavepoint = 0, kSoldier = 1, kSpring = 2, kBarrier = 3 };
constexpr u32 kClassCount = 4u;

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
        for (u32 k = 0; k < kClassCount; ++k) {
            const u32 factory = kFactories + k * 0x20u, name = kNames + k * 0x20u;
            m.write32(kFactoryTable + k * 4u, factory);
            m.write32(factory, name);
            m.write32(factory + 0x0Cu, k == kBarrier ? kBarrierCreate : kCreate);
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
        Code(m, kColliUnregister).li32(5, kSentinel).op(addi(6, 0, 0)).op(stw(6, 0, 5)).op(kBlr);
        Code(m, kHolderPtrDtor).op(kBlr);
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
        // The deleting destructor (object, how): Gadget::~Gadget. Once at SAVEPOINT's addresses, once at ELEC_BARRIER's.
        for (const auto& [create, dtor, vtable] : {std::tuple{kCreate, kDtor, kVtable},
                                                   std::tuple{kBarrierCreate, kBarrierDtor, kBarrierVtable}}) {
            Code(m, create)
                .op(stwu(1, -32, 1)).op(kMflrR0).op(stw(0, 36, 1)).op(stw(31, 28, 1)).op(stw(30, 24, 1))
                .op(mr(30, 3)).op(addi(3, 0, 0x60)).bl(kMalloc).op(mr(31, 3))
                .op(mr(3, 31)).li32(4, kParent).op(mr(5, 30)).bl(kGadgetCtor)
                .li32(3, 0x80571D50u).op(addi(4, 31, 0x30)).bl(kColliRegister)
                .op(mr(3, 30)).op(addi(4, 0, 0x200)).bl(kFlagsSet)
                .li32(0, vtable).op(stw(0, 0x18, 31)).op(mr(3, 31))
                .op(lwz(30, 24, 1)).op(lwz(31, 28, 1)).op(lwz(0, 36, 1)).op(kMtlrR0).op(addi(1, 1, 32)).op(kBlr);
            Code(m, dtor)
                .op(kMflrR0).op(stw(0, 4, 1)).op(stwu(1, -16, 1)).bl(kGadgetDtor)
                .op(lwz(0, 20, 1)).op(addi(1, 1, 16)).op(kMtlrR0).op(kBlr);
            m.write32(vtable + 8u, dtor);
        }
        cpu_.reset();
        cpu_.gpr[13] = kR13;
        range_.install();
        set_.set_object_range(&range_);
        set_.install();
        gekko::far_world::g_enabled = far;
        gekko::far_world::install(cpu_, range_, &set_);
    }

    GuestMemory& memory() { return memory_; }
    Cpu& cpu() { return cpu_; }

    // One layout entry at (x, 0, 0), authored range 5 (spawn 500, far 4000).
    void entry(u32 index, ClassIndex cls, float x = 0.0f, u8 link = 0u) {
        const u32 entry = 0x81060000u + index * 0x100u, slot = kSlots + index * 0x20u;
        memory_.write32(slot, entry);
        memory_.write32(slot + 0x10u, cls);
        for (u32 k = 0; k < 3u; ++k) put_f32(memory_, entry + 4u * k, k == 0u ? x : 0.0f);
        memory_.write32(entry + 0x18u, 1u);  // enabled, not live
        memory_.write8(entry + 0x22u, link);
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
    gekko::far_world::FarArena arena;
    require(arena.open(memory), "(C) the arena did not map");
    const u32 a = arena.alloc(0x10), b = arena.alloc(0x50), c = arena.alloc(0x10);
    require(a == gekko::far_world::FarArena::kBase + gekko::far_world::FarArena::kStackBytes + 0x20u, "(C) the first block");
    require(b == a + 0x40u && c == b + 0x80u, "(C) blocks are 32-aligned behind a 0x20 header");
    require(memory.read32(a - 0x20u + 8u) == 0x40u, "(C) the header holds the cell size like an OS heap cell");
    arena.free(b);
    require(arena.alloc(0x20) == b, "(C) first fit reuses a freed block");
    arena.free(a);
    arena.free(b);
    require(arena.alloc(0x60) == a, "(C) neighbouring free blocks coalesce");
    arena.free(0x80001234u);
    require(arena.stats().foreign_frees == 1u, "(C) a foreign pointer is ignored");
    require(arena.owns(gekko::far_world::FarArena::kBase) && !arena.owns(0x81000000u), "(C) the range");
}

}  // namespace

int main() {
    try {
        // (A) The classification.
        for (const char* name : {"GUN_SOLDIER", "BK_SOLDIER", "BK_WORM", "BK_LARVA", "EGG_PAWN", "BLACK_DOOM",
                                 "SET GENERATOR", "BA GUNSHIP", "EggFleet", "SET_VEHICLE", "WATCH CAMERA"}) {
            require(gekko::far_world::class_category(name) == gekko::far_world::Category::EnemyCoupled && !gekko::far_world::far_class(name),
                    std::string("(A) an enemy-coupled class is far: ") + name);
        }
        for (const char* name : {"ART WORK", "ART WORK ZONE", "ART GADGET", "ART GADGET ZONE", "STICK", "JUMP_BOARD",
                                 "DASHPANEL", "SAVEPOINT"})
            require(gekko::far_world::far_class(name), std::string("(A) a world / gadget class is not far: ") + name);
        for (const char* name : {"SPRING", "HINTRING", "RING", "CONTAINER", "ELEC_WALL", "PARTICLE", "an unknown name"})
            require(!gekko::far_world::far_class(name), std::string("(A) far: ") + name);

        // Holder adoption (HOLDER_ADOPTION.md): SPACEGADGET and CONTAINER follow the land with the entry's holder, are no
        // far class (no entity, no create / destructor activation); ELEC_WALL stays at the original rule (its early
        // holder has no defined pose).
        {
            namespace fw = gekko::far_world;
            for (const char* name : {"SPACEGADGET", "CONTAINER"})
                require(fw::holder_adoption_class(name) && fw::far_range_rule(name) == fw::FarRangeRule::Land &&
                            !fw::far_class(name),
                        std::string("(A) holder adoption class: ") + name);
            require(!fw::holder_adoption_class("ELEC_WALL") && fw::far_range_rule("ELEC_WALL") == fw::FarRangeRule::None,
                    "(A) ELEC_WALL is not a holder adoption class by default");
            require(!fw::holder_adoption_class("ART GADGET"), "(A) a far class is not a holder adoption class");
        }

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
            require(far_life_hook::handover_frame == nullptr && far_life_hook::handover_drawn == nullptr &&
                        far_life_hook::write_observed == nullptr && !far_life_hook::recording,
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
        // (I)'s ELEC_BARRIER (candidates are taken at the layout's first pass): far beyond its 8x range, no switch table.
        on.entry(7u, kBarrier, 20000.0f, 6u);
        const std::vector<u8> random_before = [&] {
            std::vector<u8> r(2504);
            m.read_block(kRandomGenerator, r.data(), r.size());
            return r;
        }();

        // (D) Beyond the original range, inside the far range: an inert far life.
        on.pass(2000.0f);
        require(gekko::far_world::stats().far_spawns == 1u, "(D) not exactly one far life (the SAVEPOINT) began at 2000");
        // (G) No far life for an enemy or a SPRING: neither spawned beyond its authored range.
        require(m.read32(on.slot(5u) + 0x0Cu) == 0u && m.read32(on.slot(6u) + 0x0Cu) == 0u && on.flags(5u) == 1u &&
                    on.flags(6u) == 1u,
                "(G) an enemy or SPRING spawned beyond its authored range");
        require(m.read32(on.slot(3u) + 0x0Cu) == 0u, "(D) the far life bound the slot");
        require(on.flags(3u) == 1u, "(D) the far life wrote its entry's flags (live / 0x200)");
        require(m.read32(kSentinel) == 0u, "(D) the far life registered a collider");
        require(gekko::far_world::stats().colliders_held == 1u, "(D) the collider registration was not held");
        require(m.read32(kParent + 0x14u) == 0u, "(D) the far life's task joined a live parent");
        require(m.read32(kBump) == kGameHeap, "(D) the far life allocated from the game's heap");
        std::vector<u8> random_now(2504);
        m.read_block(kRandomGenerator, random_now.data(), random_now.size());
        require(random_now == random_before, "(D) the random generator changed");
        require(far_life_hook::in_arena(far_life_hook::arena_base + gekko::far_world::FarArena::kStackBytes + 0x20u),
                "(D) the far arena");

        // Still beyond: the life stays, nothing more happens.
        on.pass(1500.0f);
        require(gekko::far_world::stats().far_spawns == 1u && gekko::far_world::stats().orig_seen == 0u, "(D) the life did not stay");

        // (E) orig_seen: the entity is ACTIVATED, not replaced: the same object (in the far arena) is bound to the slot,
        // linked under its task parent, its collider registered and its constructor's 0x200 written - what the
        // original construction makes then - and nothing is constructed (no game-heap allocation).
        const u32 entity = far_life_hook::arena_base + gekko::far_world::FarArena::kStackBytes + 0x20u;
        require(far_life_hook::in_arena(entity), "(E) the entity");
        on.pass(400.0f);
        require(gekko::far_world::stats().activations == 1u && gekko::far_world::stats().far_spawns == 1u,
                "(E) orig_seen did not activate the entity (or built another)");
        require(m.read32(on.slot(3u) + 0x0Cu) != 0u && far_life_hook::in_arena(m.read32(on.slot(3u) + 0x0Cu)),
                "(E) the slot is not bound to the entity");
        const u32 bound = m.read32(on.slot(3u) + 0x0Cu);
        require((on.flags(3u) & 0x202u) == 0x202u, "(E) the activation did not bind / flag the entry (0x200)");
        require(m.read32(kSentinel) == 1u, "(E) the activation did not register the collider");
        require(m.read32(bound + 0x10u) == kParent && m.read32(bound + 0x08u) == bound,  // (the fake Task::Task keeps no list)
                "(E) the entity's task is not linked under its parent");
        // The BK_SOLDIER and SPRING originals spawn here (0x100 bytes each from the game heap), the SAVEPOINT allocates nothing.
        require(m.read32(kBump) == kGameHeap + 0x200u, "(E) the activation constructed an object on the game's heap");
        m.read_block(kRandomGenerator, random_now.data(), random_now.size());
        require(random_now == random_before, "(E) the random generator changed");

        // (F) The original range leave: the game destroys the object (its gate, the scheduler's deleting destructor);
        // the entity is DEACTIVATED instead - its collider removed, its slot released, its task unlinked - and stays.
        on.pass(2000.0f);
        require(m.read32(on.slot(3u) + 0x0Cu) == bound, "(F) the active entity left before the game made it leave");
        on.destroy(bound);
        require(gekko::far_world::stats().deactivations == 1u, "(F) the range leave did not deactivate the entity");
        require(m.read32(on.slot(3u) + 0x0Cu) == 0u && (on.flags(3u) & 2u) == 0u, "(F) the slot was not released");
        require(m.read32(kSentinel) == 0u, "(F) the collider was not removed");
        require(m.read32(kParent + 0x14u) == 0u && m.read32(bound + 0x10u) == 0u, "(F) the task was not unlinked");
        require(gekko::far_world::stats().far_spawns == 1u, "(F) another entity was built");
        on.pass(1500.0f);
        require(gekko::far_world::stats().far_spawns == 1u && m.read32(on.slot(3u) + 0x0Cu) == 0u,
                "(F) the inactive entity was replaced or bound");

        // (H) Back within the original range: the SAME object is activated again.
        on.pass(400.0f);
        require(gekko::far_world::stats().activations == 2u && m.read32(on.slot(3u) + 0x0Cu) == bound,
                "(H) the entity was not activated again (one lifetime)");
        require(m.read32(kSentinel) == 1u && m.read32(kParent + 0x14u) == bound && (on.flags(3u) & 0x202u) == 0x202u,
                "(H) the reactivation did not make the construction's side effects again");
        require(m.read32(kBump) == kGameHeap + 0x200u, "(H) the reactivation constructed an object");

        // (I) ELEC_BARRIER (switch-aware, far range = the land's): entry 7 at x = 20000, link 6; the eye at 400. It got no
        // entity in (D)-(H): no host view, so its range was 8x the authored one.
        require(gekko::far_world::far_class("ELEC_BARRIER") && gekko::far_world::far_class("ELEC_FIREWALL") &&
                    gekko::far_world::far_class("ELEC_BIGBLOCK") && gekko::far_world::far_class("ELEC_BOMB") &&
                    gekko::far_world::far_class("BREAK_BLAST"),
                "(I) an ELEC far class is not far");
        const u64 spawns_before = gekko::far_world::stats().far_spawns;
        on.pass(400.0f);
        require(gekko::far_world::stats().far_spawns == spawns_before, "(I) an entity without a host view beyond 8x range");
        ::far_world::HostView view;
        view.valid = true;
        view.horizon = 50000.0f;
        ::far_world::publish_view(0, view);
        on.pass(400.0f);
        require(gekko::far_world::stats().far_spawns == spawns_before, "(I) an entity before the switch table exists");
        m.write32(kSwitchHolderCache, kSwitchHolder);
        m.write32(kSwitchHolder, kSwitchTable);
        m.write32(kSwitchTable + 6u * 8u, 1u);
        on.pass(400.0f);
        require(gekko::far_world::stats().far_spawns == spawns_before, "(I) an entity while switch[link] == 1");
        m.write32(kSwitchTable + 6u * 8u, 0u);
        on.pass(400.0f);
        require(gekko::far_world::stats().far_spawns == spawns_before + 1u && m.read32(on.slot(7u) + 0x0Cu) == 0u &&
                    on.flags(7u) == 1u,
                "(I) no inert entity at the horizon with the switch closed");
        m.write32(kSwitchTable + 6u * 8u, 1u);
        on.pass(400.0f);
        require(gekko::far_world::stats().switch_ends == 1u, "(I) the entity did not end when its switch became 1");
        m.write32(kSwitchTable + 6u * 8u, 0u);
        on.pass(400.0f);
        require(gekko::far_world::stats().far_spawns == spawns_before + 2u, "(I) the entity was not built again");
        far_world_hook::point_land_shown = [](const float*) { return false; };
        on.pass(400.0f);
        require(gekko::far_world::stats().region_ends == 1u, "(I) the land gate did not end the entity");
        on.pass(400.0f);
        require(gekko::far_world::stats().far_spawns == spawns_before + 2u, "(I) an entity while its land is not shown");
        far_world_hook::point_land_shown = nullptr;
        ::far_world::clear_views();

        std::printf("far world activation: one entity per entry - inert (no bind, flag, collider, task parent, "
                    "game-heap allocation or random draw) until orig_seen, activated in place (bound, linked, registered, "
                    "flagged) at orig_seen, deactivated (not destroyed) at the range leave and activated again; enemies "
                    "and SPRING never far\n");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
}
