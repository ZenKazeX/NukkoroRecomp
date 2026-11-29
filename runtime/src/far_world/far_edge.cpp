// Far World W-E: the frustum-test caller census and the seam to the driver (contract: include/far_world/far_edge.h,
// docs/far-world/WE_NOTES.md).

#include "far_world/far_edge.h"

#include <atomic>

namespace far_world {

namespace {

// Return addresses of the `bl 0x80486718` sites (site + 4), distance-streaming-re 04 4.6 and 02 5.7. Values only: the
// runtime compares LR with them and never enters them.
constexpr std::uint32_t kSectorAtomicsReturn =
    0x80460454u;  // liveness-roots: value-only
constexpr std::uint32_t kElecCoreWallReturn =
    0x80264CF8u;  // liveness-roots: value-only
constexpr std::uint32_t kSelfCullReturns[kSelfCullSites] = {
    0x80109E48u,  // liveness-roots: value-only
    0x8010C668u,  // liveness-roots: value-only
    0x80112D14u,  // liveness-roots: value-only
    0x8011A2E4u,  // liveness-roots: value-only
    0x80130C60u,  // liveness-roots: value-only
    0x80130CDCu,  // liveness-roots: value-only
    0x801439F8u,  // liveness-roots: value-only
    0x8014C208u,  // liveness-roots: value-only
    0x80230A78u,  // liveness-roots: value-only
    0x80238EA8u,  // liveness-roots: value-only
    0x802662F0u,  // liveness-roots: value-only
    0x80358AD0u,  // liveness-roots: value-only
};
// HINTRING, ITEM_BOX panel, RING, ScatteringRing, CIRCUS_POLE (lower, upper sphere), MORPHDOOR, NOBI_KUSA, ELEC_KYUU,
// VacuumRing, ELEC_FAN, EGG_LASTMECH fever ring.

std::atomic<void*> g_self{nullptr};
std::atomic<decltype(EdgeSink::rejected)> g_rejected{nullptr};

}  // namespace

int self_cull_site(std::uint32_t return_address) noexcept {
    for (unsigned i = 0; i < kSelfCullSites; ++i)
        if (kSelfCullReturns[i] == return_address)
            return static_cast<int>(i);
    return -1;
}

FrustumCaller classify_frustum_caller(std::uint32_t return_address) noexcept {
    if (return_address == kSectorAtomicsReturn)
        return FrustumCaller::SectorAtomics;
    if (return_address == kElecCoreWallReturn)
        return FrustumCaller::Gameplay;
    if (self_cull_site(return_address) >= 0)
        return FrustumCaller::SelfCullDraw;
    return FrustumCaller::Unknown;
}

void set_edge_sink(const EdgeSink& sink) noexcept {
    g_self.store(sink.self, std::memory_order_relaxed);
    g_rejected.store(sink.rejected, std::memory_order_release);
}

bool edge_active() noexcept { return g_rejected.load(std::memory_order_acquire) != nullptr; }

void edge_rejected(gekko::Cpu& c, std::uint32_t return_address, std::uint32_t atomic, Vec3 centre, float radius) {
    const auto rejected = g_rejected.load(std::memory_order_acquire);
    if (rejected == nullptr)
        return;
    const FrustumCaller caller = classify_frustum_caller(return_address);
    rejected(g_self.load(std::memory_order_relaxed), c, caller, return_address,
             caller == FrustumCaller::SectorAtomics ? atomic : 0u, centre, radius);
}

}  // namespace far_world
