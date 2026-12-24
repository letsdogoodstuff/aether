#pragma once

// How badly the tree over a figure's triangles still fits after refits. A refit keeps which triangles lie together and only
// makes the boxes larger, so rays meet more of them the further the pose is from that of the build. The GPU's boxes cannot be
// read. So this keeps a small tree of its own over the boxes around what each joint moves, and compares the area of its nodes,
// relative to the root as rays see it, with what a new tree has in the same pose.

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include "aether/render/mesh.h"

namespace aether::render {

class ShapeWatch {
public:
    // Every pose. `built`: it is what the tree is built for now. The boxes stay the same ones in the same order until then.
    void look(std::span<const Bounds> boxes, bool built) {
        boxes_.assign(boxes.begin(), boxes.end());
        if (built || order_.size() != boxes_.size()) {
            order_ = sorted(boxes_);
            wear_ = 1;
            return;
        }
        const float now = cost(boxes_, order_), best = cost(boxes_, sorted(boxes_));
        wear_ = best > 0 ? now / best : 1;
    }
    // 1: as good as new.
    float wear() const { return wear_; }
    bool worn() const { return wear_ > kWorn; }
    // The tree is built again in the pose of the last look().
    void renew() {
        order_ = sorted(boxes_);
        wear_ = 1;
        ++number_;
    }
    std::uint64_t number() const { return number_; }

    static constexpr float kWorn = 1.5f;

private:
    static float area(const Bounds& b) {
        const float x = b.max.x - b.min.x, y = b.max.y - b.min.y, z = b.max.z - b.min.z;
        return x * y + y * z + z * x;
    }
    // The boxes in the order of a tree whose nodes halve their range: split along the longest side of the centres.
    static std::vector<std::uint32_t> sorted(std::span<const Bounds> boxes) {
        std::vector<std::uint32_t> order(boxes.size());
        for (std::uint32_t i = 0; i < order.size(); ++i) order[i] = i;
        split(boxes, order);
        return order;
    }
    static void split(std::span<const Bounds> boxes, std::span<std::uint32_t> part) {
        if (part.size() < 2) return;
        const auto center = [&](std::uint32_t i, int axis) {
            const Bounds& b = boxes[i];
            return axis == 0 ? b.min.x + b.max.x : axis == 1 ? b.min.y + b.max.y : b.min.z + b.max.z;
        };
        int longest = 0;
        float most = -1;
        for (int axis = 0; axis < 3; ++axis) {
            const auto [low, high] = std::ranges::minmax(part, {}, [&](std::uint32_t i) { return center(i, axis); });
            if (const float side = center(high, axis) - center(low, axis); side > most) most = side, longest = axis;
        }
        const std::size_t half = part.size() / 2;
        std::ranges::nth_element(part, part.begin() + static_cast<std::ptrdiff_t>(half), {}, [&](std::uint32_t i) { return std::pair(center(i, longest), i); });
        split(boxes, part.first(half));
        split(boxes, part.subspan(half));
    }
    static Bounds sum(std::span<const Bounds> boxes, std::span<const std::uint32_t> part, float& areas) {
        if (part.size() == 1) return boxes[part[0]];
        const std::size_t half = part.size() / 2;
        const Bounds all = merge(sum(boxes, part.first(half), areas), sum(boxes, part.subspan(half), areas));
        areas += area(all);
        return all;
    }
    static float cost(std::span<const Bounds> boxes, std::span<const std::uint32_t> order) {
        if (order.size() < 2) return 1;
        float areas = 0;
        const float root = area(sum(boxes, order, areas));
        return root > 0 ? areas / root : 1;
    }

    std::vector<Bounds> boxes_;
    std::vector<std::uint32_t> order_;
    float wear_ = 1;
    std::uint64_t number_ = 0;
};

}  // namespace aether::render
