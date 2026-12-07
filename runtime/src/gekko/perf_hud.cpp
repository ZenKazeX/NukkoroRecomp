// The performance HUD (docs/re/independent-frame/PERFORMANCE_HUD.md): EffectLayerOverlay's perf_* members.
//
// Samples arrive at their own rates - one per game frame (perf_tick), one per presented picture (perf_picture) - and
// go into preallocated stores (perf_stats.h). The numbers are formatted and the graphs' vertices rebuilt at their own,
// lower rates (text_rate, graph_rate); between refreshes a picture costs the two feeds and a copy of the cached
// vertices. Nothing here reads the guest, waits on anything or allocates once the stores exist.
//
// Units and sources (every figure on the HUD comes from one of these; none is estimated):
//   frame time        steady clock, Present's return to Present's return (the UI thread; not the display's refresh)
//   game CPU / tick   the game thread's own cycle count (QueryThreadCycleTime) between two hand-overs, divided by the
//                     TSC's rate measured against the steady clock; one value per GAME FRAME, never per picture
//   render CPU        the UI thread's cycle count across one picture (build, record, submit, present)
//   GPU time          two GPU timestamps per frame, read back later without a stall: Direct3D 12
//                     (render/hud_gpu_timer.h) and Direct3D 11 (render_d3d11/d3d11_hud_gpu_timer.h, with a disjoint
//                     query) by the same rules (render/gpu_time.h); a refused pair is counted, never shown
//   GPU busy          sum of those GPU times per second of wall time: this process's frames only
//   late hand-overs   a game frame handed over more than 1 ms after its place on the game clock's grid
//
// Everything here is shared by both renderers: the HUD reaches the backend only through render::Renderer's
// set_frame_costs / frame_cost / video_memory (lifted_render.cpp) and draws through the packet's canvas immediates.

#include "src/gekko/effect_layer_overlay.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "render/perf_probe.h"
#include "src/gekko/perf_stats.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>
#include <psapi.h>
#endif

