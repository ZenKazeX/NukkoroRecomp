#pragma once

// Far World whole-stage preload, outside the guest heap (docs/distance-streaming/stageload/README.md, "Far World").
//
// RE 06 REWRITE SPEC (d): with Far World on, every landscape block of the stage is wanted at stage start, render-only,
// but the guest heap has 2.3-3.2 MB free in Westopolis play while one stage's block render members unpack to up to
// 3.2 MB (block_budget.tsv). So the preload lives in host memory: this module plans it (which archives, how many
// bytes, whether the budget holds) and schedules it on the stage-load timeline through the prefetch cache; parsing and
// residency are the world cache's (Far World W-A, runtime/src/far_world/world_cache.h, Sources::read), the block list
// is the landstream piece's (the BDT, read after the dat.one callback).
//
// Hook points (all host-only; no guest allocation, no task, no pass change):
//   on_build_end     stage id / index known: prefetch the stage's non-block files and its block archives by name
//   on_dat_requested the build queued dat.one (the BDT arrives with its callback: the landstream seam)
//   on_teardown      drop the stage's pins (host copies stay cached for a restart of the same stage)
//   on_restart / on_continue  no change: no file is read, the preload stays
//
// With Far World off nothing here runs (the owners never call the hooks unless a sink is set).

#include "stageload/prefetch_cache.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace stageload {

/// One stage's landscape block budget (RE 06 block_budget.tsv).
struct BlockBudget {
    std::string_view stage;          // "stg0100"
    int block_archives;              // stgNNNN_NN.one on the disc
    std::int64_t disc_bytes;         // compressed, on the disc
    std::int64_t unpacked_bytes;     // all members unpacked
    std::int64_t render_bytes;       // the render (RG1 world) members' stream bytes
    std::int64_t collision_bytes;    // the _COLI members
};

std::span<const BlockBudget> block_budgets() noexcept;
const BlockBudget* block_budget(std::int32_t stage_id) noexcept;

struct FarPreloadPlan {
    std::int32_t stage_id = 0;
    std::vector<std::string> archives;   // block archive paths to read
    std::int64_t host_bytes = 0;         // disc bytes held by the prefetch cache
    std::int64_t unpacked_bytes = 0;     // what the world cache will hold after parsing (stream bytes; RpWorlds are larger)
    bool fits = true;                    // within the host budget
};

using ExistsFn = std::function<bool(const std::string& path)>;

/// The whole-stage preload of a stage. `block_names` are the stage's block archives as the BDT names them (landstream
/// seam); when empty and `exists` is given, stgNNNN/stgNNNN_NN.one for NN = 00..99 that exist are taken (the disc's
/// numbering has gaps: stg0100 starts at 01), up to the budget table's archive count.
FarPreloadPlan plan_far_preload(std::int32_t stage_id, std::span<const std::string> block_names,
                                std::size_t host_budget_bytes, const ExistsFn& exists = {});

/// The host-side sink of the stage-load hook points (Far World on). Implemented by the integrator.
class StageLoadSink {
public:
    virtual ~StageLoadSink() = default;
    virtual void on_build_end(std::int32_t stage_id, int stage_index) = 0;
    virtual void on_dat_requested(std::int32_t stage_id) = 0;
    virtual void on_teardown(std::int32_t stage_id) = 0;
    virtual void on_restart(std::int32_t stage_id) = 0;
    virtual void on_continue(std::int32_t stage_id) = 0;
};

/// The default sink: prefetches the loader plan and the far preload through a PrefetchCache.
class FarPreloadSink final : public StageLoadSink {
public:
    FarPreloadSink(PrefetchCache& cache, std::size_t host_budget_bytes, ExistsFn exists, PlanOptions plan_options = {})
        : cache_(cache), budget_(host_budget_bytes), exists_(std::move(exists)), plan_options_(std::move(plan_options)) {}
    void on_build_end(std::int32_t stage_id, int stage_index) override;
    void on_dat_requested(std::int32_t) override {}
    void on_teardown(std::int32_t) override { cache_.end_stage(); }
    void on_restart(std::int32_t) override {}
    void on_continue(std::int32_t) override {}
    const FarPreloadPlan& last_plan() const noexcept { return last_; }

private:
    PrefetchCache& cache_;
    std::size_t budget_;
    ExistsFn exists_;
    PlanOptions plan_options_;
    FarPreloadPlan last_;
};

}  // namespace stageload
