#include "landstream/block_manage.h"

namespace landstream {

BlockManage::BlockManage(BlockManageErrata errata) : errata_(errata) {
    // ctor 0x8003ADB4 -> Init 0x8003AC74 -> Reset (the land manager's unload-all is the caller's: see Streamer),
    // then memset(+0x2E8, 0, 0x2A0) and +0x38 = 0. All of it leaves zeros; slots are "none".
    slots_.fill(kNoSlot);
}

bool BlockManage::set_bdt(std::shared_ptr<const Bdt> bdt) {
    if (!bdt) return false;  // 0x8003AB98: null -> return 0, nothing stored
    bdt_ = std::move(bdt);
    return true;
}

void BlockManage::reset(SlotPool& land) {
    // 0x8003AB30: free the BDT (+0x34 = 0), land unload-all, memset(+0x44, 0, 0x934), +0x979 = 0.
    bdt_.reset();
    land.unload_all();
    current_ = 0;
    for (auto& m : masks_) m.fill(0);
    overrides_.fill(0);
    slots_.fill(kNoSlot);
    list_.clear();
    ready_latched_ = 0;
}

void BlockManage::set_override(std::int32_t block, std::int32_t value) noexcept {
    overrides_[static_cast<std::size_t>(block)] = value;
}

bool BlockManage::point_in_box(const float min[3], const float max[3], const Vec3& p) noexcept {
    // 0x8003A5A4..0x8003A6C4: `fcmpo p, min; bge next` (reject only on "less than") then
    // `fcmpo p, max; cror eq, gt, eq; bne next` (reject on "greater" or "equal"), x then y then z.
    const float c[3] = {p.x, p.y, p.z};
    for (int k = 0; k < 3; ++k) {
        if (c[k] < min[k]) return false;
        if (c[k] > max[k] || c[k] == max[k]) return false;
    }
    return true;
}

bool BlockManage::point_test(const BdtRecord& record, const PlayerPosition& player0) const {
    if (point_) return point_in_box(record.min, record.max, *point_);
    return point_in_box(record.min, record.max, player0());
}

void BlockManage::build_mask(const PlayerPosition& player0) {
    // 0x8003A8E8: no BDT -> nothing at all (the overrides are not cleared either).
    if (!bdt_) return;
    std::array<std::int16_t, kBlocks> tmp{};
    const std::int32_t cur = current_;
    player0_tested_ = false;
    for (std::int32_t r = 0; r < bdt_->count; ++r) {
        const BdtRecord& rec = bdt_->records[static_cast<std::size_t>(r)];
        const std::size_t b = static_cast<std::size_t>(rec.block);
        const std::int32_t ov = overrides_[b];
        if (ov == 2) tmp[b] = 0;             // force out (every record of b writes 0)
        else if (ov == 1) tmp[b] = 1;        // force in
        else {
            // 0, negative or > 2: the box test (OR over records) - point_test's, with player 0's fetch kept for
            // tested_point() (one fetch per record, as the original's PointInBox makes it).
            bool in;
            if (point_) {
                in = point_in_box(rec.min, rec.max, *point_);
            } else {
                player0_last_ = player0();
                player0_tested_ = true;
                in = point_in_box(rec.min, rec.max, player0_last_);
            }
            if (in) tmp[b] = 1;
        }
    }
    bool changed = force_flip_ != 0;
    force_flip_ = 0;
    if (!changed) {
        const auto& m = masks_[static_cast<std::size_t>(cur)];
        for (int i = 0; i < kBlocks; ++i)
            if (m[static_cast<std::size_t>(i)] != tmp[static_cast<std::size_t>(i)]) {
                changed = true;
                break;
            }
    }
    if (changed) {
        std::int32_t next = current_ + 1;
        if (next >= 2) next = 0;
        masks_[static_cast<std::size_t>(next)] = tmp;
        current_ = next;
    }
    overrides_.fill(0);
}

void BlockManage::stream(SlotPool& land) {
    // 0x8003A6E8..0x8003A850, ascending block order.
    not_ready_ = 0;
    bool any_current = false;
    list_.clear();
    for (std::int32_t b = 0; b < kBlocks; ++b) {
        const std::size_t i = static_cast<std::size_t>(b);
        const bool in = masks_[0][i] != 0 || masks_[1][i] != 0;
        if (in) {
            if (slots_[i] == kNoSlot) {
                // 0x8003A770: the request is made with the BDT pointer as it is (a TBlockManage without a BDT has
                // empty masks, so this is never reached without one).
                static const Bdt kNoBdt{};
                slots_[i] = land.request(bdt_ ? *bdt_ : kNoBdt, b);
            } else if (land.slot_state(slots_[i]) == 5) {
                list_.push_back(static_cast<std::int16_t>(b));
            }
        } else if (!errata_.keep_resident && slots_[i] != kNoSlot && land.slot_state(slots_[i]) == 5) {
            land.unload(slots_[i]);
            slots_[i] = kNoSlot;
        }
        if (masks_[static_cast<std::size_t>(current_)][i] != 0) {
            any_current = true;
            const SlotIndex s = slots_[i];
            if (s == kNoSlot) {
                // 0x8003A7FC `cmplwi 0; beq`: a refused block is SKIPPED - the readiness bug (03 5.4).
                if (errata_.refused_block_not_ready) not_ready_ = 1;
            } else if (land.slot_state(s) != 5) {
                not_ready_ = 1;
            }
        }
    }
    if (any_current && not_ready_ == 0) ready_latched_ = 1;
}

void BlockManage::exec(SlotPool& land, const PlayerPosition& player0) {
    build_mask(player0);
    stream(land);
    if (grace_ != 0) grace_ = grace_ - 1;  // 0x8003AB08..0x8003AB18
}

bool BlockManage::is_in_mask(std::int32_t block, std::int32_t mode) const noexcept {
    const std::size_t b = static_cast<std::size_t>(block);
    if (mode == 0) return masks_[0][b] != 0 || masks_[1][b] != 0;
    if (mode == 1) return masks_[static_cast<std::size_t>(current_)][b] != 0;
    return false;
}

bool BlockManage::is_loading(const SlotPool& land, std::int32_t block) const {
    const SlotIndex s = slots_[static_cast<std::size_t>(block)];
    if (s == kNoSlot) return false;
    const std::int32_t state = land.slot_state(s);
    return state >= 1 && state < 5;
}

bool BlockManage::is_resident(const SlotPool& land, std::int32_t block) const {
    const SlotIndex s = slots_[static_cast<std::size_t>(block)];
    return s != kNoSlot && land.slot_state(s) == 5;
}

std::vector<std::int16_t> BlockManage::blocks_at_point(const Vec3* point, const PlayerPosition& player0) const {
    // 0x8003A3A8: u8 seen[168]; every record whose box holds the point marks its block; the list is the marked ids
    // in ascending order. (No null check of the BDT in the original: callers only run with a stage.)
    std::array<std::uint8_t, kBlocks> seen{};
    std::size_t count = 0;
    for (std::int32_t r = 0; r < bdt_->count; ++r) {
        const BdtRecord& rec = bdt_->records[static_cast<std::size_t>(r)];
        const bool hit = point ? point_in_box(rec.min, rec.max, *point) : point_in_box(rec.min, rec.max, player0());
        if (hit && seen[static_cast<std::size_t>(rec.block)] == 0) {
            seen[static_cast<std::size_t>(rec.block)] = 1;
            ++count;
        }
    }
    std::vector<std::int16_t> ids;
    ids.reserve(count);
    for (int b = 0; b < kBlocks && ids.size() < count; ++b)
        if (seen[static_cast<std::size_t>(b)]) ids.push_back(static_cast<std::int16_t>(b));
    return ids;
}

bool BlockManage::any_loading(const SlotPool& land, const BlockList* list) const {
    if (!list) return false;
    for (const std::int16_t id : list->ids)
        if (is_loading(land, id)) return true;
    return false;
}

void BlockManage::load_fields(const Fields& f) {
    force_flip_ = f.force_flip;
    grace_ = f.grace;
    current_ = f.current;
    masks_ = f.masks;
    overrides_ = f.overrides;
    slots_ = f.slots;
    list_ = f.list;
    not_ready_ = f.not_ready;
    ready_latched_ = f.ready_latched;
}

std::shared_ptr<BlockList> make_block_list_at(const BlockManage* tbm, const Vec3* point,
                                              const BlockManage::PlayerPosition& player0) {
    if (!tbm) return nullptr;
    auto ids = tbm->blocks_at_point(point, player0);
    if (ids.empty()) return nullptr;
    auto list = std::make_shared<BlockList>();
    list->ids = std::move(ids);
    return list;
}

}  // namespace landstream

namespace landstream {

void apply_block_change(BlockManage* registry_entry, const std::int32_t ids[4], std::int32_t mode) noexcept {
    if (!registry_entry) return;
    for (int k = 0; k < 4; ++k)
        // Input domain: ids < 168 (the original writes +0x2E8[id] unchecked; layouts use ids <= 66, r2-03 3d).
        if (ids[k] >= 0 && ids[k] < kBlocks) registry_entry->set_override(ids[k], mode != 0 ? 1 : 2);
}

}  // namespace landstream