namespace gekko {

namespace render = shadow::render;

namespace {

constexpr std::uint32_t rgba(std::uint32_t r, std::uint32_t g, std::uint32_t b, std::uint32_t a) {
    return r | (g << 8) | (b << 16) | (a << 24);
}
constexpr std::uint32_t kLabel = rgba(150, 158, 170, 255);
constexpr std::uint32_t kWhite = rgba(240, 242, 245, 255);
constexpr std::uint32_t kGreen = rgba(90, 230, 110, 255);
constexpr std::uint32_t kCyan = rgba(90, 215, 255, 255);
constexpr std::uint32_t kYellow = rgba(255, 215, 70, 255);
constexpr std::uint32_t kMagenta = rgba(240, 110, 240, 255);
constexpr std::uint32_t kRed = rgba(255, 70, 70, 255);
constexpr std::uint32_t kRule = rgba(255, 255, 255, 38);
constexpr std::uint32_t kReference = rgba(255, 255, 255, 70);

constexpr double kNsPerGameTick = 1e9 / 40500000.0;
constexpr double kLateMs = 1.0;

struct ReferenceLine {
    float ms;
    const char* label;
};
constexpr ReferenceLine kReferences[7] = {{16.667f, "60"}, {8.333f, "120"}, {6.944f, "144"}, {4.167f, "240"},
                                          {2.778f, "360"}, {2.083f, "480"}, {1.000f, "1000"}};

std::int64_t steady_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void fill(std::vector<render::ImmediateVertex>& out, float x0, float y0, float x1, float y1, std::uint32_t colour) {
    const render::ImmediateVertex a{{x0, y0, 0}, colour, {0, 0}}, b{{x1, y0, 0}, colour, {0, 0}},
        c{{x1, y1, 0}, colour, {0, 0}}, d{{x0, y1, 0}, colour, {0, 0}};
    out.insert(out.end(), {a, b, c, a, c, d});
}

std::string trimmed(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n"), last = s.find_last_not_of(" \t\r\n");
    return first == std::string::npos ? std::string() : s.substr(first, last - first + 1);
}

}  // namespace

const char* perf_hud_mode_name(PerfHudMode mode) noexcept {
    switch (mode) {
    case PerfHudMode::Basic: return "basic";
    case PerfHudMode::Detailed: return "detailed";
    case PerfHudMode::Engine: return "engine";
    default: return "off";
    }
}

bool parse_perf_hud_mode(const std::string& text, PerfHudMode* mode) {
    for (const PerfHudMode m : {PerfHudMode::Off, PerfHudMode::Basic, PerfHudMode::Detailed, PerfHudMode::Engine})
        if (text == perf_hud_mode_name(m)) {
            *mode = m;
            return true;
        }
    if (text == "diagnostics") {
        *mode = PerfHudMode::Engine;
        return true;
    }
    return false;
}

bool load_perf_hud_config(const std::string& path, PerfHudConfig* config, std::string* error) {
    std::ifstream in(path);
    if (!in)
        return true;  // no file: the defaults
    const auto fail = [&](int number, const std::string& why) {
        if (error != nullptr)
            *error = path + " line " + std::to_string(number) + ": " + why;
        return false;
    };
    std::string line;
    for (int number = 1; std::getline(in, line); ++number) {
        if (const auto hash = line.find('#'); hash != std::string::npos)
            line.erase(hash);
        line = trimmed(line);
        if (line.empty())
            continue;
        const auto equals = line.find('=');
        if (equals == std::string::npos)
            return fail(number, "expected key = value");
        const std::string key = trimmed(line.substr(0, equals)), value = trimmed(line.substr(equals + 1));
        const auto number_in = [&](float low, float high, float* out) {
            char* end = nullptr;
            const float v = std::strtof(value.c_str(), &end);
            if (end == value.c_str() || *end != '\0' || !(v >= low && v <= high))
                return false;
            *out = v;
            return true;
        };
        bool ok = true;
        if (key == "mode") {
            ok = parse_perf_hud_mode(value, &config->mode);
            config->mode_set = ok;
        } else if (key == "position") {
            static const char* const names[4] = {"top-left", "top-right", "bottom-left", "bottom-right"};
            ok = false;
            for (int i = 0; i < 4; ++i)
                if (value == names[i]) {
                    config->corner = i;
                    ok = true;
                }
        } else if (key == "opacity") {
            ok = number_in(0.2f, 1.0f, &config->opacity);
        } else if (key == "text_size") {
            ok = number_in(0.6f, 2.5f, &config->text_scale);
        } else if (key == "graph_width") {
            ok = number_in(120.0f, 900.0f, &config->graph_width);
        } else if (key == "graph_height") {
            ok = number_in(20.0f, 200.0f, &config->graph_height);
        } else if (key == "history") {
            ok = number_in(1.0f, 120.0f, &config->history_s);
        } else if (key == "window") {
            ok = number_in(1.0f, 60.0f, &config->window_s);
        } else if (key == "text_rate") {
            ok = number_in(1.0f, 60.0f, &config->text_hz);
        } else if (key == "graph_rate") {
            ok = number_in(5.0f, 240.0f, &config->graph_hz);
        } else if (key == "frame_time_scale") {
            if (value == "auto")
                config->frame_time_top_ms = 0.0f;
            else
                ok = number_in(0.05f, 2000.0f, &config->frame_time_top_ms);
        } else if (key == "reference_lines") {
            for (bool& r : config->reference)
                r = false;
            if (value != "none") {
                std::stringstream list(value);
                std::string item;
                while (ok && std::getline(list, item, ',')) {
                    item = trimmed(item);
                    bool found = false;
                    for (int i = 0; i < 7; ++i)
                        if (item == kReferences[i].label) {
                            config->reference[i] = true;
                            found = true;
                        }
                    ok = found;
                }
            }
        } else {
            return fail(number, "unknown key '" + key + "'");
        }
        if (!ok)
            return fail(number, "invalid value for " + key + ": '" + value + "'");
    }
    return true;
}

struct EffectLayerOverlay::Perf {
    // ---- samples ----
    perf::SampleRing frame_ms, render_cpu_ms, gpu_ms, game_cpu_ms, tick_ms;
    perf::ColumnGraph g_frame, g_fps, g_game, g_render, g_gpu;
    perf::Rate ticks, pictures, gpu_done, between, repeats;
    std::int64_t last_picture_ns = 0, last_tick_ns = 0;
    std::uint64_t last_game_cycles = 0, last_gpu_completed = 0;
    std::uint64_t last_frame = 0;
    // The game clock's grid in wall time (a filtered offset, as render/frame_timeline.h keeps it).
    bool have_offset = false;
    double offset_ns = 0.0;
    double lateness_ms = 0.0;      // the newest hand-over's
    double period_ms = 0.0;        // one game frame of the newest pair, from the game clock
    std::uint64_t late = 0;        // hand-overs more than kLateMs late, since the HUD was switched on
    // TSC rate (cycles per ms), measured against the steady clock from the first sample on.
    std::uint64_t tsc0 = 0;
    std::int64_t tsc0_ns = 0;
    double cycles_per_ms = 0.0;
    // The newest picture's independent figures and the costs.
    PerfPicture picture;
    double pair_ms = 0.0, build_ms = 0.0;
    bool have_pair = false, have_build = false;
    PerfStatus status;
    std::uint64_t dropped_at_refresh = 0;
    std::int64_t dropped_refresh_ns = 0;
    double dropped_per_s = 0.0;
    // Process and system load, sampled when the numbers are refreshed.
    std::uint64_t proc_cpu_100ns = 0, sys_idle_100ns = 0, sys_total_100ns = 0;
    std::int64_t load_ns = 0;
    double proc_cpu_percent = 0.0, sys_cpu_percent = 0.0;
    double ram_private_mb = 0.0, ram_working_mb = 0.0;
    unsigned processors = 1;
    // ---- what is drawn, rebuilt at its own rate ----
    perf::SampleRing::Summary s_frame, s_render, s_gpu, s_game, s_tick;
    double fps_now = 0.0, tick_hz = 0.0, picture_hz = 0.0, gpu_hz = 0.0, between_hz = 0.0, repeat_hz = 0.0;
    std::int64_t text_ns = 0, graph_ns = 0;
    unsigned summary_turn = 0;
    bool status_due = true;
    std::size_t columns = 0;
    float history_s = 0.0f;
    // The graphs' layout. Laid out when the stores are made (kDefaultColumns: what any output of 720 lines or more
    // gets), so the samples fed before the first picture is drawn are kept; laid out again - and emptied - only when
    // the output's size gives another column count or the history changes. (Laid out at the first draw instead, every
    // sample fed before it was wiped: graphs empty, "max 0.000", until new samples came.)
    static constexpr std::size_t kDefaultColumns = 256;
    void layout_graphs(std::size_t new_columns, float new_history_s) {
        if (new_columns == columns && new_history_s == history_s)
            return;
        columns = new_columns;
        history_s = new_history_s;
        const auto history = static_cast<std::int64_t>(new_history_s * 1e9f);
        for (perf::ColumnGraph* g : {&g_frame, &g_fps, &g_game, &g_render, &g_gpu})
            g->configure(new_columns, history);
        graph_ns = 0;
    }
    float layout_width = 0.0f;
    std::uint32_t layout_output_height = 0;
    std::vector<render::ImmediateVertex> text_glyphs, text_panels, graph_glyphs, graph_panels, graph_lines;
    PerfCost cost;
    std::int64_t switched_on_ns = 0;

