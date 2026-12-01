#pragma once

// The game's layout-object manager ("SetManager", main.dol 0x800C9A78..0x800CBE3F), the base Gadget slot methods
// (0x8015AB4C..0x8015AE67), the link-group API (0x801ED720..0x801EDA8F), the camera leave core 0x80169FC8 and the
// pending-resource spawn gate - served natively, bit for bit, on the guest's own data.
//
// Contract and evidence: docs/distance-streaming/setobj/README.md (what is native, proven, installed), INVENTORY.md
// (every guest function of the area), the RE record distance-streaming-re\01-set-objects-ranges (area 01),
// r2-02-object-gating (rule G). The arithmetic and the rules are shared with the pure native model
// (setobj/set_objects.h).
//
// What "bit for bit" means here (each owner, proven by setobj_contract_tests against the ORIGINAL instructions in the
// reference interpreter): every guest byte outside the stack below r1 is written to the same value in the same
// order of observable effects (guest calls in the same order with the same arguments: factory creates, aux object
// destructors, heap frees, file reads, ForEachSaved callbacks, task-tree marking), the return value in r3 (or f1),
// r1, r2, r13, r14..r31 and LR as the original leaves them. Not reproduced (dead by the ABI and not read by any
// caller, as with the NativeObjectRange owners already in the image): the stack below r1 (the original's frames and
// temporaries), r0, r4..r12, CTR, XER, CR, the volatile floating-point registers other than a returned f1, FPSCR.
//
// The guest data stays where class code reads it: entries (0x2C), slots (0x20), the misc pool, the link heads, the
// holder at r13+0x327C - 162 classes and 180+ call sites read them directly. Native modernisation is in what is not
// observable: the class lookup of AssignFactoryIndices / Factories_MarkUsed (a hash map built per call instead of
// 0x800 x 286 table scans), the layout parse (one native parser for the game and the tools), bounds checks the
// original lacks (never reached by retail data), and the extended-range interface (setobj::ExtendedRange).
//
// Installed in the game by System (gekko/system.cpp), after NativeObjectRange (README "Installation").

#include <cstddef>
#include <cstdint>
#include <string>

#include "gekko/types.h"
#include "setobj/set_objects.h"

namespace gekko {

class Cpu;
class NativeObjectRange;

class NativeSetManager {
public:
    explicit NativeSetManager(Cpu& cpu) noexcept : cpu_(cpu) {}

    struct Address {
        u32 address;
        const char* name;
    };
    // Every guest function this class can own, in address order.
    static const Address* addresses(std::size_t& count) noexcept;

    // Installs the owners the game uses (install_hle; an owner never declines): every address of addresses() for which
    // installed_in_game() is true. The others (Gadget::Update and the four file-reading load functions) stay game code;
    // the reasons are at installed_in_game().
    // every_owner (the contract test): all of addresses().
    void install(bool every_owner = false);
    static bool installed_in_game(u32 address) noexcept;
    // Runs the owner of `address` on `c` as if the guest had called it (pc at the entry, arguments in r3..). False when
    // `address` has no owner here. After a true return the caller continues at LR (the owner does not change pc).
    bool serve(u32 address, Cpu& c);

    // The range owner of the game (NativeObjectRange): when set, InRange 0x800CA970 and the leave test 0x800C9D54 are
    // served by calling its handlers directly from the original call sites (same LR, same result, no dispatch); unset,
    // they are guest calls through their addresses.
    void set_object_range(NativeObjectRange* range) noexcept { range_ = range; }
    NativeObjectRange* object_range() const noexcept { return range_; }

    // Far World: the extended range (pass_starting / extended_pass around every pass). Unset (always with Far World off)
    // the passes are the original's.
    void set_extended_range(setobj::ExtendedRange* policy) noexcept { extended_ = policy; }
    setobj::ExtendedRange* extended_range() const noexcept { return extended_; }

    struct Stats {
        u64 passes = 0;          // layout passes run (one or two viewports)
        u64 creates = 0;         // factory creates called by TrySpawn
        u64 restores = 0;        // 0x40 / 0x800000 restores
        u64 arms = 0;            // 0x40 armed by the 0x10000 rule
        u64 gate_closed = 0;     // SpawnGate calls that ran no pass
        u64 far_life_writes_suppressed = 0;  // layout-state writes a far life's constructor / destructor asked for
    };
    const Stats& stats() const noexcept { return stats_; }

    // The original leave test (0x800C9D54's arithmetic) of a slot, without any policy: what Far World calls orig_out.
    // False with `error` when the camera list cannot be read.
    static bool original_out_of_range(Cpu& c, u32 slot, bool& out, std::string& error);
    // The original spawn condition of TrySpawn for a slot whose live bit is ignored (flags 0x1, not 0x20000, a class,
    // InRange on the eyes given): what Far World calls orig_seen when it first holds.
    static bool original_would_spawn(Cpu& c, u32 manager, u32 slot, const u32* eyes, u32 eye_count);

    Cpu& cpu() noexcept { return cpu_; }
    Stats& mutable_stats() noexcept { return stats_; }

private:
    Cpu& cpu_;
    setobj::ExtendedRange* extended_ = nullptr;
    NativeObjectRange* range_ = nullptr;
    Stats stats_{};
};

}  // namespace gekko
