// Far World W-B: randomness isolation. Contract and evidence: include/far_world/rng_isolation.h, WB_NOTES.md.

#include "far_world/rng_isolation.h"

#include <cstring>
#include <unordered_map>

#include "gekko/cpu.h"

namespace gekko::far_world::rng {

namespace {

// The four wrappers (each sets r3 = the generator object and calls a core) and the two cores.
constexpr u32 kWrapperInt = 0x8040FAE0u;
constexpr u32 kWrapperRange = 0x8040FCD0u;
constexpr u32 kWrapperFD48 = 0x8040FD48u;
constexpr u32 kWrapperUnit = 0x8040FEE0u;
constexpr u32 kCoreScaled32 = 0x8040FB60u;  // f1 = single(2^-32 * u)
constexpr u32 kCoreScaledK = 0x8040FD70u;   // f1 = single([0x8051B638] * u)
constexpr u32 kGenerator = 0x805E1894u;     // the game's one MT19937 object (data)
constexpr u32 kCoreKHigh = 0x8051B638u;     // the double K of 0x8040FD70 (data)
constexpr double kTwoPowMinus32 = 2.3283064365386963e-10;

Classifier g_classify = nullptr;
Source g_pending{};                 // set by a wrapper's entry, consumed by its core
bool g_pending_set = false;
u32 g_stage = 0;
std::unordered_map<u64, u32> g_counters;  // draw counter per stream key
Stats g_stats;

u64 splitmix64(u64 x) noexcept {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

u64 stream_key(u32 stage, const Source& s) noexcept {
    // kind in the top byte; entity streams add slot (11 bits used of 16) and life (24 bits).
    u64 key = (static_cast<u64>(static_cast<u8>(s.kind)) << 56) ^ (static_cast<u64>(stage & 0xFFFFu) << 40);
    if (s.kind == Kind::EntityFar || s.kind == Kind::EntityNear)
        key ^= (static_cast<u64>(s.slot & 0xFFFFu) << 24) ^ static_cast<u64>(s.life & 0xFFFFFFu);
    return key;
}

void return_f32(Cpu& c, float value) {
    const double wide = static_cast<double>(value);
    u64 bits;
    std::memcpy(&bits, &wide, sizeof(bits));
    c.fpr[1].bits[0] = bits;
    c.fpr[1].bits[1] = bits;
}

u32 draw(const Source& s) {
    const u64 key = stream_key(g_stage, s);
    u32& counter = g_counters[key];
    const u32 value = keyed_value(g_stage, s, counter);
    ++counter;
    switch (s.kind) {
        case Kind::Effect: ++g_stats.effect; break;
        case Kind::Shake: ++g_stats.shake; break;
        case Kind::Rain: ++g_stats.rain; break;
        case Kind::EntityFar: ++g_stats.entity_far; break;
        case Kind::EntityNear: ++g_stats.entity_near; break;
        case Kind::Global: break;
    }
    return value;
}

// A core: serves the call from the pending stream, or declines (the original runs on the global generator).
bool serve_core(Cpu& c, double scale) {
    const Source s = g_pending;
    const bool set = g_pending_set;
    g_pending_set = false;
    if (!set || s.kind == Kind::Global || c.gpr[3] != kGenerator) {
        ++g_stats.global;
        return false;
    }
    const u32 u = draw(s);
    // fsub of the 0x4330 magic gives (double)u exactly; fmul in double; frsp.
    return_f32(c, static_cast<float>(scale * static_cast<double>(u)));
    return true;
}

}  // namespace

u32 keyed_value(u32 stage, const Source& source, u32 counter) noexcept {
    const u64 key = splitmix64(stream_key(stage, source) ^ 0x5348414457464152ull);  // "SHADWFAR"
    return static_cast<u32>(splitmix64(key + static_cast<u64>(counter) * 0xD1B54A32D192ED03ull) >> 32);
}

const Stats& stats() noexcept { return g_stats; }

void reset(u32 stage) noexcept {
    g_stage = stage;
    g_counters.clear();
    g_pending_set = false;
}

void install(Cpu& cpu, Classifier classify) {
    g_classify = classify;
    for (const u32 wrapper : {kWrapperInt, kWrapperRange, kWrapperFD48, kWrapperUnit}) {
        cpu.install_hle(wrapper, [](Cpu& c) {
            g_pending = g_classify(c);
            g_pending_set = true;
            return false;  // the wrapper's own body runs; its core consumes the classification
        }, "far world: random wrapper (classify the caller)");
    }
    cpu.install_hle(kCoreScaled32, [](Cpu& c) { return serve_core(c, kTwoPowMinus32); },
                    "far world: random core 0x8040FB60 (keyed streams)");
    cpu.install_hle(kCoreScaledK, [](Cpu& c) {
        const u64 bits = (static_cast<u64>(c.mem_read32(kCoreKHigh)) << 32) | c.mem_read32(kCoreKHigh + 4u);
        double k;
        std::memcpy(&k, &bits, sizeof(k));
        return serve_core(c, k);
    }, "far world: random core 0x8040FD70 (keyed streams)");
}

}  // namespace gekko::far_world::rng
