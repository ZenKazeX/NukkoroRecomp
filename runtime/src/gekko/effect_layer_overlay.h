#pragma once

// What the UI thread draws over the picture, into the presented packet only, after its captures were taken (a
// capture shows the game, never the overlay - except the two diagnostics named at overlay_in_captures):
//   * the effect layer list (docs/EFFECTS_INVENTORY.md "Layer switches"): F6 shows it, the keys
//     gekko/effect_layer_keys.h names (the numeric keypad) edit render/effect_layers.h's switches; while hidden and a
//     switch is set, one status line says what is not drawn;
//   * the performance HUD (docs/re/independent-frame/PERFORMANCE_HUD.md; src/gekko/perf_hud.cpp): off, basic,
//     detailed, engine diagnostics. Num * steps through the modes. Top left by default (user 2026-11-25).
//   * Far World's telemetry line (set_side_text) on the left, under the HUD, while the HUD is on.
// Everything here is drawn into the packet as canvas-space immediate draws (panels, glyphs, graph lines), which both
// renderers draw the same way: the HUD has no backend code of its own except the GPU timers (render/gpu_time.h).

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "render/frame.h"

namespace shadow::render {
class Renderer;
}

namespace gekko {

enum class PerfHudMode : std::uint8_t { Off, Basic, Detailed, Engine };

// perf_hud.cfg beside display.cfg (key = value lines; '#' comments), every key optional.
struct PerfHudConfig {
    PerfHudMode mode = PerfHudMode::Off;   // mode = off | basic | detailed | engine
    int corner = 0;                        // position = top-left (default, user 2026-11-25) | top-right | bottom-left | bottom-right
    float opacity = 0.80f;                 // opacity = 0.2 .. 1 (the panel behind the text)
    // The defaults are a fifth under the first build's 1.0 / 300 / 40 (user 2026-11-25: a bit smaller, still readable).
    float text_scale = 0.8f;               // text_size = 0.6 .. 2.5 (1: 18 of the picture's 720 height units a line)
    float graph_width = 240.0f;            // graph_width = 120 .. 900, in 720ths of the picture's height
    float graph_height = 32.0f;            // graph_height = 20 .. 200
    float history_s = 8.0f;                // history = 1 .. 120 seconds across a graph
    float window_s = 10.0f;                // window = 1 .. 60 seconds of samples behind the statistics
    float text_hz = 8.0f;                  // text_rate = 1 .. 60 refreshes of the numbers a second
    float graph_hz = 60.0f;                // graph_rate = 5 .. 240 redraws of the graphs a second
    float frame_time_top_ms = 0.0f;        // frame_time_scale = auto | <ms>: the frame-time graph's top
    bool reference[7] = {true, true, true, true, true, true, true};  // reference_lines = 60,120,144,240,360,480,1000 | none
    bool mode_set = false;                 // the file named a mode (the display.cfg switch then keeps it)
};
// False and `error` for a line that cannot be read; a missing file is not an error (the defaults stay).
bool load_perf_hud_config(const std::string& path, PerfHudConfig* config, std::string* error);
bool parse_perf_hud_mode(const std::string& text, PerfHudMode* mode);
const char* perf_hud_mode_name(PerfHudMode mode) noexcept;

// One game frame handed over by the game thread (both presentation modes; headless: one seen by the frame observer).
struct PerfTick {
    std::int64_t pushed_ns = 0;          // steady clock, the hand-over
    std::uint64_t frame = 0;             // FramePacket::tick
    std::uint64_t game_ticks = 0;        // the game clock (40.5 MHz)
    std::uint64_t game_cpu_cycles = 0;   // the game thread's cycle count at the hand-over; 0: not probed
    double pair_ms = -1.0;               // CPU time pairing it with the frame before (independent mode); < 0: none
};
// One picture recorded, submitted and presented (headless: one game frame, rendered only when it is captured).
struct PerfPicture {
    std::int64_t now_ns = 0;             // steady clock, Present returned
    std::uint64_t render_cpu_cycles = 0; // the UI thread's cycles spent on this picture (build + record + present)
    double slot_wait_ms = -1.0, credit_wait_ms = 0, present_ms = 0;  // slot_wait_ms < 0: the backend has none
    double gpu_ms = 0;                   // the newest completed frame's GPU time
    std::uint64_t gpu_completed = 0;     // frames whose GPU time has been read
    std::uint64_t gpu_rejected = 0;      // timestamp pairs refused (disjoint, reversed)
    bool gpu_timed = false;
    std::uint32_t render_width = 0, render_height = 0, output_width = 0, output_height = 0;
    double alpha = 1.0, age_ms = 0.0, build_ms = -1.0;  // independent mode; build_ms < 0: none
    enum class Kind : std::uint8_t { Frame, Between, Repeat } kind = Kind::Frame;
};
// What changes rarely; asked for when the numbers are refreshed.
struct PerfStatus {
    bool independent = false, vsync = true, headless = false;
    double cap_hz = 0.0;                 // 0: none
    const char* api = "";                // the graphics API drawing (render::graphics_api_name)
    std::uint64_t queue_pushed = 0, queue_dropped = 0, queue_pending = 0;
    std::uint64_t cuts = 0, breaks = 0, game_frames_skipped = 0;
    bool vram_known = false;
    std::uint64_t vram_usage = 0, vram_budget = 0;
};

class EffectLayerOverlay {
public:
    EffectLayerOverlay();
    ~EffectLayerOverlay();
    // UI thread: the window's fresh effect keys (gekko/effect_layer_keys.h bits).
    void keys(unsigned keys);
    // UI thread, right before the packet is rendered: appends the overlay view when there is something to show.
    // `capture`: the packet is a capture's (overlay_in_captures): the HUD only with SHADOW_PERF_HUD_CAPTURES=1.
    void append(shadow::render::FramePacket& packet, shadow::render::Renderer& renderer, std::uint32_t output_width,
                std::uint32_t output_height, bool capture = false);
    // The old FPS counter's switch (display.cfg fps_counter, --fps-counter): on = the HUD's basic mode when it is off.
    void set_fps_counter(bool on);
    // Lines shown on the LEFT side, under the HUD, while the HUD is on (Far World's telemetry, docs/far-world/
    // WA_NOTES.md): `source` is asked once per overlay, from the thread that appends it. Unset: nothing.
    void set_side_text(std::function<std::string()> source) { side_text_ = std::move(source); }
    // Captures normally never carry the overlay. They do while the HUD is on and (a) Far World's telemetry is set (its
    // evidence captures) or (b) SHADOW_PERF_HUD_CAPTURES=1 (the HUD's own headless look check; the HUD is drawn then).
    bool overlay_in_captures() const;

