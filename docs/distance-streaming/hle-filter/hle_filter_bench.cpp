// hle_filter_bench: per-call cost of the HLE filter (Cpu::hle_clear and the paths behind it) for two slot functions.
//
// A model, not the game: the statements of cpu.h hle_clear / hle_entry_slow and cpu.cpp try_hle_slow / find_hle /
// rebuild_hle_slots (release build, no verification, no fault), copied with the slot function as a parameter, over the
// real installed hook set (SHADOW_HLE_DUMP=1 lists). A generated entry is
//     if (hle_clear(A)) return body(A);  enter_slow(A, body);
// with A a literal; here A comes from an array, so the multiply and shift of the slot function are paid at run time
// (the same two instructions for both functions). Handlers decline (return false), so every call also runs its body.
//
// Classes, per slot function:
//   hooked/own     a hooked address alone in its slot   (bitmap, slot load, inline entry, handler, body)
//   hooked/shared  a hooked address in a shared slot    (bitmap, slot load, try_hle_slow, find_hle scan, handler, body)
//   miss/empty     an unhooked address, empty slot      (bitmap, body)
//   miss/occupied  an unhooked address, slot names another hook (bitmap, slot load, body)
//   miss/shared    an unhooked address in a shared slot (bitmap, slot load, try_hle_slow, find_hle scan, body)
// "miss" addresses are every word of the code range 0x80003100..0x804A0000 that is not hooked.
//
// Build: cl /O2 /EHsc /std:c++20 hle_filter_bench.cpp
// Run:   hle_filter_bench <rounds> <list>...
#include <algorithm>
#include <array>
#include <type_traits>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#define NOINLINE __declspec(noinline)
#else
#define NOINLINE __attribute__((noinline))
#endif

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

namespace {

volatile u64 g_sink = 0;

struct Entry {
    u32 address;
    bool (*invoke)(void* ctx);
    void* ctx;
    u64 hits = 0;
};

NOINLINE bool decline(void*) { return false; }
NOINLINE void body(u32 address) { g_sink = g_sink + address; }

// Layout of the side tables (what a hooked call reads after the slot test):
//   0 members: hle_slot_entry_ / hle_slot_ptr_ indexed by slot, in the Cpu (before);
//   1 heap:    the same tables on the heap (std::vector);
//   2 dense:   a u16 rank per slot in the Cpu, and the entry pointers packed in hook order (2048 at most) in the Cpu;
//              a shared slot's list on the heap.
template <u32 Bits, u32 Mul, int Layout>
struct Filter {
    static constexpr bool Heap = Layout != 0;
    static constexpr u32 kCount = 1u << Bits;
    template <class T>
    static auto side_table() {
        if constexpr (Heap) return std::vector<T>(Layout == 1 ? kCount : (std::is_same_v<T, u32> ? kCount : 0u));
        else return std::array<T, kCount>{};
    }
    u16 rank[Layout == 2 ? kCount : 1]{};
    Entry* dense[Layout == 2 ? 2048 : 1]{};
    Entry* named(u32 slot) const {
        if constexpr (Layout == 2) return dense[rank[slot]];
        else return slot_ptr[slot];
    }
    static constexpr u32 kEmpty = 1u, kAll = 3u;
    static constexpr u32 slot_of(u32 a) { return (a * Mul) >> (32u - Bits); }

    std::vector<std::unique_ptr<Entry>> hle;
    std::vector<u32> shared_list;
    u8 occupied[kCount / 8u];
    u32 slots[kCount];
    decltype(side_table<u32>()) slot_entry = side_table<u32>();
    decltype(side_table<Entry*>()) slot_ptr = side_table<Entry*>();

