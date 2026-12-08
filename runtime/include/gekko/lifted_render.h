#pragma once

// The game's rendering in the SHADOW_RENDER_LIFTED build (docs/lift-20261006/R2_DRIVER.md 4.2, 4.3): the native
// renderer (runtime/lift/render), the hand-over of frames from the game thread to the UI thread, and the R2
// scaffolding the lowered RenderWare driver sites call (runtime/scaffold/rw_driver).
//
//   * Game thread: the lowered sites describe each frame; the present's display-copy site pushes the frame packet
//     into a bounded queue that never makes the game wait (older unrendered packets are dropped). Textures and
//     meshes are created on this thread while the game loads; the renderer guards its own tables.
//   * UI thread: owns the window, its messages and the swap chain; takes the newest packet and renders it.
//
// The interface carries no graphics-API type, so the launcher compiles without the renderer's headers.

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "gekko/display_geometry.h"  // GraphicsApiChoice

namespace gekko {

class Cpu;
class HudListener;
namespace assets {
class AssetSystem;
}

// Far World Stage Scene (docs/visibility-layer/W1_NOTES.md): the whole stage's land built natively in the loading
// screen and kept for the stage (no budget, no eviction). Off by default (--far-world turns it on).
struct FarWorldSettings {
    bool enabled = false;
    unsigned workers = 0;  // the scene's build threads; 0: far_world::default_workers()
};

struct LiftedRenderOptions {
    bool warp = false;         // the software rasterizer (deterministic; headless gates)
    bool debug_layer = false;  // the D3D12 debug layer
    bool vsync = true;
    bool collect_timing = false;  // opt-in CPU-side wall-time observations; no GPU queries
    // Each view's picture framed with the game camera's own horizontal extent (the game's framing) instead of square
    // pixels from its vertical extent (docs/boundary-20261007/DESIGN.md: render/view.h Framing).
    bool game_framing = false;
    // G10 (HW_REPORT N.2): the size the R2 renderer renders at (--render-width / --render-height, display.cfg
    // render_width / render_height); 0: the window's size. Both given: exactly that size - the host makes the
    // game-visible output that size, so the camera, culling and HUD take its aspect (docs/RESOLUTION_AUDIT.md). One
    // given, or an output of another aspect (an input tape's recorded output): aspect-locked to the output - the
    // height is kept and the width follows the output's aspect (a width alone keeps the width). Presented fitted into
    // the window (bars when the shapes differ).
    std::uint32_t render_width = 0;
    std::uint32_t render_height = 0;
    // Image quality at start (display.cfg msaa / anisotropy; changed live by set_msaa / set_anisotropy): the scene's
    // sample count (1 = single-sample) and the anisotropic level of the game's filtered textures (1 = Off).
    std::uint32_t msaa_samples = 4;
    std::uint32_t anisotropy = 16;
    // The graphics API asked (display.cfg graphics_api, SHADOW_GRAPHICS_API, --graphics-api). dx11: Direct3D 11 only.
    // auto and dx12: Direct3D 12, and Direct3D 11 in the same process when Direct3D 12 cannot start (said on stderr
    // and in graphics_api_fallback; dx12 too, so a setting this PC cannot run never stops the game at every start).
    GraphicsApiChoice graphics_api = GraphicsApiChoice::Auto;
};

// Frames written to PNG files: the first frame the game finished at or after `first_frame`, then every `stride`
// frames, `count` in all (a count above 1 numbers the files). Rendered at `width` x `height` whatever the window.
struct LiftedCapture {
    std::string path;
    std::uint64_t first_frame = 0;
    std::uint64_t stride = 0;
    std::uint64_t count = 1;
    std::uint32_t width = 1280;
    std::uint32_t height = 720;
};

class LiftedRender {
public:
    LiftedRender();
    ~LiftedRender();
    LiftedRender(const LiftedRender&) = delete;
    LiftedRender& operator=(const LiftedRender&) = delete;

