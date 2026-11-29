// liveness-roots: reference-interpreter-only
// The asyncio piece of the distance + streaming rewrite (docs/distance-streaming/asyncio/README.md) against the ORIGINAL
// instructions of the game's DOL in the reference interpreter:
//
//   1. The first-letter index 0x801E2B88 (run in the interpreter over the DOL's own table) against NameListGate's build
//      from the same table: all 27 words.
//   2. The exists filter 0x801E2A28 against its C++ owner (ds_asyncio::serve_exists) from the same machine state, for
//      every one of the 3,614 names and for variants of them (lower case, '\' separators, one byte more / less, a
//      prefix), for real requester paths that are and are not on the disc, and for edge inputs (empty, 0x7F / 0x80 /
//      0x81 / 0x100 bytes without a NUL in reach, first bytes below 'A', past 'Z', >= 0x80). Compared: r3, r1, r2,
//      r13..r31, the non-volatile CR fields, LR, and every byte of the stack window below the caller (the frame the
//      original writes: back chain, saved LR, r28..r31, the name buffer - the game copies stack leftovers into heap
//      records, docs/STREAMING_BEHAVIORAL_CONTRACTS.md C4). The pure NameListGate::exists answer against the original's
//      r3 wherever it is known (Unknown is counted, and must be only the first-byte-past-'Z' inputs here).
//   3. TBGRead's reported size (BgReadSizes::reported) against the read loop 0x80045150 with RwFread 0x8047B430 replaced
//      by a stand-in that delivers every requested count (the RAM-resident namespace never reads short) over lengths
//      around the chunk and the 32-byte rounding, including lengths past 2^31 (the loop's signed compare), and chunk
//      sizes 0, 0x100, 0x2000 and 0x7FFFFFFF (the game passes only 0x2000; a negative chunk loops forever in both).
//   4. The host prefetcher (no original: it is host-only by design) over a mounted fixture directory: every submitted
//      file paged in with its exact byte and page counts, an invalid id ignored, shutdown with queued work.
//   Negative controls (each must FAIL the comparison it targets, or the test fails): an index built forward (the last
//   name of a letter instead of the first), a normalisation without upper-casing, a normalisation without the '\'
//   rewrite, an owner whose frame omits the saved registers, a reported size without the last chunk's rounding.
//
// usage: ds_asyncio_tests <sys/main.dol>

#include "gekko/cpu.h"
#include "gekko/ds_asyncio.h"
#include "gekko/guest_memory.h"
#include "gekko/asset_mount.h"
#include "shadow/backends/storage_backends.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "test_scratch.h"

using namespace gekko;
using ds_asyncio::BgReadSizes;
using ds_asyncio::NameListGate;

namespace {

constexpr u32 kExists = 0x801E2A28u, kIndexBuild = 0x801E2B88u, kReadLoop = 0x80045150u, kFread = 0x8047B430u;
constexpr u32 kR13 = 0x805EC500u, kR2 = 0x805FA780u, kGuard = kR13 + 0x4565u;
constexpr u32 kFinish = 0x817FF000u, kStack = 0x817E0000u, kWindow = 0x200u;
constexpr u32 kPath = 0x81600000u, kFile = 0x81610000u, kCell = 0x81610100u, kDest = 0x81000000u;

int g_failures = 0;
unsigned long long g_checks = 0;
void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok && ++g_failures <= 40) std::printf("FAIL: %s\n", what.c_str());
}
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
std::string hex(u32 v) {
    char b[16];
    std::snprintf(b, sizeof(b), "%08X", v);
    return b;
}
std::string printable(const std::string& s) {
    std::string out;
    for (const char ch : s) {
        const u8 b = static_cast<u8>(ch);
        if (b >= 0x20u && b < 0x7Fu) {
            out.push_back(ch);
        } else {
            char t[8];
            std::snprintf(t, sizeof(t), "\\x%02X", b);
            out += t;
        }
    }
    return out.size() > 60u ? out.substr(0, 60) + "...(" + std::to_string(s.size()) + ")" : out;
}

std::vector<u8> read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<u8>{std::istreambuf_iterator<char>(input), {}};
}

// RwFread(buffer, size, count, file) stand-in: every count delivered, nothing written (the loop never reads the bytes).
u32 g_fread_calls = 0;
void fread_stub(Cpu& c) {
    ++g_fread_calls;
    c.gpr[3] = c.gpr[5];
    c.pc = c.lr;
}

