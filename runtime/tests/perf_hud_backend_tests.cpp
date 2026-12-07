// The performance HUD on both renderers (docs/re/independent-frame/PERFORMANCE_HUD.md "Both renderers"), through the
// render facade (render/renderer.h) on WARP, without a window:
//   1. frame costs off - the default - no GPU timestamp is taken and no figure is filled (negative control);
//   2. on: Direct3D 12 and Direct3D 11 each give GPU-time samples for the frames they render (valid spans, none
//      refused), and the frame's sizes;
//   3. off again: the timing stops and its figures go;
//   4. the HUD itself: drawn by the shared overlay into one packet, rendered by both backends - the panel sits top
//      left, nothing of it on the right half, every draw drawn (no skip), and the two pictures compared pixel by pixel.
// PERF_HUD_LOOK_DIR=<dir>: the two pictures are also written there (look-dx12.png, look-dx11.png) to be looked at.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "render/frame.h"
#include "render/renderer.h"
#include "src/gekko/effect_layer_overlay.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace {

using namespace shadow::render;

int g_failures = 0, g_checks = 0;

void check(bool condition, const std::string& what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

FramePacket black_frame(std::uint64_t tick) {
    FrameBuilder builder;
    builder.begin_frame(tick, Float4{0, 0, 0, 1});
    Camera camera;
    camera.frame = look_at(Float3{0, 0, -3}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.parallel = false;
    camera.near_plane = 0.1f;
    camera.far_plane = 10.0f;
    const ViewId view = builder.view(camera, ViewRect{});
    Clear clear;
    clear.colour = clear.depth = true;
    builder.begin_pass(view, PassKind::Scene, clear);
    builder.end_pass();
    return builder.finish();
}

const char* name_of(GraphicsApi api) { return api == GraphicsApi::D3D11 ? "D3D11" : "D3D12"; }

bool make(Renderer& renderer, GraphicsApi api) {
    RendererOptions options;
    options.api = api;
    options.device.adapter = DeviceOptions::Adapter::Warp;
    std::string error;
    const bool ok = renderer.create(options, &error);
    check(ok, std::string(name_of(api)) + ": renderer on WARP: " + error);
    return ok;
}

// 1-3: the backend's GPU timer, through the facade.
void gpu_samples(GraphicsApi api) {
    const std::string n = name_of(api);
    Renderer renderer;
    if (!make(renderer, api))
        return;
    std::string error;
    std::vector<std::uint8_t> pixels;
    for (std::uint64_t t = 1; t <= 3; ++t)
        check(renderer.render_to_image(black_frame(t), 64, 64, &pixels, &error), n + ": a frame with costs off");
    {
        const FrameCost c = renderer.frame_cost();
        check(!c.gpu_timed && c.gpu_completed == 0u && c.render_width == 0u,
              n + ": [control] costs off: no timestamps, no figures");
    }
    renderer.set_frame_costs(true);
    constexpr std::uint64_t kFrames = 12;
    for (std::uint64_t t = 1; t <= kFrames; ++t)
        check(renderer.render_to_image(black_frame(100 + t), 64, 48, &pixels, &error), n + ": a timed frame: " + error);
    // A frame rendered for its histories only (nothing read back: no wait for the GPU).
    check(renderer.render_to_image(black_frame(200), 64, 48, nullptr, &error), n + ": a timed history-only frame");
    check(renderer.render_to_image(black_frame(201), 64, 48, &pixels, &error), n + ": one more timed frame");
    const FrameCost c = renderer.frame_cost();
    std::printf("%s: GPU-time samples %llu, refused %llu, skipped %llu, newest %.4f ms\n", n.c_str(),
                static_cast<unsigned long long>(c.gpu_completed), static_cast<unsigned long long>(c.gpu_rejected),
                static_cast<unsigned long long>(c.gpu_skipped), c.gpu_ms);
    check(c.gpu_timed, n + ": the device gives timestamp queries");
    check(c.gpu_completed >= 1u, n + ": GPU-time samples are produced");
    // Direct3D 12 reads a capture's span right after its own wait: every waited frame has one. Direct3D 11 reads when
    // a set is ready: at most its ring of sets (4) is still unread, none is ever waited for.
    if (api == GraphicsApi::D3D12)
        check(c.gpu_completed >= kFrames + 1u, n + ": every waited frame's span is read");
    else
        check(c.gpu_completed + c.gpu_skipped + 4u >= kFrames + 2u, n + ": all but the ring's unread sets are read");
    check(c.gpu_rejected == 0u, n + ": no span refused on a steady clock");
    check(c.gpu_ms >= 0.0 && c.gpu_ms < 10'000.0, n + ": the span is a plausible time");
    check(c.render_width == 64u && c.render_height == 48u && c.output_width == 64u && c.output_height == 48u,
          n + ": the frame's sizes");
    check(c.slot_wait_ms < 0.0, n + ": a capture has no frame-slot wait to report");
    renderer.set_frame_costs(false);
    check(renderer.render_to_image(black_frame(300), 64, 48, &pixels, &error), n + ": a frame after costs off");
    const FrameCost off = renderer.frame_cost();
    check(!off.gpu_timed && off.gpu_completed == 0u, n + ": costs off again: the timing has stopped");
    std::uint64_t usage = 0, budget = 0;
    const bool vram = renderer.video_memory(&usage, &budget);
    std::printf("%s: video memory %s (usage %llu, budget %llu)\n", n.c_str(), vram ? "read" : "not readable",
                static_cast<unsigned long long>(usage), static_cast<unsigned long long>(budget));
}

std::int64_t steady_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// The font texture an overlay made on `renderer`: the texture of its glyph draw in `packet`.
TextureHandle font_of(const FramePacket& packet) {
    for (const ImmediateDraw& draw : packet.immediates)
        if (draw.texture)
            return draw.texture;
    return TextureHandle{};
}

void write_look(const char* name, const std::vector<std::uint8_t>& rgba, int w, int h) {
    const char* dir = std::getenv("PERF_HUD_LOOK_DIR");
    if (dir == nullptr || dir[0] == '\0' || rgba.empty())
        return;
    const std::string path = std::string(dir) + "/" + name;
    if (stbi_write_png(path.c_str(), w, h, 4, rgba.data(), w * 4) == 0)
        std::printf("note: could not write %s\n", path.c_str());
    else
        std::printf("wrote %s\n", path.c_str());
}

// 4: the HUD, the same packet on both backends.
void hud_look() {
    Renderer d3d12, d3d11;
    if (!make(d3d12, GraphicsApi::D3D12) || !make(d3d11, GraphicsApi::D3D11))
        return;
    gekko::EffectLayerOverlay overlay;
    gekko::PerfHudConfig config;  // the defaults the user approved: top left, text 0.8, graphs 240 x 32
    config.mode = gekko::PerfHudMode::Detailed;
    overlay.set_perf_config(config);
    // Two seconds of made-up 60 Hz feeds ending now: frames of 16.7 ms, one of 40 ms, GPU 0.5 ms.
    const std::int64_t now = steady_ns();
    const std::int64_t begin = now - 2'000'000'000;
    for (int i = 0; i < 120; ++i) {
        const std::int64_t at = begin + static_cast<std::int64_t>(i) * 16'666'667 + (i > 60 ? 23'000'000 : 0);
        gekko::PerfTick tick;
        tick.pushed_ns = at;
        tick.frame = static_cast<std::uint64_t>(i + 1);
        tick.game_ticks = static_cast<std::uint64_t>(i + 1) * 675'000u;
        overlay.perf_tick(tick);
        gekko::PerfPicture picture;
        picture.now_ns = at;
        picture.gpu_timed = true;
        picture.gpu_completed = static_cast<std::uint64_t>(i + 1);
        picture.gpu_ms = 0.5;
        picture.slot_wait_ms = 0.1;
        picture.render_width = 1280;
        picture.render_height = 720;
        overlay.perf_picture(picture);
    }
    gekko::PerfStatus status;
    status.api = "TEST";  // one text for both pictures
    overlay.perf_status(status);
    FramePacket hud = black_frame(1);
    overlay.append(hud, d3d12, 1280, 720);
    const TextureHandle font12 = font_of(hud);
    // The other backend's font: the same atlas made by a second overlay on it.
    gekko::EffectLayerOverlay other;
    other.set_perf_mode(gekko::PerfHudMode::Basic);
    FramePacket scratch = black_frame(2);
    other.append(scratch, d3d11, 1280, 720);
    const TextureHandle font11 = font_of(scratch);
    check(static_cast<bool>(font12) && static_cast<bool>(font11), "the overlay's font on both backends");

    // Where the HUD is: its first draw is the panels, its first vertex the backdrop's top-left corner.
    bool lines = false;
    for (const ImmediateDraw& draw : hud.immediates)
        lines = lines || draw.topology == Topology::Lines;
    check(lines, "detailed mode draws its graphs as a line list");
    check(!hud.immediates.empty() && !hud.immediate_vertices.empty(), "the HUD adds its draws");
    if (!hud.immediate_vertices.empty()) {
        const Float3 corner = hud.immediate_vertices[hud.immediates.front().first_vertex].position;
        check(corner.x == 16.0f && corner.y == 16.0f, "the panel's corner is top left (16, 16 of the 720-high canvas)");
    }
    float right = 0.0f;
    for (const ImmediateVertex& v : hud.immediate_vertices)
        right = std::max(right, v.position.x);
    check(right < 640.0f, "nothing of the HUD reaches the right half (top left, the user's place)");

    FramePacket hud11 = hud;
    for (ImmediateDraw& draw : hud11.immediates)
        if (draw.texture.value == font12.value)
            draw.texture = font11;
    std::vector<std::uint8_t> a, b;
    std::string error;
    const RendererStats before12 = d3d12.stats(), before11 = d3d11.stats();
    check(d3d12.render_to_image(hud, 1280, 720, &a, &error), "D3D12 renders the HUD: " + error);
    check(d3d11.render_to_image(hud11, 1280, 720, &b, &error), "D3D11 renders the HUD: " + error);
    check(d3d12.stats().skipped_draws_total == before12.skipped_draws_total, "D3D12 drew every HUD draw");
    check(d3d11.stats().skipped_draws_total == before11.skipped_draws_total, "D3D11 drew every HUD draw");
    write_look("look-dx12.png", a, 1280, 720);
    write_look("look-dx11.png", b, 1280, 720);
    if (a.size() != b.size() || a.empty())
        return;
    std::size_t differing = 0, beyond = 0, lit_right = 0, lit = 0;
    int largest = 0;
    for (std::size_t i = 0; i < a.size(); i += 4) {
        int d = 0;
        for (int k = 0; k < 3; ++k)
            d = std::max(d, std::abs(static_cast<int>(a[i + k]) - static_cast<int>(b[i + k])));
        differing += d != 0 ? 1u : 0u;
        beyond += d > 2 ? 1u : 0u;
        largest = std::max(largest, d);
        const bool on = a[i] != 0 || a[i + 1] != 0 || a[i + 2] != 0;
        lit += on ? 1u : 0u;
        if (on && (i / 4) % 1280 >= 640)
            ++lit_right;
    }
    std::printf("HUD look: %zu pixels drawn on D3D12; D3D11 differs in %zu (largest %d / 255, %zu beyond 2)\n", lit,
                differing, largest, beyond);
    check(lit > 20'000u, "the HUD is visible (its panel and text cover a part of the picture)");
    check(lit_right == 0u, "the picture's right half is untouched");
    check(beyond == 0u, "D3D11 draws the HUD as D3D12 does (no pixel more than 2 / 255 apart)");
}

}  // namespace

int main() {
    gpu_samples(GraphicsApi::D3D12);
    gpu_samples(GraphicsApi::D3D11);
    hud_look();
    std::printf("perf_hud_backend_tests: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