    // Creates the device and the renderer and installs the scaffolding the lowered sites reach. Before guest code
    // runs.
    bool start(const LiftedRenderOptions& options, std::string* error);
    // pf-load (GEKKO_PF_LOAD_RENDER_EARLY, default on; =0 does nothing): begins start()'s device and renderer creation
    // on a host thread, before the asset mount. The next start() waits for it and takes it over when its options make
    // the same renderer (msaa, anisotropy, WARP, debug layer, the graphics API asked - not the one a fallback ended
    // on), else creates the renderer itself as before; its result, error text (a Direct3D 11 fallback included) and
    // everything after the creation are start()'s own, at start()'s place. A creation never taken over ends with the
    // process.
    static void start_early(const LiftedRenderOptions& options);
    // Waits for the creation start_early() began, if it is still running. For the caller's early error returns:
    // the creation thread must end while the program is still inside main. Left to the static's destructor, the join
    // runs under the C runtime's exit lock, and a creation thread that reaches a function-local static at that moment
    // (its atexit registration needs the same lock) never finishes: the process stays alive after its error message.
    static void settle_early();
    // After the game thread has stopped: uninstalls the scaffolding and releases the device.
    void stop();
    // The listener for System's 2D identity announcements (the scaffolding lays the 2D out with them); null before
    // start().
    HudListener* hud_listener() noexcept;
    // The fade-in of models that appear inside the view (gekko/appear_fade.h): its length in game ticks, 0 = off.
    // After start().
    void set_fade_in_ticks(std::uint64_t ticks) noexcept;
    // VISetBlack: the source of "the game has the display black" (NativeVideo::black_requested); a finished frame is
    // then shown black. After start().
    void set_display_blank(std::function<bool()> source);
    // The far-object proxies (docs/DRAW_DISTANCE.md): 1 = the original, none; above 1, to that many times each layout
    // entry's authored range; 8 and up, wherever the projected-size rule allows. After start().
    void set_draw_distance(float range_scale) noexcept;
    // Far World (--far-world, docs/far-world/WC_NOTES.md): the host render distance (infinite reverse-Z far, the
    // stage's horizon, host views for culling) and the fog as thin haze with erratum E5. Off: the original picture.
    // SHADOW_ERRATA_E5=0 / SHADOW_ERRATA=0 keep the guest's fog colour and planes; SHADOW_ERRATA_E5=1 turns E5 on
    // without Far World. After start(), before the game runs.
    void set_far_world(bool on) noexcept;
    // Far World W-A (docs/far-world/WA_NOTES.md): the world cache reads the stage's archives through `assets` (the mounted game files; any thread)
    // and draws the whole stage's landscape. Nothing at all happens while `settings.enabled` is false. After start(),
    // before the game runs. Its telemetry joins the performance HUD's overlay (left side) and the exit report.
    void set_far_world_cache(const FarWorldSettings& settings, assets::AssetSystem* assets);
    // The effect layer switches (docs/EFFECTS_INVENTORY.md "Layer switches"): `off` a comma list of layer names
    // switched off, `solo` one layer drawn alone (empty: none), `isolate` a solo without the world. False and `error`
    // for an unknown name. Any time; the window's keys change them too (effect_layer_keys, UI thread).
    bool set_effect_layers(const std::string& off, const std::string& solo, bool isolate, std::string* error);
    std::string effect_layers() const;
    static std::string effect_layer_names();  // every layer's name, comma separated
    void effect_layer_keys(unsigned keys);
    // The old FPS counter's switch: on = the performance HUD's basic mode when it is off (Num * steps through the modes).
    void set_fps_counter(bool on);
    // The performance HUD (docs/re/independent-frame/PERFORMANCE_HUD.md), on both renderers: its settings from `path`
    // (perf_hud.cfg; a missing file leaves the defaults) and, when not empty, `mode` (off | basic | detailed | engine)
    // over the file's. `display_switch` (display.cfg perf_hud, the Settings program's "Performance HUD"): on = the
    // file's mode when it names one that is not off, else detailed; used only when `mode` is empty. After start().
    // False and `error` for a file or mode that cannot be read.
    bool load_perf_hud(const std::string& path, const std::string& mode, bool display_switch, std::string* error);
    // The display.cfg switch changed while the game runs (UI thread): on as above, off = off.
    void set_perf_hud_switch(bool on);
    // UI thread: V-Sync from the next present (the swap chain allows tearing whenever the system does, so either mode
    // presents without recreating it).
    void set_vsync(bool on) noexcept;
    // Independent frame (docs/re/independent-frame/; UI thread). Off - the default, and the reference every exact gate
    // runs: one picture per game frame, the newest (present_newest as it always was). On: the UI thread draws
    // pictures at its own rate - the display's with V-Sync, `rate_hz` when above 0, else as fast as the GPU takes
    // them - each showing the game between its last two frames (render/frame_interp.h, render/frame_timeline.h), one
    // game frame behind. The game thread, its clock, its input and its audio are not touched by the choice: the game
    // makes the same packets at the same game ticks either way. The phase lock rests while it is on (the game clock
    // is not steered by the display).
    void set_independent(bool on, double rate_hz) noexcept;
    bool independent() const noexcept;
    struct IndependentStats {
        std::uint64_t game_frames = 0;       // packets taken from the game
        std::uint64_t game_frames_skipped = 0;  // ... game frames never taken (the renderer was slower than the game)
        std::uint64_t iterations = 0;        // calls of present_newest in this mode
        std::uint64_t idle = 0;              // ... that drew nothing (no new frame and the newest already shown as it is)
        std::uint64_t pictures = 0;          // pictures recorded, submitted and presented
        std::uint64_t between = 0;           // ... of them, states strictly between two game frames
        std::uint64_t at_frame = 0;          // ... states that are a game frame as the game made it
        std::uint64_t repeats = 0;           // ... the same game frame drawn again (SHADOW_IF_REPEAT only)
        std::uint64_t history_commits = 0;   // pictures that advanced the views' histories (one per game frame)
        std::uint64_t cuts = 0;              // pairs shown as B: a camera cut, a black or re-boxed frame
        std::uint64_t breaks = 0;            // pairs shown as B: the timeline was not continuous (a stall, a load)
        std::uint64_t keyed = 0, followed = 0, still = 0, snapped = 0, bones = 0, cameras = 0;  // sums over the pairs
        double alpha_sum = 0.0;              // over the pictures
        double age_sum_ms = 0.0;             // newest game frame's age when a picture was started, over the pictures
        double build_sum_ms = 0.0;           // CPU time making the pictures' packets (copy + placement)
        double pair_sum_ms = 0.0;            // CPU time pairing packets (once per game frame)
        float largest_object_step = 0.0f, largest_camera_step = 0.0f, smallest_camera_turn_cos = 1.0f;
        // Particles, over the pairs (render/frame_interp.h InterpStats).
        std::uint64_t particles = 0, particles_tagged = 0, particles_followed = 0, particles_still = 0;
        std::uint64_t particles_born = 0, particles_reused = 0, particles_placed = 0, particle_batches = 0;
        float largest_particle_step = 0.0f;
        // World-space immediate draws with a key (trails, beams), over the pairs.
        std::uint64_t immediates = 0, immediates_followed = 0, immediates_still = 0, immediates_snapped = 0;
        std::uint64_t immediate_vertices = 0;
        // ... the shown-as-B ones by cause: new key, another draw count, grown, shrunk, restyled, a vertex placed.
        std::uint64_t immediates_new = 0, immediates_recount = 0, immediates_grown = 0, immediates_shrunk = 0;
        std::uint64_t immediates_restyled = 0, immediates_placed = 0;

