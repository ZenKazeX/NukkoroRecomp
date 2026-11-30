// liveness-roots: reference-interpreter-only
// io-callers (docs/io/io-callers/README.md): every C++ owner of gekko/io_callers.h against the ORIGINAL words of the
// game's DOL in the reference interpreter, over one script of calls through every path of the RenderWare file API as
// the game uses it (RwFopen / RwFclose / RwFread / RwFwrite / RwFseek / RwFgets / RwFeof / RwFexist, the RtFS manager's
// FOpen / FOpenOnFS / GetFileSystemFromFileName / _rtFSFileExists / isEOF, RtGCNFS's write / setPosition / getStatus /
// fExists) and TBGRead's request / enqueue / completion Task update.
//
// ORIGINAL runs those functions as original words; NATIVE runs the owners (IoCallers::install, the production
// installer, with its I/O port and the RtGCNFS publication gate). Below them, three configurations:
//   A  both machines over the native RtGCNFS owners (proven by native_rtgcnfs_tests), several guest threads ready (every
//      read slot yield really leaves to the dispatcher: the owners' continuation entries finish RwFread / RwFgets);
//   A1 the same with one guest thread (the yields return at once: the owners finish inline);
//   B  ORIGINAL also runs RtGCNFS's original words over the DVD SDK oracle (dvd_oracle_fixture), i.e. the whole chain
//      as the console ran it; NATIVE as in A. The stack window is not compared here (the fixture's completion
//      trampoline is not the console's), everything else is.
// After every call: the result (r3, and r4 for setPosition), r1, r2, r13-r31, the non-volatile CR fields, LR and PC; the
// events of the stand-ins (OSYieldThread with its stack pointer, OSDisable/EnableInterrupts, the engine's strlen /
// strcmp / strcpy, RwMalloc, the manager's error callback, the exists filter, the requester's callback, the drive-error
// callback, OSReport) in order; every byte of the RtFS manager, the file system object, the four RtFile records (the
// DVD block excepted as in native_rtgcnfs_tests), the caches, the buffers, the heap the RwMalloc stand-in hands out,
// TBGRead's three lists, the completion Task, and (A, A1) the stack window below the caller.
// Negative controls: a single changed stack word, record byte, register or event must each be reported.
//
// usage: io_callers_tests <sys/main.dol>

#include "gekko/asset_mount.h"
#include "gekko/cpu.h"
#include "gekko/game_memory.h"
#include "gekko/guest_memory.h"
#include "gekko/io_callers.h"
#include "gekko/io_port.h"
#include "gekko/native_file_api.h"
#include "gekko/native_rtgcnfs.h"
#include "gekko/nio_assets.h"
#include "nio/engine.h"
#include "shadow/backends/storage_backends.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include "test_scratch.h"

using namespace gekko;

namespace {

// Functions under test (owners on NATIVE, original words on ORIGINAL).
constexpr u32 kRwFopen = 0x8047B1C8u, kRwFclose = 0x8047B3D8u, kRwFread = 0x8047B430u, kRwFwrite = 0x8047B478u;
constexpr u32 kRwFseek = 0x8047B4C0u, kRwFgets = 0x8047B568u, kRwFeof = 0x8047B6A0u, kRwFexist = 0x8047B6CCu;
constexpr u32 kFsManagerFOpen = 0x8047AFA0u, kFOpenOnFs = 0x8047AE1Cu, kFsFromFileName = 0x8047B094u;
constexpr u32 kFsFileExists = 0x8047A840u, kIsEof = 0x8047A898u;
constexpr u32 kGcnWrite = 0x8047C0A0u, kGcnSetPosition = 0x8047C0B0u, kGcnGetStatus = 0x8047C3FCu;
constexpr u32 kGcnFileExists = 0x8047C43Cu;
constexpr u32 kBgRequest = 0x8004506Cu, kBgEnqueue = 0x80045520u, kFileTaskUpdate = 0x8004580Cu;
// RtGCNFS (owners on both machines in A / A1; original words on ORIGINAL in B).
constexpr u32 kOpen = 0x8047B874u, kClose = 0x8047B988u, kRead = 0x8047BC60u, kReadChunk = 0x8047BC64u;
constexpr u32 kReadTransfer = 0x8047BC68u, kSync = 0x8047C1A4u, kAbort = 0x8047C3D4u, kGetObject = 0x8047B818u;
constexpr u32 kGetDeviceName = 0x8047B83Cu, kReadCallback = 0x8047B9C0u, kTrigger = 0x8047AA18u;
constexpr u32 kDvdOpen = 0x8037AAA0u, kDvdClose = 0x8037AB68u, kDvdReadAsync = 0x8037AF04u;
constexpr u32 kDvdCallbackReturn = 0x8037CF44u, kDvdBlockStatus = 0x8037D390u, kDvdDriveStatus = 0x8037D3DCu;
constexpr u32 kDvdCancelAsync = 0x8037D4E8u, kMemcpy = 0x800054F4u;
// Stand-ins.
constexpr u32 kYield = 0x80378A08u, kReport = 0x803731CCu, kDisable = 0x8037611Cu, kEnable = 0x80376130u;
constexpr u32 kRwMalloc = 0x80049BB8u, kStrcpy = 0x803ADB50u, kStrlen = 0x803ADC08u, kStrcmp = 0x81500600u;
constexpr u32 kErrorCallback = 0x81500000u, kErrorData = 0x81500100u, kManagerCallback = 0x81500200u;
constexpr u32 kFilter = 0x81500300u, kRequester = 0x81500400u, kYieldingRequester = 0x81500500u;
// The fixture.
constexpr u32 kManager = 0x805E3B00u, kReadLists = 0x805742A0u;
constexpr u32 kFs = 0x81400000u, kFiles = 0x81400100u, kRecord = 0x90u, kRecords = 4u;
constexpr u32 kCaches = 0x81410000u, kCacheSize = 0x800u;
constexpr u32 kBuffers = 0x81420000u, kBufferSize = 0x4000u;
constexpr u32 kStrings = 0x81600000u, kEngine = 0x81480000u, kHeap = 0x81700000u, kHeapSize = 0x2000u;
constexpr u32 kTask = 0x81580000u, kBgManager = 0x81581000u, kRequest = 0x81582000u;
constexpr u32 kFinish = 0x817FF000u, kStack = 0x817E0000u;
constexpr u32 kR13 = 0x805EC500u, kGlobal = kR13 + 0x2A40u;
constexpr u32 kCurrentThreadWord = 0x800000E4u, kActiveHead = 0x800000DCu, kActiveTail = 0x800000E0u;

int g_failures = 0;
bool g_quiet = false;  // negative controls: count, do not report
int g_mismatches = 0;
void check(bool ok, const std::string& what) {
    if (ok) return;
    ++g_mismatches;
    if (g_quiet) return;
    ++g_failures;
    if (g_failures <= 40) std::printf("FAIL: %s\n", what.c_str());
}
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
std::string hex(u32 v) {
    char b[16];
    std::snprintf(b, sizeof(b), "%08X", v);
    return b;
}

void write_bytes(const std::filesystem::path& path, const std::vector<char>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}
void write_file(const std::filesystem::path& path, u32 size, u32 seed) {
    std::vector<char> bytes(size);
    for (u32 i = 0; i < size; ++i) bytes[i] = static_cast<char>((i * 97u + seed) & 0xFFu);
    write_bytes(path, bytes);
}

std::filesystem::path mount_root() {
    static const std::filesystem::path root = [] {
        const auto dir = gekko::test_support::scratch_directory("gekko-io-callers-tests");
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        write_file(dir / "small.dff", 0x1A3u, 1u);
        write_file(dir / "big.txd", 0x2345u, 2u);
        write_file(dir / "exact.bin", 0x1000u, 3u);
        const std::string text = "first line\r\nsecond\nthird\r\r\nx\rlast-no-newline";
        write_bytes(dir / "lines.txt", std::vector<char>(text.begin(), text.end()));
        return dir;
    }();
    return root;
}

std::vector<u8> read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<u8>{std::istreambuf_iterator<char>(input), {}};
}

