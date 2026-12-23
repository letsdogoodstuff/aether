#pragma once

#include <array>
#include <cmath>
#include <cstddef>

#include "aether/core/math.h"

namespace aether::render {

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(Vec3 a) { return std::sqrt(dot(a, a)); }
// `otherwise` for a vector too short to have a direction.
inline Vec3 unit(Vec3 a, Vec3 otherwise) {
    const float l = length(a);
    return l > 1e-20f && std::isfinite(l) ? a * (1 / l) : otherwise;
}
inline Vec3 column(const Mat4& m, std::size_t c) { return {m.m[c * 4], m.m[c * 4 + 1], m.m[c * 4 + 2]}; }
inline float luminance(Vec3 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }
inline std::array<float, 4> four(Vec3 v, float w = 0) { return {v.x, v.y, v.z, w}; }
inline std::array<float, 4> row(const Mat4& m, std::size_t r) { return {m.m[r], m.m[4 + r], m.m[8 + r], m.m[12 + r]}; }

}  // namespace aether::render
