#include "aether/render/framing.h"

#include <algorithm>
#include <cmath>

#include "vec.h"

namespace aether::render {

RenderCamera look_at(Vec3 from, Vec3 at, float fov_y) {
    const Vec3 back = unit(from - at, {0, 0, 1});
    // Straight up or down, -Z is at the top.
    const Vec3 right = unit(cross(std::fabs(back.y) > 0.9999f ? Vec3{0, 0, back.y > 0 ? -1.0f : 1.0f} : Vec3{0, 1, 0}, back), {1, 0, 0});
    const Vec3 up = cross(back, right);
    RenderCamera c;
    c.transform.m = {right.x, right.y, right.z, 0, up.x, up.y, up.z, 0, back.x, back.y, back.z, 0, from.x, from.y, from.z, 1};
    c.previous_transform = c.transform;
    c.fov_y = fov_y;
    c.near_plane = 0.05f;
    c.far_plane = 10000;
    return c;
}

RenderCamera frame(const Bounds& b, Vec3 direction, float fov_y, float aspect) {
    const Vec3 middle = (b.min + b.max) * 0.5f;
    RenderCamera c = look_at(middle + unit(direction, {0, 0, 1}), middle, fov_y);
    const Vec3 right = column(c.transform, 0), up = column(c.transform, 1), back = column(c.transform, 2);
    const float tan_y = std::tan(fov_y / 2) * 0.88f, tan_x = tan_y * aspect;  // with a margin
    float distance = 0.1f;
    for (int i = 0; i < 8; ++i) {
        const Vec3 p = Vec3{(i & 1) != 0 ? b.max.x : b.min.x, (i & 2) != 0 ? b.max.y : b.min.y, (i & 4) != 0 ? b.max.z : b.min.z} - middle;
        distance = std::max(distance, dot(p, back) + std::max(std::fabs(dot(p, right)) / tan_x, std::fabs(dot(p, up)) / tan_y));
    }
    return look_at(middle + back * distance, middle, fov_y);
}

std::optional<Bounds> subject(const RenderScene& scene) {
    const auto extent = [](const Bounds& b) { return length(b.max - b.min); };
    std::vector<Bounds> all;
    for (const RenderInstance& i : scene.instances)
        if (i.camera_visible && !i.backdrop) all.push_back(i.bounds);
    if (all.empty()) return std::nullopt;
    std::ranges::sort(all, {}, extent);
    Bounds out = all.front();
    float extent_so_far = extent(out);
    for (const Bounds& b : all) {
        if (extent(b) > 4 * extent_so_far && &b != &all.front()) break;
        out = merge(out, b);
        extent_so_far = extent(out);
    }
    return out;
}

}  // namespace aether::render
