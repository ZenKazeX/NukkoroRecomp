#pragma once

// The performance HUD's numbers (docs/re/independent-frame/PERFORMANCE_HUD.md): sample stores and the statistics
// read from them. No device, no window, no clock of its own - every time is given by the caller, so the tests drive
// it with made-up samples. Nothing here allocates after construction.
//
//   SampleRing   the last kCapacity samples of one quantity with their times: percentiles, mean, minimum and maximum
//                over a rolling window of time (the window is stated on the HUD).
//   ColumnGraph  the same quantity as a scrolling graph: time cut into equal slices, one per graph column, each
//                keeping the smallest and the largest sample that fell into it. A spike one sample long is therefore
//                always on the graph, however many samples share its column; nothing is averaged.
//   Rate         events per second over a sliding window (ticks, pictures, GPU completions).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gekko::perf {

class SampleRing {
public:
    static constexpr std::size_t kCapacity = 32768;  // 13 s at 2,500 samples a second, 9 minutes at 60

    SampleRing() : values_(kCapacity), times_(kCapacity), scratch_(kCapacity) {}

    void add(std::int64_t now_ns, float value) noexcept {
        values_[head_] = value;
        times_[head_] = now_ns;
        head_ = (head_ + 1u) % kCapacity;
        if (count_ < kCapacity)
            ++count_;
    }
    void clear() noexcept { head_ = count_ = 0; }
    std::size_t size() const noexcept { return count_; }
    float last() const noexcept { return count_ != 0u ? values_[(head_ + kCapacity - 1u) % kCapacity] : 0.0f; }

    struct Summary {
        std::size_t samples = 0;  // in the window
        double seconds = 0.0;     // the window actually covered (shorter than asked while the store fills)
        float mean = 0, minimum = 0, maximum = 0, p50 = 0, p95 = 0, p99 = 0, p999 = 0;
    };
    // The samples no older than window_ns at now_ns. A percentile p is the smallest sample that at least p of the
    // samples do not exceed (nearest rank); with fewer than 1 / (1 - p) samples it is the maximum.
    Summary summary(std::int64_t now_ns, std::int64_t window_ns) noexcept {
        Summary out;
        std::size_t n = 0;
        double sum = 0.0;
        std::int64_t oldest = now_ns;
        for (std::size_t back = 1; back <= count_; ++back) {
            const std::size_t i = (head_ + kCapacity - back) % kCapacity;
            if (now_ns - times_[i] > window_ns)
                break;
            scratch_[n++] = values_[i];
            sum += values_[i];
            oldest = times_[i];
        }
        if (n == 0u)
            return out;
        out.samples = n;
        out.seconds = static_cast<double>(now_ns - oldest) / 1e9;
        out.mean = static_cast<float>(sum / static_cast<double>(n));
        const auto ends = std::minmax_element(scratch_.begin(), scratch_.begin() + static_cast<std::ptrdiff_t>(n));
        out.minimum = *ends.first;
        out.maximum = *ends.second;
        // From the highest rank down: once rank k is in place everything below it lies before it, so each lower
        // rank is looked for in a shorter range (about two passes over the window in all, not four).
        std::size_t end = n;
        const auto rank = [&](double p) {
            const std::size_t k = std::min(n - 1u, static_cast<std::size_t>(std::ceil(p * static_cast<double>(n))) -
                                                       (p > 0.0 ? 1u : 0u));
            if (k < end) {
                std::nth_element(scratch_.begin(), scratch_.begin() + static_cast<std::ptrdiff_t>(k),
                                 scratch_.begin() + static_cast<std::ptrdiff_t>(end));
                end = k + 1u;  // the next, lower rank lies at or before k
            }
            return scratch_[k];
        };
        out.p999 = rank(0.999);
        out.p99 = rank(0.99);
        out.p95 = rank(0.95);
        out.p50 = rank(0.50);
        return out;
    }

private:
    std::vector<float> values_;
    std::vector<std::int64_t> times_;
    std::vector<float> scratch_;
    std::size_t head_ = 0, count_ = 0;
};

class ColumnGraph {
public:
    static constexpr std::size_t kMaxColumns = 512;
    struct Column {
        float lowest = 0, highest = 0;
        std::uint32_t samples = 0;  // 0: nothing fell into this slice
    };

