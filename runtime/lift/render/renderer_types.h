#pragma once

// What every rendering backend shares with the game side (pc-engine/dx11 ROADMAP R2-R3): the options a renderer is
// made with, the source of a texture the game asks for, why a draw was left out, and the figures a renderer reports.
// The backends (render/renderer_d3d12.h, render_d3d11/d3d11_renderer.h) take and give exactly these; the game side
// holds the backend-neutral render::Renderer (render/renderer.h) and never names an API.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "assets/texture_import.h"
#include "render/gpu_device.h"  // DeviceOptions (adapter choice, debug layer: both APIs read them); DXGI_FORMAT

namespace shadow::render {

// The graphics API a renderer draws through. Both are native backends of the same FramePacket contract.
enum class GraphicsApi : std::uint8_t { D3D12, D3D11 };
inline const char* graphics_api_name(GraphicsApi api) noexcept {
    return api == GraphicsApi::D3D11 ? "Direct3D 11" : "Direct3D 12";
}

struct RendererOptions {
    GraphicsApi api = GraphicsApi::D3D12;
    DeviceOptions device;
    std::uint32_t msaa_samples = 4;
    DXGI_FORMAT scene_format = DXGI_FORMAT_R16G16B16A16_UNORM;  // R_DESIGN 2.5: no 8-bit banding in the scene
    std::uint32_t frames_in_flight = 2;
    std::uint32_t max_anisotropy = 16;
    // The skin cache's starting region per frame slot (G12: it grows to the frame's need, at least doubling).
    std::uint32_t skinned_vertices_per_frame = 16u << 10;
    // Diagnostics: the glare composite replaces the scene instead of adding to it (the picture is the glare alone),
    // and of the glare only its sources (1) or only its levels (2).
    bool debug_glare_only = false;
    std::uint32_t debug_glare_parts = 0;
    // Diagnostics: the glare sources bind the scene's depth through its writable view (no draw writes it).
    bool debug_writable_source_depth = false;
};

// A texture from a stored record: `texels` is the caller's own copy of the stored bytes (the record's view is
// replaced by it), so the caller's memory may be reused as soon as the request returns.
struct TextureSource {
    assets::TextureRecord record;
    std::vector<std::uint8_t> texels;
    assets::ImportOptions options;
};

// Why a draw was left out. Every skip site in a backend's frame recording counts exactly one reason; the first skips
// of a run are also logged (frame, reason, draw index).
enum class SkipReason : std::uint8_t {
    ParticleBatch,      // a particle draw whose batch is missing, empty or outside the packet's records
    ParticlePipeline,   // no pipeline state for the particle recipe
    ParticleUpload,     // the frame's upload ring had no room for the records or constants
    ImmediateInvalid,   // an immediate draw that is missing, empty or outside the packet's vertices/indices
    ImmediatePipeline,  // no pipeline state for the immediate recipe
    ImmediateImage,     // its snapshot or history does not exist this frame
    ImmediateUpload,    // the upload ring had no room for its vertices, indices or constants
    MeshMissing,        // a stale mesh handle or a submesh it does not have
    SkinMissing,        // a skinned draw the skin cache holds no vertices for
    MeshPipeline,       // no pipeline state for a mesh program
    MeshUpload,         // the upload ring had no room for the draw constants
    Count
};
inline constexpr std::size_t kSkipReasons = static_cast<std::size_t>(SkipReason::Count);
const char* skip_reason_name(SkipReason reason) noexcept;

// set_fold_under_override's value (render/renderer.h), read by both backends: -1 follows SHADOW_R2_FOLD_UNDER.
std::atomic<int>& fold_under_forced() noexcept;
// set_resolve_low_byte_override's value (render/renderer.h), read by both backends in non-shipping builds: -1 follows
// SHADOW_R2_RESOLVE_LOW_BYTE.
std::atomic<int>& resolve_low_byte_forced() noexcept;
// set_depth_bits_override's value (render/renderer.h): 0 follows SHADOW_R2_DEPTH_BITS (Direct3D 12) / off, 1..4 the
// view shows the bits of stored depth sample 0..3 (non-shipping builds).
std::atomic<int>& depth_bits_forced() noexcept;
// set_glare_source_sample_override's value (render/renderer.h): 0 off, 1..4 the glare sources' resolve returns stored
// sample 0..3 alone instead of the mean (non-shipping builds).
std::atomic<int>& glare_source_sample_forced() noexcept;
inline std::uint32_t glare_source_sample_low_byte() noexcept {
#if defined(GEKKO_SHIPPING)
    return 0u;
#else
    const int forced = glare_source_sample_forced().load(std::memory_order_relaxed);
    return forced >= 1 && forced <= 4 ? static_cast<std::uint32_t>(forced + 1) : 0u;  // PSResolve root3.x: 2..5
#endif
}

// The performance HUD's figures of the newest frame (src/gekko/perf_hud.cpp; Renderer::set_frame_costs). Off - the
// default - a backend times nothing and records no GPU timestamp. On, both backends fill the same fields by the same
// rules (render/gpu_time.h); a figure a backend has no source for is negative.
struct FrameCost {
    double slot_wait_ms = -1.0;   // the wait for the frame slot's fence (Direct3D 12 FrameLoop::begin); D3D11: none (-1)
    double credit_wait_ms = 0.0;  // the swap chain's latency waitable since the frame before (V-Sync's wait)
    double present_ms = 0.0;      // the Present call
    double gpu_ms = 0.0;          // the newest COMPLETED frame's GPU time (read a frame or more after it was recorded)
    std::uint64_t gpu_completed = 0;  // frames whose GPU time has been read and was valid
    std::uint64_t gpu_rejected = 0;   // timestamp pairs refused (disjoint clock, reversed, no frequency)
    std::uint64_t gpu_skipped = 0;    // frames not timed because every query set was still in flight (no stall)
    bool gpu_timed = false;           // false: the device gave no timestamp queries
    std::uint32_t render_width = 0, render_height = 0;  // what the scene was rendered at
    std::uint32_t output_width = 0, output_height = 0;  // the back buffer (a capture: its own size)
};

struct RendererStats {
    std::uint64_t frames = 0;
    std::uint64_t draws = 0;          // last frame
    std::uint64_t skipped_draws = 0;  // last frame: a stale handle or submesh, an unusable palette
    std::uint64_t skin_jobs = 0;      // last frame: meshes skinned
    std::uint64_t skinned_vertices = 0;
    std::uint64_t morph_jobs = 0;     // last frame: delta-morphed shapes blended (a skinned one counts in both)
    std::uint64_t skipped_draws_total = 0;  // all frames: draws not drawn (a stale handle, an unusable palette)
    std::array<std::uint64_t, kSkipReasons> skipped_by_reason{};  // all frames, per SkipReason
    std::size_t pool_textures = 0;    // now: render targets the frame graph keeps pooled
    std::uint64_t pool_created = 0;   // all frames: pooled render targets created
    std::uint64_t pool_released = 0;  // all frames: pooled render targets released after going unused
    std::uint64_t pool_memories = 0;        // shared render-target memories live (TexturePool::Memory; D3D12 only)
    std::uint64_t pool_memory_bytes = 0;    // their bytes
    std::uint64_t pool_placed_bytes = 0;    // what the textures placed in them would take each on its own
    std::string pool_memory_map;            // TexturePool::memory_map (rebuilt when the pool changes)
    std::uint64_t deferred_releases = 0;    // all frames: releases that waited for packets naming the handle
    std::size_t pending_releases = 0;       // now: releases still waiting
    std::uint64_t particle_batches = 0;  // last frame
    std::uint64_t particles = 0;
    std::uint64_t glares = 0;            // last frame: glare composites
    std::uint64_t immediates = 0;        // last frame: immediate draws
    std::uint64_t snapshots = 0;         // last frame: scene snapshots taken
    std::uint64_t history_saves = 0;     // last frame: views whose history was saved
    std::uint64_t glare_composites_folded = 0;  // all frames: glare composites folded into the view's resolve
    std::uint64_t folded_glare_spans = 0;       // all frames: the tile rows those composites were still drawn on
    std::uint64_t image_misses = 0;      // all frames: draws of a snapshot or history that did not exist
    std::uint64_t views_over_views = 0;  // all frames: views started from the views under them (split screen)
    std::uint64_t views_folded = 0;      // all frames: of those, the view under resolved straight into them
    std::uint64_t skin_overflows = 0;  // all frames: skinned draws the cache had no room for
    std::size_t pipelines = 0;
    std::size_t textures = 0;
    std::size_t meshes = 0;
    std::size_t skinned_meshes = 0;
    std::size_t morphed_meshes = 0;
    std::uint64_t textures_requested = 0;  // all asks (request_texture + create_texture)
    std::uint64_t meshes_requested = 0;
    std::uint64_t resources_failed = 0;    // jobs that could not make their resource
    std::uint64_t resolve_waits = 0;       // all frames: draws whose resource was still being made when recorded
};

}  // namespace shadow::render
