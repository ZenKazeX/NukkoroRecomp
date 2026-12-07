// The Direct3D 11 backend: device, resources, pipeline states, presentation (render_d3d11/d3d11_renderer.h). The
// frame's recording - the frame plan turned into passes - is d3d11_record.cpp.

#include "render_d3d11/d3d11_renderer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "render/frame_math.h"
#include "render/particle_fill.h"
#include "render/present_trace.h"
#include "render/profile.h"
#include "render/sampler_table.h"
#include "render/skin_cache.h"  // SkinVertex, MorphDelta (the layouts the shaders read)
#include "render_d3d11/d3d11_internal.h"

#include "render11_cs_glare_columns.h"
#include "render11_cs_glare_rows.h"
#include "render11_cs_glare_tiles_clear.h"
#include "render11_cs_skin.h"
#include "render11_ps_base.h"
#include "render11_ps_base_tiles.h"
#include "render11_ps_depth_bits.h"
#include "render11_ps_dual.h"
#include "render11_ps_dual_tiles.h"
#include "render11_ps_environment.h"
#include "render11_ps_environment_tiles.h"
#include "render11_ps_glare_blur.h"
#include "render11_ps_glare_box.h"
#include "render11_ps_glare_capture.h"
#include "render11_ps_glare_composite.h"
#include "render11_ps_glare_merge.h"
#include "render11_ps_immediate.h"
#include "render11_ps_immediate_tiles.h"
#include "render11_ps_particle.h"
#include "render11_ps_particle_tiles.h"
#include "render11_ps_resolve.h"
#include "render11_ps_resolve_glare.h"
#include "render11_ps_scale.h"
#include "render11_ps_texture.h"
#include "render11_vs_fullscreen.h"
#include "render11_vs_glare_tiles.h"
#include "render11_vs_immediate.h"
#include "render11_vs_mesh.h"
#include "render11_vs_particle.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

namespace shadow::render {

using namespace d3d11_detail;

namespace {

std::string narrow(const wchar_t* w) {
    std::string out;
    for (; *w != 0; ++w)
        out.push_back(*w < 128 ? static_cast<char>(*w) : '?');
    return out;
}

std::uint32_t align_up(std::uint32_t value, std::uint32_t alignment) {
    return (value + alignment - 1u) / alignment * alignment;
}

}  // namespace

// ---- the dynamic rings -------------------------------------------------------------------------------------------

bool D3D11Renderer::Ring::create(ID3D11Device* device, std::uint32_t bytes, UINT bind, std::string* error) {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = bytes;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = bind;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    const HRESULT hr = device->CreateBuffer(&desc, nullptr, &buffer_);
    if (FAILED(hr))
        return fail(error, "CreateBuffer (dynamic ring)", hr);
    capacity_ = bytes;
    offset_ = 0;
    fresh_ = true;
    return true;
}

D3D11Renderer::Block D3D11Renderer::Ring::write(ID3D11DeviceContext* context, const void* data, std::uint32_t bytes,
                                                std::uint32_t alignment, std::uint32_t span) {
    const std::uint32_t size = std::max<std::uint32_t>(std::max(bytes, span), 1u);  // span: the bound window
    if (size > capacity_)
        return {};
    std::uint32_t at = align_up(offset_, alignment);
    D3D11_MAP map = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (fresh_ || at + size > capacity_) {
        // Full: the buffer is renamed (the blocks already bound keep their copy), and writing starts over.
        map = D3D11_MAP_WRITE_DISCARD;
        if (!fresh_)
            ++overflows_;
        if (!advanced_)
            ++generation_;
        advanced_ = false;
        at = 0;
        fresh_ = false;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(buffer_.Get(), 0, map, 0, &mapped)))
        return {};
    if (data != nullptr)
        std::memcpy(static_cast<std::uint8_t*>(mapped.pData) + at, data, bytes);
    context->Unmap(buffer_.Get(), 0);
    offset_ = at + size;
    return Block{buffer_.Get(), at};
}

// ---- creation ------------------------------------------------------------------------------------------------------

D3D11Renderer::D3D11Renderer() : graph_(std::make_unique<d3d11::FrameGraph>()) {}

D3D11Renderer::~D3D11Renderer() {
    destroy();
}

bool D3D11Renderer::create(const RendererOptions& options, std::string* error) {
    destroy();
    options_ = options;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory_));
    if (FAILED(hr))
        return fail(error, "CreateDXGIFactory1", hr);
    Com<IDXGIAdapter1> adapter;
    const bool warp = options.device.adapter == DeviceOptions::Adapter::Warp;
    if (!warp) {
        Com<IDXGIFactory6> factory6;
        if (SUCCEEDED(factory_.As(&factory6))) {
            const DXGI_GPU_PREFERENCE preference = options.device.adapter == DeviceOptions::Adapter::LowPower
                                                       ? DXGI_GPU_PREFERENCE_MINIMUM_POWER
                                                       : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;
            for (UINT i = 0; factory6->EnumAdapterByGpuPreference(i, preference, IID_PPV_ARGS(&adapter)) !=
                             DXGI_ERROR_NOT_FOUND;
                 ++i) {
                DXGI_ADAPTER_DESC1 desc{};
                adapter->GetDesc1(&desc);
                if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0u)
                    break;
                adapter.Reset();
            }
        }
    }
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    UINT flags = 0;
    if (options.device.debug_layer)
        flags |= D3D11_CREATE_DEVICE_DEBUG;
    Com<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level{};
    const auto make = [&](UINT with_flags) {
        return D3D11CreateDevice(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN
                                                        : (warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE),
                                 nullptr, with_flags, levels, 2, D3D11_SDK_VERSION, &device_, &level, &context);
    };
    hr = make(flags);
    if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_DEBUG) != 0u)
        hr = make(flags & ~D3D11_CREATE_DEVICE_DEBUG);  // no SDK layers installed: run without them
    if (FAILED(hr))
        return fail(error, "D3D11CreateDevice (feature level 11_0)", hr);
    if (FAILED(device_.As(&device1_)) || FAILED(context.As(&context_)))
        return fail(error, "Direct3D 11.1 runtime not available (Windows 8 or later)", E_NOINTERFACE);
    D3D11_FEATURE_DATA_D3D11_OPTIONS d3d11_options{};
    if (FAILED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &d3d11_options, sizeof(d3d11_options))) ||
        !d3d11_options.ConstantBufferOffsetting)
        return fail(error, "the GPU driver lacks Direct3D 11.1 constant buffer offsets", E_FAIL);
    if (options.device.debug_layer)
        device_.As(&info_queue_);
    {
        Com<IDXGIDevice> dxgi_device;
        Com<IDXGIAdapter> used;
        if (SUCCEEDED(device_.As(&dxgi_device)) && SUCCEEDED(dxgi_device->GetAdapter(&used))) {
            DXGI_ADAPTER_DESC desc{};
            used->GetDesc(&desc);
            adapter_name_ = narrow(desc.Description);
            dedicated_video_memory_ = desc.DedicatedVideoMemory;
        }
        Com<IDXGIFactory5> factory5;
        BOOL tearing = FALSE;
        tearing_ = SUCCEEDED(factory_.As(&factory5)) &&
                   SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing,
                                                           sizeof(tearing))) &&
                   tearing != FALSE;
    }
    // MSAA: a count is offered only when the GPU takes it for the scene's colour format and its depth format both.
    msaa_supported_mask_ = 1u;
    for (std::uint32_t bit = 1; bit <= 5; ++bit) {
        const std::uint32_t count = 1u << bit;
        UINT colour_levels = 0, depth_levels = 0;
        if (SUCCEEDED(device_->CheckMultisampleQualityLevels(options.scene_format, count, &colour_levels)) &&
            SUCCEEDED(device_->CheckMultisampleQualityLevels(kSceneDepthFormat, count, &depth_levels)) &&
            colour_levels > 0 && depth_levels > 0)
            msaa_supported_mask_ |= 1u << bit;
    }
    {
        std::uint32_t samples = std::max<std::uint32_t>(options.msaa_samples, 1u);
        if (!msaa_supported(samples)) {
            std::uint32_t fallback = 1u;
            for (std::uint32_t c = 1u; c < samples; c <<= 1u)
                if (msaa_supported(c))
                    fallback = c;
            std::lock_guard<std::mutex> lock(msaa_note_mutex_);
            msaa_note_ = std::to_string(samples) + "x MSAA is not supported by this GPU for the scene's formats; " +
                         std::to_string(fallback) + "x in use";
            samples = fallback;
        }
        msaa_ = samples;
        msaa_active_.store(samples, std::memory_order_release);
    }
    if (!create_shaders(error) || !create_samplers(options.max_anisotropy, error) ||
        // The constant ring: one 512-byte window per draw (DrawConstants is 272 bytes since Far World; a heavy frame
        // writes about 0.35 MiB of 256-byte blocks on D3D12).
        !constants_.create(device_.Get(), 4u << 20, D3D11_BIND_CONSTANT_BUFFER, error) ||
        !vertices_.create(device_.Get(), 16u << 20, D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER, error) ||
        !reserve_skin(options.skinned_vertices_per_frame, error))
        return false;
    anisotropy_active_.store(sampler_anisotropy_, std::memory_order_release);
    pool_.create(device_.Get());
    worker_.start();
    created_ = true;
    return true;
}

