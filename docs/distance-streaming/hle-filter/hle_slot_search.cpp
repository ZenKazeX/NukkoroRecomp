// hle_slot_search: chooses Cpu::kHleSlotMul (runtime/include/gekko/cpu.h) for a set of installed hooks.
//
// Input files, any mix:
//   "HLEDUMP 0x80123456 <hits>"  an installed hook (the game prints them with SHADOW_HLE_DUMP=1). The union of all
//                                files is the hook set the slot function must separate.
//   "HLECALL 0x80123456 <calls>" the calls one tape made to a guest function entry, hooked or not (a profiling build
//                                with SHADOW_HLE_COUNT_CALLS=1, see README.md). Each file is one tape.
//   "SEPARATE 0x80123456"        a hard constraint: all SEPARATE addresses get distinct slots (gekko_core_tests
//                                installs sixteen real hooks and requires that none of them shares a slot).
//
// A slot holding two or more hooks is "shared": every call whose address hashes there, hooked or not, takes the
// out-of-line try_hle_slow and find_hle's scan. With HLECALL files the score is that cost: the calls that land in a
// shared slot, as a fraction of each tape's calls, summed over the tapes (so a short tape weighs as much as a long
// one). Without them it is the number of hooks in shared slots. Ties: fewer hooks in shared slots, fewer shared
// slots, the smaller multiplier.
//
// The candidates are a fixed splitmix64 sequence of odd multipliers, each thread takes every n-th one, and the
// per-thread bests are merged in the same total order, so the result does not depend on the thread count or timing.
// (Ranking by shared slots alone picks degenerate multipliers such as 0x3FFFFFFF, which put every hook into a handful
// of slots.)
//
// Build: cl /O2 /EHsc /std:c++20 hle_slot_search.cpp
// Run:   hle_slot_search <bits> <candidates> <threads> <file>...
//        hle_slot_search <bits> eval <multiplier> <file>...      (score one multiplier, list its shared slots)
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

struct Weighted {
    u32 address;
    u64 weight;  // calls per 10^12 of their tape, summed over the tapes
};

struct Score {
    u64 cost = ~0ull;       // weighted calls in shared slots (or 0 without HLECALL files)
    u32 crowded = ~0u;      // hooks that share their slot with another hook
    u32 shared = ~0u;
    u32 mul = 0;
    bool better_than(const Score& o) const {
        if (cost != o.cost) return cost < o.cost;
        if (crowded != o.crowded) return crowded < o.crowded;
        if (shared != o.shared) return shared < o.shared;
        return mul < o.mul;
    }
};

inline u32 slot_of(u32 a, u32 mul, unsigned bits) { return (a * mul) >> (32u - bits); }

// count[] is all zero on entry and on return (only the hooks' own slots are touched and reset).
Score score(const std::vector<u32>& hooks, const std::vector<Weighted>& calls, u32 mul, unsigned bits,
            std::vector<u16>& count, bool keep = false) {
    Score s{0, 0, 0, mul};
    for (const u32 a : hooks) {
        const u16 n = ++count[slot_of(a, mul, bits)];
        if (n == 2u) {
            ++s.shared;
            s.crowded += 2u;
        } else if (n > 2u) {
            ++s.crowded;
        }
    }
    if (s.shared != 0u) {
        for (const Weighted& w : calls)
            if (count[slot_of(w.address, mul, bits)] >= 2u) s.cost += w.weight;
    }
    if (!keep)
        for (const u32 a : hooks) count[slot_of(a, mul, bits)] = 0u;
    return s;
}

