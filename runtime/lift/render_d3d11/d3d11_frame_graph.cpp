#include "render_d3d11/d3d11_frame_graph.h"

#include <algorithm>
#include <cstdio>

namespace shadow::render::d3d11 {

namespace {

bool fail(std::string* error, const std::string& what, HRESULT hr) {
    if (error != nullptr) {
        char code[16];
        std::snprintf(code, sizeof(code), "0x%08X", static_cast<unsigned>(hr));
        *error = what + ": " + code;
    }
    return false;
}

// A depth texture is created typeless so it can also be read as a shader resource (diagnostics: the depth bits).
DXGI_FORMAT typeless_depth(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_TYPELESS;
    case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24G8_TYPELESS;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32G8X24_TYPELESS;
    default: return format;
    }
}
DXGI_FORMAT depth_read_format(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    default: return format;
    }
}
bool render_target_format(DXGI_FORMAT format) {
    return format != DXGI_FORMAT_R32_UINT && format != DXGI_FORMAT_R32G32B32A32_UINT;
}

}  // namespace

bool create_target(ID3D11Device* device, const TextureDesc& desc, const char* name, TargetTexture* out,
                   std::string* error) {
    *out = TargetTexture{};
    const bool depth = is_depth_format(desc.format);
    D3D11_TEXTURE2D_DESC t{};
    t.Width = std::max<std::uint32_t>(desc.width, 1);
    t.Height = std::max<std::uint32_t>(desc.height, 1);
    t.MipLevels = 1;
    t.ArraySize = 1;
    t.Format = depth ? typeless_depth(desc.format) : desc.format;
    t.SampleDesc.Count = std::max<std::uint32_t>(desc.samples, 1);
    t.Usage = D3D11_USAGE_DEFAULT;
    t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (depth)
        t.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
    else if (render_target_format(desc.format))
        t.BindFlags |= D3D11_BIND_RENDER_TARGET;
    if (desc.unordered_access && t.SampleDesc.Count == 1)
        t.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    HRESULT hr = device->CreateTexture2D(&t, nullptr, &out->texture);
    if (FAILED(hr))
        return fail(error, std::string("CreateTexture2D (") + name + ")", hr);
    const bool ms = t.SampleDesc.Count > 1;
    if (depth) {
        D3D11_DEPTH_STENCIL_VIEW_DESC v{};
        v.Format = desc.format;
        v.ViewDimension = ms ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
        hr = device->CreateDepthStencilView(out->texture.Get(), &v, &out->dsv);
        if (FAILED(hr))
            return fail(error, std::string("CreateDepthStencilView (") + name + ")", hr);
        v.Flags = D3D11_DSV_READ_ONLY_DEPTH;
        if (desc.format == DXGI_FORMAT_D24_UNORM_S8_UINT || desc.format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT)
            v.Flags |= D3D11_DSV_READ_ONLY_STENCIL;
        hr = device->CreateDepthStencilView(out->texture.Get(), &v, &out->dsv_read_only);
        if (FAILED(hr))
            return fail(error, std::string("CreateDepthStencilView read-only (") + name + ")", hr);
    } else if ((t.BindFlags & D3D11_BIND_RENDER_TARGET) != 0u) {
        hr = device->CreateRenderTargetView(out->texture.Get(), nullptr, &out->rtv);
        if (FAILED(hr))
            return fail(error, std::string("CreateRenderTargetView (") + name + ")", hr);
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format = depth ? depth_read_format(desc.format) : desc.format;
    s.ViewDimension = ms ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
    s.Texture2D.MipLevels = 1;
    hr = device->CreateShaderResourceView(out->texture.Get(), &s, &out->srv);
    if (FAILED(hr))
        return fail(error, std::string("CreateShaderResourceView (") + name + ")", hr);
    if ((t.BindFlags & D3D11_BIND_UNORDERED_ACCESS) != 0u) {
        hr = device->CreateUnorderedAccessView(out->texture.Get(), nullptr, &out->uav);
        if (FAILED(hr))
            return fail(error, std::string("CreateUnorderedAccessView (") + name + ")", hr);
    }
    return true;
}

TexturePool::Entry* TexturePool::acquire(const TextureDesc& desc, std::uint64_t frame, const char* name,
                                         std::string* error) {
    for (const std::unique_ptr<Entry>& e : entries_) {
        if (e->in_use || !render::TexturePool::pool_compatible(e->desc, desc))
            continue;
        e->in_use = true;
        e->last_frame = frame;
        return e.get();
    }
    auto entry = std::make_unique<Entry>();
    if (!create_target(device_, desc, name, &entry->target, error))
        return nullptr;
    entry->desc = desc;
    entry->in_use = true;
    entry->last_frame = frame;
    ++created_;
    entries_.push_back(std::move(entry));
    return entries_.back().get();
}

void TexturePool::end_frame(std::uint64_t frame, std::uint64_t keep_frames) {
    std::size_t kept = 0;
    for (std::unique_ptr<Entry>& e : entries_) {
        e->in_use = false;
        if (frame - e->last_frame > keep_frames) {
            ++released_;
            continue;
        }
        entries_[kept++] = std::move(e);
    }
    entries_.resize(kept);
}

// ---- builder / context ------------------------------------------------------------------------------------------

void PassBuilder::read(ResourceId resource, Access access) {
    if (resource >= graph_.resources_.size())
        return;
    graph_.passes_[pass_].uses.push_back({resource, access, Load::Keep, false});
}

void PassBuilder::write(ResourceId resource, Access access, Load load) {
    if (resource >= graph_.resources_.size())
        return;
    graph_.passes_[pass_].uses.push_back({resource, access, load, true});
}

void PassBuilder::side_effect() {
    graph_.passes_[pass_].side_effect = true;
}

ID3D11Texture2D* PassContext::texture(ResourceId id) const { return graph_.resources_[id].texture; }
ID3D11RenderTargetView* PassContext::rtv(ResourceId id) const { return graph_.resources_[id].rtv; }
ID3D11DepthStencilView* PassContext::dsv(ResourceId id) const { return graph_.resources_[id].dsv; }
ID3D11DepthStencilView* PassContext::dsv_read_only(ResourceId id) const { return graph_.resources_[id].dsv_read_only; }
ID3D11ShaderResourceView* PassContext::srv(ResourceId id) const { return graph_.resources_[id].srv; }
ID3D11UnorderedAccessView* PassContext::uav(ResourceId id) const { return graph_.resources_[id].uav; }
const TextureDesc& PassContext::desc(ResourceId id) const { return graph_.resources_[id].desc; }

void PassContext::full_viewport(ResourceId id) const {
    const TextureDesc& d = desc(id);
    const D3D11_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(d.width), static_cast<float>(d.height), 0.0f, 1.0f};
    const D3D11_RECT scissor{0, 0, static_cast<LONG>(d.width), static_cast<LONG>(d.height)};
    set_viewport(viewport, scissor);
}

