#include "render/renderer.h"

#include <atomic>
#include <cstdlib>

#include "render/renderer_d3d12.h"
#include "render_d3d11/d3d11_renderer.h"

namespace shadow::render {

std::atomic<int>& fold_under_forced() noexcept {
    static std::atomic<int> forced{-1};
    return forced;
}

void set_fold_under_override(int forced) {
    fold_under_forced().store(forced, std::memory_order_relaxed);
}

std::atomic<int>& resolve_low_byte_forced() noexcept {
    static std::atomic<int> forced{-1};
    return forced;
}

std::atomic<int>& depth_bits_forced() noexcept {
    static std::atomic<int> forced{0};
    return forced;
}

void set_depth_bits_override(int sample) {
    depth_bits_forced().store(sample, std::memory_order_relaxed);
}

std::atomic<int>& glare_source_sample_forced() noexcept {
    static std::atomic<int> forced{0};
    return forced;
}

void set_glare_source_sample_override(int sample) {
    glare_source_sample_forced().store(sample, std::memory_order_relaxed);
}

void set_resolve_low_byte_override(int forced) {
    resolve_low_byte_forced().store(forced, std::memory_order_relaxed);
}

// Exactly one backend exists at any time: the D3D12 one from construction (calls made before create - settings
// applied early, statistics read - land somewhere real), replaced by the API create() is asked for.
#define SHADOW_BACKEND(call) (d3d11_ != nullptr ? d3d11_->call : d3d12_->call)

Renderer::Renderer() : d3d12_(std::make_unique<D3D12Renderer>()) {}

Renderer::~Renderer() {
    destroy();
}

bool Renderer::create(const RendererOptions& options, std::string* error) {
    destroy();
    api_ = options.api;
    if (options.api == GraphicsApi::D3D11) {
        d3d12_.reset();
        d3d11_ = std::make_unique<D3D11Renderer>();
        return d3d11_->create(options, error);
    }
    d3d11_.reset();
    if (d3d12_ == nullptr)
        d3d12_ = std::make_unique<D3D12Renderer>();
    return d3d12_->create(options, error);
}

void Renderer::destroy() {
    if (d3d11_ != nullptr)
        d3d11_->destroy();
    if (d3d12_ != nullptr)
        d3d12_->destroy();
}

std::string Renderer::adapter_name() const {
    if (d3d11_ != nullptr)
        return d3d11_->adapter_name();
    return d3d12_->device().caps().adapter_name;
}

std::uint64_t Renderer::dedicated_video_memory() const {
    if (d3d11_ != nullptr)
        return d3d11_->dedicated_video_memory();
    return d3d12_->device().caps().dedicated_video_memory;
}

TextureHandle Renderer::request_texture(Scope scope, TextureSource source, std::string* error) {
    return SHADOW_BACKEND(request_texture(scope, std::move(source), error));
}
MeshHandle Renderer::request_mesh(Scope scope, assets::MeshData mesh, std::string* error) {
    return SHADOW_BACKEND(request_mesh(scope, std::move(mesh), error));
}
TextureHandle Renderer::create_texture(Scope scope, const assets::TextureImage& image, std::string* error) {
    return SHADOW_BACKEND(create_texture(scope, image, error));
}
MeshHandle Renderer::create_mesh(Scope scope, const assets::MeshData& mesh, std::string* error) {
    return SHADOW_BACKEND(create_mesh(scope, mesh, error));
}
void Renderer::release(TextureHandle texture, std::uint64_t named_through) {
    SHADOW_BACKEND(release(texture, named_through));
}
void Renderer::release(MeshHandle mesh, std::uint64_t named_through) {
    SHADOW_BACKEND(release(mesh, named_through));
}
void Renderer::finish_packets(std::uint64_t tick) {
    SHADOW_BACKEND(finish_packets(tick));
}
void Renderer::release_scope(Scope scope) {
    SHADOW_BACKEND(release_scope(scope));
}
bool Renderer::attach_window(HWND window, std::uint32_t width, std::uint32_t height, std::string* error) {
    return SHADOW_BACKEND(attach_window(window, width, height, error));
}
bool Renderer::resize_window(std::uint32_t width, std::uint32_t height, std::string* error) {
    return SHADOW_BACKEND(resize_window(width, height, error));
}
bool Renderer::acquire_frame() {
    return SHADOW_BACKEND(acquire_frame());
}
std::int64_t Renderer::jit_wait(bool vsync, double fill_mpx) {
    return SHADOW_BACKEND(jit_wait(vsync, fill_mpx));
}
double Renderer::particle_fill_mpx(const FramePacket& packet) const {
    return SHADOW_BACKEND(particle_fill_mpx(packet));
}
void Renderer::set_jit_fill_mpx(double fill_mpx) noexcept {
    SHADOW_BACKEND(set_jit_fill_mpx(fill_mpx));
}
std::int64_t Renderer::jit_period_ns() const noexcept {
    return SHADOW_BACKEND(jit_period_ns());
}
bool Renderer::burst_settling() const noexcept {
    return SHADOW_BACKEND(burst_settling());
}
bool Renderer::render(const FramePacket& packet, PresentMode mode, std::string* error, std::int64_t* credit_ns,
                      bool commit_history) {
    return SHADOW_BACKEND(render(packet, mode, error, credit_ns, commit_history));
}
std::int64_t Renderer::hold_bias_ns() const noexcept {
    return SHADOW_BACKEND(hold_bias_ns());
}
bool Renderer::reading(const FramePacket& packet) const noexcept {
    return SHADOW_BACKEND(reading(packet));
}
void Renderer::set_render_size(std::uint32_t width, std::uint32_t height) noexcept {
    SHADOW_BACKEND(set_render_size(width, height));
}
void Renderer::set_present_aspect(double aspect) noexcept {
    SHADOW_BACKEND(set_present_aspect(aspect));
}
void Renderer::set_msaa_samples(std::uint32_t samples) noexcept {
    SHADOW_BACKEND(set_msaa_samples(samples));
}
void Renderer::set_anisotropy(std::uint32_t level) noexcept {
    SHADOW_BACKEND(set_anisotropy(level));
}
std::uint32_t Renderer::msaa_samples() const noexcept {
    return SHADOW_BACKEND(msaa_samples());
}
std::uint32_t Renderer::anisotropy() const noexcept {
    return SHADOW_BACKEND(anisotropy());
}
std::uint32_t Renderer::msaa_supported_mask() const noexcept {
    return SHADOW_BACKEND(msaa_supported_mask());
}
bool Renderer::msaa_supported(std::uint32_t samples) const noexcept {
    return SHADOW_BACKEND(msaa_supported(samples));
}
std::string Renderer::msaa_note() const {
    return SHADOW_BACKEND(msaa_note());
}
void Renderer::set_capture_at_render_size(bool on) noexcept {
    SHADOW_BACKEND(set_capture_at_render_size(on));
}
bool Renderer::render_to_image(const FramePacket& packet, std::uint32_t width, std::uint32_t height,
                               std::vector<std::uint8_t>* rgba, std::string* error, bool commit_history) {
    return SHADOW_BACKEND(render_to_image(packet, width, height, rgba, error, commit_history));
}
void Renderer::invalidate_histories() {
    SHADOW_BACKEND(invalidate_histories());
}
void Renderer::set_frame_costs(bool on) {
    SHADOW_BACKEND(set_frame_costs(on));
}
const FrameCost& Renderer::frame_cost() const noexcept {
    return SHADOW_BACKEND(frame_cost());
}
bool Renderer::video_memory(std::uint64_t* usage_bytes, std::uint64_t* budget_bytes) const {
    return SHADOW_BACKEND(video_memory(usage_bytes, budget_bytes));
}
Renderer::Stats Renderer::stats() const {
    return SHADOW_BACKEND(stats());
}
ResourceWorker::Stats Renderer::worker_stats() const {
    return SHADOW_BACKEND(worker_stats());
}
std::vector<std::string> Renderer::take_debug_errors() {
    return SHADOW_BACKEND(take_debug_errors());
}
Device& Renderer::device() noexcept {
    if (d3d12_ == nullptr)  // a tool asked for the D3D12 device of a D3D11 renderer: a programming error
        std::abort();
    return d3d12_->device();
}

#undef SHADOW_BACKEND

}  // namespace shadow::render
