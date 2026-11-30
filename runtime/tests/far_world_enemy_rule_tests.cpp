// liveness-roots: reference-interpreter-only
// Far World enemy split (docs/far-world/ENEMY_SPLIT.md, user 2026-11-30): world residency loads far, enemies and the
// objects coupled to them spawn and activate exactly as in the original game - no far life at all.
//
// Replaces far_world_start_rule_tests (rule R3, the lock-on hand-over of a far enemy at orig_seen): enemies no longer
// get a far life, so there is no hand-over left to test; the spec change is listed in ENEMY_SPLIT.md "Tests".
//
// The real Far World hooks (far_world/entity_range.cpp) run in the reference interpreter over hand-built layout
// entries in guest memory (the range owner's spawn test 0x800CA970 from TrySpawn, then Far World's policy):
//   (A) Far World on installs none of the former enemy hold hooks (registry, lock-on start, search cylinder, core
//       constructor / destructor, start-up, set task);
//   (B) a BK_SOLDIER entry beyond its authored range is NOT spawned (the old far range would have); inside its authored
//       range it is spawned by the original answer, as a near life;
//   (C) an ART GADGET entry beyond its authored range but inside the far range IS spawned (world residency stays far),
//       and its orig_seen comes when the original range would spawn it;
//   (D) a SPRING entry (target-list entry at construction, not proven neutral) keeps its authored range;
//   (E) the classification: every enemy-coupled class is never far; exactly the (a) and (b) classes are far;
//   (F) Far World off installs nothing.
#include "far_world/entity_range.h"
#include "far_world/far_world.h"
#include "gekko/cpu.h"
#include "gekko/guest_memory.h"
#include "gekko/native_object_range.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace gekko;

// Guest functions (the same addresses entity_range.cpp hooks or used to hook).
constexpr u32 kInRange = 0x800CA970u, kSpawnReturn = 0x800CA914u, kPass1P = 0x800CAC08u;
constexpr u32 kLayoutLoad = 0x800CBC54u, kHolderFadeIn = 0x80160004u;
constexpr u32 kFormerEnemyHooks[] = {
    0x801A9088u,  // lock-on / body collision / damage registration
    0x801A6C7Cu,  // search cylinder
    0x8018F80Cu,  // enemy core constructor
    0x8018ED64u,  // enemy core destructor
    0x801A7280u,  // AI start-up / update
    0x801A6EB8u,  // enemy set task
    0x801A2F60u,  // registry lookup
};
constexpr u32 kFrameCounter = 0x8057E7F0u;

// Test objects.
constexpr u32 kManager = 0x81000000u, kSlots = 0x81001000u, kFactoryTable = 0x81020200u, kFactories = 0x81020300u;
constexpr u32 kNames = 0x81020400u, kEye = 0x81020500u, kLink = 0x81050100u, kStack = 0x817E0000u;
constexpr const char* kClassNames[] = {"BK_SOLDIER", "ART GADGET", "SPRING"};
enum ClassIndex : u32 { kSoldier = 0, kGadget = 1, kSpring = 2 };

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void put_f32(GuestMemory& m, u32 at, float v) {
    u32 bits;
    std::memcpy(&bits, &v, sizeof bits);
    m.write32(at, bits);
}

class World {
public:
    World() : cpu_{memory_}, range_{cpu_} {
        memory_.write32(kManager + 0x14u, kFactoryTable);
        memory_.write32(kManager + 0x18u, kSlots);
        memory_.write32(kManager + 0x428u, 0u);
        for (u32 k = 0; k < 3u; ++k) {
            const u32 factory = kFactories + k * 0x10u, name = kNames + k * 0x20u;
            memory_.write32(kFactoryTable + k * 4u, factory);
            memory_.write32(factory, name);
            const std::string_view text = kClassNames[k];
            for (u32 i = 0; i < text.size(); ++i) memory_.write8(name + i, static_cast<u8>(text[i]));
            memory_.write8(name + static_cast<u32>(text.size()), 0u);
        }
        memory_.write32(kFrameCounter, 1u);
        cpu_.reset();
        range_.install();
        far_world::install(cpu_, range_, nullptr);  // no native layout pass: orig_seen through the pre-pass hook
    }

    Cpu& cpu() { return cpu_; }

    // One layout entry at (0, 0, 0), authored range 1000 (the far range of a far class: 8000).
    void entry(u32 index, ClassIndex cls) {
        const u32 entry = 0x81060000u + index * 0x100u, slot = kSlots + index * 0x20u;
        memory_.write32(slot, entry);
        memory_.write32(slot + 0x10u, cls);
        for (u32 k = 0; k < 3u; ++k) put_f32(memory_, entry + 4u * k, 0.0f);
        memory_.write32(entry + 0x18u, 1u);  // enabled, not live
        memory_.write8(entry + 0x23u, 10u);
    }
    void eye(float x) {
        put_f32(memory_, kEye, x);
        put_f32(memory_, kEye + 4u, 0.0f);
        put_f32(memory_, kEye + 8u, 0.0f);
    }
    void next_frame() { memory_.write32(kFrameCounter, memory_.read32(kFrameCounter) + 1u); }