void PassContext::set_viewport(const D3D11_VIEWPORT& viewport, const D3D11_RECT& scissor) const {
    context_->RSSetViewports(1, &viewport);
    context_->RSSetScissorRects(1, &scissor);
}

// ---- graph ----------------------------------------------------------------------------------------------------------

void FrameGraph::reset(std::uint64_t frame) {
    frame_ = frame;
    resources_.clear();
    passes_.clear();
}

ResourceId FrameGraph::create_texture(const char* name, const TextureDesc& desc) {
    Resource r;
    r.name = name;
    r.kind = Kind::Created;
    r.desc = desc;
    resources_.push_back(std::move(r));
    return static_cast<ResourceId>(resources_.size() - 1);
}

ResourceId FrameGraph::import_texture(const char* name, const ImportedTexture& texture) {
    Resource r;
    r.name = name;
    r.kind = Kind::ImportedTexture;
    r.desc = texture.desc;
    r.texture = texture.texture;
    r.rtv = texture.rtv;
    r.srv = texture.srv;
    resources_.push_back(std::move(r));
    return static_cast<ResourceId>(resources_.size() - 1);
}

ResourceId FrameGraph::import_buffer(const char* name) {
    Resource r;
    r.name = name;
    r.kind = Kind::ImportedBuffer;
    resources_.push_back(std::move(r));
    return static_cast<ResourceId>(resources_.size() - 1);
}