struct Machine {
    GuestMemory bus;
    Cpu cpu{bus};
    RecompiledCode code;
    std::vector<RecompiledCode::Entry> entries;

    explicit Machine(const std::vector<u8>& dol) {
        const auto word = [&](std::size_t o) {
            return u32{dol[o]} << 24 | u32{dol[o + 1]} << 16 | u32{dol[o + 2]} << 8 | u32{dol[o + 3]};
        };
        for (u32 i = 0; i < 18u; ++i) {
            const u32 offset = word(i * 4u), address = word(0x48u + i * 4u), size = word(0x90u + i * 4u);
            if (size == 0u) continue;
            require(std::uint64_t(offset) + size <= dol.size(), "invalid DOL extent");
            bus.write_block(address, dol.data() + offset, size);
        }
        // The words the owner stands for (docs/distance-streaming/asyncio/README.md 3): stwu r1,-0xA0(r1) and
        // li r0,0x80 (the copy limit) at 0x801E2A28 / 0x801E2A38; the index build's memset size li r5,0x6C; the count word;
        // the loop's chunk at its one caller (li r7,0x2000); the RwFread prologue.
        require(bus.read32(kExists) == 0x9421FF60u && bus.read32(kExists + 0x10u) == 0x38000080u &&
                    bus.read32(kIndexBuild + 0x24u) == 0x38A0006Cu && bus.read32(NameListGate::kCount) == 3614u &&
                    bus.read32(0x800456C0u) == 0x38E02000u && bus.read32(kFread) == 0x9421FFF0u,
                "unexpected instruction evidence");
        cpu.reset();
        entries = {{kFread, 4u, fread_stub, "RwFread stand-in"}};
        code.install(entries.data(), entries.size());
        cpu.attach_recompiled(&code);
        cpu.set_msr(cpu.msr() | kMsrDR | kMsrIR | kMsrFP);
        cpu.gpr[2] = kR2;
        cpu.gpr[13] = kR13;
    }

    bool call(u32 entry) {
        cpu.gpr[1] = kStack;
        cpu.lr = kFinish;
        cpu.pc = entry;
        u64 steps = 0;
        while (cpu.pc != kFinish && !cpu.stopped() && steps++ < 50'000'000ull) cpu.run_steps(1u);
        return cpu.pc == kFinish && !cpu.stopped();
    }
    void put_bytes(u32 at, const std::string& bytes, bool nul) {
        for (std::size_t i = 0; i < bytes.size(); ++i) bus.write8(at + static_cast<u32>(i), static_cast<u8>(bytes[i]));
        if (nul) bus.write8(at + static_cast<u32>(bytes.size()), 0u);
    }
};

struct Snapshot {
    std::array<u32, 32> gpr{};
    u32 cr = 0, lr = 0;
    std::vector<u8> stack;
};
Snapshot snap(Machine& m) {
    Snapshot s;
    for (u32 i = 0; i < 32u; ++i) s.gpr[i] = m.cpu.gpr[i];
    s.cr = m.cpu.cr;
    s.lr = m.cpu.lr;
    s.stack.resize(kWindow + 0x10u);
    m.bus.peek_block(kStack - kWindow, s.stack.data(), static_cast<u32>(s.stack.size()));
    return s;
}

// The registers and stack window both runs start from.
struct Start {
    std::array<u32, 32> gpr{};
    u32 cr = 0;
    std::vector<u8> stack;
};
Start make_start(std::mt19937& rng) {
    Start s;
    for (auto& r : s.gpr) r = rng();
    s.cr = rng();
    s.stack.resize(kWindow + 0x10u);
    for (auto& b : s.stack) b = static_cast<u8>(rng());
    return s;
}
void apply(Machine& m, const Start& s) {
    for (u32 i = 0; i < 32u; ++i) m.cpu.gpr[i] = s.gpr[i];
    m.cpu.gpr[2] = kR2;
    m.cpu.gpr[13] = kR13;
    m.cpu.gpr[3] = kPath;
    m.cpu.cr = s.cr;
    m.bus.write_block(kStack - kWindow, s.stack.data(), static_cast<u32>(s.stack.size()));
}