    // `columns` slices covering `history_ns` in all. Forgets what it held.
    void configure(std::size_t columns, std::int64_t history_ns) noexcept {
        columns_ = std::clamp<std::size_t>(columns, 8u, kMaxColumns);
        slice_ns_ = std::max<std::int64_t>(history_ns / static_cast<std::int64_t>(columns_), 1);
        for (Column& c : ring_)
            c = Column{};
        have_slice_ = false;
    }
    std::size_t columns() const noexcept { return columns_; }
    std::int64_t slice_ns() const noexcept { return slice_ns_; }

    void add(std::int64_t now_ns, float value) noexcept {
        advance(now_ns);
        Column& c = ring_[static_cast<std::size_t>(slice_ % static_cast<std::int64_t>(columns_))];
        if (c.samples == 0u) {
            c.lowest = c.highest = value;
        } else {
            c.lowest = std::min(c.lowest, value);
            c.highest = std::max(c.highest, value);
        }
        ++c.samples;
    }
    // Time passes without samples too (the graph scrolls on, the slices stay empty).
    void advance(std::int64_t now_ns) noexcept {
        const std::int64_t slice = now_ns / slice_ns_;
        if (!have_slice_) {
            slice_ = slice;
            have_slice_ = true;
            return;
        }
        if (slice <= slice_)
            return;
        const std::int64_t steps = std::min<std::int64_t>(slice - slice_, static_cast<std::int64_t>(columns_));
        for (std::int64_t k = 1; k <= steps; ++k)
            ring_[static_cast<std::size_t>((slice - steps + k) % static_cast<std::int64_t>(columns_))] = Column{};
        slice_ = slice;
    }
    // Column `i` of the graph, 0 the oldest and columns() - 1 the slice time is in now.
    const Column& column(std::size_t i) const noexcept {
        const std::int64_t n = static_cast<std::int64_t>(columns_);
        const std::int64_t slice = slice_ - (n - 1 - static_cast<std::int64_t>(i));
        return ring_[static_cast<std::size_t>(((slice % n) + n) % n)];
    }
    float highest() const noexcept {
        float top = 0.0f;
        for (std::size_t i = 0; i < columns_; ++i)
            if (column(i).samples != 0u)
                top = std::max(top, column(i).highest);
        return top;
    }

private:
    std::array<Column, kMaxColumns> ring_{};
    std::size_t columns_ = 256;
    std::int64_t slice_ns_ = 1;
    std::int64_t slice_ = 0;
    bool have_slice_ = false;
};

// The graph's top for a largest value: the next of 1, 2, 5 x 10^n at or above it, so the axis labels are round and a
// sub-millisecond frame time fills the graph as well as a 33 ms one.
inline float nice_ceiling(float value) noexcept {
    if (!(value > 0.0f) || !std::isfinite(value))
        return 1.0f;
    const float decade = std::pow(10.0f, std::floor(std::log10(value)));
    for (const float step : {1.0f, 2.0f, 5.0f, 10.0f})
        if (value <= step * decade * 1.0001f)
            return step * decade;
    return 10.0f * decade;
}

class Rate {
public:
    void add(std::int64_t now_ns, std::uint64_t events = 1) noexcept {
        if (start_ns_ == 0)
            start_ns_ = now_ns;
        // The event that ends a window opens the next one: a window holds the events of [start, end), so a steady
        // source reads its exact rate (counting both ends would read one event too many).
        roll(now_ns);
        pending_ += events;
    }
    // Events per second over the last completed half second (0 until one has completed).
    double per_second(std::int64_t now_ns) noexcept {
        roll(now_ns);
        // Nothing for two windows: the rate is 0, not the last one measured.
        return now_ns - start_ns_ > 2 * kWindowNs ? 0.0 : value_;
    }

private:
    static constexpr std::int64_t kWindowNs = 500'000'000;
    void roll(std::int64_t now_ns) noexcept {
        if (start_ns_ == 0 || now_ns - start_ns_ < kWindowNs)
            return;
        if (now_ns - start_ns_ > 2 * kWindowNs) {
            value_ = 0.0;
            pending_ = 0;
            start_ns_ = now_ns;
            return;
        }
        value_ = static_cast<double>(pending_) * 1e9 / static_cast<double>(now_ns - start_ns_);
        pending_ = 0;
        start_ns_ = now_ns;
    }
    std::int64_t start_ns_ = 0;
    std::uint64_t pending_ = 0;
    double value_ = 0.0;
};

}  // namespace gekko::perf
