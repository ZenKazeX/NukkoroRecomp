// GPU time per frame for the performance HUD on Direct3D 11. Contract: render_d3d11/d3d11_hud_gpu_timer.h.

#include "render_d3d11/d3d11_hud_gpu_timer.h"

namespace shadow::render {

bool D3D11HudGpuTimer::create(ID3D11Device* device) {
    destroy();
    if (device == nullptr)
        return false;
    D3D11_QUERY_DESC disjoint{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    D3D11_QUERY_DESC stamp{D3D11_QUERY_TIMESTAMP, 0};
    for (Set& s : sets_) {
        if (FAILED(device->CreateQuery(&disjoint, &s.disjoint)) || FAILED(device->CreateQuery(&stamp, &s.begin)) ||
            FAILED(device->CreateQuery(&stamp, &s.end))) {
            destroy();
            return false;
        }
    }
    ring_.configure(kSets);
    open_ = -1;
    samples_ = GpuTimeSamples{};
    return true;
}

void D3D11HudGpuTimer::destroy() {
    for (Set& s : sets_) {
        ID3D11Query** queries[3] = {&s.disjoint, &s.begin, &s.end};
        for (ID3D11Query** q : queries) {
            if (*q != nullptr)
                (*q)->Release();
            *q = nullptr;
        }
    }
    open_ = -1;
}

void D3D11HudGpuTimer::poll(ID3D11DeviceContext* context) {
    if (context == nullptr || sets_[0].disjoint == nullptr)
        return;
    for (int set = ring_.read_next(); set >= 0; set = ring_.read_next()) {
        if (set == open_)
            return;  // the frame still being recorded
        const Set& s = sets_[set];
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
        const HRESULT hr = context->GetData(s.disjoint, &clock, sizeof(clock), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (hr == S_FALSE)
            return;  // not finished yet: neither it nor any later set (they finish in order); read next time
        if (hr != S_OK) {
            // A set that cannot be read (a removed device): refused, and the set is free again.
            samples_.take(GpuSpan{GpuSpanStatus::NoFrequency, 0.0});
            ring_.read_done();
            continue;
        }
        // The disjoint query has finished, so its two timestamps have too.
        UINT64 t0 = 0, t1 = 0;
        const bool stamps = context->GetData(s.begin, &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                            context->GetData(s.end, &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        if (stamps)
            samples_.take(gpu_span(t0, t1, clock.Frequency, clock.Disjoint != FALSE));
        else
            samples_.take(GpuSpan{GpuSpanStatus::NoFrequency, 0.0});
        ring_.read_done();
    }
}

void D3D11HudGpuTimer::begin(ID3D11DeviceContext* context) {
    open_ = -1;
    if (context == nullptr || sets_[0].disjoint == nullptr)
        return;
    poll(context);
    const int set = ring_.begin();
    if (set < 0) {
        ++samples_.skipped;  // every set is still in flight: this frame is not timed (no wait)
        return;
    }
    open_ = set;
    context->Begin(sets_[set].disjoint);
    context->End(sets_[set].begin);
}

void D3D11HudGpuTimer::end(ID3D11DeviceContext* context) {
    if (context == nullptr || open_ < 0)
        return;
    context->End(sets_[open_].end);
    context->End(sets_[open_].disjoint);
    open_ = -1;
    poll(context);  // an earlier frame may have finished meanwhile
}

}  // namespace shadow::render