void D3D11Renderer::destroy() {
    if (!created_ && !device_)
        return;
    worker_.stop();
    std::lock_guard<std::mutex> render_lock(render_mutex_);
    std::lock_guard<std::mutex> table_lock(table_mutex_);
    if (context_) {
        context_->ClearState();
        context_->Flush();
    }
    hud_gpu_.reset();
    costs_on_ = false;
    back_buffer_rtv_.Reset();
    back_buffer_.Reset();
    if (waitable_ != nullptr)
        CloseHandle(waitable_);
    waitable_ = nullptr;
    swap_chain_.Reset();
    has_window_ = false;
    textures_.clear();
    meshes_.clear();
    free_textures_.clear();
    free_meshes_.clear();
    histories_.clear();
    pending_releases_.clear();
    packets_finished_ = false;
    finished_through_ = 0;
    pipelines_.clear();
    last_pipeline_ = nullptr;
    bound_pipeline_ = nullptr;
    pool_.clear();
    constants_.destroy();
    vertices_.destroy();
    skin_uav_.Reset();
    skin_buffer_.Reset();
    skin_capacity_ = 0;
    samplers_.clear();
    vs_mesh_.Reset(), vs_particle_.Reset(), vs_immediate_.Reset(), vs_fullscreen_.Reset(), vs_glare_tiles_.Reset();
    ps_base_.Reset(), ps_environment_.Reset(), ps_dual_.Reset(), ps_particle_.Reset(), ps_immediate_.Reset();
    ps_base_tiles_.Reset(), ps_environment_tiles_.Reset(), ps_dual_tiles_.Reset(), ps_particle_tiles_.Reset(),
        ps_immediate_tiles_.Reset();
    ps_texture_.Reset(), ps_resolve_.Reset(), ps_scale_.Reset(), ps_depth_bits_.Reset(), ps_glare_capture_.Reset(),
        ps_glare_blur_.Reset(), ps_glare_box_.Reset(), ps_glare_merge_.Reset(), ps_glare_composite_.Reset(),
        ps_resolve_glare_.Reset();
    cs_glare_rows_.Reset(), cs_glare_columns_.Reset(), cs_glare_tiles_clear_.Reset(), cs_skin_.Reset();
    layout_mesh_.Reset(), layout_particle_.Reset(), layout_immediate_.Reset();
    blend_opaque_.Reset(), blend_composite_.Reset(), depth_off_.Reset(), raster_screen_.Reset();
    info_queue_.Reset();
    context_.Reset();
    device1_.Reset();
    device_.Reset();
    factory_.Reset();
    created_ = false;
}

bool D3D11Renderer::reserve_skin(std::uint32_t vertices, std::string* error) {
    if (vertices <= skin_capacity_)
        return true;
    // G12: at least doubling, so a growing scene reallocates a few times, not every frame.
    const std::uint32_t capacity = std::max(vertices, skin_capacity_ * 2u);
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = capacity * static_cast<std::uint32_t>(sizeof(SkinnedVertex));
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    Com<ID3D11Buffer> buffer;
    HRESULT hr = device_->CreateBuffer(&desc, nullptr, &buffer);
    if (FAILED(hr))
        return fail(error, "CreateBuffer (skin cache)", hr);
    D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_TYPELESS;
    u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    u.Buffer.NumElements = desc.ByteWidth / 4u;
    u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    Com<ID3D11UnorderedAccessView> uav;
    hr = device_->CreateUnorderedAccessView(buffer.Get(), &u, &uav);
    if (FAILED(hr))
        return fail(error, "CreateUnorderedAccessView (skin cache)", hr);
    skin_buffer_ = std::move(buffer);
    skin_uav_ = std::move(uav);
    skin_capacity_ = capacity;
    return true;
}

bool D3D11Renderer::create_shaders(std::string* error) {
    ID3D11Device* d = device_.Get();
#define SHADOW_VS(member, bytes)                                                                       \
    if (FAILED(hr = d->CreateVertexShader(bytes, sizeof(bytes), nullptr, &member)))                   \
        return fail(error, "CreateVertexShader " #bytes, hr);
#define SHADOW_PS(member, bytes)                                                                       \
    if (FAILED(hr = d->CreatePixelShader(bytes, sizeof(bytes), nullptr, &member)))                    \
        return fail(error, "CreatePixelShader " #bytes, hr);
#define SHADOW_CS(member, bytes)                                                                       \
    if (FAILED(hr = d->CreateComputeShader(bytes, sizeof(bytes), nullptr, &member)))                  \
        return fail(error, "CreateComputeShader " #bytes, hr);
    HRESULT hr = S_OK;
    SHADOW_VS(vs_mesh_, kRender11VSMesh)
    SHADOW_VS(vs_particle_, kRender11VSParticle)
    SHADOW_VS(vs_immediate_, kRender11VSImmediate)
    SHADOW_VS(vs_fullscreen_, kRender11VSFullscreen)
    SHADOW_VS(vs_glare_tiles_, kRender11VSGlareTiles)
    SHADOW_PS(ps_base_, kRender11PSBase)
    SHADOW_PS(ps_environment_, kRender11PSEnvironment)
    SHADOW_PS(ps_dual_, kRender11PSDual)
    SHADOW_PS(ps_particle_, kRender11PSParticle)
    SHADOW_PS(ps_immediate_, kRender11PSImmediate)
    SHADOW_PS(ps_base_tiles_, kRender11PSBaseTiles)
    SHADOW_PS(ps_environment_tiles_, kRender11PSEnvironmentTiles)
    SHADOW_PS(ps_dual_tiles_, kRender11PSDualTiles)
    SHADOW_PS(ps_particle_tiles_, kRender11PSParticleTiles)
    SHADOW_PS(ps_immediate_tiles_, kRender11PSImmediateTiles)
    SHADOW_PS(ps_texture_, kRender11PSTexture)
    SHADOW_PS(ps_resolve_, kRender11PSResolve)
    SHADOW_PS(ps_scale_, kRender11PSScale)
    SHADOW_PS(ps_depth_bits_, kRender11PSDepthBits)
    SHADOW_PS(ps_glare_capture_, kRender11PSGlareCapture)
    SHADOW_PS(ps_glare_blur_, kRender11PSGlareBlur)
    SHADOW_PS(ps_glare_box_, kRender11PSGlareBox)
    SHADOW_PS(ps_glare_merge_, kRender11PSGlareMerge)
    SHADOW_PS(ps_glare_composite_, kRender11PSGlareComposite)
    SHADOW_PS(ps_resolve_glare_, kRender11PSResolveGlare)
    SHADOW_CS(cs_glare_rows_, kRender11CSGlareRows)
    SHADOW_CS(cs_glare_columns_, kRender11CSGlareColumns)
    SHADOW_CS(cs_glare_tiles_clear_, kRender11CSGlareTilesClear)
    SHADOW_CS(cs_skin_, kRender11CSSkin)
#undef SHADOW_VS
#undef SHADOW_PS
#undef SHADOW_CS
    // The vertex layouts, as on D3D12: stream 0 position + normal (the mesh's own, or the skin cache's), stream 1
    // colour + two UV sets; one 44-byte particle per instance; 24-byte immediate vertices.
    static const D3D11_INPUT_ELEMENT_DESC mesh_inputs[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 4, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 1, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    static const D3D11_INPUT_ELEMENT_DESC particle_inputs[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"SIZE", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 20, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"ROTATION", 0, DXGI_FORMAT_R32_FLOAT, 0, 24, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 36, D3D11_INPUT_PER_INSTANCE_DATA, 1},
    };
    static const D3D11_INPUT_ELEMENT_DESC immediate_inputs[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(hr = d->CreateInputLayout(mesh_inputs, 5, kRender11VSMesh, sizeof(kRender11VSMesh), &layout_mesh_)) ||
        FAILED(hr = d->CreateInputLayout(particle_inputs, 6, kRender11VSParticle, sizeof(kRender11VSParticle),
                                         &layout_particle_)) ||
        FAILED(hr = d->CreateInputLayout(immediate_inputs, 3, kRender11VSImmediate, sizeof(kRender11VSImmediate),
                                         &layout_immediate_)))
        return fail(error, "CreateInputLayout", hr);
    // The screen passes' fixed function: no blend (or the glare composite's ONE / ONE with the scene's alpha kept), no
    // depth, scissored.
    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].BlendEnable = FALSE;
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
    blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(hr = d->CreateBlendState(&blend, &blend_opaque_)))
        return fail(error, "CreateBlendState", hr);
    blend.RenderTarget[0].BlendEnable = TRUE;
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlend = options_.debug_glare_only ? D3D11_BLEND_ZERO : D3D11_BLEND_ONE;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    if (FAILED(hr = d->CreateBlendState(&blend, &blend_composite_)))
        return fail(error, "CreateBlendState (composite)", hr);
    D3D11_DEPTH_STENCIL_DESC depth{};
    depth.DepthEnable = FALSE;
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(hr = d->CreateDepthStencilState(&depth, &depth_off_)))
        return fail(error, "CreateDepthStencilState", hr);
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.ScissorEnable = TRUE;  // D3D12 always scissors
    if (FAILED(hr = d->CreateRasterizerState(&raster, &raster_screen_)))
        return fail(error, "CreateRasterizerState", hr);
    return true;
}

