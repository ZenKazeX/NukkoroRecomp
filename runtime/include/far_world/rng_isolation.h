#pragma once

// Far World W-B: randomness isolation (docs/far-world/ARCHITECTURE.md 2.3, WB_NOTES.md).
//
// The game has one random generator, an MT19937 object at 0x805E1894 (seed 0xBADED9A7), reached only through four
// wrappers: 0x8040FAE0 int(n), 0x8040FCD0 range(a, b), 0x8040FD48 and 0x8040FEE0 unit. Every wrapper ends in one of
// two cores that take the generator object in r3 and return a float in f1: 0x8040FB60 = single(2^-32 * u) and
// 0x8040FD70 = single(K * u) (K = [0x8051B638], 1 / (2^32 - 1)), u the tempered 32-bit output.
//
// Far World on: each wrapper call is classified at its entry by who makes it; the core then either runs the
// original (the global generator, consumed as before) or returns the same function of a 32-bit value from a KEYED,
// COUNTER-BASED stream (SplitMix64 of the key and the draw counter) without touching the global generator:
//  * effects (the effect system's random slot 0x80028754 -> 0x8040FEE0): one stream;
//  * the enemy display damage shake (0x801A11CC, 0x801A11E4) and RainEffect (0x800D5478, 0x800D54AC, 0x800D54D8):
//    one stream each;
//  * an entity: draws made inside a layout spawn (its constructor, under 0x800CA8D8) or inside an enemy's start-up /
//    per-frame update (0x801A7280, 0x801A6EB8): a stream keyed by (stage, slot, life, phase FAR / NEAR); the NEAR
//    counter starts at 0 at the original spawn moment;
//  * everything else (the player, cameras, system, other gadgets, bosses): the global generator, as in the original.
// The streams depend only on the stage, the entry and the order of the entity's own draws, so the run is
// deterministic and far content cannot shift the player's or the system's random sequence.

#include "gekko/types.h"

namespace gekko {
class Cpu;
}

namespace gekko::far_world::rng {

enum class Kind : u8 { Global = 0, Effect = 1, Shake = 2, Rain = 3, EntityFar = 4, EntityNear = 5 };

struct Source {
    Kind kind = Kind::Global;
    u32 slot = 0;
    u32 life = 0;
};

// Classifies a call of a wrapper at its entry (registers as the caller set them). Supplied by the entity range.
using Classifier = Source (*)(Cpu& c);

void install(Cpu& cpu, Classifier classify);
void reset(u32 stage) noexcept;  // a new stage's layout: every stream starts again

// The value a stream gives for its next draw (exposed for the contract test).
u32 keyed_value(u32 stage, const Source& source, u32 counter) noexcept;

struct Stats {
    u64 global = 0;
    u64 effect = 0;
    u64 shake = 0;
    u64 rain = 0;
    u64 entity_far = 0;
    u64 entity_near = 0;
};
const Stats& stats() noexcept;

}  // namespace gekko::far_world::rng
