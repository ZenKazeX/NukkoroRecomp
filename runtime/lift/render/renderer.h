#pragma once

// The renderer the game side holds (docs/lift-20261006/R_DESIGN.md 2, R2_DRIVER.md 2.2; pc-engine/dx11 ROADMAP R2-R3):
// one object, whichever graphics API draws. It owns one backend - Direct3D 12 (render/renderer_d3d12.h, R2) or
// Direct3D 11 (render_d3d11/d3d11_renderer.h) - chosen by RendererOptions::api when it is created, and forwards every
// call to it. Both backends are native implementations of the same contract: they take the same FramePackets, the
// same resource requests and handles, the same lifetime rules, and report the same statistics. Nothing above this
// class names an API.
//
// Threads and locks are the backend's (see the D3D12 header for the full rules, which the D3D11 backend keeps):
// resources may be asked for and released from any thread; frames are rendered by one thread at a time.
//
// The forwarding is one predictable branch per call; calls are per resource or per frame, never per draw.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "assets/geometry_import.h"
#include "assets/texture_import.h"
#include "render/frame.h"
#include "render/renderer_types.h"
#include "render/resource_worker.h"
#include "render/swap_chain.h"  // PresentMode
// The pacing switches the host reads (static, API-free queries: whether the switch is on, which mode).
#include "render/burst_ahead.h"
#include "render/jit_pacer.h"
#include "render/skin_cache.h"  // kMaxPaletteBones: the palette size the game side keeps within

namespace shadow::render {

class D3D12Renderer;
class D3D11Renderer;
class Device;

class Renderer {
public:
    using TextureSource = render::TextureSource;
    using SkipReason = render::SkipReason;
    using Stats = RendererStats;
    static constexpr std::size_t kSkipReasons = render::kSkipReasons;
    static constexpr std::uint64_t kNoPacket = ~std::uint64_t{0};
    static const char* skip_reason_name(SkipReason reason) noexcept { return render::skip_reason_name(reason); }

    Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    ~Renderer();

    // Makes the backend RendererOptions::api names (a renderer made before with another API is destroyed first).
    // False with `error` when the API's device or its floor is not there; the caller may then create again with the
    // other API (LiftedRender's fallback).
    bool create(const RendererOptions& options, std::string* error);
    void destroy();
    GraphicsApi api() const noexcept { return api_; }
    // The adapter the backend's device runs on, and its dedicated video memory (0 before create).
    std::string adapter_name() const;
    std::uint64_t dedicated_video_memory() const;

    // ---- resources (render/renderer_d3d12.h has the full contract) ---------------------------------------------
    TextureHandle request_texture(Scope scope, TextureSource source, std::string* error);
    MeshHandle request_mesh(Scope scope, assets::MeshData mesh, std::string* error);
    TextureHandle create_texture(Scope scope, const assets::TextureImage& image, std::string* error);
    MeshHandle create_mesh(Scope scope, const assets::MeshData& mesh, std::string* error);
    void release(TextureHandle texture, std::uint64_t named_through = kNoPacket);
    void release(MeshHandle mesh, std::uint64_t named_through = kNoPacket);
    void finish_packets(std::uint64_t tick);
    void release_scope(Scope scope);

    // ---- output -------------------------------------------------------------------------------------------------
    bool attach_window(HWND window, std::uint32_t width, std::uint32_t height, std::string* error);
    bool resize_window(std::uint32_t width, std::uint32_t height, std::string* error);
    bool acquire_frame();
    std::int64_t jit_wait(bool vsync, double fill_mpx = 0.0);
    double particle_fill_mpx(const FramePacket& packet) const;
    void set_jit_fill_mpx(double fill_mpx) noexcept;
    std::int64_t jit_period_ns() const noexcept;
    bool burst_settling() const noexcept;
    bool render(const FramePacket& packet, PresentMode mode, std::string* error, std::int64_t* credit_ns = nullptr,
                bool commit_history = true);
    std::int64_t hold_bias_ns() const noexcept;
    bool reading(const FramePacket& packet) const noexcept;
    void set_render_size(std::uint32_t width, std::uint32_t height) noexcept;
    void set_present_aspect(double aspect) noexcept;
    void set_msaa_samples(std::uint32_t samples) noexcept;
    void set_anisotropy(std::uint32_t level) noexcept;
    std::uint32_t msaa_samples() const noexcept;
    std::uint32_t anisotropy() const noexcept;
    std::uint32_t msaa_supported_mask() const noexcept;
    bool msaa_supported(std::uint32_t samples) const noexcept;
    std::string msaa_note() const;
    void set_capture_at_render_size(bool on) noexcept;
    bool render_to_image(const FramePacket& packet, std::uint32_t width, std::uint32_t height,
                         std::vector<std::uint8_t>* rgba, std::string* error, bool commit_history = true);
    void invalidate_histories();

    // ---- the performance HUD (src/gekko/perf_hud.cpp; the rendering thread) ------------------------------------------
    // Off - the default - nothing is timed and no GPU timestamp is recorded. On: render() / render_to_image() time
    // their waits with the steady clock and each frame carries two GPU timestamps, read back later without a stall
    // (render/gpu_time.h has the rules both backends follow).
    void set_frame_costs(bool on);
    const FrameCost& frame_cost() const noexcept;
    // The adapter's local video memory as DXGI accounts it for this process; false when it cannot be asked.
    bool video_memory(std::uint64_t* usage_bytes, std::uint64_t* budget_bytes) const;

    // ---- introspection --------------------------------------------------------------------------------------------
    Stats stats() const;
    ResourceWorker::Stats worker_stats() const;
    std::vector<std::string> take_debug_errors();
    // The backends themselves (null when the other API is in use): tools and tests that reach below the contract.
    D3D12Renderer* d3d12() noexcept { return d3d12_.get(); }
    D3D11Renderer* d3d11() noexcept { return d3d11_.get(); }
    // The Direct3D 12 device (tools that print its capabilities). Only valid while api() is D3D12.
    Device& device() noexcept;

private:
    std::unique_ptr<D3D12Renderer> d3d12_;
    std::unique_ptr<D3D11Renderer> d3d11_;
    GraphicsApi api_ = GraphicsApi::D3D12;
};

// Diagnostics (SHADOW_R2_FOLD_CHECK, lifted_render.cpp): 0 / 1 force the fold of a view under its overlay off / on for
// the renders that follow; -1 follows SHADOW_R2_FOLD_UNDER again. Both backends follow it.
void set_fold_under_override(int forced);
// Diagnostics (shadow_d3d_replay --attr; non-shipping builds): 0..5 set what SHADOW_R2_RESOLVE_LOW_BYTE would for the
// renders that follow (0 the picture, 1 the 16-bit mean's low byte, 2..5 sample 0..3's); -1 follows the variable again.
void set_resolve_low_byte_override(int forced);
// Diagnostics (shadow_d3d_replay --attr-sources; non-shipping builds): 1..4 make the glare sources' resolve return
// stored sample 0..3 of the multisampled 8-bit sources target (exactly: an 8-bit value's low 16-bit byte is itself)
// instead of their mean; 0 the mean again. With RendererOptions::debug_glare_only and debug_glare_parts 1 the picture
// is then that sample.
void set_glare_source_sample_override(int sample);
// Diagnostics (shadow_d3d_replay --attr-depth; non-shipping builds): 1..4 make every view show the low 24 bits of
// stored depth sample 0..3 (PSDepthBits) instead of its picture, on both backends; 0 off.
void set_depth_bits_override(int sample);

}  // namespace shadow::render
