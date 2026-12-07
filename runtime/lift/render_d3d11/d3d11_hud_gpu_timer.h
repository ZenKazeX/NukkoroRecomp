#pragma once

// GPU time per frame for the performance HUD on Direct3D 11 (src/gekko/perf_hud.cpp): the Direct3D 12 timer's
// counterpart (render/hud_gpu_timer.h), by the same rules (render/gpu_time.h).
//
// Each timed frame takes one query set from a ring of kSets: a D3D11_QUERY_TIMESTAMP_DISJOINT around it and two
// D3D11_QUERY_TIMESTAMPs, at the start and the end of what the frame records on the immediate context. The sets are
// read in order with GetData(D3D11_ASYNC_GETDATA_DONOTFLUSH), at the next frame's start and again after its end: a set
// the GPU has not finished is left for later (typically read one to three frames after its frame), never waited for.
// When every set is still in flight the frame is not timed (counted as skipped) rather than stalled. A span whose
// disjoint query reports a clock change, or a frequency of 0, is refused (counted as rejected, never shown).
//
// Made only while the HUD asks for it; without it not one query is issued.

#include <d3d11.h>

#include <cstdint>

#include "render/gpu_time.h"

namespace shadow::render {

class D3D11HudGpuTimer {
public:
    static constexpr int kSets = 4;

    ~D3D11HudGpuTimer() { destroy(); }
    bool create(ID3D11Device* device);
    void destroy();
    // Before the frame's first command: finished sets are read, then the frame's first timestamp is issued.
    void begin(ID3D11DeviceContext* context);
    // After the frame's last command (before Present): the second timestamp, then the disjoint query ends.
    void end(ID3D11DeviceContext* context);
    // Reads every set the GPU has finished, in order, without waiting.
    void poll(ID3D11DeviceContext* context);

    const GpuTimeSamples& samples() const noexcept { return samples_; }

private:
    struct Set {
        ID3D11Query* disjoint = nullptr;
        ID3D11Query* begin = nullptr;
        ID3D11Query* end = nullptr;
    };
    Set sets_[kSets];
    GpuQueryRing ring_;
    int open_ = -1;  // the set of the frame between begin() and end(); -1: this frame is not timed
    GpuTimeSamples samples_;
};

}  // namespace shadow::render
