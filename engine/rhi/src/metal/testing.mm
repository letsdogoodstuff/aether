#include "../testing.h"

#include "internal.h"

namespace aether::rhi::testing {

std::size_t lose(std::string_view label, std::string_view reason) {
    const auto found = detail::devices(label);
    for (const auto& d : found) {
        const std::lock_guard lock(d->feedback->mutex);
        d->feedback->lose(std::string(reason));
    }
    return found.size();
}

std::size_t fail_oldest(std::string_view label, std::string_view reason) {
    std::size_t failed = 0;
    for (const auto& d : detail::devices(label)) {
        const std::lock_guard lock(d->feedback->mutex);
        std::size_t queue = 0;
        std::uint64_t oldest = 0;
        double begun = 0;
        for (std::size_t q = 0; q < d->feedback->notes.size(); ++q)
            for (const auto& [value, note] : d->feedback->notes[q])
                if (oldest == 0 || note.begun < begun) queue = q, oldest = value, begun = note.begun;
        if (oldest == 0) continue;
        d->feedback->lose(std::string(reason), queue, oldest, 0, 0);
        ++failed;
    }
    return failed;
}

void allow_scalers() { detail::no_more_scalers = false; }

void set_stall_limit(std::string_view label, double seconds) {
    for (const auto& d : detail::devices(label)) {
        const std::lock_guard lock(d->feedback->mutex);
        d->feedback->stall_limit = seconds;
    }
}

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
