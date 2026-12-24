#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace aether::rhi::detail {

// Maps handles to shared objects. A removed slot gets a new generation, so old handles never resolve again.
template <class H, class T>
class HandleTable {
public:
    H insert(std::shared_ptr<T> object) {
        const std::lock_guard lock(mutex_);
        std::uint32_t index = 0;
        if (free_.empty()) {
            index = static_cast<std::uint32_t>(slots_.size());
            slots_.emplace_back();
        } else {
            index = free_.back();
            free_.pop_back();
        }
        slots_[index].object = std::move(object);
        return H{index, slots_[index].generation};
    }

    std::shared_ptr<T> get(H handle) const {
        const std::lock_guard lock(mutex_);
        return valid(handle) ? slots_[handle.index].object : nullptr;
    }

    std::shared_ptr<T> remove(H handle) {
        const std::lock_guard lock(mutex_);
        if (!valid(handle)) return nullptr;
        Slot& slot = slots_[handle.index];
        // A slot whose generation would wrap is abandoned.
        if (++slot.generation != 0) free_.push_back(handle.index);
        return std::exchange(slot.object, nullptr);
    }

    void clear() {
        std::vector<Slot> dropped;
        const std::lock_guard lock(mutex_);
        dropped.swap(slots_);
        free_.clear();
    }

private:
    struct Slot {
        std::uint32_t generation = 1;
        std::shared_ptr<T> object;
    };
    bool valid(H handle) const {
        return handle.index < slots_.size() && handle.generation != 0 &&
               slots_[handle.index].generation == handle.generation && slots_[handle.index].object;
    }

    mutable std::mutex mutex_;
    std::vector<Slot> slots_;
    std::vector<std::uint32_t> free_;
};

}  // namespace aether::rhi::detail