bool D3D11Renderer::create_samplers(std::uint32_t anisotropy, std::string* error) {
    // The sampler table (render/sampler_table.h), the same 27 entries as the D3D12 sampler heap.
    const std::uint32_t level = std::clamp<std::uint32_t>(anisotropy, 1u, 16u);
    std::vector<Com<ID3D11SamplerState>> table(kSamplerCount);
    const D3D11_TEXTURE_ADDRESS_MODE modes[3] = {D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_CLAMP,
                                                 D3D11_TEXTURE_ADDRESS_MIRROR};
    const D3D11_FILTER filters[3] = {D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_FILTER_MIN_MAG_MIP_LINEAR,
                                     level > 1u ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR};
    for (std::uint32_t f = 0; f < 3; ++f)
        for (std::uint32_t u = 0; u < 3; ++u)
            for (std::uint32_t v = 0; v < 3; ++v) {
                D3D11_SAMPLER_DESC s{};
                s.Filter = filters[f];
                s.AddressU = modes[u];
                s.AddressV = modes[v];
                s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
                s.MaxAnisotropy = f == 2u ? level : 1u;
                s.ComparisonFunc = D3D11_COMPARISON_NEVER;
                s.MinLOD = 0.0f;
                s.MaxLOD = D3D11_FLOAT32_MAX;
                const std::uint32_t index =
                    sampler_index(static_cast<Filter>(f), static_cast<Address>(u), static_cast<Address>(v));
                const HRESULT hr = device_->CreateSamplerState(&s, &table[index]);
                if (FAILED(hr))
                    return fail(error, "CreateSamplerState", hr);
            }
    samplers_ = std::move(table);
    sampler_anisotropy_ = level;
    return true;
}

std::vector<std::string> D3D11Renderer::take_debug_errors() {
    std::vector<std::string> out;
    if (!info_queue_)
        return out;
    const UINT64 count = info_queue_->GetNumStoredMessages();
    for (UINT64 i = 0; i < count; ++i) {
        SIZE_T size = 0;
        if (FAILED(info_queue_->GetMessage(i, nullptr, &size)) || size == 0)
            continue;
        std::vector<std::uint8_t> storage(size);
        auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
        if (SUCCEEDED(info_queue_->GetMessage(i, message, &size)) &&
            (message->Severity == D3D11_MESSAGE_SEVERITY_ERROR || message->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION))
            out.emplace_back(message->pDescription, message->DescriptionByteLength > 0 ? message->DescriptionByteLength - 1 : 0);
    }
    info_queue_->ClearStoredMessages();
    return out;
}

// ---- resources -----------------------------------------------------------------------------------------------------
//
// The same bookkeeping as D3D12 (render/renderer_d3d12.cpp): handles allocated by the asking thread in ask order, the
// making a job of the resource worker, the slot's state published after its resource. A D3D11 resource is made with
// its data in one call on the worker thread; a release just drops the reference (the runtime keeps an object alive
// while the GPU still uses it).

bool D3D11Renderer::allocate_texture_slot(Scope scope, std::uint32_t* slot, std::string* error) {
    if (!free_textures_.empty()) {
        *slot = free_textures_.back();
        free_textures_.pop_back();
    } else if (!textures_.grow(slot)) {
        return fail(error, "texture handles exhausted", E_OUTOFMEMORY);
    }
    TextureSlot& s = textures_[*slot];
    s.scope = scope;
    s.live = true;
    s.failure.clear();
    s.state.store(kSlotPending, std::memory_order_release);
    ++stats_.textures;
    ++stats_.textures_requested;
    return true;
}

bool D3D11Renderer::allocate_mesh_slot(Scope scope, std::uint32_t* slot, std::string* error) {
    if (!free_meshes_.empty()) {
        *slot = free_meshes_.back();
        free_meshes_.pop_back();
    } else if (!meshes_.grow(slot)) {
        return fail(error, "mesh handles exhausted", E_OUTOFMEMORY);
    }
    MeshSlot& s = meshes_[*slot];
    s.scope = scope;
    s.live = true;
    s.failure.clear();
    s.state.store(kSlotPending, std::memory_order_release);
    ++stats_.meshes;
    ++stats_.meshes_requested;
    return true;
}

bool D3D11Renderer::make_texture(const assets::TextureImage& image, Texture* out, std::string* error) {
    GEKKO_PROFILE_ZONE("res/make-texture");
    if (image.width == 0 || image.height == 0 || image.mip_levels == 0)
        return fail(error, "empty texture", E_INVALIDARG);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = image.width;
    desc.Height = image.height;
    desc.MipLevels = image.mip_levels;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<D3D11_SUBRESOURCE_DATA> levels(image.mip_levels);
    for (std::uint32_t l = 0; l < image.mip_levels; ++l) {
        levels[l].pSysMem = image.rgba.data() + image.level_offsets[l];
        levels[l].SysMemPitch = image.level_width(l) * 4u;
    }
    Texture texture;
    HRESULT hr = device_->CreateTexture2D(&desc, levels.data(), &texture.texture);
    if (FAILED(hr))
        return fail(error, "CreateTexture2D (asset texture)", hr);
    hr = device_->CreateShaderResourceView(texture.texture.Get(), nullptr, &texture.srv);
    if (FAILED(hr))
        return fail(error, "CreateShaderResourceView (asset texture)", hr);
    texture.opaque = true;
    for (std::size_t i = 3; i < image.rgba.size(); i += 4)
        if (image.rgba[i] != 0xFF) {
            texture.opaque = false;
            break;
        }
    *out = std::move(texture);
    return true;
}

namespace {

// A structured buffer the deformation pass reads (immutable, made with its data).
bool make_structured(ID3D11Device* device, const void* data, std::uint32_t stride, std::uint32_t count,
                     Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>* out, std::string* error) {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = stride * count;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = stride;
    const D3D11_SUBRESOURCE_DATA initial{data, 0, 0};
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
    HRESULT hr = device->CreateBuffer(&desc, &initial, &buffer);
    if (FAILED(hr))
        return fail(error, "CreateBuffer (skin source)", hr);
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_UNKNOWN;
    view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    view.Buffer.NumElements = count;
    hr = device->CreateShaderResourceView(buffer.Get(), &view, out->ReleaseAndGetAddressOf());
    if (FAILED(hr))
        return fail(error, "CreateShaderResourceView (skin source)", hr);
    return true;
}

}  // namespace

