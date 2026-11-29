// liveness-roots: reference-interpreter-only
// io-cri (docs/io/io-cri/README.md): ADXF's AFS entry range as the I/O engine reads it
// (NativeCriFileDevice::afs_range) against the ORIGINAL adxf_GetFnameRangeEx 0x803C6348 of the game's DOL in the
// reference interpreter (with its original callees: strncpy 0x803ADB0C, the ADX error report 0x803BE0EC and what it
// calls).
//
// Partition tables are built in free guest RAM and published through ADXF's pointer table 0x805B4804: a 16-bit table
// (mode 0, the voice archive's: the partition buffer 0x805824F0 has this layout) with 4,480 files like PRS_VOICE_E.afs, a
// 32-bit table (mode 1) whose sizes wrap the 32-bit sum, an empty table, a name of exactly 0x100 bytes without a NUL.
// Every query (fixed edge cases: partition ids -1 / 0 / 255 / 256, a missing partition, files -1 / 0 / count-1 / count;
// then 3,000 seeded random ones) runs the original, then the native reading the same memory, and compares: success
// (r3 == 0) or failure (r3 == -3 and the original's failure outputs: dir 0, offset -1, sectors -1), the name buffer as
// strncpy left it, dir, offset (sectors) and size (sectors). Negative controls: three mutated readings (the size of the
// file itself added to its offset, the partition's base offset +0x114 dropped, the 16/32-bit layout flag ignored) must
// each disagree with the original on some query.
//
// usage: native_cri_afs_tests <sys/main.dol>

#include "gekko/cpu.h"
#include "gekko/guest_memory.h"
#include "gekko/native_cri_file_device.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace gekko;

namespace {

constexpr u32 kGetFnameRangeEx = 0x803C6348u;
constexpr u32 kPartitions = NativeCriFileDevice::kAfsPartitions;
constexpr u32 kR13 = 0x805EC500u, kR2 = 0x805FA780u;
constexpr u32 kFinish = 0x817FF000u, kStack = 0x817E0000u;
constexpr u32 kTables = 0x81400000u;  // partition tables
constexpr u32 kOut = 0x817F0000u;     // name buffer (0x100), then dir / offset / sectors words

int g_failures = 0, g_checks = 0;
void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        if (g_failures <= 40) std::printf("FAIL: %s\n", what.c_str());
    }
}
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Machine {
    GuestMemory bus;
    Cpu cpu{bus};

    explicit Machine(const std::vector<u8>& dol) {
        const auto word = [&](std::size_t offset) { return load_be32(dol.data() + offset); };
        for (u32 i = 0; i < 18u; ++i) {
            const u32 offset = word(i * 4u), address = word(0x48u + i * 4u), size = word(0x90u + i * 4u);
            if (!size) continue;
            require(std::uint64_t(offset) + size <= dol.size(), "invalid DOL extent");
            bus.write_block(address, dol.data() + offset, size);
        }
        // The function as recovered (README area 08 / docs/io/io-cri): stwu r1,-0x30(r1); its `lhz r29, 0x118(r30)`.
        require(bus.read32(kGetFnameRangeEx) == 0x9421FFD0u && bus.read32(0x803C64E8u) == 0xA3BE0118u,
                "unexpected adxf_GetFnameRangeEx instruction evidence");
        cpu.reset();
        cpu.gpr[2] = kR2;
        cpu.gpr[13] = kR13;
        cpu.set_msr(cpu.msr() | kMsrDR | kMsrIR | kMsrFP);
    }

    bool call(u32 entry, std::initializer_list<u32> args) {
        u32 r = 3u;
        for (const u32 v : args) cpu.gpr[r++] = v;
        cpu.gpr[1] = kStack;
        cpu.lr = kFinish;
        cpu.pc = entry;
        u64 steps = 0;
        while (cpu.pc != kFinish && !cpu.stopped() && steps++ < 50'000'000ull) cpu.run_steps(1u);
        return cpu.pc == kFinish && !cpu.stopped();
    }
};

std::vector<u8> read_file(const char* path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<u8>{std::istreambuf_iterator<char>(input), {}};
}

struct Table {
    u32 at = 0, count = 0;
    bool wide = false;
};