    // TrySpawn's range test 0x800CA970 (the range owner, then Far World's policy). A spawn marks the entry live.
    bool spawn(u32 index) {
        Cpu& c = cpu_;
        const u32 slot = kSlots + index * 0x20u;
        c.gpr[1] = kStack;
        c.gpr[3] = kManager;
        c.gpr[4] = slot;
        c.gpr[5] = kEye;
        c.lr = kSpawnReturn;
        require(c.try_hle(kInRange), "the range owner did not serve 0x800CA970");
        if (c.gpr[3] == 0u) return false;
        const u32 entry = memory_.read32(slot);
        memory_.write32(entry + 0x18u, memory_.read32(entry + 0x18u) | 2u);
        return true;
    }

    // The layout manager's per-frame pass 0x800CAC08 (manager, eye): Far World's pre-pass hook reports orig_seen.
    void pass() {
        Cpu& c = cpu_;
        c.gpr[1] = kStack;
        c.gpr[3] = kManager;
        c.gpr[4] = kEye;
        c.lr = kLink;
        (void)c.try_hle(kPass1P);
    }

private:
    GuestMemory memory_;
    Cpu cpu_;
    NativeObjectRange range_;
};

}  // namespace

int main() {
    try {
        // (F) Far World off: nothing is installed (the original game).
        {
            GuestMemory memory;
            Cpu cpu{memory};
            NativeObjectRange range{cpu};
            far_world::g_enabled = false;
            far_world::install(cpu, range, nullptr);
            require(!cpu.has_hle(kLayoutLoad) && !cpu.has_hle(kHolderFadeIn) && !cpu.has_hle(kPass1P),
                    "(F) Far World off installed a hook");
        }

        // (E) The classification.
        for (const char* name : {"GUN_SOLDIER", "GUN_BEETLE", "GUN_BIGFOOT", "GUN_ROBOT", "BK_GIANT", "BK_SOLDIER",
                                 "BK_WINGLARGE", "BK_WINGSMALL", "BK_WORM", "BK_LARVA", "BK_CHAOS", "BK_NINJA",
                                 "EGG_PAWN", "EGG_PIERROT", "EGG_SHADOWANDROID", "BLACK_DOOM", "EGG_LASTMECH",
                                 "SET GENERATOR", "BA GUNSHIP", "EggFleet", "SET_VEHICLE", "WATCH CAMERA"}) {
            require(far_world::class_category(name) == far_world::Category::EnemyCoupled,
                    std::string("(E) not classed enemy-coupled: ") + name);
            require(!far_world::far_class(name), std::string("(E) an enemy-coupled class is far: ") + name);
        }
        int far_count = 0;
        for (const char* name : {"ART WORK", "ART WORK ZONE", "ART GADGET", "ART GADGET ZONE", "STICK", "JUMP_BOARD",
                                 "DASHPANEL", "SAVEPOINT"}) {
            require(far_world::far_class(name), std::string("(E) a world / gadget class is not far: ") + name);
            ++far_count;
        }
        require(far_count == 8, "(E) the far classes");
        for (const char* name : {"SPRING", "HINTRING", "RING", "CONTAINER", "an unknown name"})
            require(far_world::class_category(name) == far_world::Category::Original && !far_world::far_class(name),
                    std::string("(E) not kept at the original range: ") + name);
        require(far_world::class_category("PARTICLE") == far_world::Category::LocalVolume &&
                    !far_world::far_class("PARTICLE"),
                "(E) PARTICLE");

        far_world::g_enabled = true;
        World w;
        const far_world::Stats before = far_world::stats();

        // (A) No enemy hold hook.
        for (const u32 address : kFormerEnemyHooks) {
            char text[64];
            std::snprintf(text, sizeof text, "(A) Far World on hooked 0x%08X", address);
            require(!w.cpu().has_hle(address), text);
        }

        // (B) An enemy: the original range only.
        w.entry(5u, kSoldier);
        w.eye(2000.0f);  // beyond the authored 1000, inside the old far range (4000 / 8000)
        require(!w.spawn(5u), "(B) an enemy beyond its authored range was spawned");
        require(far_world::stats().far_spawns == before.far_spawns, "(B) an enemy got a far spawn");
        w.next_frame();
        w.pass();
        w.eye(900.0f);
        require(w.spawn(5u), "(B) an enemy inside its authored range was not spawned");
        require(far_world::stats().near_spawns == before.near_spawns + 1u, "(B) the enemy spawn was not a near spawn");
        require(far_world::stats().far_spawns == before.far_spawns, "(B) the enemy spawn was a far spawn");

        // (C) A gadget: far residency.
        w.entry(6u, kGadget);
        w.eye(2000.0f);
        w.next_frame();
        w.pass();
        require(w.spawn(6u), "(C) the far range did not spawn the ART GADGET");
        require(far_world::stats().far_spawns == before.far_spawns + 1u, "(C) the gadget spawn was not a far spawn");
        w.next_frame();
        w.pass();
        require(far_world::stats().orig_seen == before.orig_seen, "(C) orig_seen before the original range");
        w.eye(500.0f);
        w.next_frame();
        w.pass();
        require(far_world::stats().orig_seen == before.orig_seen + 1u, "(C) orig_seen was not reported");

        // (D) SPRING: its authored range.
        w.entry(7u, kSpring);
        w.eye(2000.0f);
        w.next_frame();
        w.pass();
        require(!w.spawn(7u), "(D) a SPRING beyond its authored range was spawned");

        std::printf("far world enemy split: enemies and SPRING keep the original range (no far spawn), the ART GADGET "
                    "loads far with its orig_seen at the original range, no enemy hold hook installed; off installs "
                    "nothing\n");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
}
