// liveness-roots: reference-interpreter-only
// Far World rule R3 (distance-streaming-re r2-01 section 1.7; docs/distance-streaming/integration-fixes/README.md):
// an enemy's lock-on / body collision / damage registration 0x801A9088 is made exactly ONCE per far life, also when
// the orig_seen hand-over finds its AI start-up still in state 3 (the appear gate holding it hidden).
//
// The real Far World W-B hooks (far_world/entity_range.cpp) run in the reference interpreter over a hand-built layout
// entry, enemy core, status and start-up task in guest memory:
//   * 0x801A9088 is a stand-in that counts its runs in a guest word (lwz / addi / stw / blr);
//   * the search cylinder 0x801A6C7C is a stand-in that answers "inside" (li r3,1 / blr), so the only thing that keeps
//     the gate shut before orig_seen is Far World's cylinder hold;
//   * the start-up 0x801A7280 states 3 and 4 are modelled here exactly as 0x801A7434 .. 0x801A74AC does them: state 3
//     calls the gate (here: the cylinder through guest_call, as an OFFSETPOS gate does) and, once it reports the enemy
//     visible, stamps core+0xF8, calls status vt+0xC = 0x801A9088 and writes state 4; state 4 never calls it again.
// The hand-over is the pre-pass hook on 0x800CAC08 (the path without the native layout pass), the same activate() the
// native pass reaches through setobj::ExtendedRange::orig_seen.
//
// Cases: (A) a gated entry in state 3 at orig_seen: nothing at the hand-over, the start-up's own 3 -> 4 registers,
// total 1; (B) rule R2, a non-gated entry that reached state 4 while far: its call is held, made at orig_seen, total 1;
// (C) the guard: a second 0x801A9088 for the same far life is counted and not run; (D) Far World off installs nothing.
#include "far_world/entity_range.h"
#include "far_world/far_world.h"
#include "gekko/cpu.h"
#include "gekko/guest_memory.h"
#include "gekko/native_guest_call.h"
#include "gekko/native_object_range.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <string>

namespace {
using namespace gekko;

// Guest functions (the same addresses entity_range.cpp hooks).
constexpr u32 kInRange = 0x800CA970u, kSpawnReturn = 0x800CA914u, kInsideTrySpawn = 0x800CA900u;
constexpr u32 kPass1P = 0x800CAC08u, kEnemyCoreCtor = 0x8018F80Cu, kEnemyStart = 0x801A9088u;
constexpr u32 kCylinderTest = 0x801A6C7Cu, kEnemyStartup = 0x801A7280u;
constexpr u32 kBlockManager = 0x8051DFA8u, kFrameCounter = 0x8057E7F0u;

// Test objects.
constexpr u32 kManager = 0x81000000u, kSlots = 0x81001000u, kFactoryTable = 0x81020200u, kFactory = 0x81020300u;
constexpr u32 kName = 0x81020400u, kEye = 0x81020500u;
constexpr u32 kTbm = 0x81040000u, kBdt = 0x81041000u, kLandSlot = 0x81042000u;
constexpr u32 kCounter = 0x81050000u, kLink = 0x81050100u, kStack = 0x817E0000u;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void put_f32(GuestMemory& m, u32 at, float v) {
    u32 bits;
    std::memcpy(&bits, &v, sizeof bits);
    m.write32(at, bits);
}

// One layout entry and its enemy (core -> status -> holder -> core; start-up task -> holder; state at task+8).
struct Enemy {
    u32 index, entry, misc, core, holder, status, task;
};
Enemy make_enemy(GuestMemory& m, u32 index) {
    const u32 base = 0x81060000u + index * 0x1000u;
    Enemy e{index, base, base + 0x100u, base + 0x200u, base + 0x500u, base + 0x600u, base + 0x700u};
    const u32 slot = kSlots + index * 0x20u;
    m.write32(slot, e.entry);
    m.write32(slot + 0x10u, 0u);          // factory index 0: BK_SOLDIER
    put_f32(m, e.entry, 0.0f);            // position (0, 0, 0)
    put_f32(m, e.entry + 4u, 0.0f);
    put_f32(m, e.entry + 8u, 0.0f);
    m.write32(e.entry + 0x18u, 3u);       // enabled | live
    m.write8(e.entry + 0x23u, 10u);       // authored range 1000; far range 4000 (enemies_scale 4)
    m.write32(e.entry + 0x24u, 0x28u);    // misc size
    m.write32(e.entry + 0x28u, e.misc);
    m.write32(e.misc + 0x24u, 0u);        // AppearType 0: a W-B-eligible soldier entry
    m.write32(e.core + 4u, e.status);
    m.write32(e.status + 4u, e.holder);
    m.write32(e.holder, e.core);
    m.write32(e.task + 4u, e.holder);
    return e;
}

class World {
public:
    World() : cpu_{memory_}, range_{cpu_} {
        // 0x801A9088 stand-in: ++*(u32*)kCounter.  lis r4,0x8105 ; lwz r5,0(r4) ; addi r5,r5,1 ; stw r5,0(r4) ; blr
        put(kEnemyStart, {0x3C808105u, 0x80A40000u, 0x38A50001u, 0x90A40000u, 0x4E800020u});
        put(kCylinderTest, {0x38600001u, 0x4E800020u});  // the target is inside: li r3,1 ; blr
        memory_.write32(kManager + 0x14u, kFactoryTable);
        memory_.write32(kManager + 0x18u, kSlots);
        memory_.write32(kManager + 0x428u, 0u);
        memory_.write32(kFactoryTable, kFactory);
        memory_.write32(kFactory, kName);
        const char name[] = "BK_SOLDIER";
        for (u32 i = 0; i < sizeof name; ++i) memory_.write8(kName + i, static_cast<u8>(name[i]));
        // One resident landscape block around the origin (the ground rule).
        memory_.write32(kBlockManager, kTbm);
        memory_.write32(kTbm + 0x34u, kBdt);
        memory_.write32(kBdt + 0x40u, 1u);
        memory_.write32(kBdt + 0x44u, 0u);
        for (u32 k = 0; k < 3u; ++k) {
            put_f32(memory_, kBdt + 0x48u + k * 4u, -10000.0f);
            put_f32(memory_, kBdt + 0x54u + k * 4u, 10000.0f);
        }
        memory_.write32(kTbm + 0x588u, kLandSlot);
        memory_.write32(kLandSlot, 5u);
        memory_.write32(kFrameCounter, 1u);
        cpu_.reset();
        range_.install();
        far_world::install(cpu_, range_, nullptr);  // no native layout pass: orig_seen through the pre-pass hook
    }