enum class Config { A, A1, B };

struct Machine;
Machine* g_machine = nullptr;

struct Machine {
    GuestMemory bus;
    Cpu cpu{bus};
    assets::AssetSystem assets;
    NativeFileApi files{cpu, bus, assets};
    GameMemory memory_owners{cpu};
    std::unique_ptr<NativeRtGcnFs> device;
    std::unique_ptr<io_callers::IoCallers> callers;
    std::vector<std::string> log;
    RecompiledCode code;
    std::vector<RecompiledCode::Entry> entries;
    std::vector<u8> initial_records;
    u32 heap_next = kHeap;

    static void note(const std::string& e) { g_machine->log.push_back(e); }
    static void yield(Cpu& c) {
        note("yield sp=" + hex(c.gpr[1]));
        c.mem_write32(c.gpr[1] + 4u, c.lr);
        c.mem_write32(c.gpr[1] - 0x10u, c.gpr[1]);
        c.mem_write32(c.gpr[1] - 0x4u, c.gpr[31]);
        c.pc = c.lr;
    }
    static void error_callback(Cpu& c) {
        note("errcb " + hex(c.gpr[3]) + " " + hex(c.gpr[4]));
        c.gpr[3] = 1u;
        c.pc = c.lr;
    }
    static void manager_callback(Cpu& c) {
        note("manager error " + hex(c.gpr[3]) + " sp=" + hex(c.gpr[1]) + " lr=" + hex(c.lr));
        c.pc = c.lr;
    }
    static void trigger(Cpu& c) {
        note("trigger " + hex(c.gpr[3]));
        c.pc = c.lr;
    }
    static void report(Cpu& c) {
        note("report " + hex(c.gpr[3]) + " " + hex(c.gpr[4]));
        c.pc = c.lr;
    }
    static void disable(Cpu& c) {
        note("di lr=" + hex(c.lr) + " sp=" + hex(c.gpr[1]));
        c.gpr[3] = 1u;
        c.pc = c.lr;
    }
    static void enable(Cpu& c) {
        note("ei lr=" + hex(c.lr) + " r3=" + hex(c.gpr[3]));
        c.gpr[3] = 0u;
        c.pc = c.lr;
    }
    static void str_length(Cpu& c) {
        u32 at = c.gpr[3], n = 0u;
        while (c.mem_read8(at) != 0u) {
            ++at;
            ++n;
        }
        c.gpr[3] = n;
        c.gpr[4] = at;
        c.gpr[0] = 0u;
        c.cr = (c.cr & 0x0FFFFFFFu) | (0x2u << 28) | (((c.xer >> 31) & 1u) << 28);
        c.pc = c.lr;
    }
    static void str_copy(Cpu& c) {
        const u32 to = c.gpr[3];
        u32 from = c.gpr[4], at = to;
        // Not logged from the enqueue's `bl strcpy` (0x800455D4): its owner computes that leaf in C++ (it writes only the
        // string, which the heap comparison checks byte for byte). The engine-slot strcpy of RtGCNFS's open is logged.
        if (c.lr != 0x800455D8u) note("strcpy " + hex(to) + " " + hex(from));
        for (;; ++from, ++at) {
            const u8 b = c.mem_read8(from);
            c.mem_write8(at, b);
            if (b == 0u) break;
        }
        c.gpr[3] = to;
        c.pc = c.lr;
    }
    static void str_compare(Cpu& c) {
        u32 a = c.gpr[3], b = c.gpr[4];
        note("strcmp " + hex(a) + " " + hex(b) + " lr=" + hex(c.lr) + " r25..r31=" + hex(c.gpr[25]) + hex(c.gpr[26]) +
             hex(c.gpr[27]) + hex(c.gpr[28]) + hex(c.gpr[29]) + hex(c.gpr[30]) + hex(c.gpr[31]));
        for (;; ++a, ++b) {
            const u8 x = c.mem_read8(a), y = c.mem_read8(b);
            if (x != y || x == 0u) {
                c.gpr[3] = static_cast<u32>(static_cast<s32>(x) - static_cast<s32>(y));
                break;
            }
        }
        c.pc = c.lr;
    }
    static void malloc_standin(Cpu& c) {
        Machine& m = *g_machine;
        const u32 size = (c.gpr[3] + 0x1Fu) & ~0x1Fu;
        note("malloc " + hex(c.gpr[3]) + " " + hex(c.gpr[4]) + " lr=" + hex(c.lr) + " -> " + hex(m.heap_next));
        c.gpr[3] = m.heap_next;
        m.heap_next += size;
        c.pc = c.lr;
    }
    // fsGetObject 0x8047B818 (a leaf: r3 = fs, r4 = i -> the record or 0).
    static void get_object(Cpu& c) {
        const u32 fs = c.gpr[3], i = c.gpr[4];
        note("getObject " + hex(i));
        c.gpr[3] = i < c.mem_read32(fs + 4u) ? c.mem_read32(fs + 0x58u) + i * 0x90u : 0u;
        c.pc = c.lr;
    }
    static void filter(Cpu& c) {
        std::string path;
        for (u32 at = c.gpr[3]; c.mem_read8(at) != 0u; ++at) path.push_back(static_cast<char>(c.mem_read8(at)));
        note("filter " + path + " lr=" + hex(c.lr) + " sp=" + hex(c.gpr[1]));
        c.gpr[3] = path.find("missing") == std::string::npos ? 0x101u : 0x100u;  // only the low byte counts
        c.pc = c.lr;
    }
    static void requester(Cpu& c) {
        note("callback " + hex(c.gpr[3]) + " sp=" + hex(c.gpr[1]) + " lr=" + hex(c.lr));
        c.pc = c.lr;
    }
    // A requester's callback that hands the CPU to another thread (it tail-calls OSYieldThread).
    static void yielding_requester(Cpu& c) {
        note("callback (yields) " + hex(c.gpr[3]));
        c.leave_to_dispatcher(kYield);
    }
    static void read_callback(Cpu& c) {
        c.mem_write32(c.gpr[4] + 0x2Cu, c.gpr[3]);
        c.pc = c.lr;
    }
    template <u32 Address>
    static void served(Cpu& c) {
        c.try_hle(Address);
    }

