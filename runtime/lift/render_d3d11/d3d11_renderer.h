#pragma once

// The Direct3D 11 backend (pc-engine/dx11 SPEC.md, ROADMAP R8-R10): a native D3D11 renderer of the same FramePacket
// contract as the Direct3D 12 one (render/renderer_d3d12.h). The game side reaches it through render::Renderer.
//
// Same as Direct3D 12, by construction: the packets, the handles and their lifetimes (generations, scopes, releases
// deferred to the last packet naming them), the resource worker (textures decoded and meshes converted off the game
// thread), the frame plan (views, passes in authored order, skinning once per mesh x palette x morph, snapshots,
// histories, the glare chain with its G1 integer capture and G2 tiles, the B3a composite folded into the resolve,
// fold-under, the deterministic shader resolve, the present scale and the full-resolution HUD), the shaders (one HLSL
// source; shaders/binding.hlsli), the blend / depth / cull mapping, the exact opaque write and every skip reason.
//
// Native to Direct3D 11:
//   * Feature level 11_0 on the Direct3D 11.1 runtime (constant buffer offsets: one 256-byte block per draw in a
//     dynamic ring, bound with *SetConstantBuffers1 - the D3D12 frame ring's equivalent, no per-draw allocation);
//   * resources made by the worker thread directly as immutable textures and buffers with their initial data (the
//     device is free-threaded; no copy queue, no upload staging);
//   * every texture and sampler bound at the fixed register its shader declares (binding.hlsli) instead of a heap
//     index; pipeline states are cached state objects (input layout, shaders, blend / depth / raster states);
//   * the immediate context, used by one thread at a time under the render lock (UI thread windowed, the game thread
//     headless), exactly as the D3D12 command list is;
//   * the skin cache is one raw buffer written by the compute pass and read as vertex stream 0;
//   * flip-model swap chain with the frame-latency waitable and tearing, as on D3D12.
//
// Not carried over (diagnostics and D3D12-only measurement): the JIT pacer and burst-ahead (their waits watch a
// D3D12 fence; jit_wait returns at once), GPU timestamp and memory traces, the packet recorder, the direct resolve
// (its measured threshold table; the compose path is the default picture on both APIs), render-target aliasing (no
// placed resources in D3D11).

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

#include "assets/geometry_import.h"
#include "assets/texture_import.h"
#include "render/frame.h"
#include "render/renderer_types.h"
#include "render/resource_worker.h"
#include "render/swap_chain.h"  // PresentMode
#include "render_d3d11/d3d11_frame_graph.h"
#include "render_d3d11/d3d11_hud_gpu_timer.h"

#include <dxgi1_6.h>

namespace shadow::render {

namespace d3d11 {
class FrameGraph;
}

class D3D11Renderer {
public:
    using TextureSource = render::TextureSource;
    using SkipReason = render::SkipReason;
    using Stats = RendererStats;
    static constexpr std::uint64_t kNoPacket = ~std::uint64_t{0};

    D3D11Renderer();
    D3D11Renderer(const D3D11Renderer&) = delete;
    D3D11Renderer& operator=(const D3D11Renderer&) = delete;
    ~D3D11Renderer();

    bool create(const RendererOptions& options, std::string* error);
    void destroy();
    std::string adapter_name() const { return adapter_name_; }
    std::uint64_t dedicated_video_memory() const noexcept { return dedicated_video_memory_; }

    TextureHandle request_texture(Scope scope, TextureSource source, std::string* error);
    MeshHandle request_mesh(Scope scope, assets::MeshData mesh, std::string* error);
    TextureHandle create_texture(Scope scope, const assets::TextureImage& image, std::string* error);
    MeshHandle create_mesh(Scope scope, const assets::MeshData& mesh, std::string* error);
    void release(TextureHandle texture, std::uint64_t named_through = kNoPacket);
    void release(MeshHandle mesh, std::uint64_t named_through = kNoPacket);
    void finish_packets(std::uint64_t tick);
    void release_scope(Scope scope);

