#pragma once

// Helpers the Direct3D 11 backend's two sources share (d3d11_renderer.cpp, d3d11_record.cpp). The policy switches
// are the D3D12 backend's (render/renderer_d3d12.cpp), with the same environment variables and the same defaults, so
// the two APIs draw the same frame plan; their diagnostic-only variants are left out here.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "render/frame.h"
#include "render/renderer_types.h"  // fold_under_forced
#include "render_d3d11/d3d11_frame_graph.h"

namespace shadow::render::d3d11_detail {

inline bool fail(std::string* error, const std::string& what, HRESULT hr) {
    if (error != nullptr) {
        char code[16];
        std::snprintf(code, sizeof(code), "0x%08X", static_cast<unsigned>(hr));
        *error = what + " (" + code + ")";
    }
    return false;
}

inline std::uint32_t handle_value(std::uint32_t slot, std::uint8_t generation) {
    return (static_cast<std::uint32_t>(generation) << 24) | (slot + 1);
}

// Reversed 32-bit float depth, as on D3D12.
inline constexpr DXGI_FORMAT kSceneDepthFormat = DXGI_FORMAT_D32_FLOAT;

// The console's colour target had no alpha channel: destination-alpha factors read 1 (renderer_d3d12.cpp to_d3d).
inline D3D11_BLEND to_d3d11(Blend blend) {
    switch (blend) {
    case Blend::Zero: return D3D11_BLEND_ZERO;
    case Blend::One: return D3D11_BLEND_ONE;
    case Blend::SrcColor: return D3D11_BLEND_SRC_COLOR;
    case Blend::InvSrcColor: return D3D11_BLEND_INV_SRC_COLOR;
    case Blend::SrcAlpha: return D3D11_BLEND_SRC_ALPHA;
    case Blend::InvSrcAlpha: return D3D11_BLEND_INV_SRC_ALPHA;
    case Blend::DestAlpha: return D3D11_BLEND_ONE;
    case Blend::InvDestAlpha: return D3D11_BLEND_ZERO;
    case Blend::DestColor: return D3D11_BLEND_DEST_COLOR;
    case Blend::InvDestColor: return D3D11_BLEND_INV_DEST_COLOR;
    }
    return D3D11_BLEND_ONE;
}

inline D3D11_PRIMITIVE_TOPOLOGY to_d3d11(Topology topology) {
    switch (topology) {
    case Topology::Lines: return D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
    case Topology::LineStrip: return D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case Topology::Triangles: return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    case Topology::TriangleStrip: return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    }
    return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
}

// An environment switch read once: unset or anything but '0' is on (`default_on`), or only '1' is on.
inline bool env_switch(const char* name, bool default_on) {
#if defined(GEKKO_SHIPPING)
    (void)name;
    return default_on;
#else
    const char* v = std::getenv(name);
    if (v == nullptr || v[0] == '\0')
        return default_on;
    return default_on ? v[0] != '0' : v[0] == '1';
#endif
}

inline bool skip_clear_enabled() { static const bool on = env_switch("SHADOW_R2_SKIP_CLEAR", true); return on; }
inline bool hud_overlay_enabled() { static const bool on = env_switch("SHADOW_R2_HUD_OVERLAY", true); return on; }
inline bool exact_opaque_enabled() { static const bool on = env_switch("SHADOW_R2_EXACT_OPAQUE", true); return on; }
inline bool exact_alpha_enabled() { static const bool on = env_switch("SHADOW_R2_EXACT_ALPHA", true); return on; }
inline bool identity_blend_off() { static const bool on = env_switch("SHADOW_R2_IDENTITY_BLEND_OFF", false); return on; }
inline bool fold_glare_composite() { static const bool on = env_switch("SHADOW_R2_FOLD_GLARE", true); return on; }
inline bool glare_compute() { static const bool on = env_switch("SHADOW_R2_GLARE_COMPUTE", true); return on; }
// The glare sources' tile marks (shaders/glare_tiles.hlsli, G2) are OFF by default on Direct3D 11: the sources are
// resolved and captured whole, which is the result the tiles are specified to reproduce. Measured (pc-engine/dx11-parity
// PROBLEM_MAP.md 9, per-sample dumps of both APIs): on Direct3D 12 the picture with and without the tiles is the same
// bits (0 pixels with a differing sample in a 1080p frame); on Direct3D 11 it is not (1,265 pixels, the glare one
// 16-bit step off over a whole source), because the sources drawn by the tile-marking pixel shaders (a UAV write,
// [earlydepthstencil]) land differently in the multisampled 8-bit target than the same draws by the plain shaders.
// SHADOW_R2_GLARE_TILES=1 turns them on (non-shipping builds), for measuring.
inline bool glare_tiles() { static const bool on = env_switch("SHADOW_R2_GLARE_TILES", false); return on; }
// Diagnostics, as Direct3D 12's (renderer_d3d12.cpp resolve_low_byte; non-shipping): SHADOW_R2_RESOLVE_LOW_BYTE makes
// the views' final resolves show the low byte of each 16-bit value: 1 the resolved mean, 2..5 sample 0..3 alone.
inline std::uint32_t resolve_low_byte() {
#if defined(GEKKO_SHIPPING)
    return 0u;
#else
    static const std::uint32_t on = [] {
        const char* v = std::getenv("SHADOW_R2_RESOLVE_LOW_BYTE");
        return v != nullptr && v[0] >= '1' && v[0] <= '5' ? static_cast<std::uint32_t>(v[0] - '0') : 0u;
    }();
    return on;
#endif
}
// TEMPORARY probe (dx11-parity, removed with the finding): SHADOW_D3D11_TILES_PROBE splits the tile path in two.
inline std::uint32_t tiles_probe() {
    static const std::uint32_t on = [] {
        const char* v = std::getenv("SHADOW_D3D11_TILES_PROBE");
        return v != nullptr && v[0] >= '1' && v[0] <= '9' ? static_cast<std::uint32_t>(v[0] - '0') : 0u;
    }();
    return on;
}
inline bool fold_under() {
    static const bool on = [] {
        const char* v = std::getenv("SHADOW_R2_FOLD_UNDER");
        return !(v != nullptr && v[0] == '0');
    }();
    const int forced = fold_under_forced().load(std::memory_order_relaxed);
    return forced < 0 ? on : forced != 0;
}

// The blend writes the source colour when the fragment alpha is 1.
inline bool identity_when_opaque(const Recipe& recipe) {
    const bool src_one = recipe.src == Blend::One || recipe.src == Blend::DestAlpha || recipe.src == Blend::SrcAlpha;
    const bool dst_zero =
        recipe.dst == Blend::Zero || recipe.dst == Blend::InvDestAlpha || recipe.dst == Blend::InvSrcAlpha;
    return src_one && dst_zero;
}
inline bool identity_always(const Recipe& recipe) {
    return (recipe.src == Blend::One || recipe.src == Blend::DestAlpha) &&
           (recipe.dst == Blend::Zero || recipe.dst == Blend::InvDestAlpha);
}

}  // namespace shadow::render::d3d11_detail