        float largest_immediate_step = 0.0f;
    };
    IndependentStats independent_stats() const;
    // MSAA and anisotropic filtering, live (any thread; the renderer takes them at its next frame, render/renderer.h).
    void set_msaa(std::uint32_t samples) noexcept;
    void set_anisotropy(std::uint32_t level) noexcept;
    std::uint32_t msaa_active() const noexcept;
    std::uint32_t anisotropy_active() const noexcept;
    std::uint32_t msaa_supported_mask() const noexcept;  // bit n: 2^n samples supported
    std::string msaa_note() const;
    // The graphics API the renderer runs on after start() (D3D12 or D3D11, never Auto), and why it is not the one asked
    // (LiftedRenderOptions::graphics_api; empty when it is).
    GraphicsApiChoice graphics_api_active() const noexcept;
    std::string graphics_api_fallback() const;
    std::uint64_t far_proxy_draws() const noexcept;
    // How many models have faded in so far.
    std::uint64_t fade_ins() const noexcept;
    // The lifted build's native owners (extract/native-owners-r2.txt) on `cpu`. After start(), before guest code runs.
    void install_owners(Cpu& cpu);

    // The game-visible output size (HW_REPORT J, F1-F3): the aspect the driver's screen tests, 2D layout and lens
    // flare lay out for - the same output System::display() gives the native frustum. The host sets both together,
    // before the game runs and then only at host services (a window's resize is latched there, a tape's output
    // records are applied there), so the game sees the output change at a game tick a replay reproduces. Neither the
    // window (attach / resize) nor a capture request changes it.
    void set_output_aspect(std::uint32_t width, std::uint32_t height);
    // The aspect the game logic's on-screen test uses (gekko/gameplay_aspect.h); 0 = the output's (live play).
    void set_logic_aspect(float aspect);
    // The physical render size in use (set_output_aspect's result); 0 x 0 when none is asked (the window's size).
    std::uint32_t render_width() const noexcept;
    std::uint32_t render_height() const noexcept;
    // The render size asked (LiftedRenderOptions::render_width / render_height) while the game runs, for the current
    // output; the same thread as set_output_aspect (the host services). 0 x 0: the window's size.
    void set_render_size(std::uint32_t width, std::uint32_t height);
    // The picture's exact aspect (gekko/display_geometry.h DisplayGeometry::aspect): where the render size is placed
    // in the back buffer. The host sets it with the render size.
    void set_present_aspect(double aspect);
    // Why the render size in use is not the one asked (the GPU's memory), empty when it is.
    std::string render_note() const;