    bool attach_window(HWND window, std::uint32_t width, std::uint32_t height, std::string* error);
    bool resize_window(std::uint32_t width, std::uint32_t height, std::string* error);
    bool acquire_frame();
    std::int64_t jit_wait(bool vsync, double fill_mpx = 0.0);
    double particle_fill_mpx(const FramePacket& packet) const;
    void set_jit_fill_mpx(double) noexcept {}
    std::int64_t jit_period_ns() const noexcept { return 0; }
    bool burst_settling() const noexcept { return false; }
    bool render(const FramePacket& packet, PresentMode mode, std::string* error, std::int64_t* credit_ns = nullptr,
                bool commit_history = true);
    std::int64_t hold_bias_ns() const noexcept { return 0; }
    bool reading(const FramePacket& packet) const noexcept {
        return reading_.load(std::memory_order_acquire) == &packet;
    }
    void set_render_size(std::uint32_t width, std::uint32_t height) noexcept {
        render_size_.store((std::uint64_t{width} << 32) | height, std::memory_order_release);
    }
    void set_present_aspect(double aspect) noexcept { present_aspect_.store(aspect, std::memory_order_release); }
    void set_msaa_samples(std::uint32_t samples) noexcept { msaa_request_.store(samples, std::memory_order_release); }
    void set_anisotropy(std::uint32_t level) noexcept { anisotropy_request_.store(level, std::memory_order_release); }
    std::uint32_t msaa_samples() const noexcept { return msaa_active_.load(std::memory_order_acquire); }
    std::uint32_t anisotropy() const noexcept { return anisotropy_active_.load(std::memory_order_acquire); }
    std::uint32_t msaa_supported_mask() const noexcept { return msaa_supported_mask_; }
    bool msaa_supported(std::uint32_t samples) const noexcept;
    std::string msaa_note() const;
    void set_capture_at_render_size(bool on) noexcept { capture_at_render_size_.store(on, std::memory_order_release); }
    bool render_to_image(const FramePacket& packet, std::uint32_t width, std::uint32_t height,
                         std::vector<std::uint8_t>* rgba, std::string* error, bool commit_history = true);
    void invalidate_histories();
    // The performance HUD's figures (render/renderer.h set_frame_costs; the rendering thread). The same fields as on
    // Direct3D 12 by the same rules; the frame-slot wait has no Direct3D 11 counterpart (slot_wait_ms stays -1).
    void set_frame_costs(bool on);
    const FrameCost& frame_cost() const noexcept { return cost_; }
    bool video_memory(std::uint64_t* usage_bytes, std::uint64_t* budget_bytes) const;

    Stats stats() const {
        std::lock_guard<std::mutex> lock(table_mutex_);
        return stats_;
    }
    ResourceWorker::Stats worker_stats() const { return worker_.stats(); }
    std::vector<std::string> take_debug_errors();

private:
    template <class T>
    using Com = d3d11::Com<T>;

    // Slot tables as on D3D12 (render/renderer_d3d12.h): chunks that never move, readers without the lock.
    template <class Slot>
    class SlotTable {
    public:
        static constexpr std::uint32_t kChunkBits = 10;
        static constexpr std::uint32_t kChunk = 1u << kChunkBits;
        static constexpr std::uint32_t kMaxChunks = 1u << (24 - kChunkBits);
        static constexpr std::uint32_t kMaxSlots = kChunk * kMaxChunks - 1u;
        SlotTable() : chunks_(new std::unique_ptr<Slot[]>[kMaxChunks]) {}
        std::uint32_t size() const noexcept { return size_.load(std::memory_order_acquire); }
        Slot& operator[](std::uint32_t i) noexcept { return chunks_[i >> kChunkBits][i & (kChunk - 1u)]; }
        const Slot& operator[](std::uint32_t i) const noexcept { return chunks_[i >> kChunkBits][i & (kChunk - 1u)]; }
        bool grow(std::uint32_t* index) {
            const std::uint32_t n = size_.load(std::memory_order_relaxed);
            if (n >= kMaxSlots)
                return false;
            if ((n & (kChunk - 1u)) == 0u)
                chunks_[n >> kChunkBits].reset(new Slot[kChunk]);
            *index = n;
            size_.store(n + 1u, std::memory_order_release);
            return true;
        }
        void clear() {
            const std::uint32_t chunks = (size_.load(std::memory_order_relaxed) + kChunk - 1u) >> kChunkBits;
            for (std::uint32_t c = 0; c < chunks; ++c)
                chunks_[c].reset();
            size_.store(0, std::memory_order_release);
        }

    private:
        std::unique_ptr<std::unique_ptr<Slot[]>[]> chunks_;
        std::atomic<std::uint32_t> size_{0};
    };