bool FrameGraph::compile(TexturePool& pool, std::string* error) {
    // Culling, from the last pass back: a pass is kept when it has an outside effect, writes a resource the frame
    // does not own (the back buffer, a kept history, the skin cache) or writes something a kept later pass needs. A
    // kept pass needs what it reads and - for a write that keeps the earlier contents - what was there before.
    std::vector<std::uint8_t> needed(resources_.size(), 0);
    for (std::size_t p = passes_.size(); p-- > 0;) {
        Pass& pass = passes_[p];
        bool keep = pass.side_effect;
        for (const Use& u : pass.uses)
            if (u.write && (resources_[u.resource].kind != Kind::Created || needed[u.resource] != 0u))
                keep = true;
        pass.kept = keep;
        if (!keep)
            continue;
        for (const Use& u : pass.uses) {
            if (!u.write) {
                needed[u.resource] = 1;
            } else if (u.load == Load::Keep) {
                needed[u.resource] = 1;
            } else if (resources_[u.resource].kind == Kind::Created) {
                // Overwritten or cleared whole here: what earlier passes left in it is not needed by this pass (it may
                // still be needed by a pass between them, which marked it when it was visited).
                needed[u.resource] = 0;
                // ...but this pass's own result is needed by whoever marked it after; keep it marked for earlier
                // writers only through their own later readers.
            }
        }
        // A resource this kept pass writes stays needed for the passes before it only through a Keep write above.
    }
    for (const Pass& pass : passes_) {
        if (!pass.kept)
            continue;
        for (const Use& u : pass.uses)
            resources_[u.resource].used = true;
    }
    for (Resource& r : resources_) {
        if (r.kind != Kind::Created || !r.used)
            continue;
        TexturePool::Entry* entry = pool.acquire(r.desc, frame_, r.name.c_str(), error);
        if (entry == nullptr)
            return false;
        r.texture = entry->target.texture.Get();
        r.rtv = entry->target.rtv.Get();
        r.dsv = entry->target.dsv.Get();
        r.dsv_read_only = entry->target.dsv_read_only.Get();
        r.srv = entry->target.srv.Get();
        r.uav = entry->target.uav.Get();
    }
    return true;
}

void FrameGraph::execute(ID3D11DeviceContext1* context) {
    // The read slots every pass may use (shaders/binding.hlsli: t0..t6 in the pixel, vertex and compute stages, u0..u2
    // in compute), unbound before each pass: a texture still bound for reading when a pass binds it for writing - or
    // the other way round - is silently unbound by the runtime instead.
    ID3D11ShaderResourceView* const no_srvs[8] = {};
    ID3D11UnorderedAccessView* const no_uavs[4] = {};
    PassContext c(*this, context);
    for (Pass& pass : passes_) {
        if (!pass.kept)
            continue;
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->PSSetShaderResources(0, 8, no_srvs);
        context->VSSetShaderResources(0, 8, no_srvs);
        context->CSSetShaderResources(0, 8, no_srvs);
        context->CSSetUnorderedAccessViews(0, 4, no_uavs, nullptr);
        for (const Use& u : pass.uses) {
            if (!u.write)
                continue;
            const Resource& r = resources_[u.resource];
            if (u.load == Load::Clear) {
                if (r.dsv != nullptr && (u.access == Access::DepthWrite || u.access == Access::DepthRead))
                    context->ClearDepthStencilView(r.dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, r.desc.clear_depth,
                                                   r.desc.clear_stencil);
                else if (r.rtv != nullptr)
                    context->ClearRenderTargetView(r.rtv, r.desc.clear_color.data());
                else if (r.uav != nullptr) {
                    const UINT zero[4] = {0, 0, 0, 0};
                    context->ClearUnorderedAccessViewUint(r.uav, zero);
                }
            } else if (u.load == Load::Discard && r.kind == Kind::Created) {
                if (r.rtv != nullptr && u.access == Access::RenderTarget)
                    context->DiscardView(r.rtv);
                else if (r.dsv != nullptr && u.access == Access::DepthWrite)
                    context->DiscardView(r.dsv);
            }
        }
        if (pass.execute)
            pass.execute(c);
    }
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->PSSetShaderResources(0, 8, no_srvs);
    context->VSSetShaderResources(0, 8, no_srvs);
    context->CSSetShaderResources(0, 8, no_srvs);
    context->CSSetUnorderedAccessViews(0, 4, no_uavs, nullptr);
}

}  // namespace shadow::render::d3d11
