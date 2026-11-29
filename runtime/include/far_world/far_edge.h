#pragma once

// Far World W-E (docs/far-world/WE_NOTES.md): no cut-off edge for the content the game has resident.
//
// With Far World ON the host renderer draws to the horizon (far_render.h), but the GAME still culls what it submits
// against its own camera's far plane: RenderWare's world-sector walk (0x804626A8, plane 0 = far), the per-atomic sphere
// test of the sector loop (0x80460450 -> RwCameraFrustumTestSphere 0x80486718) and 12 self-culling object draws.
// Those verdicts drive guest code (render callbacks, the functor draws' bodies, ElecCoreWall's state, the sector
// array's heap growth), so they stay exactly the original's. The content they drop beyond the guest far plane is
// drawn by the HOST instead, read-only, from the same guest data (the renderer driver, scaffold/rw_driver/far_edge.cpp):
//
//   - world sectors of every world the game draws (its resident, in-mask landscape blocks; 0x800471BC) that the guest
//     walk did not list but the host view (to the horizon) contains, and the atomics tied to them;
//   - atomics the guest sector loop's sphere test rejected (forwarded from the frustum test below) that the host view
//     contains: object models in the layer object worlds (W-B's far entities included).
//
// This header is the seam between the frustum test (gekko::System::native_frustum_test, which classifies the caller and
// forwards the rejections) and the driver that draws them. Nothing here writes guest memory.

#include <cstdint>

#include "far_world/far_render.h"

namespace gekko {
class Cpu;
}

namespace far_world {

// Who called RwCameraFrustumTestSphere (0x80486718), from its return address (distance-streaming-re 04 4.6, 02 5.7).
enum class FrustumCaller : std::uint8_t {
    SectorAtomics,  // the RW world-sector loop 0x804603E0 (render callback atomic+0x48 when it passes): render path
    SelfCullDraw,   // one of the 11 render-only functor draws (rings, hint ring, item box, ... ; 02 5.7): render path
    Gameplay,       // ElecCoreWall 0x80264C64: its state (+0x30 / +0x5C) changes only when the test passes
    Unknown,        // not in the census: treated as gameplay (never extended)
};
inline constexpr unsigned kFrustumCallerKinds = 4;
FrustumCaller classify_frustum_caller(std::uint32_t return_address) noexcept;
// The self-cull draw's index in the census (0..11; the two-sphere CIRCUS_POLE draw has two sites), -1 otherwise.
int self_cull_site(std::uint32_t return_address) noexcept;
inline constexpr unsigned kSelfCullSites = 12;

// The driver's side. `rejected` is called (game thread, inside the guest's draw) for every sphere the GUEST frustum
// test rejected while Far World is on; the verdict the guest sees is unchanged. `atomic` is the atomic whose world
// sphere is tested (SectorAtomics only; 0 otherwise).
struct EdgeSink {
    void* self = nullptr;
    void (*rejected)(void* self, gekko::Cpu& c, FrustumCaller caller, std::uint32_t return_address,
                     std::uint32_t atomic, Vec3 centre, float radius) = nullptr;
};
void set_edge_sink(const EdgeSink& sink) noexcept;
// From the frustum test: forwards to the sink when one is set (Far World on).
void edge_rejected(gekko::Cpu& c, std::uint32_t return_address, std::uint32_t atomic, Vec3 centre, float radius);
bool edge_active() noexcept;

}  // namespace far_world
