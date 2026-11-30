#pragma once

// Native owners of the stage-load flow's guest functions (docs/distance-streaming/stageload/README.md, INVENTORY.md).
//
// Each owner is the original function rewritten in C++ against the running game's memory: it reads and writes the
// same guest objects, makes the same calls to the game's other functions (through guest_call, with the original's
// return address as the link and the callee's r1 at the original's frame, so a callee sees the stack the original
// gave it), in the same order, with the same arguments, and returns the same r3. Calls between owners go through their
// guest addresses too, so every owner can be installed or left out on its own. What is rewritten natively rather than
// called: the stage table lookups (typed native data, stage_table.h), the record setter, the setid used-type marks,
// the resource manager's ordered walk and key search (the MSL tree is read natively; insert / erase stay the game's),
// the init task's countdown / readiness / settle logic, and the build / teardown / restart / continue sequences.
//
// Proof: runtime/tests/stageload_oracle_tests.cpp runs each ORIGINAL in the reference interpreter (machine O) and the
// owner (machine N) from byte-identical memory, with every callee outside this piece a logging stand-in on both
// machines, and compares the call logs (target, link, r1, arguments, stack bytes behind pointer arguments), r3 and the
// guest memory outside the stack. Negative controls patch one original word on O and must fail.
//
// NOT installed in the shipped game (README "Installation"): the build, ResourceManager update and dat.one request
// reach synchronous disc reads through their callees, and guest_call refuses callees that yield (native_guest_call.h
// LIMIT). The library is complete and proven; install() exists for the oracle and for a later integration.

#include "gekko/cpu.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace stageload {
class StageLoadSink;
}

namespace stageload::guest {

using gekko::Cpu;
using u32 = std::uint32_t;

struct OwnedFunction {
    u32 address;
    const char* name;
};

/// Every guest function this piece owns (the INVENTORY's PROVEN rows).
std::span<const OwnedFunction> owned_functions() noexcept;
/// What the game image installs (extract/native-owners.txt, the stageload block): every owned function but the setid
/// marks 0x800CA7F0 (the setobj piece may own it; the integrator keeps one) and the hot stage-table / record leaves
/// and singletons (cheaper as the game's own few instructions; guest_owners.cpp installed_in_game), plus the
/// return-site entries of the resumable owners (build, StageManager update, ResourceManager update, task exec).
std::span<const OwnedFunction> installed_owners() noexcept;

/// The owner table native_file_api_tests compares with extract/native-owners.txt.
struct Owners {
    static const OwnedFunction* addresses(std::size_t& count) noexcept {
        const auto list = installed_owners();
        count = list.size();
        return list.data();
    }
};

/// Installs the owners as HLE handlers on c (an owner never declines a call). The game installs installed_owners();
/// the oracle installs everything it proves.
void install(Cpu& c, bool everything_proven = false);

/// Every return site of every resumable owner and how often it was resumed (entered after its callee had left to the
/// dispatcher). In the reference interpreter every call leaves, so a site never resumed is a site the oracle missed.
struct SiteCoverage {
    u32 owner, site;
    std::uint64_t resumes;
};
std::vector<SiteCoverage> site_coverage();

/// The host-side hook sink (Far World preload, far_preload.h): called at the end of the build, after the dat.one request,
/// at the start of the teardown and when restart / continue create their init task. Host-only: a sink reads nothing
/// but the values it is given and touches no guest state. nullptr (the default) = no hooks.
void set_sink(StageLoadSink* sink) noexcept;

// ---- guest addresses (PAL GUPP8P) ----------------------------------------------------------------------------------
inline constexpr u32 kR2 = 0x805FA780u, kR13 = 0x805EC500u;
inline constexpr u32 kGame = 0x8057E760u;           // the game record G
inline constexpr u32 kStageRecord = kGame + 0xA8u;   // G+0xA8: stage id, +0xAC index, flag bytes (0x80203BC4)
inline constexpr u32 kBlockManage = 0x8051DFA8u;    // TBlockManage* (area 03)

inline constexpr u32 kIndexOf = 0x80176FE8u, kFindRow = 0x80177020u, kMission = 0x80176FC8u;
inline constexpr u32 kRecordSet = 0x80203BC4u, kRecordFlag20 = 0x80203C80u, kRecordSingleton = 0x800B789Cu;
inline constexpr u32 kModeSingleton = 0x80178A2Cu, kCurrentStageManager = 0x801780C8u;
inline constexpr u32 kMarkUsedTypes = 0x800CA7F0u;
inline constexpr u32 kResourceKeyAdd = 0x8001299Cu, kResourceKeyDynamic = 0x800128D8u, kResourceKeyRemove = 0x800127F8u;
inline constexpr u32 kResourceUpdate = 0x80012A30u, kResourceTaskExec = 0x800122A0u;
inline constexpr u32 kInitCtor = 0x80177684u, kInitUpdate = 0x80177510u, kInitBlocksReady = 0x801773CCu;
inline constexpr u32 kBuild = 0x801783D4u, kTeardown = 0x801781B8u, kStageUpdate = 0x80178A48u;
inline constexpr u32 kRetryDat = 0x8017837Cu, kDatRequest = 0x80177868u;
inline constexpr u32 kManagerCtor = 0x80178C2Cu, kSetTeardown = 0x80178B2Cu, kRequestEnd = 0x80178B38u;
inline constexpr u32 kRestartUpdate = 0x802062ACu, kContinueUpdate = 0x802046BCu;

}  // namespace stageload::guest
