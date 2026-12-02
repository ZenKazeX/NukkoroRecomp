#pragma once

// TBlockManage, native (RE 03 sections 3.1, 4.1, 5.1-5.4, 5.7; r2-04 1.5(f)/(g)). One per stage: each frame (group 10
// "Landscape", Exec 0x8003AAE8) it builds the block mask from ONE point against the BDT boxes, publishes it into the
// other of two buffers when it changed, requests / unloads blocks through the land manager and recomputes the
// readiness byte that gates stage start, warps, events, goal, stage triggers and the 2P result.
//
// Everything here is the ORIGINAL rule, bit for bit (proven against the original instructions:
// runtime/tests/landstream_reference_tests.cpp): the record order, the half-open box test with float compares only,
// the override values, publish-on-change, the force flip, ascending block order in Stream, the resident list, the
// readiness byte with its bug (a refused block, slot 0, does not count as "not ready"), the latch +0x979 and the
// grace counter. The storage is native (no guest object); the slot pointers of +0x588 are slot indices of the land
// manager. Two original bugs that reach gameplay are kept and can be fixed only through Errata (off by default).

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "landstream/bdt.h"

namespace landstream {

using SlotIndex = std::int32_t;     // index into the land manager's slots; -1 = none (the guest's null pointer)
inline constexpr SlotIndex kNoSlot = -1;

// The land manager as TBlockManage uses it (implemented by LandManager; the oracle tests put the guest behind it).
class SlotPool {
public:
    virtual ~SlotPool() = default;
    // Request 0x800462EC(land, bdt, b): a slot for block b, or kNoSlot (frozen or full). The slot's state is already
    // the loader ctor's 1 when it returns (a failed loader allocation, impossible natively, would leave 0).
    virtual SlotIndex request(const Bdt& bdt, std::int32_t block) = 0;
    // The slot's state word (+0): 0 free, 1 loader created, 2 reading, 4 layers in, 5 resident.
    virtual std::int32_t slot_state(SlotIndex slot) const = 0;
    // UnloadSlot 0x800473A8 (acts only on state 5).
    virtual void unload(SlotIndex slot) = 0;
    // UnloadAll 0x80047338.
    virtual void unload_all() = 0;
};

// Erratum switches (GAME_ERRATA.md framework; proposals, not registered: each needs the user's decision). With all
// off the behaviour is the original's.
struct BlockManageErrata {
    // 03 5.4: a CURRENT-mask block whose request was refused (no slot) counts as "not ready".
    bool refused_block_not_ready = false;
    // Debug only (stage switch B64 alt, docs/STAGE_LOADING_SWITCHES.md): a resident block outside both masks is not
    // unloaded. Not an erratum: it changes guest memory and the slot pool fills.
    bool keep_resident = false;
};

// The block list MakeBlockListAt 0x8003A17C hands out ({s32 count, s16 ids[24]} behind a shared_ptr in the guest).
struct BlockList {
    std::vector<std::int16_t> ids;  // ascending; no 24-entry bound natively (shipped data has at most 17 per point)
};

class BlockManage {
public:
    using PlayerPosition = std::function<Vec3()>;  // player 0's position (0x80010244(0x80009548(), 0))

    explicit BlockManage(BlockManageErrata errata = {});

    // ---- set-up (ctor 0x8003ADB4, SetBDT 0x8003AB90, Reset 0x8003AB30) ------------------------------------------
    // SetBDT: bdt == nullptr -> false and nothing changes. The caller loads texCM afterwards (LandManager::load_texcm
    // with texcm_path(bdt)) - SetBDT does that in the same call in the original.
    bool set_bdt(std::shared_ptr<const Bdt> bdt);
    // For an adapter that mirrors a guest object: the BDT as the guest object holds it, nullptr included.
    void load_bdt(std::shared_ptr<const Bdt> bdt) { bdt_ = std::move(bdt); }
    // Reset: the BDT is dropped, the land manager unloads all, every field from +0x44 through +0x977 is zeroed
    // (current buffer, masks, overrides, slots, resident list), the latch is cleared; the readiness byte +0x978 and
    // the grace counter +0x40, the force flip and the point are NOT touched.
    void reset(SlotPool& land);

    // ---- control API -----------------------------------------------------------------------------------------------
    void set_point(const Vec3* point) noexcept { point_ = point; }      // 0x8003ACD0; nullptr = player 0
    void force_flip() noexcept { force_flip_ = 1; ready_latched_ = 0; } // 0x8003A554
    void set_override(std::int32_t block, std::int32_t value) noexcept;  // 0x8003AAD8 (block 0..167)
    void set_grace(std::int32_t value) noexcept { grace_ = value; }     // WarpHole 0x80129B48, events 0x80173EBC

    // ---- the frame (Exec 0x8003AAE8) --------------------------------------------------------------------------------
    void exec(SlotPool& land, const PlayerPosition& player0);
    void build_mask(const PlayerPosition& player0);  // 0x8003A8D4
    // Host-only (Far World V7, docs/far-world/REGION_VIS.md 4b): the point the last build_mask tested - +0x3C's when
    // set, else player 0's position as that build fetched it (its last fetch); nullptr when it tested none (every
    // record forced by an override). A copy of the build's own value: no extra call, nothing written to the guest.
    const Vec3* tested_point() const noexcept { return point_ != nullptr ? point_ : player0_tested_ ? &player0_last_ : nullptr; }
    void stream(SlotPool& land);                      // 0x8003A6DC