    GuestMemory& memory() { return memory_; }
    Cpu& cpu() { return cpu_; }
    u32 registrations() { return memory_.read32(kCounter); }
    void eye(float x) {
        put_f32(memory_, kEye, x);
        put_f32(memory_, kEye + 4u, 0.0f);
        put_f32(memory_, kEye + 8u, 0.0f);
    }
    void next_frame() { memory_.write32(kFrameCounter, memory_.read32(kFrameCounter) + 1u); }

    // The layout manager's spawn test 0x800CA8D8 -> 0x800CA970 (the range owner, then Far World's policy), then the
    // factory's create: the core constructor inside the spawn extent.
    bool spawn(const Enemy& e) {
        Cpu& c = cpu_;
        c.gpr[1] = kStack;
        c.gpr[3] = kManager;
        c.gpr[4] = kSlots + e.index * 0x20u;
        c.gpr[5] = kEye;
        c.lr = kSpawnReturn;
        require(c.try_hle(kInRange), "the range owner did not serve 0x800CA970");
        if (c.gpr[3] == 0u) return false;
        c.gpr[3] = e.core;
        c.lr = kInsideTrySpawn;
        (void)c.try_hle(kEnemyCoreCtor);
        return true;
    }

    // One exec of the start-up 0x801A7280 in states 3 / 4. `gate_is_cylinder`: the appear gate asks the search
    // cylinder (an appear-gated entry); otherwise it reports the enemy visible at once (a non-gated class).
    void startup(const Enemy& e, bool gate_is_cylinder) {
        Cpu& c = cpu_;
        c.gpr[1] = kStack;
        c.gpr[3] = e.task;
        c.lr = kLink;
        (void)c.try_hle(kEnemyStartup);  // Far World's context hook (declines)
        if (memory_.read32(e.task + 8u) != 3u) return;
        bool visible = true;
        if (gate_is_cylinder) {
            u32 inside = 0;
            require(guest_call(c, kCylinderTest, kLink, {e.core + 0xA8u, kEye}, inside), "the cylinder test did not return");
            visible = inside != 0u;
        }
        if (!visible) return;
        memory_.write32(e.core + 0xF8u, memory_.read32(kFrameCounter));  // 0x801A7480 .. 0x801A7488
        u32 ignored = 0;
        require(guest_call(c, kEnemyStart, kLink, {e.status}, ignored), "0x801A9088 did not return");  // status vt+0xC
        memory_.write32(e.task + 8u, 4u);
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
    void put(u32 at, std::initializer_list<u32> words) {
        for (u32 w : words) {
            memory_.write32(at, w);
            at += 4u;
        }
    }
    GuestMemory memory_;
    Cpu cpu_;
    NativeObjectRange range_;
};

}  // namespace

int main() {
    try {
        // (D) Far World off: nothing is installed (the original game).
        {
            GuestMemory memory;
            Cpu cpu{memory};
            NativeObjectRange range{cpu};
            far_world::g_enabled = false;
            far_world::install(cpu, range, nullptr);
            require(!cpu.has_hle(kEnemyStart) && !cpu.has_hle(kCylinderTest),
                    "(D) Far World off installed a hook on 0x801A9088 or the cylinder");
        }

        far_world::g_enabled = true;
        World w;
        GuestMemory& m = w.memory();
        const far_world::Stats before = far_world::stats();

        // (A) An appear-gated entry, spawned by the far range, its start-up in state 3 (states 1 and 2 done: the misc
        // reader, AI init and display set up) while the target is far.
        const Enemy gated = make_enemy(m, 5u);
        w.eye(2000.0f);  // beyond the authored 1000, inside the far 4000
        require(w.spawn(gated), "(A) the far range did not spawn the entry");
        require(far_world::stats().far_spawns == before.far_spawns + 1u, "(A) the spawn was not a far spawn");
        m.write32(gated.task + 8u, 3u);
        for (int f = 0; f < 3; ++f) {
            w.pass();
            w.startup(gated, true);
            w.next_frame();
        }
        require(m.read32(gated.task + 8u) == 3u, "(A) the gate opened before orig_seen (the cylinder hold failed)");
        require(w.registrations() == 0u, "(A) 0x801A9088 ran before orig_seen");
        require(far_world::stats().cylinder_blocked >= before.cylinder_blocked + 3u, "(A) the cylinder was not held");
        // The hand-over: the target comes inside the authored range.
        w.eye(500.0f);
        w.pass();
        require(far_world::stats().orig_seen == before.orig_seen + 1u, "(A) orig_seen was not reported");
        require(far_world::stats().start_left_to_startup == before.start_left_to_startup + 1u,
                "(A) the hand-over did not see the start-up in state 3");
        require(w.registrations() == 0u,
                "(A) the orig_seen hand-over made 0x801A9088 for a start-up still in state 3 (rule R3)");
        // The start-up's own 3 -> 4, now that the cylinder answers: the single registration.
        w.startup(gated, true);
        require(m.read32(gated.task + 8u) == 4u, "(A) the start-up did not leave state 3 after orig_seen");
        require(w.registrations() == 1u, "(A) the start-up's own 3 -> 4 did not register");
        for (int f = 0; f < 3; ++f) {
            w.next_frame();
            w.pass();
            w.startup(gated, true);
        }
        require(w.registrations() == 1u, "(A) 0x801A9088 ran more than once across the hand-over");

        // (C) The guard: a second 0x801A9088 for the same far life (what B5 as first written would have produced) is
        // counted and not run.
        {
            Cpu& c = w.cpu();
            c.gpr[1] = kStack;
            u32 ignored = 0;
            require(guest_call(c, kEnemyStart, kLink, {gated.status}, ignored), "(C) 0x801A9088 did not return");
            require(w.registrations() == 1u, "(C) a second 0x801A9088 for the same far life ran");
            require(far_world::stats().start_repeats == before.start_repeats + 1u, "(C) the repeat was not counted");
        }

        // (B) Rule R2: a non-gated entry whose start-up reaches state 4 while far: its call is held and made at orig_seen.
        const u32 count_b = w.registrations();
        const Enemy plain = make_enemy(m, 6u);
        w.eye(2000.0f);
        w.next_frame();
        require(w.spawn(plain), "(B) the far range did not spawn the entry");
        m.write32(plain.task + 8u, 3u);
        w.pass();
        w.startup(plain, false);
        require(m.read32(plain.task + 8u) == 4u, "(B) the non-gated start-up did not reach state 4");
        require(w.registrations() == count_b, "(B) 0x801A9088 ran before orig_seen");
        require(far_world::stats().start_deferred == before.start_deferred + 1u, "(B) the start-up's call was not held");
        w.next_frame();
        w.eye(500.0f);
        w.pass();
        require(w.registrations() == count_b + 1u, "(B) the held 0x801A9088 was not made at orig_seen (rule R2)");
        for (int f = 0; f < 3; ++f) {
            w.next_frame();
            w.pass();
            w.startup(plain, false);
        }
        require(w.registrations() == count_b + 1u, "(B) 0x801A9088 ran more than once");
        require(far_world::stats().start_repeats == before.start_repeats + 1u, "(B) an unexpected repeat");

        std::printf("far world R3: gated entry in state 3 at orig_seen -> 1 registration (the start-up's own); R2 entry "
                    "-> 1 (made at orig_seen); a repeat is counted and not run; off installs nothing\n");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
}
