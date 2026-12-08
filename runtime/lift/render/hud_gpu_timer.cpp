// GPU time per frame for the performance HUD on Direct3D 12. Contract: render/hud_gpu_timer.h.

#include "render/hud_gpu_timer.h"

namespace shadow::render {

bool HudGpuTimer::create(ID3D12Device* device, ID3D12CommandQueue* queue, std::uint32_t slots) {
    destroy();
    if (device == nullptr || queue == nullptr || slots == 0u)
        return false;
    if (FAILED(queue->GetTimestampFrequency(&frequency_)) || frequency_ == 0u)
        return false;
    D3D12_QUERY_HEAP_DESC heap{};
    heap.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    heap.Count = slots * 2u;
    if (FAILED(device->CreateQueryHeap(&heap, IID_PPV_ARGS(&heap_)))) {
        destroy();
        return false;
    }
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = static_cast<UINT64>(slots) * 2u * sizeof(std::uint64_t);
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &buffer,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback_)))) {
        destroy();
        return false;
    }
    pending_.assign(slots, 0u);
    samples_ = GpuTimeSamples{};
    return true;
}

void HudGpuTimer::destroy() {
    if (readback_ != nullptr)
        readback_->Release();
    if (heap_ != nullptr)
        heap_->Release();
    readback_ = nullptr;
    heap_ = nullptr;
    pending_.clear();
}

void HudGpuTimer::collect(std::uint32_t slot) {
    if (heap_ == nullptr || slot >= pending_.size() || pending_[slot] == 0u)
        return;
    pending_[slot] = 0u;
    const SIZE_T offset = static_cast<SIZE_T>(slot) * 2u * sizeof(std::uint64_t);
    const D3D12_RANGE range{offset, offset + 2u * sizeof(std::uint64_t)};
    void* data = nullptr;
    if (SUCCEEDED(readback_->Map(0, &range, &data)) && data != nullptr) {
        const auto* stamps = reinterpret_cast<const std::uint64_t*>(static_cast<const std::uint8_t*>(data) + offset);
        // Direct3D 12 has no disjoint query: its timestamps stay comparable across power-state changes.
        samples_.take(gpu_span(stamps[0], stamps[1], frequency_, false));
        const D3D12_RANGE nothing{0, 0};
        readback_->Unmap(0, &nothing);
    }
}

void HudGpuTimer::begin(ID3D12GraphicsCommandList* list, std::uint32_t slot) {
    if (heap_ == nullptr || slot >= pending_.size())
        return;
    collect(slot);  // the slot's last frame is complete: FrameLoop::begin waited for its fence
    list->EndQuery(heap_, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u);
}

void HudGpuTimer::end(ID3D12GraphicsCommandList* list, std::uint32_t slot) {
    if (heap_ == nullptr || slot >= pending_.size())
        return;
    list->EndQuery(heap_, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u + 1u);
    list->ResolveQueryData(heap_, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u, 2u, readback_,
                           static_cast<UINT64>(slot) * 2u * sizeof(std::uint64_t));
    pending_[slot] = 1u;
}

}  // namespace shadow::render