// Returns the mismatch description, or "" when equal.
std::string differ(const Snapshot& a, const Snapshot& b) {
    if (a.gpr[3] != b.gpr[3]) return "r3 original " + hex(a.gpr[3]) + " owner " + hex(b.gpr[3]);
    for (const u32 r : {1u, 2u, 13u})
        if (a.gpr[r] != b.gpr[r]) return "r" + std::to_string(r);
    for (u32 r = 14u; r < 32u; ++r)
        if (a.gpr[r] != b.gpr[r]) return "r" + std::to_string(r) + " original " + hex(a.gpr[r]) + " owner " + hex(b.gpr[r]);
    if ((a.cr & 0x00FFF000u) != (b.cr & 0x00FFF000u)) return "the non-volatile CR fields";
    if (a.lr != b.lr) return "LR";
    for (std::size_t i = 0; i < a.stack.size(); ++i)
        if (a.stack[i] != b.stack[i])
            return "stack byte at " + hex(kStack - kWindow + static_cast<u32>(i)) + " original " +
                   std::to_string(a.stack[i]) + " owner " + std::to_string(b.stack[i]);
    return {};
}

struct Case {
    std::string bytes;
    bool nul = true;
};

// A deliberately wrong pure gate for the negative controls: the original's algorithm with one step changed.
enum class Mutant { ForwardIndex, NoUpperCase, NoBackslash };
bool mutant_exists(const std::vector<std::string>& names, Mutant m, const std::string& path) {
    std::array<s32, 27> index;
    index.fill(-1);
    const s32 count = static_cast<s32>(names.size());
    if (m == Mutant::ForwardIndex) {
        for (s32 i = 0; i < count; ++i) {
            const s32 c = static_cast<s8>(names[static_cast<std::size_t>(i)][0]);
            if (c >= 'A' && c <= 'Z') index[static_cast<std::size_t>(c - 'A')] = i;  // ends as the LAST i
        }
    } else {
        for (s32 i = count - 1; i >= 0; --i) {
            const s32 c = static_cast<s8>(names[static_cast<std::size_t>(i)][0]);
            if (c >= 'A' && c <= 'Z') index[static_cast<std::size_t>(c - 'A')] = i;
        }
    }
    index[26] = count;
    for (s32 j = 25; j >= 0; --j)
        if (index[static_cast<std::size_t>(j)] < 0) index[static_cast<std::size_t>(j)] = index[static_cast<std::size_t>(j) + 1u];
    std::string n;
    for (std::size_t k = 0; k < path.size() && k < 0x80u; ++k) {
        u8 b = static_cast<u8>(path[k]);
        const s32 c = static_cast<s8>(b);
        if (m != Mutant::NoUpperCase && c >= 'a' && c <= 'z') b = static_cast<u8>(b - 0x20u);
        if (m != Mutant::NoBackslash && c == '\\') b = '/';
        n.push_back(static_cast<char>(b));
    }
    const s32 c = n.empty() ? 0 : static_cast<s8>(n[0]);
    if (c > 'Z') return false;
    const s32 start = c < 'A' ? 0 : index[static_cast<std::size_t>(c - 'A')];
    const s32 end = c < 'A' ? index[1] : index[static_cast<std::size_t>(c - 'A') + 1u];
    if (start == -1) return false;
    for (s32 i = start; i < end; ++i)
        if (names[static_cast<std::size_t>(i)] == n) return true;
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::printf("usage: ds_asyncio_tests <sys/main.dol>\n");
        return 2;
    }
    try {
        const std::vector<u8> dol = read_file(argv[1]);
        require(dol.size() > 0x100u, "cannot read the DOL");
        Machine m(dol);

        // ---- 1. the index ------------------------------------------------------------------------------------------
        require(m.bus.read8(kGuard) == 0u, "the index guard is set before the build");
        require(m.call(kIndexBuild), "the index build 0x801E2B88 did not return");
        check(m.bus.read8(kGuard) == 1u, "the index build sets its guard byte");
        const std::optional<NameListGate> built = NameListGate::from_guest(m.cpu);
        require(built.has_value(), "the name list is not readable from the DOL");
        const NameListGate& gate = *built;
        check(gate.size() == 3614u, "the list has 3,614 names (" + std::to_string(gate.size()) + ")");
        for (u32 k = 0; k < 27u; ++k) {
            const s32 original = static_cast<s32>(m.bus.read32(NameListGate::kIndex + k * 4u));
            check(original == gate.index_word(k), "index word " + std::to_string(k) + " original " +
                                                      std::to_string(original) + " native " +
                                                      std::to_string(gate.index_word(k)));
        }
        // Facts the README states about the list (VERIFIED here): upper case, '/' separators,
        // every name starts with 'A'..'Z', grouped by first byte, the longest has 41 bytes, no duplicates.
        std::vector<std::string> names;
        std::size_t longest = 0;
        bool sorted = true, letters = true, clean = true;
        for (std::size_t i = 0; i < gate.size(); ++i) {
            const std::string& n = gate.name(i);
            names.push_back(n);
            longest = std::max(longest, n.size());
            // The index needs the names grouped by first byte in ascending order (the list is the disc's FST order: not
            // strictly byte-sorted - 2 inversions, SNG_EV_MUSIC3.ADX / SNG_EV1101_E.ADX and STG_CMN_GDT.ONE / STG0000).
            if (i > 0 && !(gate.name(i - 1)[0] <= n[0])) sorted = false;
            if (n.empty() || n[0] < 'A' || n[0] > 'Z') letters = false;
            for (const char ch : n)
                if ((ch >= 'a' && ch <= 'z') || ch == '\\') clean = false;
        }
        check(sorted, "the list is grouped by first byte in ascending order");
        {
            std::vector<std::string> unique = names;
            std::sort(unique.begin(), unique.end());
            check(std::adjacent_find(unique.begin(), unique.end()) == unique.end(), "the list has no duplicates");
        }
        check(letters, "every name starts with A..Z");
        check(clean, "names are upper case with '/' separators");
        check(longest == 41u, "the longest name has 41 bytes (" + std::to_string(longest) + ")");

        // ---- 2. the exists filter ----------------------------------------------------------------------------------
        std::vector<Case> cases;
        const auto lower = [](std::string s) {
            for (char& ch : s)
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            return s;
        };
        const auto back = [](std::string s) {
            std::replace(s.begin(), s.end(), '/', '\\');
            return s;
        };
        for (const std::string& n : names) {
            cases.push_back({n});
            cases.push_back({lower(n)});
            cases.push_back({back(lower(n))});
            cases.push_back({n + "X"});
            if (n.size() > 1u) cases.push_back({n.substr(0, n.size() - 1u)});
        }
        for (const char* p : {"stg0100/stg0100.fog", "stg0101/stg0101.fog", "stg0100/stg0100_dat.one",
                              "stg0100/stg0100_00.one", "event/event0001.scr", "event/event0000.scr",
                              "CsdFiles/Result_E.gncp", "csdFiles/2P_Result.gncp", "stafroll/StafRoll.srd",
                              "stafroll/StafRoll.txd", "CHARACTER", "character/amy.one", "dvd:character/amy.one",
                              "/CHARACTER/AMY.ONE", "./character/amy.one", "", "A", "Z", "ZZZZ", "0", "9xyz", "@",
                              "_", "[", "`", "{", "~", "\x7F", "\x80", "\xC1stg", "\xFF"})
            cases.push_back({p});
        const std::string letters_run = "STG0100/";
        for (const std::size_t n : {0x7Fu, 0x80u, 0x81u, 0x100u}) {
            std::string s;
            while (s.size() < n) s += letters_run;
            s.resize(n);
            cases.push_back({s});
            cases.push_back({s, false});  // no NUL written: the bytes after it in memory decide (the pattern below)
        }
        // A whole name followed by 0x80 - len bytes without a NUL in reach.
        cases.push_back({std::string("ADVERTISE.TXD") + std::string(0x80u - 13u, 'Q'), false});

        std::mt19937 rng(0xA5A10u);
        u32 compared = 0, found = 0, unknown = 0, declined = 0, pure_checked = 0;
        u32 unknown_not_past_z = 0;
        for (const Case& k : cases) {
            // The path area: the case's bytes, then filler (so an unterminated case reads defined bytes).
            std::string filler(0x200u, '\0');
            for (auto& ch : filler) ch = static_cast<char>('A' + rng() % 26u);
            m.put_bytes(kPath, k.bytes + filler, true);
            if (k.nul) m.bus.write8(kPath + static_cast<u32>(k.bytes.size()), 0u);
            std::string path;
            for (u32 i = 0;; ++i) {
                const u8 b = m.bus.read8(kPath + i);
                if (b == 0u) break;
                path.push_back(static_cast<char>(b));
            }
            const Start start = make_start(rng);
            apply(m, start);
            const bool a = m.call(kExists);
            check(a, "original exists(" + printable(k.bytes) + ") did not return");
            if (!a) continue;
            const Snapshot original = snap(m);
            apply(m, start);
            m.cpu.gpr[1] = kStack;
            m.cpu.lr = kFinish;
            const bool served = ds_asyncio::serve_exists(m.cpu);
            if (!served) {
                ++declined;
                // A decline writes nothing.
                const Snapshot untouched = snap(m);
                check(std::equal(untouched.stack.begin(), untouched.stack.end(), start.stack.begin()),
                      "a declining owner wrote the stack for " + printable(k.bytes));
                continue;
            }
            const Snapshot owner = snap(m);
            const std::string why = differ(original, owner);
            check(why.empty(), "exists(" + printable(k.bytes) + "): " + why);
            ++compared;
            if (original.gpr[3] != 0u) ++found;
            const NameListGate::Answer answer = gate.exists(path);
            if (answer == NameListGate::Answer::Unknown) {
                ++unknown;
                const s32 c0 = path.empty() ? 0 : static_cast<s8>(path[0] >= 'a' && path[0] <= 'z' ? path[0] - 0x20 : path[0]);
                if (c0 <= 'Z') ++unknown_not_past_z;
            } else {
                ++pure_checked;
                check((answer == NameListGate::Answer::Yes) == (original.gpr[3] != 0u),
                      "pure exists(" + printable(path) + ") " + (answer == NameListGate::Answer::Yes ? "yes" : "no") +
                          ", original " + std::to_string(original.gpr[3]));
                check(gate.contains(path) == (answer == NameListGate::Answer::Yes),
                      "contains(" + printable(path) + ") disagrees with exists");
            }
        }
        check(found >= 3614u * 3u, "every name, its lower-case and its '\\' variant found (" + std::to_string(found) + ")");
        check(unknown_not_past_z == 0u, "Unknown only for first bytes past 'Z'");

        // ---- negative controls (each must disagree with the original somewhere) -------------------------------------
        const auto original_answer = [&](const std::string& p) {
            m.put_bytes(kPath, p, true);
            apply(m, make_start(rng));
            require(m.call(kExists), "original exists did not return");
            return m.cpu.gpr[3] != 0u;
        };
        for (const auto& [mutant, label] : {std::pair{Mutant::ForwardIndex, "an index built forward"},
                                           std::pair{Mutant::NoUpperCase, "no upper-casing"},
                                           std::pair{Mutant::NoBackslash, "no '\\' rewrite"}}) {
            bool caught = false;
            for (std::size_t i = 0; i < names.size() && !caught; i += 7u) {
                for (const std::string& p : {names[i], lower(names[i]), back(names[i])})
                    if (mutant_exists(names, mutant, p) != original_answer(p)) caught = true;
            }
            check(caught, std::string("negative control not caught: ") + label);
        }
        {
            // An owner whose frame omits the saved registers: the stack comparison must see it.
            m.put_bytes(kPath, "stg0100/stg0100.fog", true);
            const Start start = make_start(rng);
            apply(m, start);
            require(m.call(kExists), "original exists did not return");
            const Snapshot original = snap(m);
            apply(m, start);
            m.cpu.gpr[1] = kStack;
            m.cpu.lr = kFinish;
            require(ds_asyncio::serve_exists(m.cpu), "the owner declined a disc path");
            for (u32 i = 0; i < 16u; ++i) m.bus.write8(kStack - 0xA0u + 0x90u + i, start.stack[kWindow - 0xA0u + 0x90u + i]);
            check(!differ(original, snap(m)).empty(), "negative control not caught: a frame without the saved registers");
        }

        // ---- 3. TBGRead's reported size ---------------------------------------------------------------------------
        u32 sizes_checked = 0;
        bool rounding_caught = false;
        for (const u32 chunk : {0x2000u, 0u, 0x100u, 0x7FFFFFFFu}) {  // 0x80000000 (negative) never ends for some lengths
            for (const u32 length : {0u, 1u, 31u, 32u, 33u, 0x7FFu, 0x800u, 0x1FE1u, 0x1FFFu, 0x2000u, 0x2001u, 0x201Fu,
                                     0x2020u, 0x3FFFu, 0x4000u, 0x4001u, 110752u, 0x1B0A5u, 0x7FFFFFE1u, 0x7FFFFFFFu,
                                     0x80000000u, 0x80000001u, 0xFFFFFFE0u}) {
                if (chunk != 0u && chunk < 0x2000u && length > 0x100000u) continue;  // too many stand-in calls; same rule
                m.bus.write32(kFile + 4u, length);
                m.bus.write32(kCell, kDest);
                m.cpu.gpr[3] = 0x81470000u;  // manager (unused by the loop)
                m.cpu.gpr[4] = kFile;
                m.cpu.gpr[5] = kCell;
                m.cpu.gpr[6] = 0u;
                m.cpu.gpr[7] = chunk;
                const u32 calls = g_fread_calls;
                require(m.call(kReadLoop), "the read loop 0x80045150 did not return");
                const u32 original = m.cpu.gpr[3];
                const u32 native = BgReadSizes::reported(length, chunk);
                check(original == native, "reported(" + hex(length) + ", chunk " + hex(chunk) + ") original " +
                                              hex(original) + " native " + hex(native));
                check((length == 0u && chunk != 0u) ? g_fread_calls == calls : g_fread_calls > calls,
                      "RwFread calls (none for an empty file with a chunk; one even for an empty file with chunk 0)");
                // Negative control: the raw byte count (no rounding of the last chunk) must differ somewhere.
                if (length != original) rounding_caught = true;
                ++sizes_checked;
            }
        }
        check(rounding_caught, "negative control not caught: a reported size without the last chunk's rounding");
        check(BgReadSizes::allocation(0u) == 0u && BgReadSizes::allocation(1u) == 32u &&
                  BgReadSizes::allocation(32u) == 32u && BgReadSizes::allocation(110752u) == 110752u &&
                  BgReadSizes::allocation(0x1B0A5u) == 0x1B0C0u,
              "allocation = roundup32(length)");

        // ---- 4. the prefetcher --------------------------------------------------------------------------------------
        u64 prefetched_bytes = 0;
        {
            const auto root = gekko::test_support::scratch_directory("gekko-ds-asyncio-tests");
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
            std::filesystem::create_directories(root / "stg0100");
            const u32 sizes[] = {1u, 0xFFFu, 0x1000u, 0x1001u, 110752u, 0x40000u};
            for (std::size_t i = 0; i < std::size(sizes); ++i) {
                std::ofstream out(root / "stg0100" / ("f" + std::to_string(i) + ".one"), std::ios::binary);
                std::vector<char> bytes(sizes[i]);
                for (u32 j = 0; j < sizes[i]; ++j) bytes[j] = static_cast<char>(j * 7u + i);
                out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            }
            assets::AssetSystem assets;
            std::vector<u8> identity(0x20u, 0u);
            std::string error;
            require(shadow::backends::mount_host_directory(assets, root, identity, error), "the fixture did not mount");
            u64 expected_bytes = 0, expected_pages = 0;
            {
                ds_asyncio::Prefetcher prefetcher(assets);
                prefetcher.start();
                prefetcher.submit(assets::AssetId{});  // invalid: ignored
                for (std::size_t i = 0; i < std::size(sizes); ++i) {
                    const s32 entry = assets.names().resolve("stg0100/f" + std::to_string(i) + ".one");
                    require(entry >= 0, "a fixture file did not resolve");
                    prefetcher.submit(assets.asset_of(static_cast<u32>(entry)));
                    expected_bytes += sizes[i];
                    expected_pages += (sizes[i] + 0xFFFu) / 0x1000u;
                }
                prefetcher.drain_for_test();
                const ds_asyncio::Prefetcher::Stats st = prefetcher.stats();
                check(st.submitted == std::size(sizes), "prefetch: submitted count");
                check(st.prefetched + st.coalesced == std::size(sizes) && st.failed == 0u, "prefetch: every file paged in");
                check(st.coalesced != 0u || (st.bytes == expected_bytes && st.pages == expected_pages),
                      "prefetch: bytes " + std::to_string(st.bytes) + " pages " + std::to_string(st.pages));
                prefetched_bytes = st.bytes;
                // Shutdown with work queued: the destructor stops and joins.
                for (int r = 0; r < 64; ++r)
                    for (std::size_t i = 0; i < std::size(sizes); ++i)
                        prefetcher.submit(assets.asset_of(
                            static_cast<u32>(assets.names().resolve("stg0100/f" + std::to_string(i) + ".one"))));
            }
        }

        std::printf("ds asyncio: index 27/27 words; exists %u cases against the original (%u found, %u declined to the "
                    "original, pure gate %u checked / %u unknown); reported size %u cases; prefetch %llu bytes; "
                    "%llu checks, %d failure(s)\n",
                    compared, found, declined, pure_checked, unknown, sizes_checked,
                    static_cast<unsigned long long>(prefetched_bytes), g_checks, g_failures);
    } catch (const std::exception& error) {
        std::printf("ERROR: %s\n", error.what());
        return 1;
    }
    return g_failures == 0 ? 0 : 1;
}
