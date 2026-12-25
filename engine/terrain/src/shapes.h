#pragma once

// Signed distances of the stroke shapes, below 0 inside, and the noise that roughens them. Only + - * / sqrt and floor,
// which every machine rounds alike.

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "aether/terrain/terrain.h"

namespace aether::terrain {

inline float smooth01(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3 - 2 * x);
}
float noise3(float x, float y, float z, std::uint32_t seed);  // -1 to 1
float fbm3(float x, float y, float z, std::uint32_t seed);    // three octaves of it, -1 to 1
// What a stroke's `rough` adds, in the octaves of it that cells of this size can carry.
float roughness(Vec3 p, float cell, std::uint32_t seed);

struct Box {
    Vec3 min{}, max{};
    bool meets(const Box& o) const {
        return min.x <= o.max.x && max.x >= o.min.x && min.y <= o.max.y && max.y >= o.min.y && min.z <= o.max.z && max.z >= o.min.z;
    }
};

// Where the shape is, without noise or blending. `floor` is the bottom of the terrain, down to which ground fills.
Box box_of(const Shape& shape, float floor);
float distance(const Shape& shape, Vec3 p, float floor);
// The height that flatten brings the ground to at p, seen from above, and how far p is outside the shape's outline.
struct Level {
    float height = 0, outside = 0;
};
Level level_of(const Shape& shape, Vec3 p);

}  // namespace aether::terrain
