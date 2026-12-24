#include "aether/core/math.h"

#include <cmath>
#include <cstddef>

namespace aether {

Mat4 operator*(const Mat4& a, const Mat4& b) {
    Mat4 out;
    for (std::size_t c = 0; c < 4; ++c) {
        for (std::size_t r = 0; r < 4; ++r) {
            float sum = 0;
            for (std::size_t k = 0; k < 4; ++k) sum += a.m[k * 4 + r] * b.m[c * 4 + k];
            out.m[c * 4 + r] = sum;
        }
    }
    return out;
}

Mat4 compose(const Vec3& t, const Quat& q, const Vec3& s) {
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    Mat4 out;
    out.m = {(1 - 2 * (yy + zz)) * s.x, 2 * (xy + wz) * s.x,       2 * (xz - wy) * s.x,       0,
             2 * (xy - wz) * s.y,       (1 - 2 * (xx + zz)) * s.y, 2 * (yz + wx) * s.y,       0,
             2 * (xz + wy) * s.z,       2 * (yz - wx) * s.z,       (1 - 2 * (xx + yy)) * s.z, 0,
             t.x,                       t.y,                       t.z,                       1};
    return out;
}

Parts decompose(const Mat4& m) {
    Parts out;
    out.translation = {m.m[12], m.m[13], m.m[14]};
    std::array<std::array<float, 3>, 3> c{};  // columns
    std::array<float, 3> s{};
    for (std::size_t i = 0; i < 3; ++i) {
        c[i] = {m.m[i * 4], m.m[i * 4 + 1], m.m[i * 4 + 2]};
        s[i] = std::sqrt(c[i][0] * c[i][0] + c[i][1] * c[i][1] + c[i][2] * c[i][2]);
    }
    const float volume = c[0][0] * (c[1][1] * c[2][2] - c[1][2] * c[2][1]) - c[1][0] * (c[0][1] * c[2][2] - c[0][2] * c[2][1]) +
                         c[2][0] * (c[0][1] * c[1][2] - c[0][2] * c[1][1]);
    if (volume < 0) s[0] = -s[0];
    out.scale = {s[0], s[1], s[2]};
    for (std::size_t i = 0; i < 3; ++i) {
        if (!(std::fabs(s[i]) > 1e-20f)) return out;  // flat: any rotation would do
        for (float& v : c[i]) v /= s[i];
    }
    // From the largest of the four, which keeps the others exact.
    const std::array<float, 4> four{1 + c[0][0] - c[1][1] - c[2][2], 1 - c[0][0] + c[1][1] - c[2][2], 1 - c[0][0] - c[1][1] + c[2][2], 1 + c[0][0] + c[1][1] + c[2][2]};
    std::size_t most = 3;
    for (std::size_t i = 0; i < 3; ++i)
        if (four[i] > four[most]) most = i;
    const float yz = c[1][2] - c[2][1], zx = c[2][0] - c[0][2], xy = c[0][1] - c[1][0];
    Quat q;
    if (most == 3) q = {yz, zx, xy, four[3]};
    else if (most == 0) q = {four[0], c[1][0] + c[0][1], c[2][0] + c[0][2], yz};
    else if (most == 1) q = {c[1][0] + c[0][1], four[1], c[2][1] + c[1][2], zx};
    else q = {c[2][0] + c[0][2], c[2][1] + c[1][2], four[2], xy};
    const float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    out.rotation = {q.x / l, q.y / l, q.z / l, q.w / l};
    return out;
}

Mat4 affine_inverse(const Mat4& m) {
    const auto at = [&](std::size_t r, std::size_t c) { return m.m[c * 4 + r]; };
    Mat4 out;
    const float a = at(1, 1) * at(2, 2) - at(1, 2) * at(2, 1), b = at(1, 2) * at(2, 0) - at(1, 0) * at(2, 2), c = at(1, 0) * at(2, 1) - at(1, 1) * at(2, 0);
    const float volume = at(0, 0) * a + at(0, 1) * b + at(0, 2) * c;
    if (!(std::fabs(volume) > 0) || !std::isfinite(1 / volume)) return out;
    const float i = 1 / volume;
    out.m = {a * i, b * i, c * i, 0,
             (at(0, 2) * at(2, 1) - at(0, 1) * at(2, 2)) * i, (at(0, 0) * at(2, 2) - at(0, 2) * at(2, 0)) * i, (at(0, 1) * at(2, 0) - at(0, 0) * at(2, 1)) * i, 0,
             (at(0, 1) * at(1, 2) - at(0, 2) * at(1, 1)) * i, (at(0, 2) * at(1, 0) - at(0, 0) * at(1, 2)) * i, (at(0, 0) * at(1, 1) - at(0, 1) * at(1, 0)) * i, 0,
             0, 0, 0, 1};
    const Vec3 t = transform_point(out, {m.m[12], m.m[13], m.m[14]});
    out.m[12] = -t.x;
    out.m[13] = -t.y;
    out.m[14] = -t.z;
    return out;
}

Vec3 transform_point(const Mat4& a, const Vec3& p) {
    return {a.m[0] * p.x + a.m[4] * p.y + a.m[8] * p.z + a.m[12],
            a.m[1] * p.x + a.m[5] * p.y + a.m[9] * p.z + a.m[13],
            a.m[2] * p.x + a.m[6] * p.y + a.m[10] * p.z + a.m[14]};
}

Quat quat_from_euler(float x, float y, float z) {
    const float cx = std::cos(x / 2), sx = std::sin(x / 2);
    const float cy = std::cos(y / 2), sy = std::sin(y / 2);
    const float cz = std::cos(z / 2), sz = std::sin(z / 2);
    return {sx * cy * cz - cx * sy * sz, cx * sy * cz + sx * cy * sz, cx * cy * sz - sx * sy * cz,
            cx * cy * cz + sx * sy * sz};
}

}  // namespace aether