bool D3D11Renderer::make_mesh(const assets::MeshData& mesh, MeshResources* out, bool* morphed_out,
                              std::string* error) {
    GEKKO_PROFILE_ZONE("res/make-mesh");
    if (mesh.vertex_count == 0 || mesh.indices.empty())
        return fail(error, "empty mesh", E_INVALIDARG);
    // The streams exactly as D3D12 makes them (render/renderer_d3d12.cpp make_mesh): the same vertices, bit for bit.
    std::vector<PositionVertex> positions(mesh.vertex_count);
    std::vector<AttributeVertex> attributes(mesh.vertex_count);
    for (std::uint32_t v = 0; v < mesh.vertex_count; ++v) {
        PositionVertex& p = positions[v];
        std::memcpy(p.position, &mesh.positions[std::size_t{v} * 3], sizeof(p.position));
        for (int k = 0; k < 3; ++k)
            p.normal[k] = mesh.normals.empty() ? 0.0f : mesh.normals[std::size_t{v} * 3 + k];
        AttributeVertex& a = attributes[v];
        a.colour = mesh.colours.empty()
                       ? 0xFF000000u
                       : (mesh.colours[std::size_t{v} * 4] | (mesh.colours[std::size_t{v} * 4 + 1] << 8) |
                          (mesh.colours[std::size_t{v} * 4 + 2] << 16) |
                          (static_cast<std::uint32_t>(mesh.colours[std::size_t{v} * 4 + 3]) << 24));
        for (int k = 0; k < 2; ++k) {
            a.uv0[k] = mesh.uv0.empty() ? 0.0f : mesh.uv0[std::size_t{v} * 2 + k];
            a.uv1[k] = mesh.uv1.empty() ? 0.0f : mesh.uv1[std::size_t{v} * 2 + k];
        }
    }
    MeshResources created;
    created.opaque_colours = true;
    for (const AttributeVertex& a : attributes)
        if ((a.colour >> 24) != 0xFFu) {
            created.opaque_colours = false;
            break;
        }
    const auto pbytes = static_cast<std::uint32_t>(positions.size() * sizeof(PositionVertex));
    const auto abytes = static_cast<std::uint32_t>(attributes.size() * sizeof(AttributeVertex));
    const auto ibytes = static_cast<std::uint32_t>(mesh.indices.size() * sizeof(std::uint32_t));
    created.attributes_offset = align_up(pbytes, 256);
    created.indices_offset = align_up(created.attributes_offset + abytes, 256);
    std::vector<std::uint8_t> bytes(std::size_t{created.indices_offset} + ibytes, 0);
    std::memcpy(bytes.data(), positions.data(), pbytes);
    std::memcpy(bytes.data() + created.attributes_offset, attributes.data(), abytes);
    std::memcpy(bytes.data() + created.indices_offset, mesh.indices.data(), ibytes);
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = static_cast<UINT>(bytes.size());
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER;
    const D3D11_SUBRESOURCE_DATA initial{bytes.data(), 0, 0};
    HRESULT hr = device_->CreateBuffer(&desc, &initial, &created.streams);
    if (FAILED(hr))
        return fail(error, "CreateBuffer (mesh streams)", hr);
    const bool skinned = mesh.skin_indices.size() >= std::size_t{mesh.vertex_count} * 4 &&
                         mesh.skin_weights.size() >= std::size_t{mesh.vertex_count} * 4;
    const std::size_t vc = mesh.vertex_count;
    bool morphed = !mesh.delta_targets.empty() && mesh.delta_targets.size() <= kMaxMorphTargets;
    for (const assets::MeshData::DeltaTarget& t : mesh.delta_targets) {
        if ((!t.positions.empty() && t.positions.size() != vc * 3) || (!t.normals.empty() && t.normals.size() != vc * 3))
            morphed = false;
    }
    if (skinned || morphed) {
        std::vector<SkinVertex> skin(mesh.vertex_count);
        for (std::uint32_t v = 0; v < mesh.vertex_count; ++v) {
            SkinVertex& s = skin[v];
            std::memcpy(s.position, positions[v].position, sizeof(s.position));
            std::memcpy(s.normal, positions[v].normal, sizeof(s.normal));
            std::memset(s.weights, 0, sizeof(s.weights));
            s.indices = 0;
            if (!skinned)
                continue;
            std::memcpy(s.weights, &mesh.skin_weights[std::size_t{v} * 4], sizeof(s.weights));
            for (int k = 0; k < 4; ++k)
                s.indices |= static_cast<std::uint32_t>(mesh.skin_indices[std::size_t{v} * 4 + k]) << (8 * k);
        }
        if (!make_structured(device_.Get(), skin.data(), sizeof(SkinVertex), mesh.vertex_count, &created.skin, error))
            return false;
        created.skin_vertices = mesh.vertex_count;
    }
    if (morphed) {
        std::vector<MorphDelta> deltas(mesh.delta_targets.size() * vc);
        for (std::size_t t = 0; t < mesh.delta_targets.size(); ++t) {
            const assets::MeshData::DeltaTarget& target = mesh.delta_targets[t];
            for (std::size_t v = 0; v < vc; ++v) {
                MorphDelta& d = deltas[t * vc + v];
                for (int k = 0; k < 3; ++k) {
                    d.position[k] = target.positions.empty() ? 0.0f : target.positions[v * 3 + k];
                    d.normal[k] = target.normals.empty() ? 0.0f : target.normals[v * 3 + k];
                }
            }
        }
        if (!make_structured(device_.Get(), deltas.data(), sizeof(MorphDelta), static_cast<std::uint32_t>(deltas.size()),
                             &created.morph, error))
            return false;
        created.morph_targets = static_cast<std::uint32_t>(mesh.delta_targets.size());
    }
    created.skinned = skinned;
    created.vertex_count = mesh.vertex_count;
    created.submeshes = mesh.submeshes;
    *out = std::move(created);
    *morphed_out = morphed;
    return true;
}

void D3D11Renderer::install_texture(std::uint32_t slot, std::uint8_t generation, bool made, Texture texture,
                                    const std::string& failure) {
    std::lock_guard<std::mutex> lock(table_mutex_);
    TextureSlot& s = textures_[slot];
    if (!s.live || s.generation != generation)
        return;  // released while it was being made: what was made goes with `texture`
    if (made) {
        s.texture = std::move(texture);
        s.state.store(kSlotReady, std::memory_order_release);
    } else {
        s.failure = failure;
        ++stats_.resources_failed;
        s.state.store(kSlotFailed, std::memory_order_release);
    }
}

void D3D11Renderer::install_mesh(std::uint32_t slot, std::uint8_t generation, bool made, MeshResources resources,
                                 bool morphed, const std::string& failure) {
    std::lock_guard<std::mutex> lock(table_mutex_);
    MeshSlot& s = meshes_[slot];
    if (!s.live || s.generation != generation)
        return;
    if (made) {
        static_cast<MeshResources&>(s) = std::move(resources);
        if (s.skinned)
            ++stats_.skinned_meshes;
        if (morphed)
            ++stats_.morphed_meshes;
        s.state.store(kSlotReady, std::memory_order_release);
    } else {
        s.failure = failure;
        ++stats_.resources_failed;
        s.state.store(kSlotFailed, std::memory_order_release);
    }
}

TextureHandle D3D11Renderer::request_texture(Scope scope, TextureSource source, std::string* error) {
    std::lock_guard<std::mutex> lock(table_mutex_);
    std::uint32_t slot = 0;
    if (!allocate_texture_slot(scope, &slot, error))
        return {};
    TextureSlot& s = textures_[slot];
    const std::uint8_t generation = s.generation;
    s.ticket = worker_.submit([this, slot, generation, source = std::move(source)]() mutable {
        source.record.texels = assets::ByteView{source.texels.data(), source.texels.size()};
        assets::TextureImage image;
        Texture texture;
        std::string failure;
        const bool made = assets::import_texture(source.record, source.options, &image, &failure) &&
                          make_texture(image, &texture, &failure);
        install_texture(slot, generation, made, std::move(texture), failure);
    });
    return TextureHandle{handle_value(slot, generation)};
}

MeshHandle D3D11Renderer::request_mesh(Scope scope, assets::MeshData mesh, std::string* error) {
    if (mesh.vertex_count == 0 || mesh.indices.empty()) {
        fail(error, "empty mesh", E_INVALIDARG);
        return {};
    }
    std::lock_guard<std::mutex> lock(table_mutex_);
    std::uint32_t slot = 0;
    if (!allocate_mesh_slot(scope, &slot, error))
        return {};
    MeshSlot& s = meshes_[slot];
    const std::uint8_t generation = s.generation;
    s.ticket = worker_.submit([this, slot, generation, mesh = std::move(mesh)]() {
        MeshResources resources;
        bool morphed = false;
        std::string failure;
        const bool made = make_mesh(mesh, &resources, &morphed, &failure);
        install_mesh(slot, generation, made, std::move(resources), morphed, failure);
    });
    return MeshHandle{handle_value(slot, generation)};
}