    // Before the game runs. The capture's size is its picture's only; the game's output is set_output_aspect's.
    void request_capture(const LiftedCapture& capture);
    // Without a window: the requested captures are rendered as the game finishes those frames (the exact frames).
    void start_headless();

    // UI thread: the swap chain's size (the picture), not the game-visible output (set_output_aspect).
    bool attach(void* hwnd, std::uint32_t width, std::uint32_t height, std::string* error);
    bool resize(std::uint32_t width, std::uint32_t height, std::string* error);
    // UI-thread observation of an attempted render. A timeout is not a frame.
    // Durations are CPU-side wall time (including waits), never GPU execution.
    struct PresentationSample {
        bool attempted = false, success = false, has_interval = false;
        std::uint64_t index = 0, packet_tick = 0, game_ticks = 0;
        std::uint64_t packet_wait_ns = 0, capture_ns = 0, render_present_ns = 0;
        double interval_ms = 0.0;
        std::chrono::steady_clock::time_point finished_at{};
    };
    // Waits up to `wait` for a frame and renders the newest. False only on a renderer failure.
    bool present_newest(std::chrono::milliseconds wait, std::string* error,
                        PresentationSample* sample = nullptr);

    struct Telemetry {
        std::uint64_t presents = 0, attempts = 0, failures = 0;
        std::uint64_t packet_wait_ns = 0, capture_ns = 0, render_present_ns = 0;
        std::uint64_t packets = 0, dropped = 0, pending = 0;
        std::uint64_t draws_last = 0, textures = 0, meshes = 0;
        std::uint64_t skipped_draws = 0, resource_failures = 0;
    };
    // Any thread: coherent presentation totals; independently synchronized
    // queue and resource observations. Does not take the renderer's GPU lock.
    Telemetry telemetry() const;
    // After stop/join: actual presentation counters and histogram bounds.
    std::string presentation_json() const;

    // Counters of the scaffolding, the hand-over and the renderer, as report lines.
    std::string report_text() const;

    // ---- the development link (docs/comparator/README.md) ----
    // Any thread: write the first frame the game finishes at or after `frame` (a packet tick, next_frame()) to `path`
    // (PNG) at width x height, replacing a pending request. Windowed, the frame is captured just before it is
    // presented and without committing the views' histories, so the present is the frame it would have been.
    void arm_capture(const std::string& path, std::uint64_t frame, std::uint32_t width, std::uint32_t height);
    // The same for the first frame the game finishes at or after game tick `game_tick` (the game clock is the one
    // both builds of a comparison share; their frame counters differ).
    void arm_capture_at_tick(const std::string& path, std::uint64_t game_tick, std::uint32_t width,
                             std::uint32_t height);
    struct CaptureResult {
        std::uint64_t written = 0;   // captures written by this process
        std::uint64_t frame = 0;     // the newest one's packet tick
        std::uint64_t game_ticks = 0;  // ... and the game tick its frame was finished at
        std::string path;            // ... and file
        std::string error;           // the newest failure, if any
        bool pending = false;        // a request not served yet
    };
    CaptureResult capture_result() const;
    // Game thread: the packet tick of the frame the game will finish next.
    std::uint64_t next_frame() const;
    // The lifted renderer's savestate block (gekko/savestate.h RendererStateHooks): the driver's state RenderWare
    // observes; after a load the driver's handles and the views' histories are dropped. Game thread.
    void save_state(std::vector<std::uint8_t>& out) const;
    bool load_state(const std::uint8_t*& cursor, const std::uint8_t* end);
    void on_state_loaded();
    void own_words(std::vector<std::uint32_t>& out) const;
    bool frame_open() const;

private:
    bool present_independent(std::chrono::milliseconds wait, std::string* error, PresentationSample* sample);
    struct Impl;
    struct Early;
    static Early& early();
    std::unique_ptr<Impl> impl_;
};

}  // namespace gekko
