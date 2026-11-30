// Far World whole-stage preload planning (far_preload.h).

#include "stageload/far_preload.h"

#include "stageload/stage_table.h"

#include <cstdio>

namespace stageload {

namespace {
constexpr BlockBudget kBudgets[] = {
#include "stageload/block_budget_data.inc"
};

std::string stage_folder(std::int32_t stage_id) {
    char b[16];
    std::snprintf(b, sizeof(b), "stg%04d", static_cast<int>(stage_id));
    return b;
}
}  // namespace

std::span<const BlockBudget> block_budgets() noexcept { return kBudgets; }

const BlockBudget* block_budget(std::int32_t stage_id) noexcept {
    const std::string folder = stage_folder(stage_id);
    for (const BlockBudget& b : kBudgets)
        if (b.stage == folder) return &b;
    return nullptr;
}

FarPreloadPlan plan_far_preload(std::int32_t stage_id, std::span<const std::string> block_names,
                                std::size_t host_budget_bytes, const ExistsFn& exists) {
    FarPreloadPlan plan;
    plan.stage_id = stage_id;
    const BlockBudget* budget = block_budget(stage_id);
    const std::string folder = stage_folder(stage_id);
    if (!block_names.empty()) {
        plan.archives.assign(block_names.begin(), block_names.end());
    } else if (budget != nullptr && exists) {
        for (int i = 0; i < 100 && static_cast<int>(plan.archives.size()) < budget->block_archives; ++i) {
            char b[48];
            std::snprintf(b, sizeof(b), "%s/%s_%02d.one", folder.c_str(), folder.c_str(), i);
            if (exists(b)) plan.archives.emplace_back(b);
        }
    }
    if (budget != nullptr) {
        plan.host_bytes = budget->disc_bytes;
        plan.unpacked_bytes = budget->unpacked_bytes;
    }
    plan.fits = host_budget_bytes == 0u || static_cast<std::size_t>(plan.host_bytes) <= host_budget_bytes;
    return plan;
}

void FarPreloadSink::on_build_end(std::int32_t stage_id, int stage_index) {
    cache_.prefetch(make_plan(stage_index, plan_options_));
    last_ = plan_far_preload(stage_id, {}, budget_, exists_);
    if (!last_.fits) return;  // over budget: the world cache streams by priority instead (W-A)
    for (const std::string& path : last_.archives) cache_.request(path);
}

}  // namespace stageload