    Perf() {
        text_glyphs.reserve(6u * 2048u);
        text_panels.reserve(6u * 64u);
        graph_glyphs.reserve(6u * 512u);
        graph_panels.reserve(6u * 256u);
        graph_lines.reserve(4u * 6u * perf::ColumnGraph::kMaxColumns);
#if defined(_WIN32)
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        processors = std::max<unsigned>(info.dwNumberOfProcessors, 1u);
#endif
    }

    double cycles_to_ms(std::uint64_t cycles) const { return cycles_per_ms > 0.0 ? cycles / cycles_per_ms : 0.0; }

    void calibrate(std::int64_t now_ns) {
#if defined(_WIN32)
        const std::uint64_t tsc = __rdtsc();
        if (tsc0 == 0u) {
            tsc0 = tsc;
            tsc0_ns = now_ns;
        } else if (now_ns - tsc0_ns > 50'000'000) {
            cycles_per_ms = static_cast<double>(tsc - tsc0) * 1e6 / static_cast<double>(now_ns - tsc0_ns);
        }
#else
        (void)now_ns;
#endif
    }

    void sample_load(std::int64_t now_ns) {
#if defined(_WIN32)
        const auto u64 = [](const FILETIME& t) {
            return (static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
        };
        FILETIME created, exited, kernel, user, idle, sys_kernel, sys_user;
        if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) &&
            GetSystemTimes(&idle, &sys_kernel, &sys_user)) {
            const std::uint64_t proc = u64(kernel) + u64(user);
            const std::uint64_t total = u64(sys_kernel) + u64(sys_user);  // kernel time includes idle time
            if (load_ns != 0 && now_ns > load_ns && total > sys_total_100ns) {
                const double wall_100ns = static_cast<double>(now_ns - load_ns) / 100.0;
                proc_cpu_percent = 100.0 * static_cast<double>(proc - proc_cpu_100ns) / (wall_100ns * processors);
                sys_cpu_percent = 100.0 * (1.0 - static_cast<double>(u64(idle) - sys_idle_100ns) /
                                                     static_cast<double>(total - sys_total_100ns));
            }
            proc_cpu_100ns = proc;
            sys_idle_100ns = u64(idle);
            sys_total_100ns = total;
            load_ns = now_ns;
        }
        PROCESS_MEMORY_COUNTERS_EX memory{};
        memory.cb = sizeof(memory);
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                                 sizeof(memory))) {
            ram_private_mb = static_cast<double>(memory.PrivateUsage) / (1024.0 * 1024.0);
            ram_working_mb = static_cast<double>(memory.WorkingSetSize) / (1024.0 * 1024.0);
        }
#else
        (void)now_ns;
#endif
    }
};

EffectLayerOverlay::EffectLayerOverlay() {
    // The HUD's own look check, headless (docs/re/independent-frame/PERFORMANCE_HUD.md "Both renderers"): the HUD is
    // drawn into the captures too. Never set by a gate or a benchmark.
    const char* captures = std::getenv("SHADOW_PERF_HUD_CAPTURES");
    hud_in_captures_ = captures != nullptr && captures[0] == '1';
}
EffectLayerOverlay::~EffectLayerOverlay() { render::game_thread_probe().store(false, std::memory_order_relaxed); }

bool EffectLayerOverlay::overlay_in_captures() const {
    return perf_config_.mode != PerfHudMode::Off && (static_cast<bool>(side_text_) || hud_in_captures_);
}

void EffectLayerOverlay::set_fps_counter(bool on) {
    if (on && perf_config_.mode == PerfHudMode::Off)
        set_perf_mode(PerfHudMode::Basic);
    else if (!on && perf_config_.mode == PerfHudMode::Basic)
        set_perf_mode(PerfHudMode::Off);  // the counter's own mode only: a detailed HUD asked for elsewhere stays
}

void EffectLayerOverlay::set_perf_config(const PerfHudConfig& config) {
    const PerfHudMode mode = config.mode;
    perf_config_ = config;
    perf_config_.mode = PerfHudMode::Off;
    set_perf_mode(mode);
    if (perf_)  // a new history: the graphs are laid out again (the column count stays until the next draw)
        perf_->layout_graphs(perf_->columns, perf_config_.history_s);
}

