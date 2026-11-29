// Far World: host render distance and host culling (contract: include/far_world/far_render.h,
// docs/far-world/WC_NOTES.md).

#include "far_world/far_render.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>

namespace far_world {

namespace {

float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 sub(Vec3 a, Vec3 b) { return Vec3{a.x - b.x, a.y - b.y, a.z - b.z}; }

constexpr float kAssumedPixelsHigh = 1080.0f;

std::atomic<bool> g_enabled{false};
std::atomic<std::uint32_t> g_pixels_high{0};

std::mutex g_mutex;
std::array<HostView, kMaxViews> g_views{};
StageExtent g_extent{};

// A sphere against the side planes and the near plane of a view (view space: x right, y up, z forward). The side
// planes go through the eye with normals (1, 0, -w) / |(1, 0, -w)| for |x| <= z w.
bool inside_planes(const HostView& v, Vec3 rel, float radius) {
    const float x = dot(rel, v.right), y = dot(rel, v.up), z = dot(rel, v.forward);
    if (z + radius < v.near_plane)
        return false;
    const float sx = std::sqrt(1.0f + v.window_x * v.window_x);
    const float sy = std::sqrt(1.0f + v.window_y * v.window_y);
    if (std::fabs(x) - z * v.window_x > radius * sx)
        return false;
    if (std::fabs(y) - z * v.window_y > radius * sy)
        return false;
    return true;
}

}  // namespace

float eye_distance(const HostView& v, Vec3 p) {
    const Vec3 rel = sub(p, v.eye);
    return std::sqrt(dot(rel, rel));
}

float view_depth(const HostView& v, Vec3 p) { return dot(sub(p, v.eye), v.forward); }

float projected_pixels(const HostView& v, Vec3 centre, float radius) {
    const float z = view_depth(v, centre) - radius;
    if (eye_distance(v, centre) <= radius)
        return std::numeric_limits<float>::infinity();
    const float depth = std::max(z, v.near_plane);
    const float pixels_high = v.pixels_high > 0.0f ? v.pixels_high : kAssumedPixelsHigh;
    // The picture is 2 window_y high at depth 1.
    return (2.0f * radius) / (2.0f * depth * v.window_y) * pixels_high;
}

Visibility classify_sphere(const HostView& v, Vec3 centre, float radius, const CullQuery& query) {
    const Vec3 rel = sub(centre, v.eye);
    if (!inside_planes(v, rel, radius))
        return Visibility::OutsideFrustum;
    if (query.use_horizon && std::sqrt(dot(rel, rel)) - radius > v.horizon)
        return Visibility::BeyondHorizon;
    if (query.min_pixels > 0.0f && projected_pixels(v, centre, radius) < query.min_pixels)
        return Visibility::TooSmall;
    return Visibility::Visible;
}

Visibility classify_box(const HostView& v, Vec3 min, Vec3 max, const CullQuery& query) {
    const Vec3 centre{0.5f * (min.x + max.x), 0.5f * (min.y + max.y), 0.5f * (min.z + max.z)};
    const Vec3 half{0.5f * (max.x - min.x), 0.5f * (max.y - min.y), 0.5f * (max.z - min.z)};
    const float radius = std::sqrt(dot(half, half));
    if (!inside_planes(v, sub(centre, v.eye), radius))
        return Visibility::OutsideFrustum;
    if (query.use_horizon) {
        // The box's nearest point to the eye.
        const Vec3 nearest{std::clamp(v.eye.x, min.x, max.x), std::clamp(v.eye.y, min.y, max.y),
                           std::clamp(v.eye.z, min.z, max.z)};
        if (eye_distance(v, nearest) > v.horizon)
            return Visibility::BeyondHorizon;
    }
    if (query.min_pixels > 0.0f && projected_pixels(v, centre, radius) < query.min_pixels)
        return Visibility::TooSmall;
    return Visibility::Visible;
}

float horizon_of(const StageExtent& extent, Vec3 eye, float guest_far) {
    if (!extent.valid)
        return guest_far;
    // The farthest corner: per axis the bound farther from the eye.
    const float dx = std::max(std::fabs(eye.x - extent.min.x), std::fabs(eye.x - extent.max.x));
    const float dy = std::max(std::fabs(eye.y - extent.min.y), std::fabs(eye.y - extent.max.y));
    const float dz = std::max(std::fabs(eye.z - extent.min.z), std::fabs(eye.z - extent.max.z));
    const float far_corner = std::sqrt(dx * dx + dy * dy + dz * dz);
    return std::isfinite(far_corner) ? std::max(guest_far, far_corner) : guest_far;
}

void set_enabled(bool on) noexcept { g_enabled.store(on, std::memory_order_release); }
bool enabled() noexcept { return g_enabled.load(std::memory_order_acquire); }

void publish_view(unsigned viewport, const HostView& view) {
    if (viewport >= kMaxViews)
        return;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_views[viewport] = view;
}

bool view(unsigned viewport, HostView* out) {
    if (viewport >= kMaxViews || out == nullptr)
        return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    *out = g_views[viewport];
    return out->valid;
}

void clear_views() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_views = {};
}

void set_stage_extent(const StageExtent& extent) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_extent = extent;
}

StageExtent stage_extent() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_extent;
}

void set_output_pixels(std::uint32_t /*width*/, std::uint32_t height) noexcept {
    g_pixels_high.store(height, std::memory_order_relaxed);
}

std::uint32_t output_pixels_high() noexcept { return g_pixels_high.load(std::memory_order_relaxed); }

}  // namespace far_world
