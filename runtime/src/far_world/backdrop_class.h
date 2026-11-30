#pragma once

// Backdrop layers by geometry, not by name (distance-streaming-re/r2-06 section 1.4; docs/distance-streaming/backdrop).
//
// The land loader keeps up to 15 display layers per block, chosen by member-name tags (`_N_`, `_D_`, ...). The tags
// `_N_` / `_D_` are NOT a backdrop marker: 16 of the 19 `_N_` worlds (13 of the 14 GUN Fortress ones) and 13 of the 87
// `_D_` worlds of the shipped stages are small unfogged details inside their own block's region (lamps, panels, Death
// Ruins ledges). What makes a layer a region backdrop (scenery the designers show for one region only) is where its
// geometry stands relative to the region that selects the block.
//
// "Far" below: the layer's area-weighted median distance of triangle centroids to the union of the block's own BDT
// boxes is at least 1000 units (region_median_distance).
//   1. Backdrop block - every layer is backdrop. The block has no `_COLI` member, has an `_N_` or `_D_` world, and every
//      loaded layer is `_N_` / `_D_` / `_G_` or far. On blocks whose layers are within {N, D, G} this is r2-06's
//      "backdrop-only block" exactly; it also takes the collision-less backdrop scenes whose cards sit in `_O_` / `_OS_`
//      / `_P_` (Glyphic Canyon 60-66, Lethal Highway 20-22, the space stages' 0500 20, 0503 48, 0504 45, 0603 2 / 30).
//   2. Otherwise an `_N_` / `_D_` world is backdrop when far (r2-06 rule 2), else a local detail.
//   3. Otherwise a `_G_` world is backdrop when far AND the block has a backdrop `_N_` / `_D_` (the glow cards around
//      the block's skyline, e.g. Westopolis 1 / 18 / 19); else ordinary scene.
//   4. Every other layer is ordinary scene.
// Rules 1 and 2 decide every `_N_` / `_D_` world exactly as r2-06's census (77 backdrop, 29 local: the native test
// far_world_backdrop_tests checks all 106). Rules 1's geometric extension and 3 go beyond r2-06 1.4, which classified the
// `_N_` / `_D_` worlds only; they keep the collision-less backdrop scenes and the skyline glow of a block outside the
// guest's mask hidden as the tag rule did, by the same 1000-unit test.
//
// Pure functions, no state: the world cache classifies each block once per stage from its loaded geometry, and the
// Far World draw path asks the result. Host-only (no guest memory): the original game draws every layer of every block
// in its current mask and never asks this question, so nothing here can change Far World OFF.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

#include "far_world/types.h"

namespace far_world {

// The display layers in the order of the layer table 0x8051E328 (03 4.2, 04 4.2): `_N_ _D_ _OS_ _OSL_ _O_ _OW_ _OL_
// _P_ _AF_ _A_ _AL_ _K_ _M_ _G_ _GL_`.
inline constexpr int kLayerCount = 15;
inline constexpr int kLayerN = 0, kLayerD = 1, kLayerG = 13;

// "Far" (world units).
inline constexpr double kBackdropDistance = 1000.0;

enum class LayerClass : std::uint8_t {
    Absent,       // the block has no world for the layer
    Scene,        // ordinary land
    Backdrop,     // a region backdrop: shown only while its block is in the guest's current mask
    LocalDetail,  // an `_N_` / `_D_` world inside its own region: real scenery, drawn like any other land
};

// A layer's triangles as plain arrays (a triangle list: three indices per triangle into `positions`, 3 floats each).
struct LayerTriangles {
    const float* positions = nullptr;
    std::size_t vertex_count = 0;
    const std::uint32_t* indices = nullptr;
    std::size_t index_count = 0;
};

// Area-weighted median of the distances from each triangle's centroid to the nearest of `boxes` (Euclidean distance to
// the box, 0 inside it): the smallest distance at which the triangles up to it hold at least half the layer's area.
// +infinity when there are no boxes or no triangle has area (nothing ties the layer to a region).
double region_median_distance(const LayerTriangles& triangles, const Box* boxes, std::size_t box_count);

// Every layer's class. `present`: the block has a (non-empty) world for the layer; `has_collision`: the archive has a
// `_COLI` member; `median_distance(layer)`: region_median_distance of a present layer, asked only where the rules need
// it (lazily: a block without `_N_` / `_D_` asks nothing).
std::array<LayerClass, kLayerCount> classify_block_layers(const std::array<bool, kLayerCount>& present,
                                                          bool has_collision,
                                                          const std::function<double(int layer)>& median_distance);

}  // namespace far_world
