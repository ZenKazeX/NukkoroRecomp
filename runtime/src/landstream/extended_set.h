#pragma once

// Far World's extended resident set E (RE 03 15(d), r2-03 1.4, docs/far-world/ARCHITECTURE.md 2.1): landscape blocks
// kept loaded IN ADDITION to the original 32 slots, in host memory, with no fixed slot limit.
//
// Separation (the contract this type is built around):
//  - E never enters the mask buffers, the slot table +0x588, the resident list +0x828, the readiness bytes
//    +0x978 / +0x979, IsInMask (so the fog task and the layer draw), AnyLoading / IsResident, or the land manager's
//    slots. It only READS the original core through GuestView (by value), and the core has no reference to it;
//    landstream_native_tests runs the core with and without E and compares every field.
//  - Drawing: draw_set() = E's resident blocks minus the blocks the original already draws (resident AND current),
//    so nothing is drawn twice.
//  - Collision (feature on only, far entities only): far_collision_blocks() merges E's collision blocks into the
//    original set of the same facade form, ascending block id, each host block where the guest walk would have had
//    it (r2-03 1.4). Original queries keep calling collision_select.h.
//
// The loading itself is the caller's (Far World W-A's world cache reads and parses blocks on its workers): this type
// decides which blocks E wants, tracks their state and answers the questions above.

#include <bitset>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

#include "landstream/block_manage.h"
#include "landstream/collision_select.h"
#include "landstream/land_manager.h"

namespace landstream {

// The original core as Far World may see it: plain values, read after group 10.
struct GuestView {
    bool has_stage = false;
    std::bitset<kBlocks> current;    // IsInMask mode 1
    std::bitset<kBlocks> either;     // IsInMask mode 0
    std::bitset<kBlocks> resident;   // slot state 5
    std::bitset<kBlocks> drawn;      // resident AND current: the original's layer draw
    std::bitset<kBlocks> listed;     // the resident list +0x828
    bool stage_ready = false;        // +0x979
};
GuestView observe(const BlockManage* tbm, const LandManager& land);

class ExtendedSet {
public:
    enum class State : std::uint8_t { Wanted, Loading, Resident, Failed };
    struct Entry {
        State state = State::Wanted;
        std::size_t bytes = 0;
        bool has_collision = false;
        double priority = 0.0;
    };
    struct Options {
        std::size_t budget = 0;           // bytes for E; 0 = unbounded (whole stage: up to 79 archives, 4.47 MB)
        std::size_t max_in_flight = 4;    // loads started and not finished
    };
    // The host loader (W-A's world cache): start a block's load; the result comes back through loaded() / failed().
    using StartLoad = std::function<void(std::int32_t block)>;
    using Release = std::function<void(std::int32_t block)>;

    ExtendedSet(Options options, StartLoad start, Release release);

    // Every block of the stage's BDT (ascending), all wanted at first. A new stage drops the old set.
    void set_stage(const Bdt& bdt);
    void clear();
    // Per frame: priorities (caller-defined: projected size, travel direction ...), eviction under the budget
    // (lowest priority first, never a block in the original's current mask), and new loads up to max_in_flight.
    void update(const GuestView& guest, const std::function<double(std::int32_t block)>& priority);
    void loaded(std::int32_t block, std::size_t bytes, bool has_collision);
    void failed(std::int32_t block);

    // Blocks the far renderer draws: E-resident and not drawn by the original this frame. Ascending.
    std::vector<std::int32_t> draw_set(const GuestView& guest) const;
    // A far entity's query of the given form: the original form's worlds plus E's collision blocks that the
    // original form does not have, merged by ascending block id. `host` marks blocks served from E.
    struct FarBlock {
        std::int32_t block = 0;
        WorldHandle guest_world = 0;  // the slot's COLI (0 for a host block)
        bool host = false;
    };
    enum class Form : std::uint8_t { Live, Listed };
    std::vector<FarBlock> far_collision_blocks(Form form, const BlockManage* tbm, const LandManager& land) const;

    const std::map<std::int32_t, Entry>& entries() const noexcept { return entries_; }
    std::size_t resident_bytes() const noexcept { return resident_bytes_; }
    std::size_t in_flight() const noexcept { return in_flight_; }

private:
    Options options_;
    StartLoad start_;
    Release release_;
    std::map<std::int32_t, Entry> entries_;  // no slot limit: one entry per BDT block
    std::size_t resident_bytes_ = 0;
    std::size_t in_flight_ = 0;
};

}  // namespace landstream
