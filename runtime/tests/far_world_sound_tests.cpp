// liveness-roots: reference-interpreter-only
// Far World sound fix (docs/distance-streaming/sound-fix/README.md): an entity Far World spawned beyond its authored
// range makes no sound-effect request until the original game would have spawned it (orig_seen).
//
// The bug this guards: in Sky Troops (stage 402) the far ART GADGETs register looping emitters (0x801D41F8, owner =
// the object) whose per-frame flush 0x801D4650 asks Play3D 0x801D5764 for every one of them. More looping owners than
// the 32 normal channels made the allocator steal channels every frame (71,272 starts for 71,389 requests, 18 one-shots
// finished in the stage), so every other sound effect was cut off at once: only music and voices were heard.
//
// The real Far World W-B hooks (far_world/entity_range.cpp) and the real native SE manager owners run over a
// hand-built layout entry, slot and gadget object in guest memory:
//   (A) a prop spawned by the far range: its Play3D / PlayFlags / PlaySimple requests (owner = the object, bound to
//       its slot) and its base update's motion-event sound (owner 0, the object in r31) are held - result 0, counted in Report::far_held only (not a request, no lookup, no channel);
//   (B) the same entity once the original range would have spawned it (orig_seen): its requests reach the manager;
//   (C) a request whose owner is not a far life (another object, no owner) is never held;
//   (D) a prop spawned by the ORIGINAL range is not held while the original keeps it;
//   (F) any prop alive beyond the original's out-of-range radius (released there by the original, kept by Far World's
//       far leave range) is held - the Sky Troops mute after Eggman's arrival: such props' looping emitters filled the
//       32 channels with priority-2 loops, so no priority-1 one-shot found a channel;
//   (E) Far World off: no filter is installed (the original game).
#include "far_world/entity_range.h"
#include "far_world/far_world.h"
#include "gekko/cpu.h"
#include "gekko/guest_memory.h"
#include "gekko/native_gcax_midi.h"
#include "gekko/native_object_range.h"
#include "gekko/native_se_manager.h"
#include "gekko/native_sound_tables.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <string>

namespace {
using namespace gekko;

// Guest functions (the same addresses entity_range.cpp hooks).
constexpr u32 kInRange = 0x800CA970u, kSpawnReturn = 0x800CA914u, kPass1P = 0x800CAC08u;
constexpr u32 kFrameCounter = 0x8057E7F0u;
constexpr u32 kBaseUpdateEventReturn = 0x800E5508u;  // after the gadget base update's PlayFlags (motion event, owner 0)

// Test objects.
constexpr u32 kManager = 0x81000000u, kSlots = 0x81001000u, kFactoryTable = 0x81020200u, kFactory = 0x81020300u;
constexpr u32 kName = 0x81020400u, kEye = 0x81020500u, kLink = 0x81050100u, kStack = 0x817E0000u;
constexpr u32 kSeManager = 0x81070000u, kChannels = 0x81071000u, kPosition = 0x81072000u;
constexpr u32 kOther = 0x81073000u;  // an object that is not a far life (its +0x28 is no slot)
// The small-data area (r13) the original out-of-range test reads: its margin (+0x3270, 50.0f) and the player list
// (+0x2B34 -> {+8 count, +0xC data -> 8-byte elements, object at +0}; the object's position at +8).
constexpr u32 kSda = 0x81080000u, kPlayerList = 0x81090000u, kPlayerData = 0x81090100u, kPlayer = 0x81090200u;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void put_f32(GuestMemory& m, u32 at, float v) {
    u32 bits;
    std::memcpy(&bits, &v, sizeof bits);
    m.write32(at, bits);
}

// One ART GADGET layout entry at (0, 0, 0), authored range 1000 (far range 8000 with props_scale 8), and its object:
// object +0x28 = the slot, slot +0x0C = the object (Slot_Bind), as the game's factory create leaves them.
struct Prop {
    u32 index, entry, object;
};
Prop make_prop(GuestMemory& m, u32 index) {
    const u32 base = 0x81060000u + index * 0x1000u;
    Prop p{index, base, base + 0x400u};
    const u32 slot = kSlots + index * 0x20u;
    m.write32(slot, p.entry);
    m.write32(slot + 0x10u, 0u);  // factory index 0: ART GADGET
    for (u32 k = 0; k < 3u; ++k) put_f32(m, p.entry + 4u * k, 0.0f);
    m.write32(p.entry + 0x18u, 3u);  // enabled | live
    m.write8(p.entry + 0x23u, 10u);  // authored range 1000
    return p;
}

class World {
public:
    World() : cpu_{memory_}, range_{cpu_} {
        memory_.write32(kManager + 0x14u, kFactoryTable);
        memory_.write32(kManager + 0x18u, kSlots);
        memory_.write32(kManager + 0x428u, 0u);
        memory_.write32(kFactoryTable, kFactory);
        memory_.write32(kFactory, kName);
        const char name[] = "ART GADGET";
        for (u32 i = 0; i < sizeof name; ++i) memory_.write8(kName + i, static_cast<u8>(name[i]));
        // The SE manager: 43 free channels, no sound tables (a request that reaches the lookup returns 0 there, after
        // it is counted), gates clear.
        memory_.write32(kSeManager + 4u, kChannels);
        memory_.write32(kSeManager + 8u, 0u);
        memory_.write32(kSeManager + 0x14u, 0u);
        for (u32 k = 0; k < 3u; ++k) put_f32(memory_, kPosition + 4u * k, 0.0f);
        memory_.write32(kOther + 0x28u, 0x12345678u);
        memory_.write32(kFrameCounter, 1u);
        put_f32(memory_, kSda + 0x3270u, 50.0f);
        memory_.write32(kSda + 0x2B34u, kPlayerList);
        memory_.write32(kPlayerList + 8u, 1u);
        memory_.write32(kPlayerList + 0xCu, kPlayerData);
        memory_.write32(kPlayerData, kPlayer);
        cpu_.reset();
        cpu_.gpr[13] = kSda;
        range_.install();
        far_world::install(cpu_, range_, nullptr);
    }

