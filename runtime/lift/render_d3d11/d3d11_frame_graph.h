#pragma once

// The Direct3D 11 backend's frame graph (pc-engine/dx11 ROADMAP R5, R8): the same contract as render/frame_graph.h -
// passes in the game's authored order, each declaring what it reads and writes; passes nothing uses are dropped;
// graph-owned textures come from a pool kept across frames - recorded on the immediate context.
//
// What differs from Direct3D 12, natively:
//   * no barriers or resource states: the D3D11 runtime tracks hazards itself. What it does NOT forgive is a resource
//     bound for reading while it is bound for writing (it silently unbinds the read), so every pass starts with the
//     read slots and the output merger unbound;
//   * no placed-resource aliasing (D3D11 has none): each graph texture of a frame has a pooled texture of its own.
//     More video memory at very high resolutions than D3D12 (5K: about 115 MiB), the same at 1080p;
//   * clears are ClearRenderTargetView / ClearDepthStencilView before the pass; Load::Discard discards the view
//     (ID3D11DeviceContext1::DiscardView) so a tiled GPU need not load it.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11_1.h>
#include <wrl/client.h>

#include "render/frame_graph.h"  // Access, Load, TextureDesc, ResourceId (API-free declarations)

namespace shadow::render::d3d11 {

template <class T>
using Com = Microsoft::WRL::ComPtr<T>;

// A texture and the views the graph's passes use. Depth textures are typeless with a depth view, a read-only depth
// view and a shader view (R32_FLOAT) of the same storage.
struct TargetTexture {
    Com<ID3D11Texture2D> texture;
    Com<ID3D11RenderTargetView> rtv;
    Com<ID3D11DepthStencilView> dsv;
    Com<ID3D11DepthStencilView> dsv_read_only;
    Com<ID3D11ShaderResourceView> srv;
    Com<ID3D11UnorderedAccessView> uav;
};

// Makes a texture of `desc` with every view its kind allows (render target or depth, shader resource, unordered
// access when asked).
bool create_target(ID3D11Device* device, const TextureDesc& desc, const char* name, TargetTexture* out,
                   std::string* error);

class TexturePool {
public:
    struct Entry {
        TargetTexture target;
        TextureDesc desc;
        std::uint64_t last_frame = 0;
        bool in_use = false;
    };
    void create(ID3D11Device* device) { device_ = device; }
    // A texture matching `desc` (size, format, samples, unordered access) that no other resource of this frame holds.
    Entry* acquire(const TextureDesc& desc, std::uint64_t frame, const char* name, std::string* error);
    // Ends a frame: an entry unused for `keep_frames` frames is released (render/frame_graph.h kKeepFrames).
    void end_frame(std::uint64_t frame, std::uint64_t keep_frames);
    void clear() { entries_.clear(); }
    std::size_t size() const noexcept { return entries_.size(); }
    std::uint64_t created() const noexcept { return created_; }
    std::uint64_t released() const noexcept { return released_; }

private:
    ID3D11Device* device_ = nullptr;
    std::vector<std::unique_ptr<Entry>> entries_;
    std::uint64_t created_ = 0, released_ = 0;
};

// A texture the frame did not make (the back buffer, a view's kept history): its views as the caller holds them.
struct ImportedTexture {
    ID3D11Texture2D* texture = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    TextureDesc desc;
};

class FrameGraph;

class PassBuilder {
public:
    void read(ResourceId resource, Access access);
    void write(ResourceId resource, Access access, Load load = Load::Keep);
    void side_effect();

private:
    friend class FrameGraph;
    PassBuilder(FrameGraph& graph, std::uint32_t pass) : graph_(graph), pass_(pass) {}
    FrameGraph& graph_;
    std::uint32_t pass_;
};

class PassContext {
public:
    ID3D11DeviceContext1* context() const noexcept { return context_; }
    ID3D11Texture2D* texture(ResourceId id) const;
    ID3D11RenderTargetView* rtv(ResourceId id) const;
    ID3D11DepthStencilView* dsv(ResourceId id) const;
    ID3D11DepthStencilView* dsv_read_only(ResourceId id) const;
    ID3D11ShaderResourceView* srv(ResourceId id) const;
    ID3D11UnorderedAccessView* uav(ResourceId id) const;
    const TextureDesc& desc(ResourceId id) const;
    void full_viewport(ResourceId id) const;
    void set_viewport(const D3D11_VIEWPORT& viewport, const D3D11_RECT& scissor) const;

private:
    friend class FrameGraph;
    PassContext(const FrameGraph& graph, ID3D11DeviceContext1* context) : graph_(graph), context_(context) {}
    const FrameGraph& graph_;
    ID3D11DeviceContext1* context_;
};

class FrameGraph {
public:
    using Execute = std::function<void(PassContext&)>;

    void reset(std::uint64_t frame);
    ResourceId create_texture(const char* name, const TextureDesc& desc);
    ResourceId import_texture(const char* name, const ImportedTexture& texture);
    // A buffer only ordered by the graph (the skin cache): D3D11 tracks its hazards itself.
    ResourceId import_buffer(const char* name);

    template <class Setup>
    void add_pass(const char* name, Setup&& setup, Execute execute) {
        const auto index = static_cast<std::uint32_t>(passes_.size());
        passes_.push_back(Pass{name, {}, false, false, std::move(execute)});
        PassBuilder builder(*this, index);
        setup(builder);
    }

    // Culls and assigns pooled textures. False (with the reason) when a pooled texture could not be made.
    bool compile(TexturePool& pool, std::string* error);
    // Records the kept passes on the immediate context.
    void execute(ID3D11DeviceContext1* context);
    std::size_t pass_count() const noexcept { return passes_.size(); }

private:
    friend class PassBuilder;
    friend class PassContext;
    struct Use {
        ResourceId resource;
        Access access;
        Load load;
        bool write;
    };
    struct Pass {
        std::string name;
        std::vector<Use> uses;
        bool side_effect;
        bool kept;
        Execute execute;
    };
    enum class Kind : std::uint8_t { Created, ImportedTexture, ImportedBuffer };
    struct Resource {
        std::string name;
        Kind kind;
        TextureDesc desc;
        ID3D11Texture2D* texture = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        ID3D11DepthStencilView* dsv_read_only = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        ID3D11UnorderedAccessView* uav = nullptr;
        bool used = false;
    };

    std::uint64_t frame_ = 0;
    std::vector<Resource> resources_;
    std::vector<Pass> passes_;
};

}  // namespace shadow::render::d3d11
