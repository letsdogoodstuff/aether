#include "glass_order.h"

#include <algorithm>
#include <numeric>

#include "vec.h"

namespace aether::render {

// Whether nothing of `a` can hide anything of `b`.
static bool behind(const Bounds& a, const Bounds& b, Vec3 eye) {
    return (a.max.x <= b.min.x && eye.x >= a.max.x) || (a.min.x >= b.max.x && eye.x <= a.min.x) ||
           (a.max.y <= b.min.y && eye.y >= a.max.y) || (a.min.y >= b.max.y && eye.y <= a.min.y) ||
           (a.max.z <= b.min.z && eye.z >= a.max.z) || (a.min.z >= b.max.z && eye.z <= a.min.z);
}

std::vector<std::uint32_t> far_to_near(std::span<const Bounds> bounds, Vec3 eye) {
    std::vector<float> distance;
    for (const Bounds& b : bounds) distance.push_back(length((b.min + b.max) * 0.5f - eye));
    std::vector<std::uint32_t> order(bounds.size());
    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, [&](std::uint32_t a, std::uint32_t b) { return distance[a] > distance[b]; });
    if (order.size() > kPartedAtMost) return order;

    // Depth first: before a box come those that have to. A circle of them is cut where it is entered.
    std::vector<std::uint32_t> out;
    std::vector<bool> seen(order.size());
    struct Step { std::uint32_t box; std::size_t next; };
    std::vector<Step> way;
    for (const std::uint32_t first : order) {
        if (seen[first]) continue;
        seen[first] = true;
        way.push_back({first, 0});
        while (!way.empty()) {
            const std::uint32_t box = way.back().box;
            std::size_t& next = way.back().next;
            while (next < order.size() && (seen[order[next]] || !behind(bounds[order[next]], bounds[box], eye) || behind(bounds[box], bounds[order[next]], eye))) ++next;
            if (next == order.size()) {
                out.push_back(box);
                way.pop_back();
            } else {
                const std::uint32_t other = order[next++];
                seen[other] = true;
                way.push_back({other, 0});
            }
        }
    }
    return out;
}

}  // namespace aether::render