u32 candidate(u64 i) {
    u64 z = (i + 1u) * 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return static_cast<u32>(z) | 1u;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "usage: hle_slot_search <bits> <candidates> <threads> <file>...\n"
                             "       hle_slot_search <bits> eval <multiplier> <file>...\n");
        return 2;
    }
    const unsigned bits = static_cast<unsigned>(std::atoi(argv[1]));
    const bool eval = std::strcmp(argv[2], "eval") == 0;
    const u64 candidates = eval ? 0u : std::strtoull(argv[2], nullptr, 10);
    const unsigned threads = eval ? 1u : static_cast<unsigned>(std::max(1, std::atoi(argv[3])));
    const u32 eval_mul = eval ? static_cast<u32>(std::strtoul(argv[3], nullptr, 10)) : 0u;

    std::map<u32, u64> hook_hits;
    std::vector<u32> separate;
    std::map<u32, u64> weight;  // address -> summed per-tape share
    std::vector<std::pair<std::string, std::map<u32, u64>>> tapes;
    for (int i = 4; i < argc; ++i) {
        FILE* f = std::fopen(argv[i], "r");
        if (f == nullptr) {
            std::fprintf(stderr, "cannot open %s\n", argv[i]);
            return 2;
        }
        std::map<u32, u64> calls, hits;
        char line[512];
        while (std::fgets(line, sizeof line, f) != nullptr) {
            if (std::strncmp(line, "SEPARATE ", 9) == 0) {
                separate.push_back(static_cast<u32>(std::strtoul(line + 9, nullptr, 16)));
                continue;
            }
            const bool dump = std::strncmp(line, "HLEDUMP ", 8) == 0, call = std::strncmp(line, "HLECALL ", 8) == 0;
            if (!dump && !call) continue;
            char* end = nullptr;
            const u32 a = static_cast<u32>(std::strtoul(line + 8, &end, 16));
            const u64 n = std::strtoull(end, nullptr, 10);
            if (dump) {
                hook_hits[a] = std::max(hook_hits[a], n);
                hits[a] = n;
            } else {
                calls[a] += n;
            }
        }
        std::fclose(f);
        // A native owner's entry (serve_native_owner) does not pass try_hle_slow, so the profile does not count it:
        // its served calls (the hook's hits in the same run) stand in.
        if (!calls.empty())
            for (const auto& [a, n] : hits) calls[a] = std::max(calls[a], n);
        if (!calls.empty()) tapes.emplace_back(argv[i], std::move(calls));
    }
    for (const auto& [name, calls] : tapes) {
        u64 total = 0;
        for (const auto& [a, n] : calls) total += n;
        for (const auto& [a, n] : calls) weight[a] += static_cast<u64>(static_cast<double>(n) / total * 1e12);
        std::printf("tape %s: %zu functions, %llu calls\n", name.c_str(), calls.size(), static_cast<unsigned long long>(total));
    }
    std::vector<u32> hooks;
    for (const auto& [a, h] : hook_hits) hooks.push_back(a);
    std::vector<Weighted> calls;
    for (const auto& [a, w] : weight)
        if (w != 0u) calls.push_back({a, w});
    // Hottest first: the inner loop then touches the costly addresses first (same result, better locality).
    std::sort(calls.begin(), calls.end(), [](const Weighted& x, const Weighted& y) {
        return x.weight != y.weight ? x.weight > y.weight : x.address < y.address;
    });
    std::printf("hooks: %zu, weighted functions: %zu, slots: %u\n", hooks.size(), calls.size(), 1u << bits);

    auto report = [&](const char* label, u32 mul) {
        std::vector<u16> count(std::size_t{1} << bits);
        const Score s = score(hooks, calls, mul, bits, count, true);
        std::printf("%s %u: cost %.6f (share of calls in shared slots, summed over %zu tapes), %u hooks in %u shared slots\n",
                    label, mul, s.cost / 1e12, tapes.size(), s.crowded, s.shared);
        std::map<u32, std::vector<u32>> by_slot;
        for (const u32 a : hooks)
            if (count[slot_of(a, mul, bits)] >= 2u) by_slot[slot_of(a, mul, bits)].push_back(a);
        for (const auto& [slot, members] : by_slot) {
            std::printf("  slot %5u: hooks", slot);
            for (const u32 a : members) std::printf(" %08X", a);
            for (const auto& [name, tc] : tapes) {
                u64 n = 0, t = 0;
                for (const auto& [a, c] : tc) {
                    t += c;
                    if (slot_of(a, mul, bits) == slot) n += c;
                }
                std::printf(" | %llu calls (%.4f %%)", static_cast<unsigned long long>(n), 100.0 * n / t);
            }
            std::printf("\n");
        }
    };
    if (eval) {
        report("eval", eval_mul);
        return 0;
    }
    if (bits == 13u) report("current", 1214178991u);
    if (bits == 14u) report("current", 85103295u);

    auto separated = [&](u32 mul) {
        std::vector<u32> slots;
        for (const u32 a : separate) slots.push_back(slot_of(a, mul, bits));
        std::sort(slots.begin(), slots.end());
        return std::adjacent_find(slots.begin(), slots.end()) == slots.end();
    };
    if (!separate.empty()) std::printf("constraint: %zu SEPARATE addresses in distinct slots\n", separate.size());
    std::vector<Score> best(threads);
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t) {
        pool.emplace_back([&, t] {
            std::vector<u16> local(std::size_t{1} << bits);
            for (u64 i = t; i < candidates; i += threads) {
                const Score s = score(hooks, calls, candidate(i), bits, local);
                if (s.better_than(best[t]) && separated(s.mul)) best[t] = s;
            }
        });
    }
    for (auto& th : pool) th.join();
    Score overall;
    for (const Score& s : best)
        if (s.better_than(overall)) overall = s;
    report("best", overall.mul);
    return 0;
}