    void rebuild() {
        std::fill(std::begin(slots), std::end(slots), kEmpty);
        std::fill(std::begin(occupied), std::end(occupied), u8{0xFF});
        shared_list.clear();
        for (std::size_t i = 0; i < hle.size(); ++i) {
            const u32 index = slot_of(hle[i]->address);
            u32& slot = slots[index];
            slot = slot == kEmpty ? hle[i]->address : kAll;
            slot_entry[index] = static_cast<u32>(i);
            if constexpr (Layout == 2) {
                rank[index] = static_cast<u16>(i);
                dense[i] = hle[i].get();
            } else {
                slot_ptr[index] = hle[i].get();
            }
        }
        for (u32 index = 0; index < kCount; ++index)
            if (slots[index] == kEmpty) occupied[index >> 3] = static_cast<u8>(occupied[index >> 3] & ~(1u << (index & 7u)));
        std::vector<std::pair<u32, u32>> shared;
        for (std::size_t i = 0; i < hle.size(); ++i) {
            const u32 index = slot_of(hle[i]->address);
            if (slots[index] == kAll) shared.emplace_back(index, static_cast<u32>(i));
        }
        std::sort(shared.begin(), shared.end());
        for (std::size_t k = 0; k < shared.size();) {
            const u32 index = shared[k].first, first = static_cast<u32>(shared_list.size());
            for (; k < shared.size() && shared[k].first == index; ++k) shared_list.push_back(shared[k].second);
            slot_entry[index] = (first << 8) | (static_cast<u32>(shared_list.size()) - first);
        }
    }
    NOINLINE const Entry* find(u32 address) const {
        const u32 slot = slot_of(address);
        const u32 named = slots[slot];
        if (named == address && named > kAll) return this->named(slot);
        if (named != kAll) return nullptr;
        const u32 packed = slot_entry[slot];
        for (u32 k = packed >> 8, end = (packed >> 8) + (packed & 0xFFu); k < end; ++k)
            if (hle[shared_list[k]]->address == address) return hle[shared_list[k]].get();
        return nullptr;
    }
    NOINLINE bool try_slow(u32 address) {
        const u32 slot = slot_of(address);
        const Entry* entry = (slots[slot] == address && address > kAll) ? named(slot) : find(address);
        if (entry != nullptr && entry->invoke(entry->ctx)) {
            ++const_cast<Entry*>(entry)->hits;
            return true;
        }
        return false;
    }
    bool clear(u32 address) const {
        const u32 index = slot_of(address);
        if ((occupied[index >> 3] & (1u << (index & 7u))) != 0u) {
            const u32 slot = slots[index];
            if (slot == address || slot == kAll) return false;
        }
        return true;
    }
    // hle_entry_slow (the clang per-site form): the slot that names A inline, everything else try_hle_slow.
    bool entry_slow(u32 address) {
        const u32 slot = slot_of(address);
        if (slots[slot] == address && address > kAll) {
            Entry* const entry = named(slot);
            if (entry->invoke(entry->ctx)) {
                ++entry->hits;
                return true;
            }
            return false;
        }
        return try_slow(address);
    }
    void call(u32 address) {
        if (clear(address)) return body(address);
        if (entry_slow(address)) return;
        body(address);
    }
};

template <class F>
double time_class(F& f, const std::vector<u32>& addresses, int rounds) {
    if (addresses.empty()) return 0.0;
    // warm
    for (u32 a : addresses) f.call(a);
    const auto t0 = std::chrono::steady_clock::now();
    for (int r = 0; r < rounds; ++r)
        for (u32 a : addresses) f.call(a);
    const auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / (static_cast<double>(addresses.size()) * rounds);
}

template <u32 Bits, u32 Mul, int Heap>
void run(const char* label, const std::map<u32, u64>& hooks, int rounds) {
    auto f = std::make_unique<Filter<Bits, Mul, Heap>>();
    for (const auto& [a, h] : hooks) f->hle.push_back(std::make_unique<Entry>(Entry{a, &decline, nullptr, 0}));
    f->rebuild();
    std::vector<u32> own, shared, empty, occupied, missshared;
    u64 hits_own = 0, hits_shared = 0;
    u32 shared_slots = 0;
    std::vector<u32> per_slot(Filter<Bits, Mul, Heap>::kCount);
    for (const auto& [a, h] : hooks) ++per_slot[Filter<Bits, Mul, Heap>::slot_of(a)];
    for (u32 c : per_slot) shared_slots += c >= 2u;
    for (const auto& [a, h] : hooks) {
        if (per_slot[Filter<Bits, Mul, Heap>::slot_of(a)] >= 2u) {
            shared.push_back(a);
            hits_shared += h;
        } else {
            own.push_back(a);
            hits_own += h;
        }
    }
    for (u32 a = 0x80003100u; a < 0x804A0000u; a += 4u) {
        if (hooks.count(a) != 0u) continue;
        const u32 n = per_slot[Filter<Bits, Mul, Heap>::slot_of(a)];
        (n == 0u ? empty : n == 1u ? occupied : missshared).push_back(a);
    }
    const double t_own = time_class(*f, own, rounds), t_shared = time_class(*f, shared, rounds * 4);
    const double t_empty = time_class(*f, empty, std::max(1, rounds / 50)), t_occ = time_class(*f, occupied, std::max(1, rounds / 10));
    const double t_ms = time_class(*f, missshared, rounds * 4);
    const double misses = static_cast<double>(empty.size() + occupied.size() + missshared.size());
    std::printf("%s (%u slots): %u shared slots, %zu hooks in them (%llu of %llu hook hits)\n", label,
                Filter<Bits, Mul, Heap>::kCount, shared_slots, shared.size(), static_cast<unsigned long long>(hits_shared),
                static_cast<unsigned long long>(hits_own + hits_shared));
    std::printf("  ns/call  hooked/own %.2f  hooked/shared %.2f  miss/empty %.2f  miss/occupied %.2f  miss/shared %.2f\n",
                t_own, t_shared, t_empty, t_occ, t_ms);
    std::printf("  unhooked words: empty %.2f %%  occupied %.2f %%  shared %.3f %%\n", 100.0 * empty.size() / misses,
                100.0 * occupied.size() / misses, 100.0 * missshared.size() / misses);
    const double hooked_mean = (hits_own * t_own + hits_shared * t_shared) / static_cast<double>(hits_own + hits_shared);
    const double miss_mean = (empty.size() * t_empty + occupied.size() * t_occ + missshared.size() * t_ms) / misses;
    std::printf("  mean ns/call: hooked (weighted by hits) %.3f, unhooked (uniform over code words) %.3f\n", hooked_mean,
                miss_mean);
    // A game-like stream: 4 M calls, every other one a hooked address drawn in proportion to its hits this run, the
    // others unhooked words of the code range drawn uniformly. The same stream (same seed) for both slot functions.
    std::vector<u32> trace;
    {
        std::vector<std::pair<u64, u32>> cumulative;
        u64 total = 0;
        for (const auto& [a, h] : hooks) {
            if (h == 0u) continue;
            total += h;
            cumulative.emplace_back(total, a);
        }
        u64 state = 0x243F6A8885A308D3ull;
        auto next = [&state] {
            state = state * 6364136223846793005ull + 1442695040888963407ull;
            return state >> 11;
        };
        const std::vector<u32>* pools[3] = {&empty, &occupied, &missshared};
        const std::size_t words = empty.size() + occupied.size() + missshared.size();
        trace.reserve(4u << 20);
        for (u32 i = 0; i < (4u << 20); ++i) {
            if ((i & 1u) == 0u) {
                const u64 pick = next() % total;
                trace.push_back(std::upper_bound(cumulative.begin(), cumulative.end(), std::make_pair(pick, ~0u))->second);
            } else {
                std::size_t w = static_cast<std::size_t>(next() % words);
                for (const auto* pool : pools) {
                    if (w < pool->size()) {
                        trace.push_back((*pool)[w]);
                        break;
                    }
                    w -= pool->size();
                }
            }
        }
    }
    const double t_trace = time_class(*f, trace, std::max(1, rounds / 20));
    std::printf("  game-like stream (half hooked by hits, half unhooked): %.3f ns/call\n", t_trace);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: hle_filter_bench <rounds> <list>...\n");
        return 2;
    }
    const int rounds = std::max(1, std::atoi(argv[1]));
    std::map<u32, u64> hooks;
    for (int i = 2; i < argc; ++i) {
        FILE* f = std::fopen(argv[i], "r");
        if (f == nullptr) return 2;
        char line[512];
        while (std::fgets(line, sizeof line, f) != nullptr) {
            if (std::strncmp(line, "HLEDUMP ", 8) != 0) continue;
            char* end = nullptr;
            const u32 a = static_cast<u32>(std::strtoul(line + 8, &end, 16));
            const u64 h = std::strtoull(end, nullptr, 10);
            u64& slot = hooks[a];
            slot = std::max(slot, h);
        }
        std::fclose(f);
    }
    std::printf("hooks: %zu\n", hooks.size());
    for (int rep = 0; rep < 3; ++rep) {
        run<13u, 1214178991u, 0>("before: 13 bits, 1214178991, side tables in the Cpu", hooks, rounds);
        run<14u, 85103295u, 1>("14 bits, 85103295, side tables on the heap", hooks, rounds);
        run<14u, 85103295u, 0>("14 bits, 85103295, side tables in the Cpu", hooks, rounds);
        run<14u, 85103295u, 2>("14 bits, 85103295, dense entry table in the Cpu", hooks, rounds);
    }
    return 0;
}