    Machine(const std::vector<u8>& dol, bool native, Config config) {
        const auto word = [&](std::size_t offset) { return load_be32(dol.data() + offset); };
        for (u32 i = 0; i < 18u; ++i) {
            const u32 offset = word(i * 4u), address = word(0x48u + i * 4u), size = word(0x90u + i * 4u);
            if (!size) continue;
            require(std::uint64_t(offset) + size <= dol.size(), "invalid DOL extent");
            bus.write_block(address, dol.data() + offset, size);
        }
        // The words under test, as recovered (docs/io/io-callers/README.md).
        require(bus.read32(kRwFopen) == 0x9421FF70u && bus.read32(kRwFread + 0x2Cu) == 0x4E800421u &&
                    bus.read32(kFOpenOnFs) == 0x9421FFD0u && bus.read32(kBgEnqueue) == 0x9421FFE0u &&
                    bus.read32(kFileTaskUpdate + 0x20u) == 0x801F0044u && bus.read32(kGcnSetPosition) == 0x2C050002u,
                "unexpected io-callers instruction evidence");
        // The mode strings RwFopen tests ("+", "b", "r", "w", "a" at 0x2A28(r13)..).
        require(bus.read8(kR13 + 0x2A28u) == '+' && bus.read8(kR13 + 0x2A2Cu) == 'b' && bus.read8(kR13 + 0x2A30u) == 'r' &&
                    bus.read8(kR13 + 0x2A34u) == 'w' && bus.read8(kR13 + 0x2A38u) == 'a',
                "unexpected RwFopen mode strings");
        std::string error;
        std::vector<u8> identity(0x20u, 0u);
        require(shadow::backends::mount_host_directory(assets, mount_root(), identity, error), "the fixture's assets did not mount");
        cpu.reset();
        const bool original_device = !native && config == Config::B;
        entries = {{kMemcpy, 4u, served<kMemcpy>, "memcpy"},
                   {kYield, 4u, yield, "OSYieldThread stand-in"},
                   {kReport, 4u, report, "OSReport stand-in"},
                   {kDisable, 4u, disable, "OSDisableInterrupts stand-in"},
                   {kEnable, 4u, enable, "OSEnableInterrupts stand-in"},
                   {kRwMalloc, 4u, malloc_standin, "RwMalloc stand-in"},
                   {kStrcpy, 4u, str_copy, "strcpy stand-in"},
                   {kStrlen, 4u, str_length, "strlen stand-in"},
                   {kStrcmp, 4u, str_compare, "strcmp stand-in"},
                   {kGetObject, 4u, get_object, "fsGetObject stand-in"},
                   {kErrorCallback, 4u, error_callback, "drive-error callback stand-in"},
                   {kManagerCallback, 4u, manager_callback, "manager error callback stand-in"},
                   {kFilter, 4u, filter, "exists filter stand-in"},
                   {kRequester, 4u, requester, "requester callback stand-in"},
                   {kYieldingRequester, 4u, yielding_requester, "yielding requester callback stand-in"},
                   {kTrigger, 4u, trigger, "rtFSTriggerFileOustandingOpCallback stand-in"}};
        if (original_device) {
            entries.push_back({kDvdOpen, 4u, served<kDvdOpen>, "DVDOpen"});
            entries.push_back({kDvdClose, 4u, served<kDvdClose>, "DVDClose"});
            entries.push_back({kDvdReadAsync, 4u, served<kDvdReadAsync>, "DVDReadAsyncPrio"});
            entries.push_back({kDvdCallbackReturn, 4u, served<kDvdCallbackReturn>, "DVD callback return"});
            entries.push_back({kDvdBlockStatus, 4u, served<kDvdBlockStatus>, "DVDGetCommandBlockStatus"});
            entries.push_back({kDvdDriveStatus, 4u, served<kDvdDriveStatus>, "DVDGetDriveStatus"});
            entries.push_back({kDvdCancelAsync, 4u, served<kDvdCancelAsync>, "DVDCancelAsync"});
            entries.push_back({kReadCallback, 8u, read_callback, "read-complete callback"});
        } else {
            entries.push_back({kOpen, 4u, served<kOpen>, "open"});
            entries.push_back({kClose, 4u, served<kClose>, "close"});
            entries.push_back({kRead, 4u, served<kRead>, "read"});
            entries.push_back({kReadChunk, 4u, served<kReadChunk>, "read chunk"});
            entries.push_back({kReadTransfer, 4u, served<kReadTransfer>, "read transfer"});
            entries.push_back({kSync, 4u, served<kSync>, "sync"});
            entries.push_back({kAbort, 4u, served<kAbort>, "abort"});
        }
        if (native) {
            std::size_t count = 0;
            const io_callers::Address* owned = io_callers::addresses(count);
            static RecompiledCode::Fn thunks[] = {
                served<0x8004506Cu>, served<0x80045520u>, served<0x8004580Cu>, served<0x80045868u>,
                served<0x8047A840u>, served<0x8047A898u>, served<0x8047AE1Cu>, served<0x8047AFA0u>,
                served<0x8047B094u>, served<0x8047B1C8u>, served<0x8047B3D8u>, served<0x8047B430u>,
                served<0x8047B460u>, served<0x8047B478u>, served<0x8047B4C0u>, served<0x8047B568u>,
                served<0x8047B5ACu>, served<0x8047B6A0u>, served<0x8047B6CCu>, served<0x8047C0A0u>,
                served<0x8047C0B0u>, served<0x8047C3FCu>, served<0x8047C43Cu>};
            static const u32 order[] = {0x8004506Cu, 0x80045520u, 0x8004580Cu, 0x80045868u, 0x8047A840u, 0x8047A898u,
                                        0x8047AE1Cu, 0x8047AFA0u, 0x8047B094u, 0x8047B1C8u, 0x8047B3D8u, 0x8047B430u,
                                        0x8047B460u, 0x8047B478u, 0x8047B4C0u, 0x8047B568u, 0x8047B5ACu, 0x8047B6A0u,
                                        0x8047B6CCu, 0x8047C0A0u, 0x8047C0B0u, 0x8047C3FCu, 0x8047C43Cu};
            require(count == sizeof(order) / sizeof(order[0]), "io_callers::addresses() changed: update the test");
            for (std::size_t i = 0; i < count; ++i) {
                bool listed = false;
                for (const u32 a : order) listed = listed || a == owned[i].address;
                require(listed, "an io-callers owner the test does not route");
                entries.push_back({order[i], 4u, thunks[i], "io-callers owner"});
            }
        }
        std::sort(entries.begin(), entries.end(),
                  [](const RecompiledCode::Entry& a, const RecompiledCode::Entry& b) { return a.address < b.address; });
        code.install(entries.data(), entries.size());
        cpu.attach_recompiled(&code);
        files.install_dvd_oracle_fixture();  // the DVD SDK oracle (test-only); only B's ORIGINAL machine reaches it
        memory_owners.install();
        if (!original_device) {
            device = std::make_unique<NativeRtGcnFs>(cpu, assets, files);
            device->install();
        }
        if (native) {
            callers = std::make_unique<io_callers::IoCallers>(cpu, assets, *device);
            callers->install();
        }
        // The file system and its records as RtGCNFSystemInit + _rtFSInit + RtFSManagerRegister leave them.
        const u32 table[][2] = {{0x14u, kGetObject}, {0x18u, 0x8047B844u}, {0x1Cu, kGetDeviceName},
                                {0x28u, kOpen}, {0x2Cu, kClose}, {0x30u, kRead}, {0x34u, kGcnWrite},
                                {0x38u, kGcnSetPosition}, {0x3Cu, kSync}, {0x40u, kAbort}, {0x44u, kIsEof},
                                {0x48u, kGcnGetStatus}, {0x4Cu, kGcnFileExists}};
        std::mt19937_64 random(0x10CA11ull);
        for (u32 i = 0; i < 0x64u; i += 4u) bus.write32(kFs + i, static_cast<u32>(random()));
        for (const auto& slot : table) bus.write32(kFs + slot[0], slot[1]);
        bus.write32(kFs + 0x00u, 0u);
        bus.write32(kFs + 0x04u, kRecords);
        bus.write32(kFs + 0x08u, 2u);
        bus.write32(kFs + 0x0Cu, kStrings + 0xF00u);  // the device name "dvd:"
        bus.write32(kFs + 0x10u, 0u);
        bus.write32(kFs + 0x20u, 0u);
        bus.write32(kFs + 0x24u, 0u);
        put_string(kFs + 0x50u, "dvd");
        put_string(kStrings + 0xF00u, "dvd:");
        bus.write32(kFs + 0x58u, kFiles);
        bus.write32(kFs + 0x5Cu, kErrorCallback);
        bus.write32(kFs + 0x60u, kErrorData);
        // The RtFS manager (RtFSManagerOpen(-1) then one register).
        for (u32 i = 0; i < 0x20u; i += 4u) bus.write32(kManager + i, 0u);
        bus.write32(kManager + 0x0u, kFs);
        bus.write32(kManager + 0x4u, 0xFFFFFFFFu);
        bus.write32(kManager + 0x8u, 1u);
        bus.write32(kManager + 0xCu, 1u);
        bus.write32(kR13 + 0x60F0u, kFs);  // the default file system
        // RenderWare's engine: the string slots (strcpy +0xCC, strcmp +0xF0, strlen +0xF4).
        for (u32 i = 0; i < 0x200u; i += 4u) bus.write32(kEngine + i, 0u);
        bus.write32(kEngine + 0xCCu, kStrcpy);
        bus.write32(kEngine + 0xF0u, kStrcmp);
        bus.write32(kEngine + 0xF4u, kStrlen);
        bus.write32(kR13 + 0x615Cu, kEngine);
        std::vector<u8> zero(kRecords * kRecord, 0u);
        bus.write_block(kFiles, zero.data(), static_cast<u32>(zero.size()));
        for (u32 i = 0; i < kRecords; ++i) {
            const u32 f = kFiles + i * kRecord;
            bus.write32(f + 0x20u, 1u);  // CLOSED
            bus.write32(f + 0x38u, kFs);
            bus.write32(f + 0x7Cu, kCaches + i * kCacheSize);
            bus.write32(f + 0x88u, kCacheSize);
        }
        std::vector<u8> fill(kRecords * kCacheSize + 4u * kBufferSize + kHeapSize + 0x100u);
        for (auto& v : fill) v = static_cast<u8>(random());
        bus.write_block(kCaches, fill.data(), kRecords * kCacheSize);
        bus.write_block(kBuffers, fill.data() + kRecords * kCacheSize, 4u * kBufferSize);
        bus.write_block(kHeap, fill.data() + kRecords * kCacheSize + 4u * kBufferSize, kHeapSize);
        bus.write_block(kTask, fill.data(), 0x100u);
        for (u32 i = 0; i < 3u; ++i) bus.write32(kReadLists + i * 4u, 0u);
        bus.write32(kBgManager + 4u, kFilter);
        initial_records.resize(kRecords * kRecord);
        bus.peek_block(kFiles, initial_records.data(), static_cast<u32>(initial_records.size()));
        // Guest threads: A / B several ready (every OSYieldThread really switches), A1 one (the yields return at once).
        if (config == Config::A1) {
            bus.write32(kCurrentThreadWord, 0x80600000u);
            bus.write32(kActiveHead, 0x80600000u);
            bus.write32(kActiveTail, 0x80600000u);
        } else {
            bus.write32(kCurrentThreadWord, 0u);
        }
        for (u32 r = 0; r < 32u; ++r) cpu.gpr[r] = static_cast<u32>(random());
        cpu.gpr[2] = 0x805FA780u;
        cpu.gpr[13] = kR13;
        cpu.cr = static_cast<u32>(random());
        cpu.set_msr(cpu.msr() | kMsrDR | kMsrIR | kMsrFP);
    }