// A partition table as adxf_GetPtStat / adxf_LoadPtBothNw leave it: +8 count, +0xC u16 count, +0xF layout (1 = 32-bit),
// +0x10 name, +0x110 dir, +0x114 base offset, +0x118 first offset, then the sizes (16- or 32-bit).
Table build(GuestMemory& bus, u32 at, u32 count, bool wide, const std::string& name, bool name_unterminated, u32 base,
            u32 first, std::mt19937& random) {
    const u32 bytes = 0x11Cu + count * 4u + 0x40u;
    for (u32 i = 0; i < bytes; i += 4u) bus.write32(at + i, 0u);
    bus.write32(at + 0x8u, count);
    bus.write16(at + 0xCu, static_cast<u16>(count));
    bus.write8(at + 0xFu, wide ? 1u : 0u);
    for (u32 i = 0; i < 0x100u; ++i) bus.write8(at + 0x10u + i, 0u);
    for (std::size_t i = 0; i < name.size() && i < 0x100u; ++i) bus.write8(at + 0x10u + static_cast<u32>(i), static_cast<u8>(name[i]));
    if (name_unterminated)
        for (u32 i = static_cast<u32>(name.size()); i < 0x100u; ++i) bus.write8(at + 0x10u + i, static_cast<u8>('A' + i % 26u));
    bus.write32(at + 0x110u, 0x00C0FFEEu);
    bus.write32(at + 0x114u, base);
    if (wide) {
        bus.write32(at + 0x118u, first);
        for (u32 i = 0; i < count; ++i) bus.write32(at + 0x11Cu + i * 4u, random() % 3u == 0u ? random() : random() % 0x400u);
    } else {
        bus.write16(at + 0x118u, static_cast<u16>(first));
        for (u32 i = 0; i < count; ++i) bus.write16(at + 0x11Au + i * 2u, static_cast<u16>(random() % 0x60u));
    }
    return {at, count, wide};
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::printf("usage: native_cri_afs_tests <sys/main.dol>\n");
        return 2;
    }
    try {
        const std::vector<u8> dol = read_file(argv[1]);
        require(dol.size() > 0x100u, "cannot read the DOL");
        Machine m(dol);
        std::mt19937 random(0xAF5u);
        for (u32 i = 0; i < 0x100u; ++i) m.bus.write32(kPartitions + i * 4u, 0u);
        const Table voice = build(m.bus, kTables, 4480u, false, "PRS_VOICE_E.afs", false, 0u, 9u, random);
        const Table wide = build(m.bus, kTables + 0x10000u, 300u, true, "sound\\wide.afs", false, 0x123u, 0x40000u, random);
        const Table empty = build(m.bus, kTables + 0x20000u, 0u, false, "empty.afs", false, 0u, 0u, random);
        const Table longname = build(m.bus, kTables + 0x30000u, 40u, false, "X", true, 7u, 1u, random);
        m.bus.write32(kPartitions + 0u * 4u, voice.at);
        m.bus.write32(kPartitions + 1u * 4u, wide.at);
        m.bus.write32(kPartitions + 5u * 4u, empty.at);
        m.bus.write32(kPartitions + 255u * 4u, longname.at);

        struct Query {
            u32 partition, file;
        };
        std::vector<Query> queries = {{0u, 0u},        {0u, 1u},          {0u, 4479u},      {0u, 4480u},
                                      {0u, ~0u},       {1u, 0u},          {1u, 299u},       {1u, 300u},
                                      {2u, 0u},        {5u, 0u},          {255u, 0u},       {255u, 39u},
                                      {256u, 0u},      {~0u, 0u},         {0x80000000u, 1u}, {0u, 0x7FFFFFFFu}};
        const u32 ids[] = {0u, 1u, 2u, 5u, 255u, 256u};
        for (int i = 0; i < 3000; ++i) {
            const u32 pt = ids[random() % 6u];
            const u32 count = pt == 0u ? 4480u : pt == 1u ? 300u : pt == 255u ? 40u : 4u;
            queries.push_back({pt, random() % 8u == 0u ? random() : random() % (count + 2u)});
        }

        // The mutated readings (negative controls): they must each disagree with the original somewhere.
        enum Mutation { kInclusive, kNoBase, kNoLayout, kMutations };
        u32 mutant_misses[kMutations] = {};
        const auto mutant = [&](Mutation which, const Query& q, u32& sector) {
            NativeCriFileDevice::AfsRange r;
            if (!NativeCriFileDevice::afs_range(m.cpu, q.partition, q.file, r)) return false;
            const u32 pt = m.bus.read32(kPartitions + q.partition * 4u);
            sector = r.sector;
            if (which == kInclusive) sector += r.sectors;
            if (which == kNoBase) sector -= m.bus.read32(pt + 0x114u);
            if (which == kNoLayout && m.bus.read8(pt + 0xFu) == 1u) {  // read a 32-bit table as a 16-bit one
                u32 sum = m.bus.read16(pt + 0x118u);
                for (u32 i = 0; i < q.file; ++i) sum += m.bus.read16(pt + 0x11Au + i * 2u);
                sector = m.bus.read32(pt + 0x114u) + sum;
            }
            return true;
        };

        u32 successes = 0, failures = 0;
        for (const Query& q : queries) {
            for (u32 i = 0; i < 0x100u; ++i) m.bus.write8(kOut + i, 0xEEu);
            for (u32 i = 0; i < 3u; ++i) m.bus.write32(kOut + 0x100u + i * 4u, 0xA5A5A5A5u);
            const std::string what = "partition " + std::to_string(static_cast<s32>(q.partition)) + " file " +
                                     std::to_string(static_cast<s32>(q.file));
            if (!m.call(kGetFnameRangeEx, {q.partition, q.file, kOut, kOut + 0x100u, kOut + 0x104u, kOut + 0x108u})) {
                check(false, what + ": the original did not return (" + m.cpu.stop().detail + ")");
                break;
            }
            const u32 r3 = m.cpu.gpr[3];
            const u32 dir = m.bus.read32(kOut + 0x100u), offset = m.bus.read32(kOut + 0x104u),
                      size = m.bus.read32(kOut + 0x108u);
            NativeCriFileDevice::AfsRange range;
            const bool ok = NativeCriFileDevice::afs_range(m.cpu, q.partition, q.file, range);
            check(ok == (r3 == 0u), what + ": success " + std::to_string(ok) + " vs original r3 " + std::to_string(static_cast<s32>(r3)));
            if (!ok) {
                ++failures;
                check(r3 == 0xFFFFFFFDu && dir == 0u && offset == ~0u && size == ~0u, what + ": the original's failure outputs");
                continue;
            }
            ++successes;
            check(dir == range.dir, what + ": dir");
            check(offset == range.sector, what + ": offset " + std::to_string(offset) + " vs " + std::to_string(range.sector));
            check(size == range.sectors, what + ": size " + std::to_string(size) + " vs " + std::to_string(range.sectors));
            std::string copied;
            for (u32 i = 0; i < 0x100u; ++i) {
                const u8 ch = m.bus.read8(kOut + i);
                if (ch == 0u) break;
                copied.push_back(static_cast<char>(ch));
            }
            check(copied == range.name, what + ": name '" + copied + "' vs '" + range.name + "'");
            for (int k = 0; k < kMutations; ++k) {
                u32 sector = 0;
                if (mutant(static_cast<Mutation>(k), q, sector) && sector != offset) ++mutant_misses[k];
            }
        }
        check(successes > 1000u && failures > 100u, "both outcomes were exercised");
        check(mutant_misses[kInclusive] > 0u, "(control) the inclusive sum is detected");
        check(mutant_misses[kNoBase] > 0u, "(control) the dropped base offset is detected");
        check(mutant_misses[kNoLayout] > 0u, "(control) the ignored 16/32-bit layout is detected");
        std::printf("AFS entry range: %zu queries against adxf_GetFnameRangeEx (%u found, %u refused), controls %u / %u / %u "
                    "disagreements, %d checks, %d failure(s)\n",
                    queries.size(), successes, failures, mutant_misses[kInclusive], mutant_misses[kNoBase],
                    mutant_misses[kNoLayout], g_checks, g_failures);
    } catch (const std::exception& error) {
        std::printf("ERROR: %s\n", error.what());
        return 1;
    }
    return g_failures == 0 ? 0 : 1;
}