TextureHandle D3D11Renderer::create_texture(Scope scope, const assets::TextureImage& image, std::string* error) {
    std::uint32_t slot = 0;
    std::uint8_t generation = 0;
    std::uint64_t ticket = 0;
    {
        std::lock_guard<std::mutex> lock(table_mutex_);
        if (!allocate_texture_slot(scope, &slot, error))
            return {};
        TextureSlot& s = textures_[slot];
        generation = s.generation;
        ticket = s.ticket = worker_.submit([this, slot, generation, image]() {
            Texture texture;
            std::string failure;
            const bool made = make_texture(image, &texture, &failure);
            install_texture(slot, generation, made, std::move(texture), failure);
        });
    }
    worker_.wait(ticket);
    const TextureHandle handle{handle_value(slot, generation)};
    std::lock_guard<std::mutex> lock(table_mutex_);
    TextureSlot* s = texture_slot(handle);
    if (s != nullptr && s->state.load(std::memory_order_acquire) == kSlotReady)
        return handle;
    if (s != nullptr) {
        fail(error, s->failure, E_FAIL);
        release_locked(handle);
    }
    return {};
}

MeshHandle D3D11Renderer::create_mesh(Scope scope, const assets::MeshData& mesh, std::string* error) {
    if (mesh.vertex_count == 0 || mesh.indices.empty()) {
        fail(error, "empty mesh", E_INVALIDARG);
        return {};
    }
    std::uint32_t slot = 0;
    std::uint8_t generation = 0;
    std::uint64_t ticket = 0;
    {
        std::lock_guard<std::mutex> lock(table_mutex_);
        if (!allocate_mesh_slot(scope, &slot, error))
            return {};
        MeshSlot& s = meshes_[slot];
        generation = s.generation;
        ticket = s.ticket = worker_.submit([this, slot, generation, &mesh]() {
            MeshResources resources;
            bool morphed = false;
            std::string failure;
            const bool made = make_mesh(mesh, &resources, &morphed, &failure);
            install_mesh(slot, generation, made, std::move(resources), morphed, failure);
        });
    }
    worker_.wait(ticket);
    const MeshHandle handle{handle_value(slot, generation)};
    std::lock_guard<std::mutex> lock(table_mutex_);
    MeshSlot* s = mesh_slot(handle);
    if (s != nullptr && s->state.load(std::memory_order_acquire) == kSlotReady)
        return handle;
    if (s != nullptr) {
        fail(error, s->failure, E_FAIL);
        release_locked(handle);
    }
    return {};
}

D3D11Renderer::TextureSlot* D3D11Renderer::texture_slot(TextureHandle handle) {
    if (!handle)
        return nullptr;
    const std::uint32_t slot = (handle.value & 0xFFFFFFu) - 1;
    if (slot >= textures_.size())
        return nullptr;
    TextureSlot& s = textures_[slot];
    return s.live && s.generation == (handle.value >> 24) ? &s : nullptr;
}

D3D11Renderer::MeshSlot* D3D11Renderer::mesh_slot(MeshHandle handle) {
    if (!handle)
        return nullptr;
    const std::uint32_t slot = (handle.value & 0xFFFFFFu) - 1;
    if (slot >= meshes_.size())
        return nullptr;
    MeshSlot& s = meshes_[slot];
    return s.live && s.generation == (handle.value >> 24) ? &s : nullptr;
}

const D3D11Renderer::TextureSlot* D3D11Renderer::drawable_texture(TextureHandle handle) {
    const TextureSlot* s = texture_slot(handle);
    if (s == nullptr)
        return nullptr;
    std::uint8_t state = s->state.load(std::memory_order_acquire);
    if (state == kSlotPending) {
        ++render_stats_.resolve_waits;
        worker_.wait(s->ticket);
        state = s->state.load(std::memory_order_acquire);
    }
    return state == kSlotReady ? s : nullptr;
}

const D3D11Renderer::MeshSlot* D3D11Renderer::drawable_mesh(MeshHandle handle) {
    const MeshSlot* s = mesh_slot(handle);
    if (s == nullptr)
        return nullptr;
    std::uint8_t state = s->state.load(std::memory_order_acquire);
    if (state == kSlotPending) {
        ++render_stats_.resolve_waits;
        worker_.wait(s->ticket);
        state = s->state.load(std::memory_order_acquire);
    }
    return state == kSlotReady ? s : nullptr;
}

void D3D11Renderer::release(TextureHandle handle, std::uint64_t named_through) {
    std::lock_guard<std::mutex> lock(table_mutex_);
    if (named_through != kNoPacket && !(packets_finished_ && named_through <= finished_through_) &&
        texture_slot(handle) != nullptr) {
        pending_releases_.push_back(PendingRelease{true, handle.value, named_through});
        ++stats_.deferred_releases;
        stats_.pending_releases = pending_releases_.size();
        return;
    }
    release_locked(handle);
}

void D3D11Renderer::release(MeshHandle handle, std::uint64_t named_through) {
    std::lock_guard<std::mutex> lock(table_mutex_);
    if (named_through != kNoPacket && !(packets_finished_ && named_through <= finished_through_) &&
        mesh_slot(handle) != nullptr) {
        pending_releases_.push_back(PendingRelease{false, handle.value, named_through});
        ++stats_.deferred_releases;
        stats_.pending_releases = pending_releases_.size();
        return;
    }
    release_locked(handle);
}

void D3D11Renderer::finish_packets(std::uint64_t tick) {
    std::lock_guard<std::mutex> lock(table_mutex_);
    if (!packets_finished_ || tick > finished_through_)
        finished_through_ = tick;
    packets_finished_ = true;
    std::size_t kept = 0;
    for (const PendingRelease& p : pending_releases_) {
        if (p.named_through > finished_through_) {
            pending_releases_[kept++] = p;
            continue;
        }
        if (p.texture)
            release_locked(TextureHandle{p.handle});
        else
            release_locked(MeshHandle{p.handle});
    }
    pending_releases_.resize(kept);
    stats_.pending_releases = kept;
}

void D3D11Renderer::release_locked(TextureHandle handle) {
    TextureSlot* s = texture_slot(handle);
    if (s == nullptr)
        return;
    if (s->state.load(std::memory_order_acquire) == kSlotReady)
        s->texture = Texture{};
    s->state.store(kSlotEmpty, std::memory_order_release);
    s->live = false;
    s->generation = static_cast<std::uint8_t>(s->generation == 255 ? 1 : s->generation + 1);
    free_textures_.push_back((handle.value & 0xFFFFFFu) - 1);
    --stats_.textures;
}

void D3D11Renderer::release_locked(MeshHandle handle) {
    MeshSlot* s = mesh_slot(handle);
    if (s == nullptr)
        return;
    if (s->state.load(std::memory_order_acquire) == kSlotReady) {
        if (s->skinned)
            --stats_.skinned_meshes;
        if (s->morph_targets != 0u)
            --stats_.morphed_meshes;
        static_cast<MeshResources&>(*s) = MeshResources{};
    }
    s->state.store(kSlotEmpty, std::memory_order_release);
    s->skinned = false;
    s->submeshes.clear();
    s->live = false;
    s->generation = static_cast<std::uint8_t>(s->generation == 255 ? 1 : s->generation + 1);
    free_meshes_.push_back((handle.value & 0xFFFFFFu) - 1);
    --stats_.meshes;
}

void D3D11Renderer::release_scope(Scope scope) {
    std::lock_guard<std::mutex> lock(table_mutex_);
    for (std::uint32_t i = 0; i < textures_.size(); ++i) {
        if (textures_[i].live && textures_[i].scope == scope)
            release_locked(TextureHandle{handle_value(i, textures_[i].generation)});
    }
    for (std::uint32_t i = 0; i < meshes_.size(); ++i) {
        if (meshes_[i].live && meshes_[i].scope == scope)
            release_locked(MeshHandle{handle_value(i, meshes_[i].generation)});
    }
}

// ---- pipelines -----------------------------------------------------------------------------------------------------

