// Tests of the performance HUD's numbers (runtime/src/gekko/perf_stats.h, runtime/lift/render/gpu_time.h;
// docs/re/independent-frame/PERFORMANCE_HUD.md): the rolling statistics, the graph columns that must keep every spike,
// the scale, the rates, and the GPU-time rules both renderers share (valid / disjoint / invalid timestamp pairs, the
// query ring that never waits). Made-up samples and times only: no device, no game, no clock. Every rule has a
// negative control: a value the rule must refuse, or a result a wrong implementation would give.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>

#include "render/gpu_time.h"
#include "src/gekko/perf_stats.h"

namespace {

using namespace gekko::perf;

int g_failures = 0, g_checks = 0;

void check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

bool near(double a, double b, double tolerance) { return std::fabs(a - b) <= tolerance; }

constexpr std::int64_t kMs = 1'000'000;

void ring_tests() {
    auto ring = std::make_unique<SampleRing>();
    check(ring->summary(0, 10'000 * kMs).samples == 0u, "an empty store has no statistics");
    // 1000 frames of 1 ms with one of 40 ms and nine of 5 ms among them.
    std::int64_t now = 0;
    for (int i = 0; i < 1000; ++i) {
        const float ms = i == 500 ? 40.0f : (i % 100 == 7 && i < 900) ? 5.0f : 1.0f;
        now += static_cast<std::int64_t>(ms * kMs);
        ring->add(now, ms);
    }
    const SampleRing::Summary all = ring->summary(now, 100'000 * kMs);
    check(all.samples == 1000u, "every sample inside the window is counted");
    check(all.maximum == 40.0f && all.minimum == 1.0f, "the single 40 ms frame is the maximum (nothing smoothed)");
    check(all.p50 == 1.0f && all.p95 == 1.0f, "the median and p95 are the ordinary frame");
    check(all.p99 == 1.0f || all.p99 == 5.0f, "p99 is a sample that occurred");
    check(all.p999 == 5.0f, "p99.9 of 1000 is the 999th smallest: one of the 5 ms frames");
    check(near(all.mean, (990.0 + 45.0 + 40.0) / 1000.0, 1e-4), "the mean is the samples' mean");
    check(near(all.seconds, (now - kMs) / 1e9, 1e-6), "the window covered is from the oldest sample in it to now");
    // The window: only the last 100 ms (100 frames of 1 ms, none of the slow ones after frame 900).
    const SampleRing::Summary recent = ring->summary(now, 100 * kMs);
    check(recent.samples >= 99u && recent.samples <= 101u && recent.maximum == 1.0f,
          "samples older than the window are left out");
    check(ring->last() == 1.0f, "the newest sample is the last one added");
    // Few samples: a high percentile is the maximum, never an invented value.
    ring->clear();
    ring->add(1, 2.0f);
    ring->add(2, 9.0f);
    ring->add(3, 4.0f);
    const SampleRing::Summary few = ring->summary(3, 1000);
    check(few.p999 == 9.0f && few.p99 == 9.0f && few.p50 == 4.0f, "with three samples p99 and p99.9 are the largest");
    // More samples than the store holds: the newest kCapacity remain.
    ring->clear();
    for (std::size_t i = 0; i < SampleRing::kCapacity + 500u; ++i)
        ring->add(static_cast<std::int64_t>(i), i < 500u ? 99.0f : 1.0f);
    const SampleRing::Summary wrapped = ring->summary(static_cast<std::int64_t>(SampleRing::kCapacity + 499u),
                                                      INT64_MAX / 2);
    check(wrapped.samples == SampleRing::kCapacity && wrapped.maximum == 1.0f, "the oldest samples are overwritten");
}

void graph_tests() {
    ColumnGraph graph;
    graph.configure(100, 100 * kMs);  // 100 columns of 1 ms
    check(graph.columns() == 100u && graph.slice_ns() == kMs, "the history is cut into equal slices");
    // 2,500 samples a second for 40 ms: 0.4 ms frames, with ONE 7 ms sample among the hundred.
    std::int64_t t = 1000 * kMs;
    for (int i = 0; i < 100; ++i) {
        graph.add(t, i == 57 ? 7.0f : 0.4f);
        t += 400'000;
    }
    graph.advance(t);
    std::size_t with_spike = 0, filled = 0;
    float lowest_in_spike_column = 0.0f;
    for (std::size_t i = 0; i < graph.columns(); ++i) {
        const ColumnGraph::Column& c = graph.column(i);
        if (c.samples == 0u)
            continue;
        ++filled;
        if (c.highest == 7.0f) {
            ++with_spike;
            lowest_in_spike_column = c.lowest;
        }
    }
    check(with_spike == 1u, "one sample among several in its column is still that column's maximum");
    check(lowest_in_spike_column == 0.4f, "... and the column keeps its smallest sample too");
    check(filled >= 39u && filled <= 41u, "40 ms of samples fill 40 one-millisecond columns");
    check(graph.highest() == 7.0f, "the graph's largest value is the spike");
    // [control] An averaging column would have shown (0.4 + 7 + 0.4) / 3 = 2.6: the check above must not accept it.
    check(graph.highest() > 2.6f * 2.0f, "[control] the spike's column is not an average of its samples");
    // Time passing without samples scrolls the graph and leaves empty columns.
    graph.advance(t + 30 * kMs);
    check(graph.column(graph.columns() - 1u).samples == 0u, "a slice without samples is empty, not repeated");
    // The newest sample was 0.4 ms before `t`, in the slice before t's: 31 columns back from the current one.
    check(graph.column(graph.columns() - 32u).samples != 0u && graph.column(graph.columns() - 31u).samples == 0u,
          "the samples are 30 columns older than they were");
    // Longer than the whole history without a sample: nothing is left.
    graph.advance(t + 500 * kMs);
    check(graph.highest() == 0.0f, "after the history has passed the graph is empty");
    // A sample older than the newest slice does not move time back.
    graph.add(t + 500 * kMs, 3.0f);
    graph.add(t + 400 * kMs, 9.0f);
    check(graph.column(graph.columns() - 1u).highest == 9.0f, "a late sample joins the current column");
}

void scale_tests() {
    check(nice_ceiling(0.38f) == 0.5f, "0.38 ms -> 0.5");
    check(near(nice_ceiling(0.05f), 0.05, 1e-6), "0.05 ms -> 0.05");
    check(nice_ceiling(1.0f) == 1.0f, "1 -> 1");
    check(nice_ceiling(1.01f) == 2.0f, "1.01 -> 2");
    check(nice_ceiling(16.7f) == 20.0f, "16.7 -> 20");
    check(nice_ceiling(3300.0f) == 5000.0f, "3300 fps -> 5000");
    check(nice_ceiling(0.0f) == 1.0f && nice_ceiling(-4.0f) == 1.0f, "nothing to scale: 1");
    for (float v = 0.001f; v < 9000.0f; v *= 1.37f)
        check(nice_ceiling(v) >= v && nice_ceiling(v) <= v * 2.6f, "the top is at or above the value and within 2.5x");
}

void rate_tests() {
    Rate rate;
    check(rate.per_second(0) == 0.0, "no events: no rate");
    // 60 events a second for two seconds.
    std::int64_t t = 5'000 * kMs;
    for (int i = 0; i < 120; ++i) {
        rate.add(t);
        t += 16'666'667;
    }
    check(near(rate.per_second(t), 60.0, 0.01), "60 events a second read as 60.00 (no event counted twice)");
    // 2,500 a second.
    Rate fast;
    t = 0;
    for (int i = 0; i < 5000; ++i) {
        fast.add(t += 400'000);
    }
    check(near(fast.per_second(t), 2500.0, 30.0), "2,500 events a second read as 2,500");
    // Events stop: the rate falls to 0 instead of staying at the last value.
    Rate stopping;
    std::int64_t u = 10'000 * kMs;
    for (int i = 0; i < 60; ++i)
        stopping.add(u += 16'666'667);
    check(stopping.per_second(u + 100 * kMs) > 50.0, "[control] a source that just ran still reads its rate");
    check(stopping.per_second(u + 3'000 * kMs) == 0.0, "a source that stopped reads 0, not its last rate");
    Rate counted;
    counted.add(1 * kMs, 10);
    counted.add(501 * kMs, 10);
    check(near(counted.per_second(502 * kMs), 20.0, 0.01), "ten events in half a second read as 20 a second");
    // [control] counting both ends of a window would read 61 / s for a steady 60 / s: the 60.00 check above must
    // separate the two (61 is outside its tolerance).
    check(!near(61.0, 60.0, 0.01), "[control] one event too many is outside the rate's tolerance");
}

// Percentiles by nearest rank on a known set: 1..100 ms, one sample each, in a shuffled order.
void percentile_tests() {
    auto ring = std::make_unique<SampleRing>();
    std::int64_t now = 0;
    for (int i = 0; i < 100; ++i) {
        const int v = (i * 37) % 100 + 1;  // 37 is prime to 100: every value 1..100 once
        ring->add(now += kMs, static_cast<float>(v));
    }
    const SampleRing::Summary s = ring->summary(now, 1'000 * kMs);
    check(s.samples == 100u, "100 samples");
    check(s.p50 == 50.0f, "p50 of 1..100 by nearest rank is 50");
    check(s.p95 == 95.0f, "p95 of 1..100 is 95");
    check(s.p99 == 99.0f, "p99 of 1..100 is 99");
    check(s.p999 == 100.0f, "p99.9 of 100 samples is the maximum");
    check(s.minimum == 1.0f && s.maximum == 100.0f && near(s.mean, 50.5, 1e-4), "minimum, maximum and mean");
    // [control] an interpolating percentile would give 50.5 / 95.05 / 99.01: none of them is accepted above.
    check(s.p50 != 50.5f && s.p95 != 95.05f, "[control] the percentiles are samples, not interpolated values");
    // The order the samples arrive in does not matter.
    auto sorted = std::make_unique<SampleRing>();
    now = 0;
    for (int v = 100; v >= 1; --v)
        sorted->add(now += kMs, static_cast<float>(v));
    const SampleRing::Summary r = sorted->summary(now, 1'000 * kMs);
    check(r.p50 == s.p50 && r.p95 == s.p95 && r.p99 == s.p99 && r.p999 == s.p999, "the same set in another order");
    // A summary does not disturb the store: asked twice, the same answer.
    const SampleRing::Summary again = ring->summary(now, 1'000 * kMs);
    check(again.p95 == s.p95 && again.samples == s.samples, "a summary leaves the samples as they were");
}

// render/gpu_time.h: the rules a pair of GPU timestamps is taken or refused by, the same for both renderers.
void gpu_time_tests() {
    using namespace shadow::render;
    // A valid pair: 1,000,000 ticks of a 1 GHz clock are 1 ms; 25,000 ticks of a 10 MHz clock 2.5 ms.
    GpuSpan a = gpu_span(5'000'000, 6'000'000, 1'000'000'000, false);
    check(a.valid() && near(a.ms, 1.0, 1e-12), "1e6 ticks at 1 GHz are 1 ms");
    a = gpu_span(100, 25'100, 10'000'000, false);
    check(a.valid() && near(a.ms, 2.5, 1e-12), "25,000 ticks at 10 MHz are 2.5 ms");
    check(gpu_span(7, 7, 1'000, false).valid() && gpu_span(7, 7, 1'000, false).ms == 0.0,
          "equal stamps are a valid 0 ms (an empty frame on a fast clock)");
    // Refused pairs (negative controls of the rule above: each differs from a valid pair in one thing only).
    check(gpu_span(5'000'000, 6'000'000, 1'000'000'000, true).status == GpuSpanStatus::Disjoint,
          "a disjoint clock (D3D11 TIMESTAMP_DISJOINT) refuses the pair");
    check(gpu_span(5'000'000, 6'000'000, 0, false).status == GpuSpanStatus::NoFrequency, "no frequency: refused");
    check(gpu_span(6'000'000, 5'000'000, 1'000'000'000, false).status == GpuSpanStatus::Reversed,
          "an end before the begin is refused (no wrap-around turned into a huge span)");
    check(gpu_span(0, 20'000'000'000ull, 1'000'000'000, false).status == GpuSpanStatus::TooLong,
          "a 20 s span (an unwritten or reset query) is refused");
    check(gpu_span(0, 9'999'000'000ull, 1'000'000'000, false).valid(), "[control] 9.999 s is still taken");
    check(!gpu_span(0, 0, 0, true).valid(), "disjoint and no frequency together: refused");

    // The samples: a refused pair never changes what is shown or counted as done.
    GpuTimeSamples samples;
    samples.take(gpu_span(0, 2'000'000, 1'000'000'000, false));
    check(samples.completed == 1u && near(samples.last_ms, 2.0, 1e-12) && samples.rejected == 0u, "one valid span");
    samples.take(gpu_span(0, 9'000'000, 1'000'000'000, true));
    check(samples.completed == 1u && near(samples.last_ms, 2.0, 1e-12) && samples.rejected == 1u,
          "a disjoint span is counted as refused and leaves the newest valid one shown");
    samples.take(gpu_span(9, 3, 1'000, false));
    samples.take(gpu_span(0, 3, 0, false));
    check(samples.completed == 1u && samples.rejected == 3u, "reversed and frequency-less spans are refused too");
    samples.take(gpu_span(0, 500'000, 1'000'000'000, false));
    check(samples.completed == 2u && near(samples.last_ms, 0.5, 1e-12), "the next valid span is shown");

    // The query ring (Direct3D 11): frames take sets in turn; a set is reused only after it has been read; when every
    // set is in flight the frame is skipped, never waited for; sets are read in the order they were used.
    GpuQueryRing ring;
    ring.configure(3);
    check(ring.read_next() == -1, "nothing to read before a frame");
    check(ring.begin() == 0 && ring.begin() == 1 && ring.begin() == 2, "three frames take sets 0, 1, 2");
    check(ring.begin() == -1 && ring.begin() == -1, "a fourth frame with every set in flight is skipped (no wait)");
    check(ring.read_next() == 0, "the oldest set is read first");
    ring.read_done();
    check(ring.read_next() == 1, "then the next oldest");
    check(ring.begin() == 0, "the set read is the next one used");
    check(ring.begin() == -1, "[control] sets 1 and 2 are still in flight: no set is handed out twice");
    ring.read_done();
    ring.read_done();
    check(ring.read_next() == 0 && ring.waiting() == 1, "reading continues in use order across the wrap");
    ring.read_done();
    check(ring.read_next() == -1 && ring.waiting() == 0, "everything read");
    ring.read_done();  // reading more than was used changes nothing
    check(ring.waiting() == 0 && ring.begin() == 1, "an extra read_done is ignored; frames go on with the next set");
    // A GPU that runs two frames behind: frames 0..99 with the result of frame n ready at frame n + 2.
    GpuQueryRing lag;
    lag.configure(4);
    int timed = 0, skipped = 0, read = 0;
    int used_by_frame[100];
    for (int frame = 0; frame < 100; ++frame) {
        // Results ready: every set whose frame is at least 2 frames old.
        while (lag.read_next() >= 0 && read < frame - 1) {
            lag.read_done();
            ++read;
        }
        used_by_frame[frame] = lag.begin();
        if (used_by_frame[frame] >= 0)
            ++timed;
        else
            ++skipped;
    }
    check(timed == 100 && skipped == 0, "with four sets a GPU two frames behind times every frame");
    check(used_by_frame[0] == 0 && used_by_frame[5] == 1 && used_by_frame[99] == 3, "sets are used in turn");
    GpuQueryRing stuck;
    stuck.configure(4);
    int stuck_timed = 0;
    for (int frame = 0; frame < 10; ++frame)
        stuck_timed += stuck.begin() >= 0 ? 1 : 0;
    check(stuck_timed == 4, "a GPU that never finishes: four frames timed, the rest skipped (never a wait)");
}

}  // namespace

int main() {
    ring_tests();
    graph_tests();
    scale_tests();
    rate_tests();
    percentile_tests();
    gpu_time_tests();
    std::printf("perf_stats_tests: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
