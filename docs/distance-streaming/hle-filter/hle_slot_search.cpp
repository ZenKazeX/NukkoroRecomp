// hle_slot_search: chooses Cpu::kHleSlotMul (runtime/include/gekko/cpu.h) for a set of installed hooks.
//
// Input: one or more hook lists, each line "HLEDUMP 0x80123456 <hits>" (the game prints them with SHADOW_HLE_DUMP=1)
// or a bare hex address. The union of all lists is the set the slot function must separate.
//
// For every odd multiplier M of a deterministic sequence it counts the slots of (a * M) >> (32 - bits) that hold two
// or more hooks (the "shared" slots of the game's "HLE filter: N of M hooked slots shared" line) and keeps the best:
// fewest hooks in shared slots, then fewest shared slots, then fewest hook hits in shared slots, then the smaller
// multiplier. (Ranking by shared slots alone picks degenerate multipliers such as 0x3FFFFFFF, which put every hook
// into a handful of slots.) The result does not
// depend on the thread count.
//
// Build: cl /O2 /EHsc /std:c++20 hle_slot_search.cpp
// Run:   hle_slot_search <bits> <candidates> <threads> <list>...   (also prints the current constant's count)
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <vector>

namespace {

struct Hook {
    std::uint32_t address;
    std::uint64_t hits;
};

struct Score {
    std::uint32_t crowded = ~0u;  // hooks that share their slot with another hook
    std::uint32_t shared = ~0u;
    std::uint64_t hits = ~0ull;
    std::uint32_t mul = 0;
    bool better_than(const Score& o) const {
        if (crowded != o.crowded) return crowded < o.crowded;
        if (shared != o.shared) return shared < o.shared;
        if (hits != o.hits) return hits < o.hits;
        return mul < o.mul;
    }
};

// count[] is all zero on entry and on return (only the hooks' own slots are touched and reset).
Score score(const std::vector<Hook>& hooks, std::uint32_t mul, unsigned bits, std::vector<std::uint16_t>& count,
            bool keep = false) {
    Score s{0, 0, 0, mul};
    for (const Hook& h : hooks) {
        const std::uint32_t slot = (h.address * mul) >> (32u - bits);
        const std::uint16_t n = ++count[slot];
        if (n == 2u) {
            ++s.shared;
            s.crowded += 2u;
        } else if (n > 2u) {
            ++s.crowded;
        }
    }
    if (s.shared != 0u) {
        for (const Hook& h : hooks) {
            if (count[(h.address * mul) >> (32u - bits)] >= 2u) s.hits += h.hits;
        }
    }
    if (!keep) {
        for (const Hook& h : hooks) count[(h.address * mul) >> (32u - bits)] = 0u;
    }
    return s;
}

// splitmix64: the candidate sequence (deterministic, independent of the thread split).
std::uint32_t candidate(std::uint64_t i) {
    std::uint64_t z = (i + 1u) * 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return static_cast<std::uint32_t>(z) | 1u;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "usage: hle_slot_search <bits> <candidates> <threads> <list>...\n");
        return 2;
    }
    const unsigned bits = static_cast<unsigned>(std::atoi(argv[1]));
    const std::uint64_t candidates = std::strtoull(argv[2], nullptr, 10);
    const unsigned threads = static_cast<unsigned>(std::max(1, std::atoi(argv[3])));
    std::map<std::uint32_t, std::uint64_t> merged;  // address -> largest hit count seen in any list
    for (int i = 4; i < argc; ++i) {
        FILE* f = std::fopen(argv[i], "r");
        if (f == nullptr) {
            std::fprintf(stderr, "cannot open %s\n", argv[i]);
            return 2;
        }
        char line[512];
        while (std::fgets(line, sizeof line, f) != nullptr) {
            const char* p = line;
            if (std::strncmp(p, "HLEDUMP ", 8) == 0) p += 8;
            else if (std::strncmp(p, "0x", 2) != 0 && std::strncmp(p, "8", 1) != 0) continue;
            char* end = nullptr;
            const unsigned long a = std::strtoul(p, &end, 16);
            if (end == p) continue;
            const unsigned long long hits = std::strtoull(end, nullptr, 10);
            std::uint64_t& slot = merged[static_cast<std::uint32_t>(a)];
            slot = std::max<std::uint64_t>(slot, hits);
        }
        std::fclose(f);
    }
    std::vector<Hook> hooks;
    for (const auto& [a, h] : merged) hooks.push_back({a, h});
    std::printf("hooks: %zu (union of %d lists), slots: %u\n", hooks.size(), argc - 4, 1u << bits);

    std::vector<std::uint16_t> count(std::size_t{1} << bits);
    const Score current = score(hooks, 1214178991u, bits, count);
    std::printf("current 1214178991: %u hooks in %u shared slots, %llu hook hits in shared slots\n", current.crowded,
                current.shared,
                static_cast<unsigned long long>(current.hits));

    std::vector<Score> best(threads);
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t) {
        pool.emplace_back([&, t] {
            std::vector<std::uint16_t> local(std::size_t{1} << bits);
            for (std::uint64_t i = t; i < candidates; i += threads) {
                const Score s = score(hooks, candidate(i), bits, local);
                if (s.better_than(best[t])) best[t] = s;
            }
        });
    }
    for (auto& th : pool) th.join();
    Score overall;
    for (const Score& s : best)
        if (s.better_than(overall)) overall = s;
    std::printf("best %u: %u hooks in %u shared slots, %llu hook hits in shared slots\n", overall.mul, overall.crowded,
                overall.shared,
                static_cast<unsigned long long>(overall.hits));
    score(hooks, overall.mul, bits, count, true);
    for (const Hook& h : hooks) {
        const std::uint32_t slot = (h.address * overall.mul) >> (32u - bits);
        if (count[slot] >= 2u) std::printf("  slot %5u: %08X (%llu hits)\n", slot, h.address, static_cast<unsigned long long>(h.hits));
    }
    return 0;
}