const D3D11Renderer::Pipeline* D3D11Renderer::mesh_pipeline(Program program, const Recipe& recipe,
                                                            std::uint32_t samples, bool lines, bool tiles, bool plain,
                                                            bool no_depth) {
    const PipelineKey key{static_cast<std::uint8_t>(program), static_cast<std::uint8_t>(recipe.src),
                          static_cast<std::uint8_t>(recipe.dst), static_cast<std::uint8_t>(recipe.cull),
                          recipe.depth_test, recipe.depth_write, samples, lines, tiles, plain, no_depth};
    if (last_pipeline_ != nullptr && !(key < last_pipeline_key_) && !(last_pipeline_key_ < key))
        return last_pipeline_;
    if (const auto found = pipelines_.find(key); found != pipelines_.end()) {
        last_pipeline_key_ = key;
        last_pipeline_ = &found->second;
        return last_pipeline_;
    }
    Pipeline p;
    p.vs = vs_mesh_.Get();
    p.layout = layout_mesh_.Get();
    switch (program) {
    case Program::Base: p.ps = tiles ? ps_base_tiles_.Get() : ps_base_.Get(); break;
    case Program::Environment: p.ps = tiles ? ps_environment_tiles_.Get() : ps_environment_.Get(); break;
    case Program::Dual: p.ps = tiles ? ps_dual_tiles_.Get() : ps_dual_.Get(); break;
    case Program::Particles:
        p.vs = vs_particle_.Get();
        p.ps = tiles ? ps_particle_tiles_.Get() : ps_particle_.Get();
        p.layout = layout_particle_.Get();
        break;
    case Program::Immediate:
        p.vs = vs_immediate_.Get();
        p.ps = tiles ? ps_immediate_tiles_.Get() : ps_immediate_.Get();
        p.layout = layout_immediate_.Get();
        break;
    }
    // The fixed function exactly as D3D12 sets it (render/renderer_d3d12.cpp mesh_pipeline).
    D3D11_DEPTH_STENCIL_DESC depth{};
    depth.DepthEnable = no_depth ? FALSE : TRUE;
    static const bool strict_depth = [] {
        const char* v = std::getenv("GEKKO_DEPTH_TEST");
        return v != nullptr && std::strcmp(v, "less") == 0;
    }();
    depth.DepthFunc = !recipe.depth_test                       ? D3D11_COMPARISON_ALWAYS
                      : strict_depth && program == Program::Base ? D3D11_COMPARISON_GREATER
                                                                 : D3D11_COMPARISON_GREATER_EQUAL;
    depth.DepthWriteMask = recipe.depth_write && !no_depth ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    D3D11_BLEND_DESC blend{};
    D3D11_RENDER_TARGET_BLEND_DESC& b = blend.RenderTarget[0];
    b.BlendEnable = identity_blend_off() && recipe.src == Blend::One && recipe.dst == Blend::Zero ? FALSE : TRUE;
    b.SrcBlend = to_d3d11(recipe.src);
    b.DestBlend = to_d3d11(recipe.dst);
    b.BlendOp = D3D11_BLEND_OP_ADD;
    b.SrcBlendAlpha = D3D11_BLEND_ZERO;  // the scene's alpha stays 1
    b.DestBlendAlpha = D3D11_BLEND_ONE;
    b.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    b.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (plain) {
        b.BlendEnable = FALSE;
        b.RenderTargetWriteMask =
            D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    }
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = recipe.cull == Cull::Back    ? D3D11_CULL_BACK
                      : recipe.cull == Cull::Front ? D3D11_CULL_FRONT
                                                   : D3D11_CULL_NONE;
    raster.FrontCounterClockwise = TRUE;  // the faces the game keeps are counter-clockwise on screen
    raster.DepthClipEnable = TRUE;
    raster.ScissorEnable = TRUE;
    raster.MultisampleEnable = samples > 1u ? TRUE : FALSE;
    if (FAILED(device_->CreateDepthStencilState(&depth, &p.depth)) || FAILED(device_->CreateBlendState(&blend, &p.blend)) ||
        FAILED(device_->CreateRasterizerState(&raster, &p.raster)))
        return nullptr;
    const auto inserted = pipelines_.emplace(key, std::move(p));
    render_stats_.pipelines = pipelines_.size();
    last_pipeline_key_ = key;
    last_pipeline_ = &inserted.first->second;
    return last_pipeline_;
}

void D3D11Renderer::bind(const Pipeline* p) {
    if (p == bound_pipeline_)
        return;
    const Pipeline* was = bound_pipeline_;
    ID3D11DeviceContext1* c = context_.Get();
    if (was == nullptr || was->vs != p->vs)
        c->VSSetShader(p->vs, nullptr, 0);
    if (was == nullptr || was->ps != p->ps)
        c->PSSetShader(p->ps, nullptr, 0);
    if (was == nullptr || was->layout != p->layout)
        c->IASetInputLayout(p->layout);
    if (was == nullptr || was->blend.Get() != p->blend.Get())
        c->OMSetBlendState(p->blend.Get(), nullptr, 0xFFFFFFFFu);
    if (was == nullptr || was->depth.Get() != p->depth.Get())
        c->OMSetDepthStencilState(p->depth.Get(), 0);
    if (was == nullptr || was->raster.Get() != p->raster.Get())
        c->RSSetState(p->raster.Get());
    bound_pipeline_ = p;
}

void D3D11Renderer::bind_screen(Screen screen, bool composite_blend) {
    ID3D11DeviceContext1* c = context_.Get();
    bound_pipeline_ = nullptr;  // the next mesh draw binds its whole state
    ID3D11PixelShader* ps = nullptr;
    ID3D11VertexShader* vs = vs_fullscreen_.Get();
    switch (screen) {
    case Screen::GlareCapture: ps = ps_glare_capture_.Get(); break;
    case Screen::GlareBlur: ps = ps_glare_blur_.Get(); break;
    case Screen::GlareBox: ps = ps_glare_box_.Get(); break;
    case Screen::GlareMerge: ps = ps_glare_merge_.Get(); break;
    case Screen::GlareComposite: ps = ps_glare_composite_.Get(); break;
    case Screen::Resolve: ps = ps_resolve_.Get(); break;
    case Screen::DepthBits: ps = ps_depth_bits_.Get(); break;
    case Screen::Under: ps = ps_texture_.Get(); break;
    case Screen::Scale: ps = ps_scale_.Get(); break;
    case Screen::ResolveGlare: ps = ps_resolve_glare_.Get(); break;
    case Screen::ResolveTiles:
        vs = vs_glare_tiles_.Get();
        ps = ps_resolve_.Get();
        break;
    }
    c->VSSetShader(vs, nullptr, 0);
    c->PSSetShader(ps, nullptr, 0);
    c->IASetInputLayout(nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->OMSetBlendState(composite_blend ? blend_composite_.Get() : blend_opaque_.Get(), nullptr, 0xFFFFFFFFu);
    c->OMSetDepthStencilState(depth_off_.Get(), 0);
    c->RSSetState(raster_screen_.Get());
}

bool D3D11Renderer::set_root(const std::uint32_t root[16], bool compute) {
    const Block block = constants_.write(context_.Get(), root, 16u * sizeof(std::uint32_t), 256);
    if (!block)
        return false;
    const UINT first = block.offset / 16u, count = 16u;
    ID3D11Buffer* buffer = block.buffer;
    if (compute) {
        context_->CSSetConstantBuffers1(0, 1, &buffer, &first, &count);
    } else {
        context_->VSSetConstantBuffers1(0, 1, &buffer, &first, &count);
        context_->PSSetConstantBuffers1(0, 1, &buffer, &first, &count);
    }
    return true;
}

// ---- quality, statistics -------------------------------------------------------------------------------------------

bool D3D11Renderer::msaa_supported(std::uint32_t samples) const noexcept {
    if (samples == 0u || (samples & (samples - 1u)) != 0u || samples > 32u)
        return false;
    std::uint32_t bit = 0;
    while ((1u << bit) < samples)
        ++bit;
    return (msaa_supported_mask_ & (1u << bit)) != 0u;
}

std::string D3D11Renderer::msaa_note() const {
    std::lock_guard<std::mutex> lock(msaa_note_mutex_);
    return msaa_note_;
}

void D3D11Renderer::apply_quality() {
    if (const std::uint32_t asked = msaa_request_.exchange(0u, std::memory_order_acq_rel); asked != 0u && asked != msaa_) {
        std::lock_guard<std::mutex> lock(msaa_note_mutex_);
        if (msaa_supported(asked)) {
            msaa_ = asked;
            msaa_active_.store(asked, std::memory_order_release);
            msaa_note_.clear();
            std::fprintf(stderr, "[render] MSAA %ux\n", asked);
        } else {
            msaa_note_ = std::to_string(asked) + "x MSAA is not supported by this GPU for the scene's formats; " +
                         std::to_string(msaa_) + "x stays in use";
            std::fprintf(stderr, "[render] %s\n", msaa_note_.c_str());
        }
    }
    // Anisotropic filtering: a new sampler table (D3D11 keeps the old states alive for frames still in flight).
    if (const std::uint32_t asked = anisotropy_request_.exchange(0u, std::memory_order_acq_rel);
        asked != 0u && std::clamp<std::uint32_t>(asked, 1u, 16u) != sampler_anisotropy_) {
        std::string error;
        if (create_samplers(asked, &error))
            anisotropy_active_.store(sampler_anisotropy_, std::memory_order_release);
        std::fprintf(stderr, "[render] anisotropic filtering %s\n",
                     asked <= 1u ? "off (the original linear filter)" : (std::to_string(asked) + "x").c_str());
    }
}

void D3D11Renderer::publish_render_stats() {
    const Stats& r = render_stats_;
    std::lock_guard<std::mutex> lock(table_mutex_);
    stats_.frames = r.frames;
    stats_.draws = r.draws;
    stats_.skipped_draws = r.skipped_draws;
    stats_.skipped_by_reason = r.skipped_by_reason;
    stats_.pool_textures = pool_.size();
    stats_.pool_created = pool_.created();
    stats_.pool_released = pool_.released();
    stats_.skin_jobs = r.skin_jobs;
    stats_.skinned_vertices = r.skinned_vertices;
    stats_.morph_jobs = r.morph_jobs;
    stats_.skipped_draws_total = r.skipped_draws_total;
    stats_.particle_batches = r.particle_batches;
    stats_.particles = r.particles;
    stats_.glares = r.glares;
    stats_.immediates = r.immediates;
    stats_.snapshots = r.snapshots;
    stats_.history_saves = r.history_saves;
    stats_.glare_composites_folded = r.glare_composites_folded;
    stats_.folded_glare_spans = r.folded_glare_spans;
    stats_.image_misses = r.image_misses;
    stats_.views_over_views = r.views_over_views;
    stats_.views_folded = r.views_folded;
    stats_.skin_overflows = r.skin_overflows;
    stats_.pipelines = r.pipelines;
    stats_.resolve_waits = r.resolve_waits;
}

void D3D11Renderer::invalidate_histories() {
    std::lock_guard<std::mutex> lock(render_mutex_);
    for (History& history : histories_)
        history.valid = false;
}

// ---- presentation --------------------------------------------------------------------------------------------------

bool D3D11Renderer::acquire_back_buffer(std::string* error) {
    // Flip model on D3D11: buffer 0 is always the one to draw into; the runtime rotates the buffers itself.
    HRESULT hr = swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back_buffer_));
    if (FAILED(hr))
        return fail(error, "GetBuffer", hr);
    D3D11_RENDER_TARGET_VIEW_DESC view{};
    view.Format = swap_format_;
    view.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    hr = device_->CreateRenderTargetView(back_buffer_.Get(), &view, &back_buffer_rtv_);
    if (FAILED(hr))
        return fail(error, "CreateRenderTargetView (back buffer)", hr);
    return true;
}