void EffectLayerOverlay::set_perf_mode(PerfHudMode mode) {
    perf_config_.mode = mode;
    // The game thread stamps its frames only while a mode that shows its figures is on.
    render::game_thread_probe().store(mode >= PerfHudMode::Detailed, std::memory_order_relaxed);
    if (mode == PerfHudMode::Off) {
        perf_.reset();  // the stores go; the next switch-on starts from nothing
        return;
    }
    if (!perf_) {
        perf_ = std::make_unique<Perf>();
        perf_->switched_on_ns = steady_ns();
        perf_->layout_graphs(Perf::kDefaultColumns, perf_config_.history_s);
    }
    perf_->text_ns = perf_->graph_ns = 0;
    perf_->status_due = true;
}

EffectLayerOverlay::PerfCost EffectLayerOverlay::perf_cost() const noexcept {
    return perf_ ? perf_->cost : PerfCost{};
}

bool EffectLayerOverlay::perf_wants_status(std::int64_t now_ns) const noexcept {
    if (!perf_)
        return false;
    return perf_->status_due ||
           now_ns - perf_->text_ns >= static_cast<std::int64_t>(1e9 / perf_config_.text_hz);
}

void EffectLayerOverlay::perf_status(const PerfStatus& status) {
    if (!perf_)
        return;
    Perf& p = *perf_;
    const std::int64_t now = steady_ns();
    if (p.dropped_refresh_ns != 0 && now - p.dropped_refresh_ns >= 500'000'000) {
        p.dropped_per_s = static_cast<double>(status.queue_dropped - p.dropped_at_refresh) * 1e9 /
                          static_cast<double>(now - p.dropped_refresh_ns);
        p.dropped_at_refresh = status.queue_dropped;
        p.dropped_refresh_ns = now;
    } else if (p.dropped_refresh_ns == 0) {
        p.dropped_at_refresh = status.queue_dropped;
        p.dropped_refresh_ns = now;
    }
    p.status = status;
    p.status_due = false;
}

void EffectLayerOverlay::perf_tick(const PerfTick& tick) {
    if (!perf_)
        return;
    const std::int64_t begin = steady_ns();
    Perf& p = *perf_;
    p.calibrate(tick.pushed_ns);
    p.ticks.add(tick.pushed_ns);
    if (p.last_tick_ns != 0) {
        const float interval = static_cast<float>(static_cast<double>(tick.pushed_ns - p.last_tick_ns) / 1e6);
        p.tick_ms.add(tick.pushed_ns, interval);
    }
    // The game thread's CPU time for this game frame: its cycles between two hand-overs of consecutive frames.
    if (tick.game_cpu_cycles != 0u && p.last_game_cycles != 0u && tick.game_cpu_cycles >= p.last_game_cycles &&
        tick.frame == p.last_frame + 1u && p.cycles_per_ms > 0.0) {
        const float ms = static_cast<float>(p.cycles_to_ms(tick.game_cpu_cycles - p.last_game_cycles));
        p.game_cpu_ms.add(tick.pushed_ns, ms);
        p.g_game.add(tick.pushed_ns, ms);
    }
    // Where the hand-over fell against the game clock's grid.
    const double offset = static_cast<double>(tick.pushed_ns) - static_cast<double>(tick.game_ticks) * kNsPerGameTick;
    if (!p.have_offset) {
        p.offset_ns = offset;
        p.have_offset = true;
        p.lateness_ms = 0.0;
    } else {
        p.lateness_ms = (offset - p.offset_ns) / 1e6;
        if (p.lateness_ms > kLateMs)
            ++p.late;
        if (p.lateness_ms > 4.0 || p.lateness_ms < -4.0)
            p.offset_ns = offset;  // the mapping starts again (a load, a pause, the pacer's re-anchor)
        else
            p.offset_ns += (offset - p.offset_ns) / 16.0;
    }
    p.last_tick_ns = tick.pushed_ns;
    p.last_game_cycles = tick.game_cpu_cycles;
    p.last_frame = tick.frame;
    if (tick.pair_ms >= 0.0) {
        p.pair_ms = tick.pair_ms;
        p.have_pair = true;
    }
    ++p.cost.feeds;
    p.cost.feed_ms_sum += static_cast<double>(steady_ns() - begin) / 1e6;
}

void EffectLayerOverlay::perf_picture(const PerfPicture& picture) {
    if (!perf_)
        return;
    const std::int64_t begin = steady_ns();
    Perf& p = *perf_;
    p.calibrate(picture.now_ns);
    p.pictures.add(picture.now_ns);
    if (picture.kind == PerfPicture::Kind::Between)
        p.between.add(picture.now_ns);
    else if (picture.kind == PerfPicture::Kind::Repeat)
        p.repeats.add(picture.now_ns);
    if (p.last_picture_ns != 0) {
        const float ms = static_cast<float>(static_cast<double>(picture.now_ns - p.last_picture_ns) / 1e6);
        p.frame_ms.add(picture.now_ns, ms);
        p.g_frame.add(picture.now_ns, ms);
        if (ms > 0.0f)
            p.g_fps.add(picture.now_ns, 1000.0f / ms);
    }
    p.last_picture_ns = picture.now_ns;
    if (picture.render_cpu_cycles != 0u && p.cycles_per_ms > 0.0) {
        const float ms = static_cast<float>(p.cycles_to_ms(picture.render_cpu_cycles));
        p.render_cpu_ms.add(picture.now_ns, ms);
        p.g_render.add(picture.now_ns, ms);
    }
    // One GPU sample per completed frame, not per picture started (a completion is read two frames later).
    if (picture.gpu_completed < p.last_gpu_completed)
        p.last_gpu_completed = 0;  // the renderer's timer was made again (the HUD left detailed and came back)
    if (picture.gpu_timed && picture.gpu_completed > p.last_gpu_completed) {
        p.gpu_done.add(picture.now_ns, p.last_gpu_completed == 0u ? 1u : picture.gpu_completed - p.last_gpu_completed);
        p.last_gpu_completed = picture.gpu_completed;
        p.gpu_ms.add(picture.now_ns, static_cast<float>(picture.gpu_ms));
        p.g_gpu.add(picture.now_ns, static_cast<float>(picture.gpu_ms));
        ++p.cost.gpu_samples;
    }
    p.cost.gpu_rejected = picture.gpu_rejected;
    if (picture.build_ms >= 0.0) {
        p.build_ms = picture.build_ms;
        p.have_build = true;
    }
    p.picture = picture;
    ++p.cost.feeds;
    p.cost.feed_ms_sum += static_cast<double>(steady_ns() - begin) / 1e6;
}

