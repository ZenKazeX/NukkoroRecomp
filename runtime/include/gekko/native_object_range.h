#pragma once

// The layout objects' range - where the game spawns them - served natively,
// exactly as the original decides it.
//
// Every stage's set layout (stgNNNN_cmn/_nrm/_hrd/_ds1.dat, "sky2") gives each
// object an authored range byte (entry +0x23, 2..30 on Westopolis). The layout
// manager (0x800CAA2C two players / 0x800CAC08 one, each frame) spawns a
// dormant object when a player is within that range and asks a live one to
// leave once every player is outside it. Contract and original-code evidence:
// docs/DRAW_DISTANCE.md.
//
// The four guest functions that define the range, owned here:
//  * 0x800CA970 in_range(manager, slot, point): an entry flagged 0x80800 is
//    always in range; otherwise |entry.position - point|^2 <= (100 * range)^2
//    (single precision; NaN is out of range).
//  * 0x800C9D54 out_of_range(slot): 0 for an entry flagged 0x800; otherwise
//    1 iff every player's |position - entry.position|^2 is not below
//    (100 * range + margin)^2 (0x80169FC8; margin r13+0x3270, 50 from the
//    static initialiser 0x800CA324; two players when 0x8057E760+0xB2 != 0).
//  * 0x800C9D20 range_radius(slot) -> f1 = 100 * range + 100.
//  * 0x800CA200 range(slot, float* out): *out = 100 * range.
//
// The range is gameplay: what is alive, what thinks, what the game's heap
// holds. It stays the original's, bit for bit. Seeing farther is the native
// renderer's job (the far-object proxies, docs/DRAW_DISTANCE.md), not a
// larger range.

#include <cstddef>
#include <string>

#include "gekko/types.h"

namespace gekko {

class Cpu;

class NativeObjectRange {
public:
    explicit NativeObjectRange(Cpu& cpu) noexcept : cpu_(cpu) {}

    void install();

    struct Address {
        u32 address;
        const char* name;
    };
    static const Address* addresses(std::size_t& count) noexcept;

    // Told of each spawn the range admits (the layout entry and its type's
    // factory) and of the next range test, which the manager makes once that
    // spawn's factory has returned: everything the game created in between
    // belongs to the spawned object.
    class Listener {
    public:
        virtual ~Listener() = default;
        virtual void spawn_opened(u32 entry, u32 factory) = 0;
        virtual void range_tested() = 0;
    };
    void set_listener(Listener* listener) noexcept { listener_ = listener; }

    // Far World (docs/far-world/ARCHITECTURE.md 2.2): the seam through which the far entity range takes part in the
    // spawn and leave decisions. Unset (the default, and always with Far World off) the four functions above are the
    // original's, unchanged.
    class FarPolicy {
    public:
        virtual ~FarPolicy() = default;
        // The spawn test of 0x800CA8D8 (manager, slot, entry, point): `within` is the original answer (flag 0x80800
        // included). Returns the answer the spawn uses.
        virtual bool spawn_test(Cpu& c, u32 manager, u32 slot, u32 entry, u32 point, bool within) = 0;
        // A leave test 0x800C9D54 of `slot`: true when the policy decides it (`out` is then the answer), false to
        // keep the original test.
        virtual bool leave_test(Cpu& c, u32 slot, u32 entry, bool& out) = 0;
    };
    void set_far_policy(FarPolicy* policy) noexcept { far_ = policy; }

    // 0x80169FC8's test, shared with the far range: true when every measured player's |position - pos|^2 is not
    // below `limit` (pos = an entry's position). False with `error` set when the player list cannot be read (the
    // original stops in its assert there); `out` is then unspecified.
    static bool every_player_outside(Cpu& c, const float pos[3], float limit, bool& out, std::string& error);
    // The original single-precision |a - b|^2 (0x8040DE54 then 0x8040DF7C).
    static float distance_squared(const float a[3], const float b[3]) noexcept;

    struct Stats {
        u64 spawn_tests = 0;     // in_range from the spawn path (0x800CA8D8)
        u64 spawns = 0;          // ... that admitted the object
        u64 leave_tests = 0;     // in_range from the despawn paths
        u64 leaves = 0;          // ... that found the object out of range
        u64 always_in_range = 0; // entries flagged 0x80800
        u64 out_of_range_tests = 0;
        u64 radius_reads = 0;    // 0x800C9D20 + 0x800CA200
    };
    const Stats& stats() const noexcept { return stats_; }

    // The owners' handlers, for another native owner that calls these functions from the original's call sites
    // (NativeSetManager's pass): r3.. hold the arguments, LR the return site the caller passes (the spawn bookkeeping
    // keys on it); the result is left in r3 (f1 for the radius), exactly as the installed handler leaves it.
    void serve_in_range(Cpu& c) { in_range(c); }
    // True when a listener or a Far World policy takes part in the range tests (their answers or bookkeeping then
    // depend on each call, so a caller must make every call).
    bool observed() const noexcept { return listener_ != nullptr || far_ != nullptr; }
    void serve_out_of_range(Cpu& c) { out_of_range(c); }

    // The original arithmetic, exposed for the tests.
    static float in_range_limit(u32 range_byte) noexcept;
    static float out_of_range_radius(u32 range_byte, float margin) noexcept;

private:
    void in_range(Cpu& c);
    void out_of_range(Cpu& c);
    void range_radius(Cpu& c);
    void range(Cpu& c);

    Cpu& cpu_;
    Listener* listener_ = nullptr;
    FarPolicy* far_ = nullptr;
    Stats stats_{};
};

}  // namespace gekko