    // ---- the performance HUD (UI thread; headless: the game thread, which then draws the captures) ----
    void set_perf_config(const PerfHudConfig& config);
    void set_perf_mode(PerfHudMode mode);
    PerfHudMode perf_mode() const noexcept { return perf_config_.mode; }
    const PerfHudConfig& perf_config() const noexcept { return perf_config_; }
    // True while the HUD shows figures that need the engine's probes (detailed, engine): the caller then times its
    // pictures (Renderer::set_frame_costs) and the game thread stamps its frames (render/perf_probe.h).
    bool perf_probing() const noexcept { return perf_config_.mode >= PerfHudMode::Detailed; }
    bool perf_sampling() const noexcept { return perf_config_.mode != PerfHudMode::Off; }
    void perf_tick(const PerfTick& tick);
    void perf_picture(const PerfPicture& picture);
    // True when the numbers are about to be refreshed: the caller then gives the status.
    bool perf_wants_status(std::int64_t now_ns) const noexcept;
    void perf_status(const PerfStatus& status);
    // The HUD's own cost so far: CPU time spent in its feeds and its drawing, and the vertices it adds per picture.
    struct PerfCost {
        double feed_ms_sum = 0.0, draw_ms_sum = 0.0;
        std::uint64_t feeds = 0, pictures = 0, vertices_last = 0;
        std::uint64_t gpu_samples = 0, gpu_rejected = 0;  // GPU-time samples taken / refused by the timer
    };
    PerfCost perf_cost() const noexcept;

    static void put_text(std::vector<shadow::render::ImmediateVertex>& out, float x, float y, const char* text,
                         std::uint32_t colour, float scale);
    static float text_advance(float scale) noexcept;
    static float text_line(float scale) noexcept;

private:
    struct Perf;
    bool font(shadow::render::Renderer& renderer);
    void text(float x, float y, const std::string& line, std::uint32_t colour);
    void box(float x0, float y0, float x1, float y1, std::uint32_t colour);
    // Draws the HUD into panels_ / glyphs_ / lines_; returns the canvas y under its panel (0: nothing drawn).
    float perf_draw(std::int64_t now_ns, float canvas_width, std::uint32_t output_height);

    bool visible_ = false;
    PerfHudConfig perf_config_;
    std::unique_ptr<Perf> perf_;
    bool hud_in_captures_ = false;  // SHADOW_PERF_HUD_CAPTURES=1 (read once at construction)
    std::function<std::string()> side_text_;
    std::uint32_t cursor_ = 1;  // a layer (EffectLayer), never None
    bool font_tried_ = false;
    shadow::render::TextureHandle font_;
    // The atlas: 16 x 6 cells of the printable ASCII from ' ', each kCell wide and kRow high.
    std::vector<shadow::render::ImmediateVertex> glyphs_;
    std::vector<shadow::render::ImmediateVertex> panels_;
    std::vector<shadow::render::ImmediateVertex> lines_;  // the HUD's graph strokes (line list)
};

}  // namespace gekko