    enum : std::uint8_t { kSlotEmpty = 0, kSlotPending = 1, kSlotReady = 2, kSlotFailed = 3 };
    struct Texture {
        Com<ID3D11Texture2D> texture;
        Com<ID3D11ShaderResourceView> srv;
        bool opaque = false;  // every texel's alpha is 255 (the exact opaque write, as on D3D12)
    };
    struct TextureSlot {
        Texture texture;
        Scope scope = Scope::Session;
        std::uint8_t generation = 1;
        bool live = false;
        std::atomic<std::uint8_t> state{kSlotEmpty};
        std::uint64_t ticket = 0;
        std::string failure;
    };
    struct MeshResources {
        // G13: the three streams in one buffer (vertex and index binding), at 256-byte boundaries.
        Com<ID3D11Buffer> streams;
        std::uint32_t attributes_offset = 0;
        std::uint32_t indices_offset = 0;
        // The deformation pass's sources (SkinVertex[vertex_count], MorphDelta[targets x vertex_count]).
        Com<ID3D11ShaderResourceView> skin;
        std::uint32_t skin_vertices = 0;  // 0: neither skinned nor morphed
        bool skinned = false;
        Com<ID3D11ShaderResourceView> morph;
        std::uint32_t morph_targets = 0;
        std::uint32_t vertex_count = 0;
        std::vector<assets::MeshData::Submesh> submeshes;
        bool opaque_colours = false;
    };
    struct MeshSlot : MeshResources {
        Scope scope = Scope::Session;
        std::uint8_t generation = 1;
        bool live = false;
        std::atomic<std::uint8_t> state{kSlotEmpty};
        std::uint64_t ticket = 0;
        std::string failure;
    };

    enum class Program : std::uint8_t { Base, Environment, Dual, Particles, Immediate };
    enum class Screen : std::uint8_t {
        GlareCapture, GlareBlur, GlareBox, GlareMerge, GlareComposite, Resolve, DepthBits, Under, Scale, ResolveGlare, ResolveTiles
    };
    enum class Compute : std::uint8_t { GlareRows, GlareColumns, GlareTilesClear, Skin };
    struct PipelineKey {
        std::uint8_t program, src, dst, cull;
        bool depth_test, depth_write;
        std::uint32_t samples;
        bool lines, tiles, plain, no_depth;
        bool operator<(const PipelineKey& o) const {
            return std::tie(program, src, dst, cull, depth_test, depth_write, samples, lines, tiles, plain, no_depth) <
                   std::tie(o.program, o.src, o.dst, o.cull, o.depth_test, o.depth_write, o.samples, o.lines, o.tiles,
                            o.plain, o.no_depth);
        }
    };
    // A pipeline state: what D3D12 bakes into one object, D3D11 binds as a handful of cached state objects.
    struct Pipeline {
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11InputLayout* layout = nullptr;
        Com<ID3D11BlendState> blend;
        Com<ID3D11DepthStencilState> depth;
        Com<ID3D11RasterizerState> raster;
    };
    struct History {
        d3d11::TargetTexture target;
        std::uint32_t width = 0, height = 0;
        bool valid = false;
    };
    struct Output {
        ID3D11Texture2D* texture = nullptr;  // the back buffer, or null (a graph-owned capture image)
        ID3D11RenderTargetView* rtv = nullptr;
        DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
        std::uint32_t width = 0, height = 0;
        std::uint32_t present_width = 0, present_height = 0;
        double picture_aspect = 0.0;
    };
    // A block of a dynamic ring: the buffer it is in and its byte offset.
    struct Block {
        ID3D11Buffer* buffer = nullptr;
        std::uint32_t offset = 0;
        explicit operator bool() const noexcept { return buffer != nullptr; }
    };
    // A dynamic buffer written front to back (NO_OVERWRITE), renamed whole when full (DISCARD): what the D3D12 frame
    // ring is. `generation` counts the renames (a block of an older generation is gone).
    class Ring {
    public:
        bool create(ID3D11Device* device, std::uint32_t bytes, UINT bind, std::string* error);
        void destroy() { buffer_.Reset(); }
        // `span` (when larger than `bytes`): the bytes the block takes in the ring (its bound window).
        Block write(ID3D11DeviceContext* context, const void* data, std::uint32_t bytes, std::uint32_t alignment,
                    std::uint32_t span = 0);
        // Makes sure the next `bytes` of writes fit without renaming the buffer: when they would not, the next write
        // renames it first. A draw's blocks are all written after one reserve, so none of them is renamed away
        // before the draw reads it (a rename makes every block written before it unreadable by later draws).
        // The generation moves HERE, not at that write: a block cached from before (a light set, the zero palette)
        // is then rewritten by its owner's generation check before the draw. Moving it only at the next write let a
        // draw reuse a cached light block, rename the buffer with its own draw block, and read the light set (its
        // loop counts) from the renamed buffer's undefined memory: the GPU hang (TDR) of W5-rerun.
        void reserve(std::uint32_t bytes) noexcept {
            if (!fresh_ && offset_ + bytes > capacity_) {
                fresh_ = true;
                ++generation_;
                advanced_ = true;
            }
        }
        std::uint64_t generation() const noexcept { return generation_; }
        std::uint32_t used() const noexcept { return offset_; }
        std::uint64_t overflows() const noexcept { return overflows_; }

