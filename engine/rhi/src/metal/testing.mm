#include "../testing.h"

#include "internal.h"

namespace aether::rhi::testing {

std::shared_ptr<void> hold(std::string_view label) {
    const auto held = std::make_shared<std::vector<id<MTLSharedEvent>>>();
    for (const auto& d : detail::devices(label)) {
        const id<MTLSharedEvent> event = [d->metal newSharedEvent];
        held->push_back(event);
        const std::lock_guard lock(d->submit_mutex);
        for (const detail::Queue& queue : d->queues) [queue.metal waitForEvent:event value:1];
    }
    return {held.get(), [held](void*) { for (const id<MTLSharedEvent>& event : *held) event.signaledValue = 1; }};
}

}  // namespace aether::rhi::testing
