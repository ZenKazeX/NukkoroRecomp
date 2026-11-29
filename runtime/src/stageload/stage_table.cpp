// The stage table as typed native data (stage_table.h).

#include "stageload/stage_table.h"

namespace stageload {

namespace {
constexpr StageRow kRows[kStageCount] = {
#include "stageload/stage_table_data.inc"
};
}  // namespace

const std::uint32_t kUnknownIdFlags =
#include "stageload/stage_table_minus1_flags.inc"
    ;

std::span<const StageRow, kStageCount> stage_rows() noexcept { return std::span<const StageRow, kStageCount>(kRows); }

int index_of(std::int32_t id) noexcept {
    // 0x80176FE8: ctr = 59, first equal id wins.
    for (int i = 0; i < kStageCount; ++i)
        if (kRows[i].id == id) return i;
    return -1;
}

const StageRow* find(std::int32_t id) noexcept {
    const int i = index_of(id);
    return i < 0 ? nullptr : &kRows[i];
}

std::int32_t mission(int index, int path) noexcept { return kRows[index].paths[static_cast<std::size_t>(path)].mission; }

StageRecord stage_record(std::int32_t id) noexcept {
    StageRecord r;
    r.id = id;
    r.index = index_of(id);
    // The original takes table + index * 0x50 without a check: index -1 is the row before the table, whose +8 word is
    // kUnknownIdFlags. The NULL branch (0x80203C08) is unreachable: the sum is never 0.
    const std::uint32_t flags = r.index < 0 ? kUnknownIdFlags : kRows[r.index].flags;
    r.boss = static_cast<std::uint8_t>(flags & 1u);
    r.two_players = static_cast<std::uint8_t>((flags >> 2) & 1u);
    r.final_boss = static_cast<std::uint8_t>((flags >> 3) & 1u);
    r.event = static_cast<std::uint8_t>((flags >> 5) & 1u);
    r.boss8 = r.boss;
    return r;
}

}  // namespace stageload
