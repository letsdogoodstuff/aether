#include "../testing.h"

#include "internal.h"

namespace aether::rhi::testing {

std::shared_ptr<void> hold(std::string_view label) {
    const auto held = std::make_shared<std::vector<detail::ComPtr<ID3D12Fence>>>();
    for (const auto& d : detail::devices(label)) {
        detail::ComPtr<ID3D12Fence> fence;
        if (FAILED(d->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) continue;
        held->push_back(fence);
        const std::lock_guard lock(d->submit_mutex);
        for (const detail::Queue& queue : d->queues) queue.queue->Wait(fence.Get(), 1);
    }
    return {held.get(), [held](void*) { for (const auto& fence : *held) fence->Signal(1); }};
}

}  // namespace aether::rhi::testing