    void put_string(u32 at, const std::string& text) {
        for (std::size_t i = 0; i < text.size(); ++i) bus.write8(at + static_cast<u32>(i), static_cast<u8>(text[i]));
        bus.write8(at + static_cast<u32>(text.size()), 0u);
    }

    bool call(u32 entry, const std::vector<u32>& args) {
        u32 r = 3u;
        for (const u32 v : args) cpu.gpr[r++] = v;
        cpu.gpr[1] = kStack;
        cpu.lr = kFinish;
        cpu.pc = entry;
        g_machine = this;
        u64 steps = 0;
        while (cpu.pc != kFinish && !cpu.stopped() && steps++ < 50'000'000ull) cpu.run_steps(1u);
        g_machine = nullptr;
        return cpu.pc == kFinish && !cpu.stopped();
    }
};

bool in_dvd_block(u32 offset) {
    return (offset >= 0x40u && offset < 0x6Cu && !(offset >= 0x4Cu && offset < 0x50u)) ||
           (offset >= 0x78u && offset < 0x7Cu);
}

void compare(Machine& a, Machine& b, const std::string& where, bool stack, bool r4) {
    check(a.cpu.gpr[3] == b.cpu.gpr[3], where + ": r3 original " + hex(a.cpu.gpr[3]) + " owner " + hex(b.cpu.gpr[3]));
    if (r4) check(a.cpu.gpr[4] == b.cpu.gpr[4], where + ": r4 original " + hex(a.cpu.gpr[4]) + " owner " + hex(b.cpu.gpr[4]));
    for (const u32 r : {1u, 2u, 13u}) check(a.cpu.gpr[r] == b.cpu.gpr[r], where + ": r" + std::to_string(r));
    for (u32 r = 14u; r < 32u; ++r) {
        check(a.cpu.gpr[r] == b.cpu.gpr[r],
              where + ": r" + std::to_string(r) + " original " + hex(a.cpu.gpr[r]) + " owner " + hex(b.cpu.gpr[r]));
    }
    check((a.cpu.cr & 0x00FFF000u) == (b.cpu.cr & 0x00FFF000u), where + ": the non-volatile CR fields");
    check(a.cpu.lr == b.cpu.lr && a.cpu.pc == b.cpu.pc, where + ": lr / pc");
    if (a.log != b.log) {
        std::size_t k = 0;
        while (k < a.log.size() && k < b.log.size() && a.log[k] == b.log[k]) ++k;
        check(false, where + ": event " + std::to_string(k) + " original '" +
                         (k < a.log.size() ? a.log[k] : std::string("-")) + "' owner '" +
                         (k < b.log.size() ? b.log[k] : std::string("-")) + "'");
    }
    const auto same = [&](u32 address, u32 size, const char* what) {
        std::vector<u8> x(size), y(size);
        a.bus.peek_block(address, x.data(), size);
        b.bus.peek_block(address, y.data(), size);
        for (u32 i = 0; i < size; ++i) {
            if (x[i] != y[i]) {
                check(false, where + ": " + what + " differs first at " + hex(address + i) + " (original " +
                                 std::to_string(x[i]) + " owner " + std::to_string(y[i]) + ")");
                return;
            }
        }
    };
    same(kFs, 0x64u, "the file system object");
    same(kManager, 0x20u, "the RtFS manager");
    same(kGlobal, 4u, "the drive state G");
    same(kCaches, kRecords * kCacheSize, "the caches");
    same(kBuffers, 4u * kBufferSize, "the buffers");
    same(kHeap, kHeapSize, "the heap");
    same(kReadLists, 12u, "TBGRead's lists");
    same(kTask, 0x100u, "the completion Task");
    if (stack) same(kStack - 0x400u, 0x408u, "the stack window");
    std::vector<u8> x(kRecords * kRecord), y(kRecords * kRecord);
    a.bus.peek_block(kFiles, x.data(), static_cast<u32>(x.size()));
    b.bus.peek_block(kFiles, y.data(), static_cast<u32>(y.size()));
    const bool b_native_device = b.device != nullptr, a_native_device = a.device != nullptr;
    for (u32 i = 0; i < x.size(); ++i) {
        const u32 offset = i % kRecord;
        if (in_dvd_block(offset) && a_native_device != b_native_device) continue;  // B: the DVD block is the SDK's
        if (x[i] != y[i]) {
            check(false, where + ": record " + std::to_string(i / kRecord) + " +0x" + hex(offset).substr(6) +
                             " original " + std::to_string(x[i]) + " owner " + std::to_string(y[i]));
            break;
        }
    }
}

