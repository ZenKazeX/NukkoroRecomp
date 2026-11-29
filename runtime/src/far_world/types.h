#pragma once

// Far World W-A: the small value types the world cache shares with its callers (docs/far-world/WA_NOTES.md).

#include <cstddef>
#include <cstdint>
#include <memory>

namespace far_world {

struct Box {
    float lo[3] = {0, 0, 0};
    float hi[3] = {0, 0, 0};
};

// A camera of this frame (a viewport's), world space. `pixel_focal`: pixels per unit of tangent (half the render
// height over the view window's half height).
struct Camera {
    float position[3] = {0, 0, 0};
    float right[3] = {1, 0, 0};
    float up[3] = {0, 1, 0};
    float forward[3] = {0, 0, 1};
    float window_x = 1.0f, window_y = 0.75f;
    float near_plane = 1.0f;
    float pixel_focal = 360.0f;
};

// An archive's bytes: a borrowed span that `owner` keeps alive (an asset handle, a file buffer).
struct ArchiveBytes {
    std::shared_ptr<const void> owner;
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

}  // namespace far_world
