#pragma once

// Far World (docs/far-world/ARCHITECTURE.md 2.4, docs/far-world/WC_NOTES.md): the host render distance and the host
// culling API.
//
// With Far World ON the host renderer no longer stops at the guest camera's far plane: it draws with an infinite
// reverse-Z projection (render/frame_math.h projection_of with an infinite far: depth = near / z), so depth precision
// holds at any distance, and its "horizon" - the distance the haze is laid out to and the culling limit below - is
// derived from the stage itself: the farthest corner, seen from the eye, of the box around every landscape block box
// of the stage's block table (STGnnnn.BDT, distance-streaming-re 03). The guest camera's near / far / fog planes
// (+0x80 / +0x84 / +0x88) are only ever read: gameplay reads them (distance-streaming-re 04 finding 5).
//
// The culling API is for content the HOST adds (the world cache W-A, far entities W-B). Guest content keeps the
// guest's own culling. A view is published once per frame per viewport by the renderer's driver when the in-stage
// camera opens its bracket (game thread); any thread may read it (view()).
//
// Typical use (game thread, after the in-stage camera's bracket opened this frame; or any thread with last frame's):
//
//     far_world::HostView v;
//     if (far_world::view(0, &v)) {
//         const far_world::Visibility vis = far_world::classify_sphere(v, centre, radius);
//         if (vis == far_world::Visibility::Visible) { /* draw; LOD from far_world::projected_pixels(v, ...) */ }
//     }
//
// Pure host arithmetic below; the state functions are thread-safe. Nothing here touches guest memory.

#include <cstdint>

namespace far_world {

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

// A host view: the in-stage camera as the host renderer draws it.
struct HostView {
    bool valid = false;
    std::uint64_t frame = 0;  // the renderer driver's frame counter when it was published
    Vec3 eye;                 // world space
    Vec3 right, up, forward;  // unit axes: screen right, screen up, the direction looked in
    // The displayed picture's half extents at forward distance 1 (render/view.h displayed_window: the game's window
    // widened to the output, Hor+), so the frustum is the picture's.
    float window_x = 0.5f, window_y = 0.375f;
    float near_plane = 1.0f;   // the guest's near plane (kept)
    float guest_far = 30000.0f;  // the guest's far plane (what the guest culls its own content with)
    float horizon = 30000.0f;    // the host render distance: max(guest far, the stage's extent from the eye)
    float pixels_high = 0.0f;    // the view's height in output pixels (0: unknown; projected_pixels then assumes 1080)
};

enum class Visibility : std::uint8_t {
    Visible,         // inside the frustum, nearer than the horizon, at least min_pixels on screen
    OutsideFrustum,  // behind the near plane or outside a side plane
    BeyondHorizon,   // wholly farther than the horizon (only when the query uses it)
    TooSmall,        // inside, but smaller on screen than min_pixels
};

struct CullQuery {
    float min_pixels = 1.0f;   // screen-size cull: the projected diameter must reach this many pixels (0: off)
    bool use_horizon = true;   // cull beyond the horizon too
};

// Distance from the eye (world units).
float eye_distance(const HostView& v, Vec3 p);
// Forward (view-space z) distance of a point.
float view_depth(const HostView& v, Vec3 p);
// The projected diameter of a sphere in output pixels (a conservative estimate: the sphere's nearest depth, clamped
// to the near plane). Infinite for a sphere around the eye.
float projected_pixels(const HostView& v, Vec3 centre, float radius);
// Frustum + horizon + screen-size classification. Conservative: a sphere that touches the frustum is Visible.
Visibility classify_sphere(const HostView& v, Vec3 centre, float radius, const CullQuery& query = CullQuery{});
// The same for an axis-aligned box (tested as its bounding sphere for the planes, exactly for the horizon).
Visibility classify_box(const HostView& v, Vec3 min, Vec3 max, const CullQuery& query = CullQuery{});

// ---- the stage's extent and the horizon ----------------------------------------------------------------------------

struct StageExtent {
    bool valid = false;
    Vec3 min, max;  // the box around every BDT box of the stage
};
// max(guest_far, the distance from `eye` to the farthest corner of the extent); guest_far when the extent is not valid.
float horizon_of(const StageExtent& extent, Vec3 eye, float guest_far);

// ---- shared state (thread-safe) -------------------------------------------------------------------------------------

// --far-world (set before the game runs; read by every Far World component).
void set_enabled(bool on) noexcept;
bool enabled() noexcept;

inline constexpr unsigned kMaxViews = 4;  // viewports (1P: 0; 2P: 0 and 1)
// The renderer driver publishes each viewport's view every frame.
void publish_view(unsigned viewport, const HostView& view);
// The latest published view of a viewport; false when none (Far World off, no stage camera yet).
bool view(unsigned viewport, HostView* out);
// Forget every published view (a stage change: nothing stale is culled against).
void clear_views();

void set_stage_extent(const StageExtent& extent);
StageExtent stage_extent();

// The output's size in pixels (the game-visible output; LiftedRender::set_output_aspect).
void set_output_pixels(std::uint32_t width, std::uint32_t height) noexcept;
std::uint32_t output_pixels_high() noexcept;

}  // namespace far_world
