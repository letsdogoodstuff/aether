#include "lamp_memory.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

#include "vec.h"

namespace aether::render {

namespace {
// Whether `now` may light a place that `before` did not reach. How strong it is does not matter, nor its colour, as long as it is not dark.
bool reaches_elsewhere(const RenderLight& before, const RenderLight& now) {
    const auto dark = [](const RenderLight& l) { return !(l.intensity > 0) || !(l.color.x > 0 || l.color.y > 0 || l.color.z > 0); };
    return (dark(before) && !dark(now)) || !(before.position == now.position) || now.range > before.range || !(before.direction == now.direction) || !(before.right == now.right) ||
           !(before.up == now.up) || before.radius != now.radius || before.cos_inner != now.cos_inner || before.cos_outer != now.cos_outer || before.half_width != now.half_width ||
           before.half_height != now.half_height || before.two_sided != now.two_sided || !(before.pattern == now.pattern);
}
float skin(const Bounds& b) {
    const Vec3 e = b.max - b.min;
    return e.x * e.y + e.y * e.z + e.z * e.x;
}
}  // namespace

bool LampMemory::number(std::span<const RenderLight> lights) {
    for (auto& [key, k] : known_) k.here = false;
    std::map<std::uint64_t, std::uint32_t> times;
    std::vector<std::uint32_t> next(kMostLamps * 2, kNone);
    std::vector<std::pair<std::uint32_t, Known*>> unknown;  // they get a bit when those of lamps that are gone are free
    others_ = lamps_ = 0;
    for (std::uint32_t i = 0; i < lights.size() && i < kMostLamps; ++i) {
        const RenderLight& l = lights[i];
        if (!l.cast_shadows || l.type == LightType::directional) {
            next[kMostLamps + others_++] = i;
            continue;
        }
        ++lamps_;
        const std::uint64_t id = l.entity.value << 2 | static_cast<std::uint64_t>(l.type);
        const auto [at, added] = known_.try_emplace({id, times[id]++});
        Known& k = at->second;
        k.here = true;
        if (added) {
            unknown.emplace_back(i, &k);
        } else {
            next[k.bit] = i;
            if (reaches_elsewhere(k.light, l)) fresh_[k.bit / 32] |= 1u << (k.bit % 32);
        }
        k.light = l;
    }
    std::erase_if(known_, [](const auto& one) { return !one.second.here; });
    std::uint32_t free = 0;
    for (const auto& [i, k] : unknown) {
        while (next[free] != kNone) ++free;
        k->bit = free;
        next[free] = i;
        fresh_[free / 32] |= 1u << (free % 32);
    }
    used_ = {};
    words_ = 0;
    for (std::uint32_t bit = 0; bit < kMostLamps; ++bit)
        if (next[bit] != kNone) used_[bit / 32] |= 1u << (bit % 32), words_ = bit / 32 + 1;
    if (next == numbers_) return false;
    numbers_ = std::move(next);
    return true;
}

LampMemory::Bits LampMemory::take_fresh() {
    Bits out = std::exchange(fresh_, {});
    for (std::size_t w = 0; w < out.size(); ++w) out[w] &= used_[w];
    return out;
}

std::vector<Bounds> few_boxes(std::vector<Bounds> boxes, std::size_t most) {
    if (boxes.size() < 2) return boxes;
    // In the order of a curve that fills space, neighbours in the list are neighbours in the world.
    Bounds all = boxes.front();
    for (const Bounds& b : boxes) all = merge(all, b);
    const Vec3 size = all.max - all.min;
    const float side = std::max({size.x, size.y, size.z, 1e-6f});
    const auto place = [&](const Bounds& b) {
        const Vec3 c = (b.min + b.max) * 0.5f - all.min;
        std::uint32_t code = 0;
        for (std::uint32_t bit = 0; bit < 10; ++bit) {
            const auto of = [&](float v) { return static_cast<std::uint32_t>(std::clamp(v / side, 0.0f, 1.0f) * 1023) >> bit & 1; };
            code |= (of(c.x) | of(c.y) << 1 | of(c.z) << 2) << (3 * bit);
        }
        return code;
    };
    std::vector<std::pair<std::uint32_t, Bounds>> order;
    order.reserve(boxes.size());
    for (const Bounds& b : boxes) order.emplace_back(place(b), b);
    std::ranges::stable_sort(order, {}, [](const auto& o) { return o.first; });
    // Together where one box is hardly larger than the two: as the parts of a thing.
    std::vector<Bounds> out;
    for (const auto& [code, b] : order) {
        if (!out.empty())
            if (const Bounds both = merge(out.back(), b); skin(both) <= 1.2f * (skin(out.back()) + skin(b))) {
                out.back() = both;
                continue;
            }
        out.push_back(b);
    }
    // Still too many. A crowd is first cut down in one go, or the search below would take long.
    if (out.size() > 4 * most) {
        const std::size_t before = out.size(), after = 4 * most;
        for (std::size_t i = 0; i < before; ++i) {
            const std::size_t to = i * after / before;
            out[to] = i == 0 || (i - 1) * after / before != to ? out[i] : merge(out[to], out[i]);
        }
        out.resize(after);
    }
    // Then the pair of neighbours whose common box is the smallest, again and again.
    while (out.size() > most) {
        std::size_t best = 0;
        float least = std::numeric_limits<float>::infinity();
        for (std::size_t i = 0; i + 1 < out.size(); ++i)
            if (const float s = skin(merge(out[i], out[i + 1])); s < least) least = s, best = i;
        out[best] = merge(out[best], out[best + 1]);
        out.erase(out.begin() + static_cast<std::ptrdiff_t>(best) + 1);
    }
    return out;
}

}  // namespace aether::render
