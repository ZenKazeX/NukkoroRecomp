// The native stage manifest and loader plan (stage_manifest.h).

#include "stageload/stage_manifest.h"

#include <array>

namespace stageload {

namespace {
constexpr ManifestEntry kManifest[] = {
#include "stageload/stage_manifest_data.inc"
};

constexpr std::array<std::string_view, 3> kBootResident = {
    "common/CommonEffect.one",  // effect slot 0, boot reference never released (0x801D3188(0) at 0x801E258C)
    "character/shadow.one",     // character slot 12, taken twice at boot (0x800AD790(0xE))
    "sound/B0_SYSTEM.mlt",      // system sound bank, slot 0
};

// The earliest pass of each phase, relative to the build pass k (stage_manifest.h). Phases after the read pause are
// lower bounds: their real pass depends on read time and TBlockManage.
int earliest(ManifestPhase phase) {
    switch (phase) {
    case ManifestPhase::NowLoading: return -1;  // the loading screen exists from the StageManager ctor's pass
    case ManifestPhase::Build: return StagePasses::kBuild;
    case ManifestPhase::Resource: return StagePasses::kResourcePass;
    case ManifestPhase::Async: return StagePasses::kFirstAsyncRead;
    case ManifestPhase::Callback: return StagePasses::kFirstAsyncRead + 1;
    case ManifestPhase::Players: return StagePasses::kFirstAsyncRead + 3;
    case ManifestPhase::Streamed: return StagePasses::kFirstAsyncRead + 2;
    }
    return 0;
}

void replace_all(std::string& s, std::string_view from, std::string_view to) {
    for (std::size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size()))
        s.replace(at, from.size(), to);
}
}  // namespace

std::span<const ManifestEntry> manifest_all() noexcept { return kManifest; }

std::vector<ManifestEntry> manifest_for(int stage_index) {
    std::vector<ManifestEntry> out;
    for (const ManifestEntry& e : kManifest)
        if (e.stage_index == stage_index) out.push_back(e);
    return out;
}

std::span<const std::string_view> boot_resident_files() noexcept { return kBootResident; }

LoaderPlan make_plan(int stage_index, const PlanOptions& options) {
    LoaderPlan plan;
    plan.stage_index = stage_index;
    for (const ManifestEntry& e : kManifest) {
        if (e.stage_index != stage_index) continue;
        plan.stage_id = e.stage_id;
        if ((e.flags & kManifestPattern) != 0u) continue;
        const bool optional = (e.flags & kManifestOptional) != 0u;
        if (optional && !options.include_optional) continue;
        std::string path(e.path);
        if ((e.flags & kManifestLanguage) != 0u) {
            // the record lists the English names: `_EN` text files and `_E` voice banks
            if (options.text_language != "EN") replace_all(path, "_EN", "_" + options.text_language);
            if (options.voice_language != 'E') replace_all(path, "_E.mlt", std::string("_") + options.voice_language + ".mlt");
        }
        plan.items.push_back(PlanItem{std::move(path), e.phase, earliest(e.phase), e.disc_bytes, optional});
        if (e.disc_bytes > 0) plan.known_bytes += e.disc_bytes;
    }
    return plan;
}

}  // namespace stageload
