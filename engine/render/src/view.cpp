#include "view.h"

#include <cmath>

#include "vec.h"

namespace aether::render {

Mat4 clip_from_world(const RenderCamera& c, const Mat4& t, std::uint32_t width, std::uint32_t height, gpu::float2 jitter) {
    const Vec3 right = column(t, 0), up = column(t, 1), back = column(t, 2), eye = column(t, 3);
    Mat4 view;
    view.m = {right.x, up.x, back.x, 0, right.y, up.y, back.y, 0, right.z, up.z, back.z, 0, -dot(right, eye), -dot(up, eye), -dot(back, eye), 1};
    const float w = static_cast<float>(width), h = static_cast<float>(height), n = c.near_plane, f = c.far_plane;
    // Moving the sample by +j moves the image by -j.
    const float jx = -2 * jitter[0] / w, jy = 2 * jitter[1] / h;
    Mat4 p;
    if (c.orthographic) {
        const float half_h = c.ortho_height / 2, half_w = half_h * w / h;
        p.m = {1 / half_w, 0, 0, 0, 0, 1 / half_h, 0, 0, 0, 0, 1 / (f - n), 0, jx, jy, f / (f - n), 1};
    } else {
        const float tan_y = std::tan(c.fov_y / 2), tan_x = tan_y * w / h;
        p.m = {1 / tan_x, 0, 0, 0, 0, 1 / tan_y, 0, 0, -jx, -jy, n / (f - n), -1, 0, 0, n * f / (f - n), 0};
    }
    return p * view;
}

gpu::Frame make_frame(const RenderCamera& c, std::uint32_t width, std::uint32_t height, gpu::float2 jitter, float exposure,
                      std::uint32_t index, std::uint32_t light_count) {
    const float half_h = c.orthographic ? c.ortho_height / 2 : std::tan(c.fov_y / 2);
    const float half_w = half_h * static_cast<float>(width) / static_cast<float>(height);
    return {.clip_from_world = clip_from_world(c, c.transform, width, height, jitter),
            .clip_from_world_still = clip_from_world(c, c.transform, width, height),
            .previous_clip_from_world = clip_from_world(c, c.previous_transform, width, height),
            .eye = four(column(c.transform, 3), c.orthographic ? 1.0f : 0.0f),
            .forward = four(column(c.transform, 2) * -1, c.near_plane),
            .right = four(column(c.transform, 0) * half_w, c.far_plane),
            .up = four(column(c.transform, 1) * half_h),
            .size = {width, height},
            .jitter = jitter,
            .exposure = exposure,
            .index = index,
            .light_count = light_count};
}

float exposure_scale(float ev100) { return 1 / (1.2f * std::exp2(ev100)); }

gpu::float2 frame_jitter(std::uint32_t index) {
    if (index == 0) return {0, 0};
    const auto radical = [](std::uint32_t i, std::uint32_t base) {
        float out = 0, f = 1;
        for (; i != 0; i /= base) {
            f /= static_cast<float>(base);
            out += f * static_cast<float>(i % base);
        }
        return out;
    };
    return {radical(index, 2) - 0.5f, radical(index, 3) - 0.5f};
}

gpu::float2 rest_jitter(std::uint32_t index) {
    if (index == 0) return {0, 0};
    const auto turn = [index](std::uint32_t step) { return static_cast<float>((index * step) >> 8) / 16777216.0f - 0.5f; };
    return {turn(1497195729u), turn(822824255u)};
}

Frustum::Frustum(const Mat4& m) {
    const auto x = row(m, 0), y = row(m, 1), z = row(m, 2), w = row(m, 3);
    for (std::size_t i = 0; i < 4; ++i) {
        planes[0][i] = w[i] + x[i];
        planes[1][i] = w[i] - x[i];
        planes[2][i] = w[i] + y[i];
        planes[3][i] = w[i] - y[i];
        planes[4][i] = z[i];
        planes[5][i] = w[i] - z[i];
    }
}
bool Frustum::touches(const Bounds& b) const {
    for (const auto& p : planes) {
        const float x = p[0] > 0 ? b.max.x : b.min.x, y = p[1] > 0 ? b.max.y : b.min.y, z = p[2] > 0 ? b.max.z : b.min.z;
        if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0) return false;
    }
    return true;
}

}  // namespace aether::render