    private:
        Com<ID3D11Buffer> buffer_;
        std::uint32_t capacity_ = 0, offset_ = 0;
        std::uint64_t generation_ = 0, overflows_ = 0;
        bool fresh_ = true;      // the next write renames the buffer
        bool advanced_ = false;  // reserve() already moved the generation for that rename
    };

    // ---- resources ----
    bool allocate_texture_slot(Scope scope, std::uint32_t* slot, std::string* error);
    bool allocate_mesh_slot(Scope scope, std::uint32_t* slot, std::string* error);
    bool make_texture(const assets::TextureImage& image, Texture* out, std::string* error);
    bool make_mesh(const assets::MeshData& mesh, MeshResources* out, bool* morphed, std::string* error);
    void install_texture(std::uint32_t slot, std::uint8_t generation, bool made, Texture texture,
                         const std::string& failure);
    void install_mesh(std::uint32_t slot, std::uint8_t generation, bool made, MeshResources resources, bool morphed,
                      const std::string& failure);
    TextureSlot* texture_slot(TextureHandle handle);
    MeshSlot* mesh_slot(MeshHandle handle);
    const TextureSlot* drawable_texture(TextureHandle handle);
    const MeshSlot* drawable_mesh(MeshHandle handle);
    void release_locked(TextureHandle texture);
    void release_locked(MeshHandle mesh);

    // ---- pipelines ----
    bool create_shaders(std::string* error);
    bool create_samplers(std::uint32_t anisotropy, std::string* error);
    const Pipeline* mesh_pipeline(Program program, const Recipe& recipe, std::uint32_t samples, bool lines,
                                  bool tiles, bool plain, bool no_depth);
    // Binds a mesh pipeline's states (only what changed since the last bind).
    void bind(const Pipeline* pipeline);
    void bind_screen(Screen screen, bool composite_blend);
    ID3D11SamplerState* sampler(std::uint32_t index) const {
        return index < samplers_.size() ? samplers_[index].Get() : nullptr;
    }
    // The 16 root constants of a screen / compute pass, as a 256-byte block bound at b0 of the stages that read it.
    bool set_root(const std::uint32_t root[16], bool compute);

    // ---- frames ----
    bool record(const FramePacket& packet, const Output& output, ID3D11Texture2D* capture, std::string* error,
                bool commit_history);
    void apply_quality();
    void publish_render_stats();
    bool take_credit();

    RendererOptions options_;
    Com<IDXGIFactory2> factory_;
    Com<ID3D11Device> device_;
    Com<ID3D11Device1> device1_;
    Com<ID3D11DeviceContext1> context_;
    Com<ID3D11InfoQueue> info_queue_;
    std::string adapter_name_;
    std::uint64_t dedicated_video_memory_ = 0;
    bool tearing_ = false;

