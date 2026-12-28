#pragma once
// Local axes for ray tracing a rigid batch. The engine still receives
// Godot's transforms and world bounds for culling and motion.
#include <algorithm>
#include <array>
#include <cmath>
#include "aether/render/mesh.h"

namespace aether::godot_adapter {

// Diagonal girders and walls can put a ray inside hundreds of overlapping
// boxes. Try an orthogonal frame suggested by the long horizontal edges.
// Compare the area of the triangle boxes before using it. This runs only at
// upload. Neither indices, part boundaries nor raster geometry change.
inline Mat4 align_for_rays(render::MeshData& data) {
    if (!data.skin.empty() || data.indices.size() < 192 || data.positions.empty()) return {};
    struct Axis {
        double weight = 0;
        float longest = 0, x = 1, z = 0;
    };
    std::array<Axis, 128> axes{};
    const auto edge = [&](Vec3 a, Vec3 b) {
        float x = b.x - a.x, z = b.z - a.z;
        // All four directions of a rectangular grid vote for the same axis.
        if (std::abs(z) > std::abs(x)) { const float t = x; x = z; z = -t; }
        if (x < 0) { x = -x; z = -z; }
        const float length2 = x*x + z*z;
        if (length2 < .25f || !std::isfinite(length2)) return;
        const auto bin = static_cast<std::size_t>(std::clamp(64.5f + 64.f * (z / x), 0.f, 128.f));
        Axis& target = axes[bin % axes.size()];
        target.weight += length2;
        if (target.longest < length2) {
            target.longest = length2;
            target.x = x;
            target.z = z;
        }
    };
    const auto& p = data.positions;
    const auto& ids = data.indices;
    for (std::size_t i = 0; i + 2 < ids.size(); i += 3) {
        const Vec3 a = p[ids[i]], b = p[ids[i+1]], c = p[ids[i+2]];
        edge(a,b); edge(b,c); edge(c,a);
    }
    const auto& choice = *std::ranges::max_element(axes, {}, &Axis::weight);
    if (choice.longest < 4 || std::abs(choice.z) < .025f * choice.x) return {};
    const float cosine = choice.x / std::sqrt(choice.longest), sine = choice.z / std::sqrt(choice.longest);
    const auto turn = [&](Vec3 v) { return Vec3{cosine*v.x + sine*v.z, v.y, cosine*v.z - sine*v.x}; };
    const auto cost = [](Vec3 a, Vec3 b, Vec3 c) {
        const double x = std::max({a.x,b.x,c.x}) - std::min({a.x,b.x,c.x});
        const double y = std::max({a.y,b.y,c.y}) - std::min({a.y,b.y,c.y});
        const double z = std::max({a.z,b.z,c.z}) - std::min({a.z,b.z,c.z});
        return x*y + y*z + z*x;
    };
    double before = 0, after = 0;
    for (std::size_t i = 0; i + 2 < ids.size(); i += 3) {
        const Vec3 a = p[ids[i]], b = p[ids[i+1]], c = p[ids[i+2]];
        before += cost(a,b,c);
        after += cost(turn(a),turn(b),turn(c));
    }
    if (!(after < .85 * before)) return {};
    Vec3 low = p.front(), high = p.front();
    for (const auto& v : p) {
        low = {std::min(low.x,v.x),std::min(low.y,v.y),std::min(low.z,v.z)};
        high = {std::max(high.x,v.x),std::max(high.y,v.y),std::max(high.z,v.z)};
    }
    const Vec3 middle{low.x*.5f + high.x*.5f,low.y*.5f + high.y*.5f,low.z*.5f + high.z*.5f};
    for (auto& v : data.positions) v = turn({v.x - middle.x, v.y - middle.y, v.z - middle.z});
    for (auto& n : data.normals) n = turn(n);
    return Mat4{{cosine,0,sine,0, 0,1,0,0, -sine,0,cosine,0, middle.x,middle.y,middle.z,1}};
}

}  // namespace aether::godot_adapter