bool D3D11Renderer::attach_window(HWND window, std::uint32_t width, std::uint32_t height, std::string* error) {
    std::lock_guard<std::mutex> lock(render_mutex_);
    back_buffer_rtv_.Reset();
    back_buffer_.Reset();
    if (waitable_ != nullptr)
        CloseHandle(waitable_);
    waitable_ = nullptr;
    swap_chain_.Reset();
    swap_width_ = std::max<std::uint32_t>(width, 1);
    swap_height_ = std::max<std::uint32_t>(height, 1);
    // As on D3D12 (render/swap_chain.cpp): flip model, three buffers, one frame of latency through the waitable, tearing
    // when the system has it.
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = swap_width_;
    desc.Height = swap_height_;
    desc.Format = swap_format_;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 3;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);
    Com<IDXGISwapChain1> swap_chain;
    HRESULT hr = factory_->CreateSwapChainForHwnd(device_.Get(), window, &desc, nullptr, nullptr, &swap_chain);
    if (FAILED(hr))
        return fail(error, "CreateSwapChainForHwnd", hr);
    factory_->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    hr = swap_chain.As(&swap_chain_);
    if (FAILED(hr))
        return fail(error, "IDXGISwapChain2", hr);
    swap_chain_->SetMaximumFrameLatency(1);
    waitable_ = swap_chain_->GetFrameLatencyWaitableObject();
    if (!acquire_back_buffer(error))
        return false;
    has_window_ = true;
    frame_acquired_ = false;
    credit_debt_ = 0;
    return true;
}

bool D3D11Renderer::resize_window(std::uint32_t width, std::uint32_t height, std::string* error) {
    std::lock_guard<std::mutex> lock(render_mutex_);
    if (!has_window_)
        return fail(error, "no window attached", E_FAIL);
    width = std::max<std::uint32_t>(width, 1);
    height = std::max<std::uint32_t>(height, 1);
    if (width == swap_width_ && height == swap_height_)
        return true;
    pool_.clear();
    // Every reference to the back buffer goes before ResizeBuffers (the context may still hold it bound).
    context_->ClearState();
    bound_pipeline_ = nullptr;
    back_buffer_rtv_.Reset();
    back_buffer_.Reset();
    context_->Flush();
    frame_acquired_ = false;
    const HRESULT hr = swap_chain_->ResizeBuffers(
        0, width, height, DXGI_FORMAT_UNKNOWN,
        DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u));
    if (FAILED(hr)) {
        swap_width_ = swap_height_ = 0;
        return fail(error, "ResizeBuffers", hr);
    }
    swap_width_ = width;
    swap_height_ = height;
    return acquire_back_buffer(error);
}

bool D3D11Renderer::take_credit() {
    // As on D3D12: every present is matched by one credit; a wait that took none leaves one owed, taken back without
    // waiting once it is there.
    if (waitable_ == nullptr)
        return true;
    const auto credit_begin = costs_on_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    struct CreditTime {  // the performance HUD's credit wait (set_frame_costs), on every return below
        D3D11Renderer& r;
        std::chrono::steady_clock::time_point begin;
        ~CreditTime() {
            if (r.costs_on_)
                r.credit_wait_pending_ms_ +=
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        }
    } credit_time{*this, credit_begin};
    present_trace::record(present_trace::Ev::WaitBegin);
    const ULONGLONG deadline = GetTickCount64() + 1000;
    DWORD result = WaitForSingleObjectEx(waitable_, 1000, TRUE);
    while (result == WAIT_IO_COMPLETION) {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            result = WAIT_TIMEOUT;
            break;
        }
        result = WaitForSingleObjectEx(waitable_, static_cast<DWORD>(deadline - now), TRUE);
    }
    const bool took = result == WAIT_OBJECT_0;
    present_trace::record(present_trace::Ev::WaitEnd, took ? 1u : 0u);
    if (!took) {
        credit_debt_ = std::min<std::uint32_t>(credit_debt_ + 1u, 3u);
        if (static std::atomic<bool> reported{false}; !reported.exchange(true))
            std::fprintf(stderr, "[render] swap chain credit wait ended without a credit (timeout or failure); owed\n");
    }
    while (took && credit_debt_ > 0u && WaitForSingleObjectEx(waitable_, 0, FALSE) == WAIT_OBJECT_0)
        --credit_debt_;
    return took;
}

void D3D11Renderer::set_frame_costs(bool on) {
    std::lock_guard<std::mutex> lock(render_mutex_);
    if (costs_on_ == on)
        return;
    costs_on_ = on;
    cost_ = FrameCost{};
    credit_wait_pending_ms_ = 0.0;
    if (on) {
        hud_gpu_ = std::make_unique<D3D11HudGpuTimer>();
        if (!device_ || !hud_gpu_->create(device_.Get()))
            hud_gpu_.reset();
    } else {
        hud_gpu_.reset();  // a query still in flight is released by the runtime once the GPU is done with it
    }
}

void D3D11Renderer::note_hud_gpu() {
    cost_.gpu_timed = hud_gpu_ != nullptr;
    if (hud_gpu_) {
        const GpuTimeSamples& s = hud_gpu_->samples();
        cost_.gpu_ms = s.last_ms;
        cost_.gpu_completed = s.completed;
        cost_.gpu_rejected = s.rejected;
        cost_.gpu_skipped = s.skipped;
    }
}