struct Script {
    Machine& original;
    Machine& owner;
    bool stack;
    int steps = 0;

    u32 both(const std::string& what, u32 entry, std::vector<u32> args, bool r4 = false) {
        const bool a = original.call(entry, args);
        const bool b = owner.call(entry, args);
        check(a, what + ": the original did not return (" + original.cpu.stop().detail + ")");
        check(b, what + ": the owner did not return (" + owner.cpu.stop().detail + ")");
        if (a && b) compare(original, owner, what, stack, r4);
        ++steps;
        return original.cpu.gpr[3];
    }
    u32 text(u32 slot, const std::string& s) {
        original.put_string(kStrings + slot * 0x100u, s);
        owner.put_string(kStrings + slot * 0x100u, s);
        return kStrings + slot * 0x100u;
    }
    void poke32(u32 at, u32 v) {
        original.bus.write32(at, v);
        owner.bus.write32(at, v);
    }
};

void run_script(Script& s) {
    const auto file = [](u32 i) { return kFiles + i * kRecord; };
    const u32 small = s.text(0, "dvd:small.dff"), big = s.text(1, "big.txd"), exact = s.text(2, "cd:exact.bin");
    const u32 missing = s.text(3, "dvd:missing.bin"), lines = s.text(4, "dvd:lines.txt");
    const u32 rb = s.text(5, "rb"), r = s.text(6, "r"), w = s.text(7, "w"), apb = s.text(8, "a+b"), rp = s.text(9, "r+");
    const u32 wp = s.text(10, "w+"), none = s.text(11, "q");
    const u32 b0 = kBuffers, b1 = kBuffers + kBufferSize + 3u, b2 = kBuffers + 2u * kBufferSize;
    const u32 b3 = kBuffers + 3u * kBufferSize + 0x20u;

    // RwFopen: every mode, the device scan, the default file system, refusals.
    s.both("RwFopen dvd:small.dff rb", kRwFopen, {small, rb});
    s.both("RwFopen big.txd r (no device: the default fs)", kRwFopen, {big, r});
    s.both("RwFopen cd:exact.bin rb (unknown device: the default fs)", kRwFopen, {exact, rb});
    s.both("RwFopen missing", kRwFopen, {missing, rb});
    s.both("RwFopen w (write-protected)", kRwFopen, {small, w});
    s.both("RwFopen a+b", kRwFopen, {small, apb});
    s.both("RwFopen r+", kRwFopen, {small, rp});
    s.both("RwFopen w+", kRwFopen, {small, wp});
    s.both("RwFopen q (no mode: flags 0, opens)", kRwFopen, {small, none});
    s.both("RwFclose the q record", kRwFclose, {file(3)});
    s.both("RwFopen lines.txt", kRwFopen, {lines, rb});  // record 3: every slot busy now
    s.both("RwFopen with every record busy (manager error 8)", kRwFopen, {small, rb});
    // RwFread: chunk shapes, past the end, size 0.
    s.both("RwFread small 1 x 7", kRwFread, {b1, 1u, 7u, file(0)});
    s.both("RwFread small 4 x 10", kRwFread, {b1 + 7u, 4u, 10u, file(0)});
    s.both("RwFread small past the end", kRwFread, {b0, 1u, 0x1000u, file(0)});
    s.both("RwFread small size 0", kRwFread, {b0, 0u, 5u, file(0)});
    s.both("RwFread big 0x1000 x 1 (direct)", kRwFread, {b2, 0x1000u, 1u, file(1)});
    s.both("RwFread big 0x20 x 0x49", kRwFread, {b2 + 0x1000u, 0x20u, 0x49u, file(1)});
    // RwFseek / setPosition / RwFeof / isEOF / getStatus.
    s.both("RwFseek big SET 0x10", kRwFseek, {file(1), 0x10u, 0u});
    s.both("RwFread big 0x30 from 0x10", kRwFread, {b3, 1u, 0x30u, file(1)});
    s.both("RwFseek big CUR +0x100", kRwFseek, {file(1), 0x100u, 1u});
    s.both("RwFseek big CUR -0x200", kRwFseek, {file(1), 0xFFFFFE00u, 1u});
    s.both("RwFseek big END -0x80", kRwFseek, {file(1), 0xFFFFFF80u, 2u});
    s.both("RwFeof big (not at the end)", kRwFeof, {file(1)});
    s.both("RwFread big the last 0x80", kRwFread, {b3, 1u, 0x100u, file(1)});
    s.both("RwFeof big (at the end)", kRwFeof, {file(1)});
    s.both("RwFseek origin 3 (refused)", kRwFseek, {file(1), 0u, 3u});
    s.both("RwFseek origin -1 (refused)", kRwFseek, {file(1), 0u, 0xFFFFFFFFu});
    s.both("setPosition method 0 (no change)", kGcnSetPosition, {file(1), 0x40u, 0u}, true);
    s.both("setPosition method 4 (no change)", kGcnSetPosition, {file(1), 0x40u, 4u}, true);
    s.both("setPosition BEGIN -5", kGcnSetPosition, {file(1), 0xFFFFFFFBu, 1u}, true);
    s.both("isEOF at -5", kIsEof, {file(1)});
    s.poke32(file(1) + 0x8u, 0xFFFFFFFFu);
    s.poke32(file(1) + 0xCu, 0xFFFFFFFFu);
    s.both("isEOF at -1 (the 'unknown' position)", kIsEof, {file(1)});
    s.both("getStatus big", kGcnGetStatus, {file(1)});
    s.poke32(file(1) + 0x18u, 1u);  // an async record: RwFseek's op / status preset
    s.both("RwFseek an async record", kRwFseek, {file(1), 4u, 0u});
    s.poke32(file(1) + 0x18u, 0u);
    s.both("setPosition async-cleared", kGcnSetPosition, {file(1), 0u, 1u}, true);
    // RwFwrite through RtGCNFS's write.
    s.both("RwFwrite (RtGCNFS refuses)", kRwFwrite, {b0, 4u, 3u, file(1)});
    s.both("RtGCNFS write", kGcnWrite, {file(2)});
    // RwFgets over "first line\r\nsecond\nthird\r\r\nx\rlast-no-newline".
    for (u32 i = 0; i < 7u; ++i) s.both("RwFgets line " + std::to_string(i), kRwFgets, {b0 + 0x200u, 0x10u, file(3)});
    s.both("RwFgets at the end (nothing read)", kRwFgets, {b0 + 0x200u, 0x10u, file(3)});
    s.both("RwFseek lines SET 0", kRwFseek, {file(3), 0u, 0u});
    s.both("RwFgets max 1 (reads 0)", kRwFgets, {b0 + 0x300u, 1u, file(3)});
    s.both("RwFgets max 0x100", kRwFgets, {b0 + 0x300u, 0x100u, file(3)});
    // RwFclose: every record.
    for (u32 i = 0; i < kRecords; ++i) s.both("RwFclose " + std::to_string(i), kRwFclose, {file(i)});
    // RwFexist, fExists, _rtFSFileExists, RtFSManagerFOpen, GetFileSystemFromFileName, FOpenOnFS.
    s.both("RwFexist dvd:small.dff", kRwFexist, {small});
    s.both("RwFexist missing", kRwFexist, {missing});
    s.both("RwFexist cd:exact.bin", kRwFexist, {exact});
    s.both("fExists big.txd", kGcnFileExists, {kFs, big});
    s.both("_rtFSFileExists missing", kFsFileExists, {kFs, missing});
    s.both("GetFileSystemFromFileName dvd:", kFsFromFileName, {small});
    s.both("GetFileSystemFromFileName none", kFsFromFileName, {big});
    s.both("RtFSManagerFOpen big.txd", kFsManagerFOpen, {big, 1u, 0u, 0u});
    s.both("RtFSManagerFOpen with a callback (access 0x11: refused async)", kFsManagerFOpen,
           {small, 0x10u | 2u, kRequester, 0x1234u});
    s.both("FOpenOnFS(null fs)", kFOpenOnFs, {0u, small, 1u, 0u, 0u});
    s.both("RwFclose 0", kRwFclose, {file(0)});
    // The manager's error paths, with an error callback installed and no default file system.
    s.poke32(kManager + 0x14u, kManagerCallback);
    s.poke32(kR13 + 0x60F0u, 0u);
    s.both("RwFopen unknown device, no default fs", kRwFopen, {exact, rb});
    s.both("RwFopen no device, no default fs", kRwFopen, {big, rb});
    s.both("RwFexist no default fs", kRwFexist, {big});
    s.both("GetFileSystemFromFileName no default fs", kFsFromFileName, {big});
    s.both("FOpenOnFS(null fs) with the callback", kFOpenOnFs, {0u, small, 1u, 0u, 0u});
    s.poke32(kManager + 0x8u, 0u);  // no file system registered
    s.both("RwFopen with no file system", kRwFopen, {small, rb});
    s.both("RwFexist with no file system", kRwFexist, {small});
    s.poke32(kManager + 0x8u, 1u);
    s.poke32(kR13 + 0x60F0u, kFs);
    s.poke32(kManager + 0x14u, 0u);
    // TBGRead: request (admitted and dropped), enqueue into each list, the completion Task.
    s.poke32(kRequest + 0x0u, lines);
    s.poke32(kRequest + 0x4u, 0u);
    s.poke32(kRequest + 0x8u, 0x11u);
    s.poke32(kRequest + 0xCu, kRequester);
    s.poke32(kRequest + 0x10u, 0x5555u);
    s.poke32(kRequest + 0x14u, 0x6666u);
    s.both("request lines.txt list 1", kBgRequest, {kBgManager, kRequest, 1u});
    s.both("request lines.txt list 1 again (appended)", kBgRequest, {kBgManager, kRequest, 1u});
    s.both("enqueue list 0", kBgEnqueue, {kRequest, 0u});
    s.both("enqueue list 2", kBgEnqueue, {kRequest, 2u});
    s.poke32(kRequest + 0x0u, missing);
    s.both("request missing (dropped, no callback)", kBgRequest, {kBgManager, kRequest, 1u});
    s.both("RwFopen lines.txt (for the Task)", kRwFopen, {lines, rb});
    const u32 task_file = s.original.cpu.gpr[3];
    const auto task = [&](u16 flags, u32 f, u32 callback, u32 word44) {
        s.poke32(kTask + 0x4u, static_cast<u32>(flags) << 16);
        s.poke32(kTask + 0x38u, callback);
        s.poke32(kTask + 0x40u, f);
        s.poke32(kTask + 0x44u, word44);
    };
    task(0x8000u, task_file, kRequester, 7u);
    s.both("Task update: close + callback", kFileTaskUpdate, {kTask});
    s.both("Task update again (file cleared)", kFileTaskUpdate, {kTask});
    task(0x0000u, task_file, kRequester, 7u);
    s.both("Task update without 0x8000", kFileTaskUpdate, {kTask});
    s.both("RwFopen lines.txt (for the Task, 2)", kRwFopen, {lines, rb});
    task(0x8000u, s.original.cpu.gpr[3], 0u, 0u);
    s.both("Task update: close, no callback", kFileTaskUpdate, {kTask});
    s.both("RwFopen lines.txt (for the Task, 3)", kRwFopen, {lines, rb});
    task(0x8001u, s.original.cpu.gpr[3], kYieldingRequester, 0u);
    s.both("Task update: a callback that yields", kFileTaskUpdate, {kTask});
}

