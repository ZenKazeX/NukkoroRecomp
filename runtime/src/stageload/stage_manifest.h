#pragma once

// The native stage manifest and loader plan (docs/distance-streaming/stageload/README.md, "Manifest and plan").
//
// Manifest: every file a stage load reads, per stage, phase and order, as typed data generated from the RE record's
// stage_files.tsv (2,075 rows; that table was produced from the DOL and the disc by gen_stage_files.py, RE 06).
// Plan: the manifest of one stage with names resolved for the language, each file tagged with the first task-tree pass
// (relative to the build pass k) at which the ORIGINAL flow can read it. The plan is advisory: it drives host-side
// prefetching only (prefetch_cache.h). The guest still issues every read itself, in its own order, at its own pass;
// a file the plan misses or names wrongly costs a cache miss, never a behaviour change.
//
// Pass timing of the original (RE 06 2.4 with r2-04 1.5 corrections; bit-exact facts the owners reproduce):
//   k      the build (StageManager state 0, after the tree walk): phase B reads, synchronous
//   k+1    ResourceManagerTask (group 0, first in the walk): phase R archives, synchronous, ascending resource key;
//          pending count = n, so SetManagerTask (group 6, same pass) sees n
//   k+2    pending count back to 0: the set-object pass may run
//   k+30   TStageInitalizeTask's 30th update lifts the read pause (after the read manager ran in that pass)
//   k+31   the first background read (the .fog, then stgNNNN_dat.one: FIFO)
//   D      dat.one completion task: TBlockManage created, texCM read synchronously (phase C)
//   C      TBlockManage reports the start blocks ready; TStageInitalizeTask (group 6) sees it at C+1, creates and places
//          the players there, and ends two updates later (settle count 3), setting 0x805F0CC8 (PlayAction)

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace stageload {

enum class ManifestPhase : std::uint8_t {
    Build,       // B: inside the build 0x801783D4, synchronous
    NowLoading,  // N: the loading screen's own files (stage title)
    Async,       // A: queued at the build, read by TBGRead after the pause lifts (.fog, dat.one)
    Callback,    // C: inside the dat.one callback (texCM, synchronous)
    Resource,    // R: ResourceManagerTask pass k+1 (object archives, ascending key)
    Players,     // P: queued at player creation, loaded in the next resource pass
    Streamed,    // S: streamed during play (landscape blocks, BGM): patterns, not one file
};

enum ManifestFlag : std::uint32_t {
    kManifestLanguage = 0x1,     // the name depends on the text / voice language
    kManifestOptional = 0x2,     // exists-checked by the game: may be absent on the disc
    kManifestPattern = 0x4,      // a pattern (block archives, ...), not one file name
    kManifestConditional = 0x8,  // read only in some modes / flags (hard mode, 2P, event stages ...)
};

struct ManifestEntry {
    std::int16_t stage_index;
    std::int32_t stage_id;
    ManifestPhase phase;
    std::string_view path;
    std::int64_t disc_bytes;  // -1 unknown / pattern
    std::uint32_t flags;
};

/// Every row, in stage order then load order.
std::span<const ManifestEntry> manifest_all() noexcept;
/// One stage's rows in load order.
std::vector<ManifestEntry> manifest_for(int stage_index);

/// Pass offsets of the original flow (relative to the build pass k). Facts, not tunables.
struct StagePasses {
    static constexpr int kBuild = 0;
    static constexpr int kResourcePass = 1;
    static constexpr int kPendingClear = 2;
    static constexpr int kReadPauseLift = 30;
    static constexpr int kFirstAsyncRead = 31;
    static constexpr int kSettleAfterPlayers = 2;  // the init task ends two updates after the players' update
};

struct PlanOptions {
    std::string text_language = "EN";  // fonts, title, pause CSD (`_EN`)
    char voice_language = 'E';          // `_E` / `_J` sound banks (0x8057E7A0)
    bool include_optional = true;       // also prefetch exists-checked files
};

struct PlanItem {
    std::string path;         // resolved, relative to the disc's files root
    ManifestPhase phase;
    int earliest_pass;        // first pass (from k) at which the original may read it
    std::int64_t disc_bytes;
    bool optional;
};

struct LoaderPlan {
    int stage_index = -1;
    std::int32_t stage_id = 0;
    std::vector<PlanItem> items;  // in the original's read order
    std::int64_t known_bytes = 0;
};

/// The plan of one stage (patterns left out).
LoaderPlan make_plan(int stage_index, const PlanOptions& options = {});

/// Files every stage keeps from boot (0x801E258C): never released, never re-read by a stage load.
std::span<const std::string_view> boot_resident_files() noexcept;

}  // namespace stageload