bool D3D11Renderer::video_memory(std::uint64_t* usage_bytes, std::uint64_t* budget_bytes) const {
    if (!device_)
        return false;
    Com<IDXGIDevice> dxgi;
    Com<IDXGIAdapter> adapter;
    Com<IDXGIAdapter3> adapter3;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (FAILED(device_.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter.As(&adapter3)) ||
        FAILED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
        return false;
    *usage_bytes = info.CurrentUsage;
    *budget_bytes = info.Budget;
    return true;
}

bool D3D11Renderer::acquire_frame() {
    std::lock_guard<std::mutex> lock(render_mutex_);
    if (!has_window_ || frame_acquired_)
        return true;
    GEKKO_PROFILE_ZONE("gpu/swap-wait");
    const bool took = take_credit();
    frame_acquired_ = true;
    return took;
}

std::int64_t D3D11Renderer::jit_wait(bool, double) {
    return 0;  // the JIT pacer watches a D3D12 fence; on D3D11 frames start at once (the default on D3D12 too)
}

double D3D11Renderer::particle_fill_mpx(const FramePacket& packet) const {
    const std::uint64_t size = render_size_.load(std::memory_order_acquire);
    std::uint32_t w = static_cast<std::uint32_t>(size >> 32), h = static_cast<std::uint32_t>(size);
    if (w == 0u || h == 0u) {
        w = swap_width_;
        h = swap_height_;
    }
    return estimate_particle_fill(packet, w, h).pixels / 1e6;
}

bool D3D11Renderer::render(const FramePacket& packet, PresentMode mode, std::string* error, std::int64_t* credit_ns,
                           bool commit_history) {
    GEKKO_PROFILE_ZONE("gpu/render");
    const bool eager = credit_ns != nullptr;
    struct ReadEnd {
        std::atomic<const FramePacket*>& slot;
        const FramePacket* before;
        ~ReadEnd() { slot.store(before, std::memory_order_release); }
    } read_end{reading_, reading_.exchange(&packet, std::memory_order_acq_rel)};
    std::lock_guard<std::mutex> render_lock(render_mutex_);
    if (!has_window_)
        return fail(error, "no window attached", E_FAIL);
    apply_quality();
    if (!frame_acquired_ && !eager) {
        GEKKO_PROFILE_ZONE("gpu/swap-wait");
        take_credit();
    }
    frame_acquired_ = false;
    if (!back_buffer_)
        return fail(error, "no back buffer: the last swap chain resize failed", E_FAIL);
    Output output;
    output.texture = back_buffer_.Get();
    output.rtv = back_buffer_rtv_.Get();
    output.format = swap_format_;
    output.width = swap_width_;
    output.height = swap_height_;
    const std::uint64_t size = render_size_.load(std::memory_order_acquire);
    const auto render_w = static_cast<std::uint32_t>(size >> 32), render_h = static_cast<std::uint32_t>(size);
    output.picture_aspect = present_aspect_.load(std::memory_order_acquire);
    if (render_w != 0u && render_h != 0u && (render_w != output.width || render_h != output.height)) {
        output.present_width = output.width;
        output.present_height = output.height;
        output.width = render_w;
        output.height = render_h;
    }
    if (present_trace::enabled()) {
        const ParticleFill fill = estimate_particle_fill(packet, output.width, output.height);
        present_trace::record(present_trace::Ev::FrameFeatures, packet.tick, fill.particles,
                              static_cast<std::uint64_t>(fill.pixels), packet.draws.size());
    }
    if (costs_on_ && hud_gpu_)
        hud_gpu_->begin(context_.Get());
    const bool ok = record(packet, output, nullptr, error, commit_history);
    if (costs_on_) {
        if (hud_gpu_)
            hud_gpu_->end(context_.Get());
        cost_.slot_wait_ms = -1.0;  // no frame-slot fence on Direct3D 11
        cost_.render_width = output.width;
        cost_.render_height = output.height;
        cost_.output_width = swap_width_;
        cost_.output_height = swap_height_;
    }
    pool_.end_frame(frame_number_, render::TexturePool::kKeepFrames);
    publish_render_stats();
    if (!ok)
        return false;
    if (eager) {
        GEKKO_PROFILE_ZONE("gpu/swap-wait");
        *credit_ns = take_credit() ? std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count()
                                   : 0;
    }
    GEKKO_PROFILE_ZONE("gpu/present");
    const UINT interval = mode == PresentMode::VSync ? 1 : 0;
    const UINT flags = (mode == PresentMode::Immediate && tearing_) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    present_trace::record(present_trace::Ev::PresentBegin, interval, flags);
    const auto present_begin = costs_on_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const HRESULT hr = swap_chain_->Present(interval, flags);
    present_trace::record(present_trace::Ev::PresentEnd, static_cast<std::uint32_t>(hr), 0u);
    if (costs_on_) {
        cost_.present_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - present_begin).count();
        cost_.credit_wait_ms = credit_wait_pending_ms_;
        credit_wait_pending_ms_ = 0.0;
        note_hud_gpu();
    }
    if (hr == DXGI_STATUS_OCCLUDED)
        return true;
    if (FAILED(hr)) {
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            static bool reported = false;
            const HRESULT reason = device_->GetDeviceRemovedReason();
            if (!reported) {
                reported = true;
                std::fprintf(stderr, "[render] GPU device lost (Present 0x%08X, reason 0x%08X); frames stop here\n",
                             static_cast<unsigned>(hr), static_cast<unsigned>(reason));
            }
            return fail(error, "Present: device lost", reason);
        }
        return fail(error, "Present", hr);
    }
    return true;
}

bool D3D11Renderer::render_to_image(const FramePacket& packet, std::uint32_t width, std::uint32_t height,
                                    std::vector<std::uint8_t>* rgba, std::string* error, bool commit_history) {
    // A lost device (TDR, driver reset) named once with its reason and the frame it was first seen on: headless runs
    // render only capture and history frames, and a later Map / create failure alone does not say why.
    const auto lost = [this, &packet](const char* where) {
        static bool reported = false;
        const HRESULT reason = device_->GetDeviceRemovedReason();
        if (reason != S_OK && !reported) {
            reported = true;
            std::fprintf(stderr, "[render] GPU device lost at %s, frame %llu (reason 0x%08X)\n", where,
                         static_cast<unsigned long long>(packet.tick), static_cast<unsigned>(reason));
        }
    };
    GEKKO_PROFILE_ZONE("gpu/render-to-image");
    struct ReadEnd {
        std::atomic<const FramePacket*>& slot;
        const FramePacket* before;
        ~ReadEnd() { slot.store(before, std::memory_order_release); }
    } read_end{reading_, reading_.exchange(&packet, std::memory_order_acq_rel)};
    std::lock_guard<std::mutex> render_lock(render_mutex_);
    apply_quality();
    Com<ID3D11Texture2D> staging;
    if (rgba != nullptr) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        const HRESULT hr = device_->CreateTexture2D(&desc, nullptr, &staging);
        if (FAILED(hr)) {
            lost("capture create");
            return fail(error, "CreateTexture2D (capture)", hr);
        }
    }
    Output output;
    output.width = width;
    output.height = height;
    output.picture_aspect = present_aspect_.load(std::memory_order_acquire);
    if (capture_at_render_size_.load(std::memory_order_acquire)) {
        const std::uint64_t size = render_size_.load(std::memory_order_acquire);
        const auto render_w = static_cast<std::uint32_t>(size >> 32), render_h = static_cast<std::uint32_t>(size);
        if (render_w != 0u && render_h != 0u && (render_w != width || render_h != height)) {
            output.present_width = width;
            output.present_height = height;
            output.width = render_w;
            output.height = render_h;
        }
    }
    if (costs_on_ && hud_gpu_)
        hud_gpu_->begin(context_.Get());
    const bool ok = record(packet, output, staging.Get(), error, commit_history);
    if (costs_on_) {
        if (hud_gpu_)
            hud_gpu_->end(context_.Get());
        cost_.slot_wait_ms = -1.0;
        cost_.render_width = output.width;
        cost_.render_height = output.height;
        cost_.output_width = width;
        cost_.output_height = height;
        note_hud_gpu();
    }
    pool_.end_frame(frame_number_, render::TexturePool::kKeepFrames);
    publish_render_stats();
    if (!ok || rgba == nullptr) {
        context_->Flush();
        lost(ok ? "history frame" : "record");
        return ok;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);  // waits for the GPU
    if (costs_on_ && hud_gpu_) {  // the capture's own queries are usually finished now: read without waiting
        hud_gpu_->poll(context_.Get());
        note_hud_gpu();
    }
    if (FAILED(hr)) {
        lost("capture map");
        return fail(error, "could not map the capture", hr);
    }
    rgba->resize(std::size_t{width} * height * 4);
    for (std::uint32_t y = 0; y < height; ++y)
        std::memcpy(rgba->data() + std::size_t{y} * width * 4,
                    static_cast<const std::uint8_t*>(mapped.pData) + std::size_t{y} * mapped.RowPitch,
                    std::size_t{width} * 4);
    context_->Unmap(staging.Get(), 0);
    return true;
}

}  // namespace shadow::render