float EffectLayerOverlay::perf_draw(std::int64_t now_ns, float canvas_width, std::uint32_t output_height) {
    if (!perf_)
        return 0.0f;
    Perf& p = *perf_;
    const PerfHudConfig& cfg = perf_config_;
    const PerfHudMode mode = cfg.mode;
    const float scale = cfg.text_scale;
    const float advance = text_advance(scale), line = text_line(scale);
    const bool graphs = mode >= PerfHudMode::Detailed;
    const bool engine = mode == PerfHudMode::Engine;
    constexpr int kChars = 60;  // the panel's width in characters
    const float pad = 8.0f * scale;
    const float width = std::max(cfg.graph_width, advance * kChars) + 2.0f * pad;
    const float graph_w = width - 2.0f * pad;
    // One output pixel in canvas units (the canvas is 720 high whatever the output).
    const float pixel = output_height != 0u ? 720.0f / static_cast<float>(output_height) : 1.0f;

    // The graphs' columns: one per output pixel across the graph, at most ColumnGraph::kMaxColumns / 2.
    if (graphs) {
        const std::size_t columns =
            std::clamp<std::size_t>(static_cast<std::size_t>(graph_w / pixel), 32u, Perf::kDefaultColumns);
        p.layout_graphs(columns, cfg.history_s);  // nothing unless the output's size or the history changed
    }
    const bool relayout = canvas_width != p.layout_width || output_height != p.layout_output_height;
    p.layout_width = canvas_width;
    p.layout_output_height = output_height;

    const std::int64_t begin = steady_ns();
    const bool text_due = relayout || now_ns - p.text_ns >= static_cast<std::int64_t>(1e9 / cfg.text_hz);
    const bool graph_due =
        graphs && (relayout || text_due || now_ns - p.graph_ns >= static_cast<std::int64_t>(1e9 / cfg.graph_hz));

    // ---- layout: text rows, then the graphs ----
    const int text_rows = mode == PerfHudMode::Basic ? 1 : engine ? 21 : 10;
    const float graph_block = cfg.graph_height + line * 0.8f + 4.0f;
    const float height = 2.0f * pad + line * static_cast<float>(text_rows) + (graphs ? 5.0f * graph_block + 4.0f : 0.0f);
    const float margin = 16.0f;
    const float x0 = (cfg.corner & 1) != 0 ? canvas_width - margin - (mode == PerfHudMode::Basic ? advance * 30.0f + 2.0f * pad : width) : margin;
    const float y0 = (cfg.corner & 2) != 0 ? 720.0f - margin - height : margin;
    const float panel_w = mode == PerfHudMode::Basic ? advance * 30.0f + 2.0f * pad : width;
    const std::uint32_t backdrop = rgba(8, 10, 14, static_cast<std::uint32_t>(std::clamp(cfg.opacity, 0.2f, 1.0f) * 255.0f));

    if (text_due) {
        p.text_ns = now_ns;
        p.status_due = true;
        const auto window = static_cast<std::int64_t>(cfg.window_s * 1e9f);
        // The frame-time statistics with every refresh; the other four stores one per refresh in turn, so a refresh
        // never sorts more than two windows (the HUD must not make the spikes it shows).
        p.s_frame = p.frame_ms.summary(now_ns, window);
        switch (p.summary_turn++ % 4u) {
        case 0: p.s_render = p.render_cpu_ms.summary(now_ns, window); break;
        case 1: p.s_gpu = p.gpu_ms.summary(now_ns, window); break;
        case 2: p.s_game = p.game_cpu_ms.summary(now_ns, window); break;
        default: p.s_tick = p.tick_ms.summary(now_ns, window); break;
        }
        p.picture_hz = p.pictures.per_second(now_ns);
        p.tick_hz = p.ticks.per_second(now_ns);
        p.gpu_hz = p.gpu_done.per_second(now_ns);
        p.between_hz = p.between.per_second(now_ns);
        p.repeat_hz = p.repeats.per_second(now_ns);
        p.fps_now = p.frame_ms.last() > 0.0f ? 1000.0 / p.frame_ms.last() : 0.0;
        if (graphs)
            p.sample_load(now_ns);

        p.text_glyphs.clear();
        p.text_panels.clear();
        fill(p.text_panels, x0, y0, x0 + panel_w, y0 + height, backdrop);
        float y = y0 + pad;
        const float x = x0 + pad;
        char value[128];
        // A row: a grey label, then its values in the row's colour.
        const auto row = [&](const char* label, std::uint32_t colour) {
            put_text(p.text_glyphs, x, y, label, kLabel, scale);
            put_text(p.text_glyphs, x + advance * 7.0f, y, value, colour, scale);
            y += line;
        };
        const auto rule = [&] { fill(p.text_panels, x, y - 1.0f, x0 + panel_w - pad, y - 1.0f + pixel, kRule); };
        const auto fps_of = [](float ms) { return ms > 0.0f ? 1000.0 / ms : 0.0; };
        const perf::SampleRing::Summary& f = p.s_frame;
        if (mode == PerfHudMode::Basic) {
            std::snprintf(value, sizeof(value), "%7.1f   %7.3f ms", fps_of(f.mean), static_cast<double>(p.frame_ms.last()));
            row("FPS", kGreen);
        } else {
            std::snprintf(value, sizeof(value), "%7.1f now %7.1f avg %6.1f min %7.1f max", p.fps_now, fps_of(f.mean),
                          fps_of(f.maximum), fps_of(f.minimum));
            row("FPS", kGreen);
            // The low figures are the frame rates of the p99 and p99.9 frame times (not averages of the slowest frames).
            std::snprintf(value, sizeof(value), "%7.1f 1%%  %7.1f 0.1%%   (of p99, p99.9)", fps_of(f.p99), fps_of(f.p999));
            row("LOW", kGreen);
            std::snprintf(value, sizeof(value), "%7.3f now %7.3f avg  ms", static_cast<double>(p.frame_ms.last()),
                          static_cast<double>(f.mean));
            row("FRAME", kWhite);
            std::snprintf(value, sizeof(value), "%7.3f p95 %7.3f p99 %7.3f p99.9", static_cast<double>(f.p95),
                          static_cast<double>(f.p99), static_cast<double>(f.p999));
            row("", f.p999 > 2.0f * f.p50 && f.p50 > 0.0f ? kRed : kWhite);
            rule();
            if (p.s_game.samples != 0u)
                std::snprintf(value, sizeof(value), "%7.2f Hz   game CPU %6.3f ms/tick", p.tick_hz,
                              static_cast<double>(p.s_game.mean));
            else
                std::snprintf(value, sizeof(value), "%7.2f Hz   game CPU    --   ms/tick", p.tick_hz);
            row("SIM", kCyan);
            std::snprintf(value, sizeof(value), "CPU %6.3f ms/frame", static_cast<double>(p.s_render.mean));
            row("RENDER", kYellow);
            if (p.picture.gpu_timed)
                std::snprintf(value, sizeof(value), "%6.3f ms/frame  busy %5.1f %% (this app)",
                              static_cast<double>(p.s_gpu.mean),
                              std::min(100.0, static_cast<double>(p.s_gpu.mean) * p.gpu_hz / 10.0));
            else
                std::snprintf(value, sizeof(value), "not measured (no timestamp queries)");
            row("GPU", kMagenta);
            if (p.status.vram_known)
                std::snprintf(value, sizeof(value), "CPU %4.1f%% app %4.1f%% all  RAM %5.0f  VRAM %5.0f MB",
                              p.proc_cpu_percent, p.sys_cpu_percent, p.ram_private_mb,
                              static_cast<double>(p.status.vram_usage) / (1024.0 * 1024.0));
            else
                std::snprintf(value, sizeof(value), "CPU %4.1f%% app %4.1f%% all  RAM %5.0f MB  VRAM --",
                              p.proc_cpu_percent, p.sys_cpu_percent, p.ram_private_mb);
            row("LOAD", kWhite);
            const std::uint32_t rw = p.picture.render_width, rh = p.picture.render_height;
            char cap[24];
            if (p.status.cap_hz > 0.0)
                std::snprintf(cap, sizeof(cap), "%.0f", p.status.cap_hz);
            else
                std::snprintf(cap, sizeof(cap), "none");
            std::snprintf(value, sizeof(value), "%ux%u %.3f:1 vsync %s cap %s %s %s", rw, rh,
                          rh != 0u ? static_cast<double>(rw) / rh : 0.0, p.status.vsync ? "on" : "off", cap,
                          p.status.headless ? "HEADLESS" : p.status.independent ? "INDEPENDENT" : "COUPLED",
                          p.status.api);
            row("OUT", kWhite);
        }
        if (engine) {
            rule();
            std::snprintf(value, sizeof(value), "sim %7.2f/s  pictures %8.1f/s", p.tick_hz, p.picture_hz);
            row("RATES", kCyan);
            if (p.picture.gpu_timed)
                std::snprintf(value, sizeof(value), "GPU done %8.1f/s  presents %8.1f/s  refused %llu", p.gpu_hz,
                              p.picture_hz, static_cast<unsigned long long>(p.picture.gpu_rejected));
            else
                std::snprintf(value, sizeof(value), "GPU done      --     presents %8.1f/s", p.picture_hz);
            row("", kMagenta);
            // The display's refresh is not read back: a present is a call that returned, not a refresh shown.
            std::snprintf(value, sizeof(value), "display refresh: not measured");
            row("", kLabel);
            std::snprintf(value, sizeof(value), "between %8.1f/s repeated %7.1f/s", p.between_hz, p.repeat_hz);
            row("FRAMES", kGreen);
            std::snprintf(value, sizeof(value), "dropped %6.1f/s (game frames never drawn)", p.dropped_per_s);
            row("", p.dropped_per_s > 0.5 ? kRed : kWhite);
            if (p.status.independent)
                std::snprintf(value, sizeof(value), "alpha %5.3f  age %6.2f ms  publish %6.2f Hz", p.picture.alpha,
                              p.picture.age_ms, p.tick_hz);
            else
                std::snprintf(value, sizeof(value), "alpha  --    age   --       publish %6.2f Hz", p.tick_hz);
            row("SNAP", kCyan);
            std::snprintf(value, sizeof(value), "pair %7.4f ms/tick  build %7.4f ms/frame",
                          p.have_pair ? p.pair_ms : 0.0, p.have_build ? p.build_ms : 0.0);
            row("COST", kYellow);
            const double backlog = p.period_ms > 0.0 ? std::max(0.0, p.lateness_ms) / p.period_ms : 0.0;
            std::snprintf(value, sizeof(value), "backlog %5.2f frames  late %llu (> 1 ms)", backlog,
                          static_cast<unsigned long long>(p.late));
            row("SIM", p.late != 0u ? kRed : kCyan);
            if (p.picture.slot_wait_ms >= 0.0)
                std::snprintf(value, sizeof(value), "queue %llu  fence %6.3f  present %6.3f ms",
                              static_cast<unsigned long long>(p.status.queue_pending), p.picture.slot_wait_ms,
                              p.picture.present_ms);
            else  // no frame-slot fence on this API (Direct3D 11) or for this picture (a capture)
                std::snprintf(value, sizeof(value), "queue %llu  fence   --    present %6.3f ms",
                              static_cast<unsigned long long>(p.status.queue_pending), p.picture.present_ms);
            row("WAIT", kWhite);
            std::snprintf(value, sizeof(value), "swap-chain credit %6.3f ms", p.picture.credit_wait_ms);
            row("", kWhite);
            std::snprintf(value, sizeof(value), "timeline breaks %llu  cuts %llu",
                          static_cast<unsigned long long>(p.status.breaks),
                          static_cast<unsigned long long>(p.status.cuts));
            row("PAIRS", p.status.independent ? kWhite : kLabel);
        }
        if (mode != PerfHudMode::Basic) {
            std::snprintf(value, sizeof(value), "last %.1f s, %zu frames; graphs %.0f s", f.seconds, f.samples,
                          static_cast<double>(cfg.history_s));
            put_text(p.text_glyphs, x, y, "STATS", kLabel, scale);
            put_text(p.text_glyphs, x + advance * 7.0f, y, value, kLabel, scale);
        }
    }
    // One game frame of the newest pair (for the backlog and the game graph's deadline).
    if (p.s_tick.samples != 0u)
        p.period_ms = p.s_tick.p50;

    if (graph_due) {
        p.graph_ns = now_ns;
        p.graph_glyphs.clear();
        p.graph_panels.clear();
        p.graph_lines.clear();
        const float small = scale * 0.8f;
        const float small_line = text_line(small), small_advance = text_advance(small);
        float y = y0 + pad + line * static_cast<float>(text_rows) + 4.0f;
        const float x = x0 + pad;
        const float column_w = graph_w / static_cast<float>(p.columns);
        // One graph: its title row, then the strokes. `top` 0: from the window's p95 (auto). A column is one stroke
        // from the smallest to the largest sample of its slice, joined to the column before it; a sample above `top`
        // is clipped at the top edge and marked, a sample above `spike` is drawn red.
        const auto graph = [&](perf::ColumnGraph& g, const char* title, const char* unit, std::uint32_t colour,
                               float top, float newest, float spike, bool references, bool higher_is_better) {
            g.advance(now_ns);
            const float highest = g.highest();
            if (!(top > 0.0f))
                top = perf::nice_ceiling(highest);
            char label[112];
            std::snprintf(label, sizeof(label), "%-10s %9.3f %-3s  top %g  max %.3f", title,
                          static_cast<double>(newest), unit, static_cast<double>(top), static_cast<double>(highest));
            put_text(p.graph_glyphs, x, y, label, colour, small);
            y += small_line;
            const float gy = y, gh = cfg.graph_height;
            fill(p.graph_panels, x, gy, x + graph_w, gy + gh, rgba(255, 255, 255, 14));
            fill(p.graph_panels, x, gy + gh, x + graph_w, gy + gh + pixel, kRule);
            if (references) {
                float labelled_y = 1e9f;  // a label is left out when it would sit on the one above it
                for (int i = 6; i >= 0; --i) {
                    if (!cfg.reference[i] || kReferences[i].ms > top || kReferences[i].ms < top * 0.08f)
                        continue;
                    const float ry = gy + gh - gh * kReferences[i].ms / top;
                    fill(p.graph_panels, x, ry, x + graph_w, ry + pixel, kReference);
                    if (labelled_y - ry < small_line * 0.8f)
                        continue;
                    labelled_y = ry;
                    put_text(p.graph_glyphs,
                             x + graph_w - small_advance * static_cast<float>(std::strlen(kReferences[i].label)) - 2.0f,
                             ry - small_line * 0.5f, kReferences[i].label, kLabel, small * 0.85f);
                }
            }
            const auto to_y = [&](float v) { return gy + gh - gh * std::clamp(v / top, 0.0f, 1.0f); };
            bool have_previous = false;
            float previous_lo = 0.0f, previous_hi = 0.0f;
            for (std::size_t i = 0; i < p.columns; ++i) {
                const perf::ColumnGraph::Column& c = g.column(i);
                if (c.samples == 0u) {
                    have_previous = false;
                    continue;
                }
                float y_hi = to_y(c.highest), y_lo = to_y(c.lowest);  // y_hi is the upper end on screen
                if (have_previous) {
                    if (y_lo < previous_hi)
                        y_lo = previous_hi;  // the column lies above the one before: reach down to it
                    if (y_hi > previous_lo)
                        y_hi = previous_lo;  // below it: reach up
                }
                previous_hi = to_y(c.highest);
                previous_lo = to_y(c.lowest);
                have_previous = true;
                if (y_lo - y_hi < pixel)
                    y_lo = y_hi + pixel;  // a stroke is at least one output pixel
                const float cx = x + (static_cast<float>(i) + 0.5f) * column_w;
                // The part of the stroke on the bad side of the spike line is red, the rest the graph's colour: a
                // column that holds one spike among ordinary samples shows both.
                float split = y_hi;  // from y_hi down to split: red
                if (spike > 0.0f) {
                    if (!higher_is_better && c.highest > spike)
                        split = std::clamp(to_y(spike), y_hi, y_lo);
                    if (higher_is_better && c.lowest < spike)
                        split = std::clamp(to_y(spike), y_hi, y_lo);
                }
                const bool red_top = !higher_is_better;
                const std::uint32_t upper = (split > y_hi && red_top) ? kRed : colour;
                const std::uint32_t lower = (split < y_lo && !red_top && spike > 0.0f && c.lowest < spike) ? kRed : colour;
                if (split > y_hi) {
                    p.graph_lines.push_back(render::ImmediateVertex{{cx, y_hi, 0}, upper, {0, 0}});
                    p.graph_lines.push_back(render::ImmediateVertex{{cx, split, 0}, upper, {0, 0}});
                }
                if (y_lo > split) {
                    p.graph_lines.push_back(render::ImmediateVertex{{cx, split, 0}, lower, {0, 0}});
                    p.graph_lines.push_back(render::ImmediateVertex{{cx, y_lo, 0}, lower, {0, 0}});
                }
                if (c.highest > top)  // off the scale: a marker on the top edge
                    fill(p.graph_panels, cx - pixel, gy - 2.0f * pixel, cx + pixel, gy + pixel, kRed);
            }
            y += gh + 4.0f;
        };
        const float frame_top = cfg.frame_time_top_ms > 0.0f ? cfg.frame_time_top_ms
                                                              : perf::nice_ceiling(std::max(p.s_frame.p95 * 2.0f, 0.05f));
        // A spike (red): a sample beyond both four times the window's median and twice its p95 - the frames that
        // stand out of the run's own spread, wherever the scale is.
        const auto spike_of = [](const perf::SampleRing::Summary& s) { return std::max(s.p50 * 4.0f, s.p95 * 2.0f); };
        const float frame_spike = spike_of(p.s_frame);
        graph(p.g_frame, "FRAME TIME", "ms", kWhite, frame_top, p.frame_ms.last(), frame_spike, true, false);
        const float fps_median = p.s_frame.p50 > 0.0f ? 1000.0f / p.s_frame.p50 : 0.0f;
        graph(p.g_fps, "FPS", "", kGreen, perf::nice_ceiling(fps_median * 1.5f),
              p.frame_ms.last() > 0.0f ? 1000.0f / p.frame_ms.last() : 0.0f,
              frame_spike > 0.0f ? 1000.0f / frame_spike : 0.0f, false, true);
        // The game frame's deadline is its own period: a tick that took longer is red.
        graph(p.g_game, "GAME CPU", "ms", kCyan, perf::nice_ceiling(std::max(p.s_game.p95 * 2.0f, 0.05f)),
              p.game_cpu_ms.last(), static_cast<float>(p.period_ms), false, false);
        graph(p.g_render, "RENDER CPU", "ms", kYellow, perf::nice_ceiling(std::max(p.s_render.p95 * 2.0f, 0.05f)),
              p.render_cpu_ms.last(), spike_of(p.s_render), false, false);
        graph(p.g_gpu, "GPU TIME", "ms", kMagenta, perf::nice_ceiling(std::max(p.s_gpu.p95 * 2.0f, 0.05f)),
              p.gpu_ms.last(), spike_of(p.s_gpu), false, false);
    }

    panels_.insert(panels_.end(), p.text_panels.begin(), p.text_panels.end());
    glyphs_.insert(glyphs_.end(), p.text_glyphs.begin(), p.text_glyphs.end());
    std::uint64_t vertices = p.text_panels.size() + p.text_glyphs.size();
    if (graphs) {
        panels_.insert(panels_.end(), p.graph_panels.begin(), p.graph_panels.end());
        glyphs_.insert(glyphs_.end(), p.graph_glyphs.begin(), p.graph_glyphs.end());
        lines_.insert(lines_.end(), p.graph_lines.begin(), p.graph_lines.end());
        vertices += p.graph_panels.size() + p.graph_glyphs.size() + p.graph_lines.size();
    }
    p.cost.vertices_last = vertices;
    ++p.cost.pictures;
    p.cost.draw_ms_sum += static_cast<double>(steady_ns() - begin) / 1e6;
    return y0 + height;
}

}  // namespace gekko