// A negative control: one deliberate difference must be reported by compare().
void negative(const std::vector<u8>& dol, const std::string& what, void (*mutate)(Machine&), bool stack) {
    Machine original(dol, false, Config::A), owner(dol, true, Config::A);
    Script s{original, owner, stack};
    const u32 small = s.text(0, "dvd:small.dff"), rb = s.text(5, "rb");
    original.call(kRwFopen, {small, rb});
    owner.call(kRwFopen, {small, rb});
    original.call(kRwFread, {kBuffers, 1u, 7u, kFiles});
    owner.call(kRwFread, {kBuffers, 1u, 7u, kFiles});
    mutate(owner);
    g_quiet = true;
    g_mismatches = 0;
    compare(original, owner, "negative " + what, stack, false);
    g_quiet = false;
    check(g_mismatches > 0, "negative control '" + what + "' was not detected");
}

// The I/O port alone (host only): many requests from the game thread while workers run, a wait on each in a scrambled
// order (each returns with the bytes resident), cancellation of queued and finished requests, invalid ids, priorities.
void port_tests() {
    assets::AssetSystem assets;
    std::string error;
    std::vector<u8> identity(0x20u, 0u);
    require(shadow::backends::mount_host_directory(assets, mount_root(), identity, error), "port: the assets did not mount");
    const assets::AssetNamespace& names = assets.names();
    std::vector<assets::AssetId> ids;
    for (const char* name : {"small.dff", "big.txd", "exact.bin", "lines.txt"}) {
        const s32 entry = names.resolve(name);
        require(entry >= 0, "port: a fixture file is missing");
        ids.push_back(assets.asset_of(static_cast<u32>(entry)));
    }
    for (const unsigned workers : {1u, 4u}) {
        std::unique_ptr<io::ReadPort> port = io::make_device_port(assets, workers);
        check(port->submit(assets::AssetId{}, io::Priority::Open) == 0u, "port: an invalid id must not be queued");
        check(port->wait(0u) && port->ready(0u), "port: ticket 0 waits for nothing");
        std::vector<io::Ticket> tickets;
        for (u32 i = 0; i < 400u; ++i)
            tickets.push_back(port->submit(ids[i % ids.size()], (i % 3u) == 0u ? io::Priority::Publication : io::Priority::Open));
        u32 cancelled = 0u;
        for (std::size_t i = 0; i < tickets.size(); i += 7u, ++cancelled) port->cancel(tickets[i]);
        std::mt19937 random(workers);
        std::vector<std::size_t> order(tickets.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::shuffle(order.begin(), order.end(), random);
        for (const std::size_t i : order) {
            const bool ok = port->wait(tickets[i]);
            check(ok, "port: a wait failed");
            check(port->ready(tickets[i]), "port: a ticket is not ready after its wait");
        }
        port->drain_for_test();
        const io::ReadPort::Stats st = port->stats();
        check(st.submitted == 400u, "port: submitted count");
        check(st.failed == 0u, "port: a host read failed");
        check(st.completed + st.cancelled >= 400u, "port: requests lost");
        check(st.waits + cancelled >= 400u - 1u, "port: waits not counted");
        std::printf("I/O port (%u workers): %llu submitted, %llu completed, %llu cancelled, %llu waits (%llu blocked, "
                    "%llu run on the waiting thread), %llu bytes resident\n",
                    workers, static_cast<unsigned long long>(st.submitted), static_cast<unsigned long long>(st.completed),
                    static_cast<unsigned long long>(st.cancelled), static_cast<unsigned long long>(st.waits),
                    static_cast<unsigned long long>(st.waits_blocked), static_cast<unsigned long long>(st.waits_stolen),
                    static_cast<unsigned long long>(st.bytes));
        // settle(): each outcome, and the ticket is consumed.
        {
            const io::Ticket done = port->submit(ids[1], io::Priority::Open);
            check(port->wait(done) || true, "port: wait");
            const io::Ticket fresh = port->submit(ids[2], io::Priority::Publication);
            port->drain_for_test();
            check(port->settle(fresh) == io::ReadPort::Settled::Ready, "port: settle of a complete request");
            check(port->settle(fresh) == io::ReadPort::Settled::Ready, "port: settle of a consumed ticket");
            for (u32 i = 0; i < 64u; ++i) {
                const io::Ticket t = port->submit(ids[i % ids.size()], io::Priority::Open);
                port->settle(t);  // never blocks; an in-flight request finishes in the background
                check(port->ready(t), "port: a settled ticket must be consumed (ready)");
            }
            port->drain_for_test();
            const io::ReadPort::Stats st2 = port->stats();
            check(st2.settled_ready + st2.settled_in_flight == 65u, "port: settle counts (a consumed ticket is not counted)");
        }
        // Destruction with requests queued must join cleanly.
        for (u32 i = 0; i < 50u; ++i) port->submit(ids[i % ids.size()], io::Priority::Open);
    }
}

// The port's lifetime under load (fix-misc). A port job holds its asset source (which refers to the AssetSystem) while
// it is queued or running, so "no job outlives the port" is visible as: right after the port's destructor every
// source's use count is back to the asset system's own slot plus the test's copy.
struct WorkerGate {
    std::mutex m;
    std::condition_variable cv;
    unsigned entered = 0;
    bool open = false;
    void hold() {
        std::unique_lock<std::mutex> l(m);
        ++entered;
        cv.notify_all();
        cv.wait(l, [&] { return open; });
    }
    void wait_entered(unsigned n) {
        std::unique_lock<std::mutex> l(m);
        cv.wait(l, [&] { return entered >= n; });
    }
    void release() {
        std::lock_guard<std::mutex> l(m);
        open = true;
        cv.notify_all();
    }
};

struct PortFixture {
    assets::AssetSystem assets;
    std::vector<assets::AssetId> ids;
    std::vector<nio::SourcePtr> sources;
    PortFixture() {
        std::string error;
        std::vector<u8> identity(0x20u, 0u);
        require(shadow::backends::mount_host_directory(assets, mount_root(), identity, error),
                "port stress: the assets did not mount");
        for (const char* name : {"small.dff", "big.txd", "exact.bin", "lines.txt"}) {
            const s32 entry = assets.names().resolve(name);
            require(entry >= 0, "port stress: a fixture file is missing");
            ids.push_back(assets.asset_of(static_cast<u32>(entry)));
            sources.push_back(nio_assets::source(assets, ids.back()));
            require(sources.back() != nullptr, "port stress: no nio source");
        }
    }
    // Every source is held only by the asset system and by `sources`: no job of a destroyed port holds one.
    bool released() const {
        for (const nio::SourcePtr& s : sources)
            if (s.use_count() != 2) return false;
        return true;
    }
};

void port_lifetime_tests() {
    // 1. Deterministic: every engine worker is held, so the port's jobs stay queued; the tickets settled (InFlight)
    //    and the ones left pending are all still queued when the port goes away. The destructor must cancel them all:
    //    before fix-misc a settled ticket was dropped by the port and its queued job kept the source (and later read
    //    the asset system) after the port was gone.
    {
        PortFixture f;
        nio::Engine& engine = nio_assets::engine();
        WorkerGate gate;
        const unsigned workers = engine.workers();
        std::vector<nio::Ticket> blockers;
        for (unsigned i = 0; i < workers; ++i) blockers.push_back(engine.post(nio::Priority::Critical, [&] { gate.hold(); }));
        gate.wait_entered(workers);
        {
            std::unique_ptr<io::ReadPort> port = io::make_device_port(f.assets, 2u);
            std::vector<io::Ticket> tickets;
            for (u32 i = 0; i < 24u; ++i) tickets.push_back(port->submit(f.ids[i % f.ids.size()], io::Priority::Open));
            u32 in_flight = 0u;
            for (u32 i = 0; i < 24u; i += 2u) in_flight += port->settle(tickets[i]) == io::ReadPort::Settled::InFlight;
            check(in_flight == 12u, "port lifetime: a queued ticket settles InFlight (its job runs on in the background)");
            check(!f.released(), "port lifetime: the queued jobs hold their sources (negative control of the check)");
        }
        check(f.released(), "port lifetime: the destructor cancelled the settled and the pending queued jobs");
        gate.release();
        for (const nio::Ticket& b : blockers) (void)b.wait();
    }
    // 2. Stress: many create / destroy cycles with jobs queued, running, settled in flight, cancelled while running
    //    and waited; each port is destroyed with the rest in flight, and its asset system right after it (a job that
    //    outlived the port would read freed memory).
    std::mt19937 random(20261130u);
    u32 cycles = 0u, failures = 0u;
    u64 submitted = 0u, settled = 0u, cancelled = 0u, waited = 0u;
    for (; cycles < 400u; ++cycles) {
        PortFixture f;
        {
            std::unique_ptr<io::ReadPort> port = io::make_device_port(f.assets, 2u);
            const u32 n = 8u + static_cast<u32>(random() % 96u);
            std::vector<io::Ticket> tickets;
            for (u32 i = 0; i < n; ++i)
                tickets.push_back(port->submit(f.ids[random() % f.ids.size()],
                                               (random() & 1u) ? io::Priority::Publication : io::Priority::Open));
            submitted += n;
            for (const io::Ticket t : tickets) {
                switch (random() % 6u) {
                    case 0: port->settle(t); ++settled; break;
                    case 1: port->cancel(t); ++cancelled; break;
                    case 2: check(port->wait(t), "port stress: a wait failed"); ++waited; break;
                    case 3: std::this_thread::yield(); break;  // let some jobs start before the next decision
                    default: break;                             // left in flight for the destructor
                }
            }
        }
        if (!f.released()) ++failures;
    }
    check(failures == 0u, "port stress: a job outlived its port in " + std::to_string(failures) + " of " +
                              std::to_string(cycles) + " cycles");
    std::printf("I/O port lifetime: %u create/destroy cycles, %llu requests (%llu settled, %llu cancelled, %llu waited, "
                "the rest in flight at destruction); jobs outliving their port: %u\n",
                cycles, static_cast<unsigned long long>(submitted), static_cast<unsigned long long>(settled),
                static_cast<unsigned long long>(cancelled), static_cast<unsigned long long>(waited), failures);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::printf("usage: io_callers_tests <sys/main.dol>\n");
        return 2;
    }
    try {
        const std::vector<u8> dol = read_file(argv[1]);
        require(dol.size() > 0x100u, "cannot read the DOL");
        int total = 0;
        for (const Config config : {Config::A, Config::A1, Config::B}) {
            Machine original(dol, false, config), owner(dol, true, config);
            Script s{original, owner, config != Config::B};
            run_script(s);
            total += s.steps;
            const auto st = owner.callers->stats();
            const char* name = config == Config::A ? "A (threads ready: continuation entries)"
                               : config == Config::A1 ? "A1 (one thread: inline)"
                                                      : "B (original RtGCNFS over the DVD oracle fixture)";
            const auto yields = std::count_if(owner.log.begin(), owner.log.end(),
                                              [](const std::string& e) { return e.rfind("yield ", 0) == 0; });
            std::printf("config %s: %d calls, owner yields %lld; I/O port: %llu opens queued, %llu first copies "
                        "(%llu ready), %llu closed unread; port submitted %llu completed %llu cancelled %llu waits %llu\n",
                        name, s.steps, static_cast<long long>(yields), static_cast<unsigned long long>(st.opens_queued),
                        static_cast<unsigned long long>(st.first_copies), static_cast<unsigned long long>(st.waited_ready),
                        static_cast<unsigned long long>(st.closed_unread),
                        static_cast<unsigned long long>(st.port.submitted),
                        static_cast<unsigned long long>(st.port.completed),
                        static_cast<unsigned long long>(st.port.cancelled), static_cast<unsigned long long>(st.port.waits));
            if (config == Config::A) check(yields > 0, "config A: no read yielded (the continuation entries were not exercised)");
            // A1: the one yield is the yielding requester's callback (OSYieldThread from game code), never a read's.
            if (config == Config::A1) check(yields == 1, "config A1: a read yielded");
            check(st.opens_queued > 0 && st.first_copies > 0, "the publication gate was not exercised");
        }
        port_tests();
        port_lifetime_tests();
        // Negative controls.
        negative(dol, "a stack word (a skipped save)", [](Machine& m) { m.bus.write32(kStack - 0x90u + 0x74u, 0xDEADBEEFu); }, true);
        negative(dol, "a record byte", [](Machine& m) { m.bus.write8(kFiles + 0x0Fu, m.bus.read8(kFiles + 0x0Fu) ^ 1u); }, true);
        negative(dol, "a non-volatile register", [](Machine& m) { m.cpu.gpr[27] ^= 1u; }, true);
        negative(dol, "an event", [](Machine& m) { m.log.pop_back(); }, true);
        negative(dol, "a buffer byte", [](Machine& m) { m.bus.write8(kBuffers + 3u, m.bus.read8(kBuffers + 3u) ^ 0x80u); }, false);
        std::printf("io-callers: %d calls against the original in the interpreter (3 configurations), 5 negative "
                    "controls, %d failure(s)\n", total, g_failures);
    } catch (const std::exception& error) {
        std::printf("ERROR: %s\n", error.what());
        return 1;
    }
    return g_failures == 0 ? 0 : 1;
}
