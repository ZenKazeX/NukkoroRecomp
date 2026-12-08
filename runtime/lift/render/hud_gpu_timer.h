#pragma once

// GPU time per frame for the performance HUD on Direct3D 12 (src/gekko/perf_hud.cpp): two timestamps a frame, at the
// start and the end of its command list, resolved into a readback buffer and read when the frame slot comes round
// again - after the fence wait the frame loop already makes for that slot, so nothing waits and nothing is read back
// from a frame still on the GPU. A capture (render_to_image), which waits for its own frame, is read at once
// (collect). Made only while the HUD asks for it; without it not one call is added to a command list. Unlike
// GEKKO_GPU_TRACE (gpu_timer.h) it keeps no rows: the newest valid span and counts (render/gpu_time.h, the rules the
// Direct3D 11 timer follows too).
//
// "GPU time" is the span between the two timestamps on the GPU's clock: the frame's own execution plus whatever the
// GPU did for others in between. It is not the time the frame waited in the queue before it started.

#include <d3d12.h>

#include <cstdint>
#include <vector>

#include "render/gpu_time.h"

namespace shadow::render {

class HudGpuTimer {
public:
    ~HudGpuTimer() { destroy(); }
    bool create(ID3D12Device* device, ID3D12CommandQueue* queue, std::uint32_t slots);
    void destroy();
    // Right after the frame loop returned `slot` (its previous frame is complete): that frame's time is taken, then
    // the new frame's first timestamp is recorded.
    void begin(ID3D12GraphicsCommandList* list, std::uint32_t slot);
    // Before the list is closed.
    void end(ID3D12GraphicsCommandList* list, std::uint32_t slot);
    // The slot's frame is known complete (its fence was waited for): its time is taken now.
    void collect(std::uint32_t slot);

    const GpuTimeSamples& samples() const noexcept { return samples_; }

private:
    ID3D12QueryHeap* heap_ = nullptr;
    ID3D12Resource* readback_ = nullptr;
    std::uint64_t frequency_ = 0;
    std::vector<std::uint8_t> pending_;
    GpuTimeSamples samples_;
};

}  // namespace shadow::render
