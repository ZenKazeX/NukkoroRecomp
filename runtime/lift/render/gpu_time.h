#pragma once

// GPU time per frame for the performance HUD (src/gekko/perf_hud.cpp), the part both backends share: what a pair of
// GPU timestamps means, when it means nothing, and the order a ring of timestamp query sets is used in without the
// CPU ever waiting for the GPU. No API here - the backends' timers (render/hud_gpu_timer.h for Direct3D 12,
// render_d3d11/d3d11_hud_gpu_timer.h for Direct3D 11) read their queries and hand the raw values to these functions,
// so the two report the same figure by the same rules. runtime/tests/perf_stats_tests.cpp drives them with made-up
// values.
//
// A span is VALID only when
//   * the clock's frequency is known (> 0),
//   * the clock did not jump between the two stamps (Direct3D 11's TIMESTAMP_DISJOINT; Direct3D 12 has no disjoint
//     query - its timestamps stay valid across a power-state change - and passes false),
//   * the end stamp is not before the begin stamp,
//   * and the span is shorter than kLongestSpanMs (a stamp from a reset or unwritten query reads as nonsense).
// Anything else is REJECTED: counted, never shown, never mixed into the statistics.

#include <cstdint>

namespace shadow::render {

enum class GpuSpanStatus : std::uint8_t { Valid, NoFrequency, Disjoint, Reversed, TooLong };

struct GpuSpan {
    GpuSpanStatus status = GpuSpanStatus::NoFrequency;
    double ms = 0.0;  // meaningful only when status == Valid
    bool valid() const noexcept { return status == GpuSpanStatus::Valid; }
};

inline constexpr double kLongestSpanMs = 10'000.0;  // no frame of this renderer takes ten seconds on the GPU

inline GpuSpan gpu_span(std::uint64_t begin, std::uint64_t end, std::uint64_t frequency, bool disjoint) noexcept {
    GpuSpan span;
    if (frequency == 0u) {
        span.status = GpuSpanStatus::NoFrequency;
        return span;
    }
    if (disjoint) {
        span.status = GpuSpanStatus::Disjoint;
        return span;
    }
    if (end < begin) {
        span.status = GpuSpanStatus::Reversed;
        return span;
    }
    const double ms = static_cast<double>(end - begin) * 1000.0 / static_cast<double>(frequency);
    if (!(ms < kLongestSpanMs)) {
        span.status = GpuSpanStatus::TooLong;
        return span;
    }
    span.status = GpuSpanStatus::Valid;
    span.ms = ms;
    return span;
}

// What a backend's timer has read so far. The HUD takes one GPU sample each time `completed` grows.
struct GpuTimeSamples {
    double last_ms = 0.0;         // the newest valid span
    std::uint64_t completed = 0;  // valid spans read
    std::uint64_t rejected = 0;   // spans read and refused (disjoint, reversed, no frequency, too long)
    std::uint64_t skipped = 0;    // frames not timed because every query set was still in flight (never waited for)

    void take(const GpuSpan& span) noexcept {
        if (span.valid()) {
            last_ms = span.ms;
            ++completed;
        } else {
            ++rejected;
        }
    }
};

// A ring of `sets` query sets for an API whose queries are read whenever they are ready (Direct3D 11): frame n uses
// set n % sets; a set is reused only after it has been read. Begin a frame with begin(): -1 when the set it would
// use is still in flight - that frame is not timed (counted in `skipped`) rather than waited for. read_next() names
// the oldest set waiting to be read (in the order they were ended), -1 when none is.
class GpuQueryRing {
public:
    static constexpr int kMaxSets = 8;

    void configure(int sets) noexcept {
        sets_ = sets < 1 ? 1 : (sets > kMaxSets ? kMaxSets : sets);
        next_ = 0;
        oldest_ = 0;
        waiting_ = 0;
        for (bool& b : busy_)
            b = false;
    }
    int sets() const noexcept { return sets_; }
    int waiting() const noexcept { return waiting_; }

    // The set this frame's queries go in, or -1 (every set is still waiting to be read: the frame is not timed).
    int begin() noexcept {
        if (busy_[next_])
            return -1;
        const int set = next_;
        busy_[set] = true;
        next_ = (next_ + 1) % sets_;
        ++waiting_;
        return set;
    }
    // The oldest set ended and not yet read, or -1.
    int read_next() const noexcept { return waiting_ > 0 ? oldest_ : -1; }
    // That set has been read (its result taken or refused): it may be used again.
    void read_done() noexcept {
        if (waiting_ == 0)
            return;
        busy_[oldest_] = false;
        oldest_ = (oldest_ + 1) % sets_;
        --waiting_;
    }

private:
    bool busy_[kMaxSets] = {};
    int sets_ = 4;
    int next_ = 0, oldest_ = 0, waiting_ = 0;
};

}  // namespace shadow::render
