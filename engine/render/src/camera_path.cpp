#include "aether/render/camera_path.h"

#include <algorithm>
#include <cmath>

#include "vec.h"

namespace aether::render {

RenderCamera along(std::span<const PathKey> keys, double time) {
    if (keys.empty()) return {};
    if (time <= keys.front().time || keys.size() == 1) return look_at(keys.front().position, keys.front().look_at, keys.front().fov_y);
    if (time >= keys.back().time) return look_at(keys.back().position, keys.back().look_at, keys.back().fov_y);
    const auto next = std::ranges::upper_bound(keys, time, {}, &PathKey::time);
    const auto i = static_cast<std::size_t>(next - keys.begin()) - 1;
    const PathKey &a = keys[i], &b = keys[i + 1];
    const auto length = static_cast<float>(b.time - a.time);
    const float t = static_cast<float>(time - a.time) / length, t2 = t * t, t3 = t2 * t;
    // Cubic Hermite curves whose speed at a key is that of the straight line between its neighbours.
    const auto between = [&](auto&& of) {
        const auto speed = [&](std::size_t k) {
            if (k == 0 || k + 1 == keys.size()) return of(a) * 0.0f;
            return (of(keys[k + 1]) - of(keys[k - 1])) * (1 / static_cast<float>(keys[k + 1].time - keys[k - 1].time));
        };
        return of(a) * (2 * t3 - 3 * t2 + 1) + speed(i) * ((t3 - 2 * t2 + t) * length) + of(b) * (3 * t2 - 2 * t3) + speed(i + 1) * ((t3 - t2) * length);
    };
    return look_at(between([](const PathKey& k) { return k.position; }), between([](const PathKey& k) { return k.look_at; }),
                   std::clamp(between([](const PathKey& k) { return k.fov_y; }), 0.01f, 3.0f));
}

RenderCamera orbit(const RenderCamera& camera, Vec3 center, float radians) {
    const float c = std::cos(radians), s = std::sin(radians);
    const auto turn = [&](Vec3 v) { return Vec3{c * v.x + s * v.z, v.y, c * v.z - s * v.x}; };
    RenderCamera out = camera;
    for (std::size_t i = 0; i < 3; ++i) {
        const Vec3 axis = turn(column(camera.transform, i));
        out.transform.m[i * 4] = axis.x;
        out.transform.m[i * 4 + 1] = axis.y;
        out.transform.m[i * 4 + 2] = axis.z;
    }
    const Vec3 eye = turn(column(camera.transform, 3) - center) + center;
    out.transform.m[12] = eye.x;
    out.transform.m[13] = eye.y;
    out.transform.m[14] = eye.z;
    return out;
}

}  // namespace aether::render
