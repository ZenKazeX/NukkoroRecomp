// The native land display / culling installed as the running game's owner (landdisp/install.h). The owners' bodies,
// faithful to the guest stack, are in owners.cpp.
#include "landdisp/install.h"

#include "gekko/cpu.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace landdisp {
using gekko::u32;
namespace {

constexpr u32 kExecEntry = 0x8004620Cu;
constexpr u32 kRecipeEntry = 0x80046D80u;
constexpr u32 kSyncEntry = 0x80461BF4u;

RenderSink g_sink;
InstallStats g_stats;

bool hookable(gekko::Cpu& cpu, u32 entry) {
    if (cpu.is_inlined_leaf(entry)) {
        std::fprintf(stderr, "[landdisp] 0x%08X is inlined into its callers: not installed\n", entry);
        return false;
    }
    return true;
}

}  // namespace

bool enabled_by_environment() {
    const char* env = std::getenv("SHADOW_NATIVE_LANDDISP");
    return env == nullptr || std::strcmp(env, "0") != 0;
}

const InstallStats& stats() { return g_stats; }

bool install(gekko::Cpu& cpu, const RenderSink* sink) {
    if (!enabled_by_environment()) return false;
    if (!hookable(cpu, kExecEntry) || !hookable(cpu, kRecipeEntry) || !hookable(cpu, kSyncEntry)) return false;
    if (sink != nullptr) {
        g_sink = *sink;
        owner::set_sink(&g_sink);
    } else {
        owner::set_sink(nullptr);
    }
    cpu.install_hle(
        kExecEntry,
        [](gekko::Cpu& c) {
            ++g_stats.layer_passes;
            return owner::exec(c);
        },
        "LandDispManager::Exec (native landdisp, whole layer)");
    cpu.install_hle(
        kRecipeEntry,
        [](gekko::Cpu& c) {
            ++g_stats.recipe_calls;
            return owner::recipe_entry(c);
        },
        "LandLayerStates 0x80046D80 (native landdisp)");
    cpu.install_hle(
        kSyncEntry,
        [](gekko::Cpu& c) {
            ++g_stats.syncs;
            return owner::sync(c);
        },
        "world camera sync hook 0x80461BF4 + WorldSyncCamera 0x804626A8 (native landdisp)");
    return true;
}

}  // namespace landdisp