    // Shaders and their input layouts (made once at create).
    Com<ID3D11VertexShader> vs_mesh_, vs_particle_, vs_immediate_, vs_fullscreen_, vs_glare_tiles_;
    Com<ID3D11PixelShader> ps_base_, ps_environment_, ps_dual_, ps_particle_, ps_immediate_;
    Com<ID3D11PixelShader> ps_base_tiles_, ps_environment_tiles_, ps_dual_tiles_, ps_particle_tiles_,
        ps_immediate_tiles_;
    Com<ID3D11PixelShader> ps_texture_, ps_resolve_, ps_scale_, ps_depth_bits_, ps_glare_capture_, ps_glare_blur_,
        ps_glare_box_, ps_glare_merge_, ps_glare_composite_, ps_resolve_glare_;
    Com<ID3D11ComputeShader> cs_glare_rows_, cs_glare_columns_, cs_glare_tiles_clear_, cs_skin_;
    Com<ID3D11InputLayout> layout_mesh_, layout_particle_, layout_immediate_;
    // Fixed-function states of the screen passes.
    Com<ID3D11BlendState> blend_opaque_, blend_composite_;
    Com<ID3D11DepthStencilState> depth_off_;
    Com<ID3D11RasterizerState> raster_screen_;
    std::vector<Com<ID3D11SamplerState>> samplers_;  // by sampler_table.h index
    std::uint32_t sampler_anisotropy_ = 16;

    std::map<PipelineKey, Pipeline> pipelines_;
    PipelineKey last_pipeline_key_{};
    const Pipeline* last_pipeline_ = nullptr;
    // What the context has bound now (redundant-state elimination across draws).
    const Pipeline* bound_pipeline_ = nullptr;

    Ring constants_;  // constant blocks: draws, lights, palettes, root constants
    Ring vertices_;   // particle records, immediate vertices and indices
    std::uint64_t light_generation_ = ~0ull;  // the constant ring's generation the light blocks were written in

    // The skin cache: one raw buffer (vertex stream + compute output), grown to a frame's need.
    Com<ID3D11Buffer> skin_buffer_;
    Com<ID3D11UnorderedAccessView> skin_uav_;
    std::uint32_t skin_capacity_ = 0;  // vertices
    bool reserve_skin(std::uint32_t vertices, std::string* error);

    // The swap chain.
    Com<IDXGISwapChain2> swap_chain_;
    HANDLE waitable_ = nullptr;
    Com<ID3D11Texture2D> back_buffer_;
    Com<ID3D11RenderTargetView> back_buffer_rtv_;
    std::uint32_t swap_width_ = 0, swap_height_ = 0;
    DXGI_FORMAT swap_format_ = DXGI_FORMAT_R8G8B8A8_UNORM;
    bool has_window_ = false;
    bool frame_acquired_ = false;
    std::uint32_t credit_debt_ = 0;
    bool acquire_back_buffer(std::string* error);

    // The performance HUD's timing (set_frame_costs; the rendering thread's). Off: none of it runs.
    bool costs_on_ = false;
    FrameCost cost_;
    double credit_wait_pending_ms_ = 0.0;
    std::unique_ptr<D3D11HudGpuTimer> hud_gpu_;
    void note_hud_gpu();  // cost_'s GPU fields from hud_gpu_

    SlotTable<TextureSlot> textures_;
    std::vector<std::uint32_t> free_textures_;
    SlotTable<MeshSlot> meshes_;
    std::vector<std::uint32_t> free_meshes_;
    std::vector<History> histories_;
    struct PendingRelease {
        bool texture = false;
        std::uint32_t handle = 0;
        std::uint64_t named_through = 0;
    };
    std::vector<PendingRelease> pending_releases_;
    bool packets_finished_ = false;
    std::uint64_t finished_through_ = 0;
    std::atomic<const FramePacket*> reading_{nullptr};

    std::unique_ptr<d3d11::FrameGraph> graph_;
    d3d11::TexturePool pool_;
    std::uint64_t frame_number_ = 0;

    Stats stats_;
    Stats render_stats_;
    ResourceWorker worker_;
    std::atomic<std::uint64_t> render_size_{0};
    std::atomic<double> present_aspect_{0.0};
    std::atomic<std::uint32_t> msaa_request_{0};
    std::atomic<std::uint32_t> anisotropy_request_{0};
    std::atomic<std::uint32_t> msaa_active_{4};
    std::atomic<std::uint32_t> anisotropy_active_{16};
    std::uint32_t msaa_ = 4;
    std::uint32_t msaa_supported_mask_ = 1u;
    mutable std::mutex msaa_note_mutex_;
    std::string msaa_note_;
    std::atomic<bool> capture_at_render_size_{false};
    bool created_ = false;
    mutable std::mutex table_mutex_;
    std::mutex render_mutex_;
};

}  // namespace shadow::render
