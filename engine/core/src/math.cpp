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