    GuestMemory& memory() { return memory_; }
    // The camera's eye and the player stand at (x, 0, 0).
    void eye(float x) {
        for (u32 at : {kEye, kPlayer + 8u}) {
            put_f32(memory_, at, x);
            put_f32(memory_, at + 4u, 0.0f);
            put_f32(memory_, at + 8u, 0.0f);
        }
    }
    void next_frame() { memory_.write32(kFrameCounter, memory_.read32(kFrameCounter) + 1u); }

    // TrySpawn's range test 0x800CA970 (the range owner, then Far World's policy); the factory create binds the
    // object to the slot.
    bool spawn(const Prop& p) {
        Cpu& c = cpu_;
        const u32 slot = kSlots + p.index * 0x20u;
        c.gpr[1] = kStack;
        c.gpr[3] = kManager;
        c.gpr[4] = slot;
        c.gpr[5] = kEye;
        c.lr = kSpawnReturn;
        require(c.try_hle(kInRange), "the range owner did not serve 0x800CA970");
        if (c.gpr[3] == 0u) return false;
        memory_.write32(slot + 0x0Cu, p.object);
        memory_.write32(p.object + 0x28u, slot);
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

    // The three request owners as the flush 0x801D4650 and the objects call them (r6 = the owner word).
    u32 play_3d(u32 owner) {
        set_request(owner);
        cpu_.gpr[7] = 1u;     // positional
        cpu_.gpr[8] = 0u;     // volume
        cpu_.gpr[9] = 2u;     // duration (the flush's li r9,2)
        se_manager::serve_play_3d(cpu_, services_);
        return cpu_.gpr[3];
    }
    u32 play_flags(u32 owner) {
        set_request(owner);
        cpu_.gpr[7] = 1u;
        se_manager::serve_play_flags(cpu_, services_);
        return cpu_.gpr[3];
    }
    // The gadget base update's motion-event sound: PlayFlags with owner 0, called from inside 0x800E5280 with the
    // object in r31.
    u32 play_event(u32 object) {
        set_request(0u);
        cpu_.lr = kBaseUpdateEventReturn;
        cpu_.gpr[31] = object;
        cpu_.gpr[7] = 1u;
        se_manager::serve_play_flags(cpu_, services_);
        cpu_.gpr[31] = 0u;
        return cpu_.gpr[3];
    }
    u32 play_simple(u32 owner) {
        cpu_.gpr[1] = kStack;
        cpu_.lr = kLink;
        cpu_.gpr[3] = kSeManager;
        cpu_.gpr[4] = 0x733Du;
        cpu_.gpr[5] = 0u;
        cpu_.gpr[6] = owner;
        se_manager::serve_play_simple(cpu_, services_);
        return cpu_.gpr[3];
    }
    const se_manager::Report& report() const { return report_; }

private:
    void set_request(u32 owner) {
        cpu_.gpr[1] = kStack;
        cpu_.lr = kLink;
        cpu_.gpr[3] = kSeManager;
        cpu_.gpr[4] = 0x733Du;  // a Sky Troops emitter id
        cpu_.gpr[5] = kPosition;
        cpu_.gpr[6] = owner;
    }
    GuestMemory memory_;
    Cpu cpu_;
    NativeObjectRange range_;
    se_manager::Report report_{};
    gcax_midi::Report midi_{};
    sound_tables::Report tables_{};
    se_manager::Services services_{report_, midi_, tables_};
};

}  // namespace

int main() {
    try {
        // (E) Far World off: no filter (the original game).
        {
            GuestMemory memory;
            Cpu cpu{memory};
            NativeObjectRange range{cpu};
            far_world::g_enabled = false;
            far_world::install(cpu, range, nullptr);
            require(se_manager::far_request_filter == nullptr, "(E) Far World off installed the sound filter");
        }

        far_world::g_enabled = true;
        World w;
        require(se_manager::far_request_filter != nullptr, "Far World on did not install the sound filter");
        GuestMemory& m = w.memory();

        // (A) A prop beyond its authored range (eye at 2000) but inside the far range: held.
        const Prop far = make_prop(m, 7u);
        w.eye(2000.0f);
        w.pass();
        require(w.spawn(far), "(A) the far range did not spawn the prop");
        const far_world::Stats before = far_world::stats();
        for (int f = 0; f < 3; ++f) {
            require(w.play_3d(far.object) == 0u, "(A) Play3D of a far life returned a channel");
            require(w.play_flags(far.object) == 0u, "(A) PlayFlags of a far life returned 1");
            require(w.play_simple(far.object) == 0u, "(A) PlaySimple of a far life returned 1");
            require(w.play_event(far.object) == 0u, "(A) the base update's event sound of a far life returned 1");
            w.next_frame();
            w.pass();
        }
        require(w.report().far_held == 12u, "(A) the far life's requests were not all held");
        require(w.report().requests == 0u, "(A) a held request reached the manager (counted as a request)");
        require(w.report().started == 0u && w.report().kept_alive == 0u, "(A) a held request touched a channel");
        require(far_world::stats().sounds_held == before.sounds_held + 12u, "(A) Far World did not count the holds");

        // (C) Owners that are not far lives: another object, and no owner at all.
        require(w.play_3d(kOther) == 0u, "(C) Play3D with no tables returned a channel");
        require(w.play_flags(0u) == 0u, "(C) PlayFlags with no tables returned 1");
        require(w.report().far_held == 12u, "(C) a request of an owner that is no far life was held");
        require(w.report().requests == 2u, "(C) the requests of other owners did not reach the manager");

        // (B) The hand-over: the eye comes inside the authored range, the pass reports orig_seen; from then on the
        // entity is the original's and so are its requests.
        w.eye(500.0f);
        w.next_frame();
        w.pass();
        require(far_world::stats().orig_seen == before.orig_seen + 1u, "(B) orig_seen was not reported");
        (void)w.play_3d(far.object);
        (void)w.play_flags(far.object);
        (void)w.play_simple(far.object);
        (void)w.play_event(far.object);
        require(w.report().far_held == 12u, "(B) a request after orig_seen was held");
        require(w.report().requests == 6u, "(B) the requests after orig_seen did not reach the manager");

        // (D) A prop the original range spawns (the eye inside its authored range): never held.
        const Prop near = make_prop(m, 9u);
        w.next_frame();
        w.pass();
        require(w.spawn(near), "(D) the original range did not spawn the prop");
        (void)w.play_3d(near.object);
        require(w.report().far_held == 12u, "(D) a request of a near spawn was held");
        require(w.report().requests == 7u, "(D) the near spawn's request did not reach the manager");

        // (F) The player walks away: beyond the original's out-of-range radius (1000 + 50) the original releases the
        // prop, Far World keeps it (its far leave radius is 8000 x 1.1 + 50), and its requests are held - near spawn
        // and far spawn after orig_seen alike. Back inside, they pass again.
        const far_world::Stats before_f = far_world::stats();
        w.eye(1060.0f);
        (void)w.play_3d(near.object);
        (void)w.play_3d(far.object);
        (void)w.play_event(near.object);
        require(w.report().far_held == 15u, "(F) the requests of entities the original has released were not held");
        require(w.report().requests == 7u, "(F) a request of an entity the original has released reached the manager");
        require(far_world::stats().sounds_held_beyond == before_f.sounds_held_beyond + 3u,
                "(F) Far World did not count the holds past the original's release");
        w.eye(1040.0f);  // inside 1050: the original keeps the prop
        (void)w.play_3d(near.object);
        (void)w.play_3d(far.object);
        require(w.report().far_held == 15u, "(F) a request inside the original's out-of-range radius was held");
        require(w.report().requests == 9u, "(F) the requests inside the original's radius did not reach the manager");

        std::printf("far world sound: 12 requests of a far life held before orig_seen (no request, no channel), its "
                    "requests pass after orig_seen; other owners never held; any prop beyond the original's release held; off installs nothing\n");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
}
