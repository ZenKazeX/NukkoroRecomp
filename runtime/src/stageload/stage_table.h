#pragma once

// The stage table 0x804C5AE8 as typed native data (docs/distance-streaming/stageload/README.md, "Stage table").
//
// 59 rows of 0x50 bytes in the DOL's data (RE: distance-streaming-re/06-stage-load-flow section 6, r2-05 item 4). The
// rows are generated from main.dol by tools/stageload/gen_stageload_data.py and checked word for word against the DOL
// by stageload_native_tests, so a stale table fails CTest. The lookups below are the game's own lookups, proven
// against the original instructions by stageload_oracle_tests:
//
//   index_of(id)        0x80176FE8  linear search, row position or -1
//   find(id)            0x80177020  row or none (the guest passes -1 for "the current stage", G+0xA8)
//   mission(index, path)0x80176FC8  row[index].path[path].mission, no bounds check in the original
//   StageRecord::set    0x80203BC4  the per-stage record G+0xA8: id, index, flag bytes (see stage_record below)
//
// Pure C++20: no guest memory, no gekko/ header.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace stageload {

/// Row flag bits (word +0x08). Readers VERIFIED in the RE record; meanings INFERRED where marked.
enum StageFlag : std::uint32_t {
    kFlagBoss = 0x1,         // boss stage (record bytes +8 / +9)
    kFlag2PArena = 0x2,      // 2P arena (0x802060F0 / 0x8020618C); not copied into the record
    kFlagTwoPlayers = 0x4,   // two players / two cameras (record byte +0xA = G+0xB2)
    kFlagFinalBoss = 0x8,    // BossLast only: 50 start rings, player attachment 0x800B822C, clear event 926 (INFERRED)
    kFlagFinalStory = 0x10,  // DoomsCore / BossLast: no route record, boss pause screen (INFERRED)
    kFlagEvent = 0x20,       // event stage: no HUD (record byte +0xC = G+0xB4)
};

/// One route out of a stage (row +0x1C + 0xC * path).
struct StagePath {
    std::int32_t next;        // next stage index, -2 none (0x802D1EC8, 0x80205010)
    std::int32_t mission;     // mission id, -1 none (0x80176FC8 -> 0x8016E4EC)
    std::int32_t clear_text;  // stage-clear message text id, -1 none (0x8020554C)
};

/// Hooks a row can name; each is called with r3 = the guest row address. 0 = none.
struct StageHooks {
    std::uint32_t build;     // +0x0C, called at the end of the build 0x801783D4
    std::uint32_t on_continue;  // +0x10, ContinueAction 0x802046BC
    std::uint32_t on_restart;   // +0x14, RestartAction 0x802062AC
    std::uint32_t teardown;  // +0x18, teardown 0x801781B8
};

struct StageRow {
    std::uint32_t guest_row;   // the row's address in the DOL (what the hooks get in r3)
    std::int32_t id;           // +0x00 stage id (100 = Westopolis ...)
    std::uint32_t name_ptr;    // +0x04 guest address of the name
    std::string_view name;     // the name string ("City1", "BossBK1", ...)
    std::uint32_t flags;       // +0x08 StageFlag bits
    StageHooks hooks;          // +0x0C .. +0x18
    std::array<StagePath, 3> paths;  // +0x1C / +0x28 / +0x34
    std::int32_t expert_mission;     // +0x40 Expert-mode mission id
    std::int32_t intro_text;         // +0x44 mission-intro message id (normal mode)
    std::int32_t message;            // +0x48 id passed to 0x801FB210 (INFERRED text / voice)
    std::int32_t clear_event_column; // +0x4C column of the clear-event table 0x8054C5D4

    bool has(StageFlag f) const noexcept { return (flags & f) != 0; }
};

inline constexpr std::uint32_t kStageTableAddress = 0x804C5AE8u;
inline constexpr std::uint32_t kStageRowSize = 0x50u;
inline constexpr int kStageCount = 59;
/// The word the record setter reads as "flags" for an id the table does not have (row -1 + 8 = 0x804C5AA0, the
/// string bytes "EVEN"): an original latent bug kept bit for bit (r2-05 4.1).
extern const std::uint32_t kUnknownIdFlags;

/// All rows, in table order.
std::span<const StageRow, kStageCount> stage_rows() noexcept;

/// 0x80176FE8: the row position of id, -1 when absent.
int index_of(std::int32_t id) noexcept;

/// 0x80177020 with an explicit id: the row, nullptr when absent.
const StageRow* find(std::int32_t id) noexcept;

/// 0x80176FC8: the mission id of a route. Precondition (the original checks nothing): 0 <= index < 59, path 0..2.
std::int32_t mission(int index, int path) noexcept;

/// The per-stage record G+0xA8 (0x8057E808..), as 0x80203BC4 writes it.
struct StageRecord {
    std::int32_t id = 0;       // +0x00
    std::int32_t index = 0;    // +0x04 row position, -1 unknown
    std::uint8_t boss8 = 0;    // +0x08 = +0x09
    std::uint8_t boss = 0;     // +0x09 flags & 1
    std::uint8_t two_players = 0;  // +0x0A (flags >> 2) & 1
    std::uint8_t final_boss = 0;   // +0x0B (flags >> 3) & 1
    std::uint8_t event = 0;        // +0x0C (flags >> 5) & 1
    // cleared by the setter: +0x0D, +0x18, +0x19, +0x21, +0x23
};

/// 0x80203BC4's computation: the record for id. An unknown id gives index -1 and the "EVEN" flags (kept).
StageRecord stage_record(std::int32_t id) noexcept;

}  // namespace stageload