    // ---- queries ------------------------------------------------------------------------------------------------------
    // PointInBox 0x8003A578: per axis reject p < min and reject p >= max (fcmpo: NaN passes both tests).
    static bool point_in_box(const float min[3], const float max[3], const Vec3& p) noexcept;
    bool is_in_mask(std::int32_t block, std::int32_t mode) const noexcept;  // 0x8003AA58: 0 either, 1 current
    SlotIndex slot(std::int32_t block) const noexcept { return slots_[static_cast<std::size_t>(block)]; }  // 0x8003A568
    bool is_loading(const SlotPool& land, std::int32_t block) const;   // 0x8003A4E8
    bool is_resident(const SlotPool& land, std::int32_t block) const;  // 0x8003A524
    // BlocksAtPoint 0x8003A3A8: the ids (ascending, each once) of every block with a record whose box holds the
    // point (nullptr = player 0).
    std::vector<std::int16_t> blocks_at_point(const Vec3* point, const PlayerPosition& player0) const;
    // AnyLoading 0x80039F04 over a list a caller holds (nullptr = expired / empty: false).
    bool any_loading(const SlotPool& land, const BlockList* list) const;
    // The readiness predicate the six readers evaluate: grace == 0 && +0x978 == 0 (TStageInitalizeTask also needs
    // ready_latched()).
    bool ready() const noexcept { return grace_ == 0 && not_ready_ == 0; }

    // ---- state (guest field in the comment) -----------------------------------------------------------------------
    const Bdt* bdt() const noexcept { return bdt_.get(); }                            // +0x34
    std::uint8_t force_flip_pending() const noexcept { return force_flip_; }          // +0x38
    const Vec3* point() const noexcept { return point_; }                             // +0x3C
    std::int32_t grace() const noexcept { return grace_; }                            // +0x40
    std::int32_t current() const noexcept { return current_; }                        // +0x44
    const std::array<std::int16_t, kBlocks>& mask(int buffer) const noexcept { return masks_[static_cast<std::size_t>(buffer)]; }  // +0x48 / +0x198
    const std::array<std::int32_t, kBlocks>& overrides() const noexcept { return overrides_; }  // +0x2E8
    const std::array<SlotIndex, kBlocks>& slots() const noexcept { return slots_; }  // +0x588
    // +0x828: the resident blocks of either buffer, ascending (the guest adds the -1 terminator).
    const std::vector<std::int16_t>& resident_list() const noexcept { return list_; }
    std::uint8_t not_ready() const noexcept { return not_ready_; }                    // +0x978
    std::uint8_t ready_latched() const noexcept { return ready_latched_; }            // +0x979
    const BlockManageErrata& errata() const noexcept { return errata_; }

    // For the oracle tests and an installer that mirrors a guest object: set every field at once.
    struct Fields {
        std::uint8_t force_flip = 0;
        std::int32_t grace = 0, current = 0;
        std::array<std::array<std::int16_t, kBlocks>, 2> masks{};
        std::array<std::int32_t, kBlocks> overrides{};
        std::array<SlotIndex, kBlocks> slots{};
        std::vector<std::int16_t> list;
        std::uint8_t not_ready = 0, ready_latched = 0;
    };
    void load_fields(const Fields& fields);

private:
    bool point_test(const BdtRecord& record, const PlayerPosition& player0) const;

    BlockManageErrata errata_;
    std::shared_ptr<const Bdt> bdt_;
    std::uint8_t force_flip_ = 0;
    const Vec3* point_ = nullptr;
    std::int32_t grace_ = 0;
    std::int32_t current_ = 0;
    std::array<std::array<std::int16_t, kBlocks>, 2> masks_{};
    std::array<std::int32_t, kBlocks> overrides_{};
    std::array<SlotIndex, kBlocks> slots_{};
    std::vector<std::int16_t> list_;
    // +0x978: the ctor does not write it (a stale heap byte until the first Stream). No reader can see that value:
    // the only reader that runs before group 10 in the creation pass, TStageInitalizeTask (group 6), also needs
    // +0x979, which Reset cleared (r2-04 1.5(g)); every other reader runs after the first Stream. 0 natively.
    std::uint8_t not_ready_ = 0;
    std::uint8_t ready_latched_ = 0;
    // tested_point(): player 0's position as the last build_mask fetched it, and whether it fetched it.
    Vec3 player0_last_{};
    bool player0_tested_ = false;
};

// BlockChange::ProcessHits 0x800ED948, for one contact that is a Player::Player (participant +0x5C == 1): the
// TBlockManage registry entry of the PLAYER index (+0x54; only [0] exists, so player 1 changes nothing), then for
// each of the four ids at +0x44..+0x50 that is >= 0: SetOverride(id, mode != 0 ? 1 : 2). The overrides are consumed
// by the next BuildMask (group 10 of the next frame; BlockChange updates in group 11) and BlockChange re-asserts them
// every frame the contact lasts. An id without a BDT record has no effect (BuildMask reads overrides per record).
void apply_block_change(BlockManage* registry_entry, const std::int32_t ids[4], std::int32_t mode) noexcept;

// MakeBlockListAt 0x8003A17C: a shared list of the blocks at the point; nullptr when there is no TBlockManage or no
// block holds the point (the original then also leaks its 0x34-byte allocation; nothing natively).
std::shared_ptr<BlockList> make_block_list_at(const BlockManage* tbm, const Vec3* point,
                                              const BlockManage::PlayerPosition& player0);

}  // namespace landstream
