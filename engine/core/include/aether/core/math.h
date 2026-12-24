#pragma once

#include <array>

namespace aether {

// Right-handed, Y up, -Z forward; metres and radians.
struct Vec3 {
    float x = 0, y = 0, z = 0;
    friend bool operator==(const Vec3&, const Vec3&) = default;
};

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
    friend bool operator==(const Quat&, const Quat&) = default;
};

// Column-major, column vectors: m[column * 4 + row]. Translation is in m[12..14].
struct Mat4 {
    std::array<float, 16> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    friend bool operator==(const Mat4&, const Mat4&) = default;
};

Mat4 operator*(const Mat4& a, const Mat4& b);
Mat4 compose(const Vec3& translation, const Quat& rotation, const Vec3& scale);  // T * R * S
// The parts that compose() would make `m` of. Shear is left out, and a mirrored matrix gets a negative x scale.
struct Parts {
    Vec3 translation{};
    Quat rotation{};
    Vec3 scale{1, 1, 1};
};
Parts decompose(const Mat4& m);
Mat4 affine_inverse(const Mat4& m);  // of one with the last row 0 0 0 1; the identity if there is none
Vec3 transform_point(const Mat4& m, const Vec3& p);
// Rotation about fixed X, then Y, then Z.
Quat quat_from_euler(float x, float y, float z);

}  // namespace aether
