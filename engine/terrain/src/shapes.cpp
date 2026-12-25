#include "shapes.h"

#include <limits>

namespace aether::terrain {
namespace {

float lerp(float a, float b, float t) { return a + (b - a) * t; }
float length2(float a, float b) { return std::sqrt(a * a + b * b); }
float length3(float a, float b, float c) { return std::sqrt(a * a + b * b + c * c); }

float lattice(std::int32_t x, std::int32_t y, std::int32_t z, std::uint32_t seed) {
    std::uint32_t h = seed * 0x9E3779B1u ^ static_cast<std::uint32_t>(x) * 0x85EBCA77u ^ static_cast<std::uint32_t>(y) * 0xC2B2AE3Du ^
                      static_cast<std::uint32_t>(z) * 0x27D4EB2Fu;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return static_cast<float>(h >> 8) * (2.0f / 16777215.0f) - 1;
}

// The nearest point of the line through `points`, seen from above: how far, and the height there.
struct Near {
    float distance = std::numeric_limits<float>::max(), height = 0;
};
Near nearest_flat(const std::vector<Vec3>& points, float x, float z) {
    Near best;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const Vec3 a = points[i], b = points[std::min(i + 1, points.size() - 1)];
        const float ex = b.x - a.x, ez = b.z - a.z, len = ex * ex + ez * ez;
        const float t = len > 0 ? std::clamp(((x - a.x) * ex + (z - a.z) * ez) / len, 0.0f, 1.0f) : 0.0f;
        const float d = length2(x - a.x - ex * t, z - a.z - ez * t);
        if (d < best.distance) best = {d, lerp(a.y, b.y, t)};
    }
    return best;
}

// Of the outline in x and z: below 0 inside.
float polygon(const std::vector<Vec3>& points, float x, float z) {
    float d = std::numeric_limits<float>::max();
    bool inside = false;
    for (std::size_t i = 0, j = points.size() - 1; i < points.size(); j = i++) {
        const Vec3 a = points[i], b = points[j];
        const float ex = b.x - a.x, ez = b.z - a.z, wx = x - a.x, wz = z - a.z, len = ex * ex + ez * ez;
        const float t = len > 0 ? std::clamp((wx * ex + wz * ez) / len, 0.0f, 1.0f) : 0.0f;
        d = std::min(d, length2(wx - ex * t, wz - ez * t));
        if ((a.z > z) != (b.z > z) && x < a.x + (z - a.z) / (b.z - a.z) * ex) inside = !inside;
    }
    return inside ? -d : d;
}

float rectangle(const Vec3& min, const Vec3& max, float x, float z) { return std::max({min.x - x, x - max.x, min.z - z, z - max.z}); }

float radius_at(const Shape& s, std::size_t i) { return s.radii.empty() ? s.radius : s.radii[std::min(i, s.radii.size() - 1)]; }

}  // namespace

float noise3(float x, float y, float z, std::uint32_t seed) {
    const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    const auto i = static_cast<std::int32_t>(fx), j = static_cast<std::int32_t>(fy), k = static_cast<std::int32_t>(fz);
    const float u = smooth01(x - fx), v = smooth01(y - fy), w = smooth01(z - fz);
    const auto at = [&](int a, int b, int c) { return lattice(i + a, j + b, k + c, seed); };
    return lerp(lerp(lerp(at(0, 0, 0), at(1, 0, 0), u), lerp(at(0, 1, 0), at(1, 1, 0), u), v),
                lerp(lerp(at(0, 0, 1), at(1, 0, 1), u), lerp(at(0, 1, 1), at(1, 1, 1), u), v), w);
}

float fbm3(float x, float y, float z, std::uint32_t seed) {
    return (noise3(x, y, z, seed) + 0.5f * noise3(x * 2.03f, y * 2.03f, z * 2.03f, seed + 1) +
            0.25f * noise3(x * 4.01f, y * 4.01f, z * 4.01f, seed + 2)) / 1.75f;
}

// Bumps narrower than about two cells cannot be meshed: they come out as single folded triangles, which stay dark in
// sunlight that their neighbours see. So a finer octave fades in only as the cells get small enough for it: none of it
// where its lattice is two cells wide, all of it from three. The widest one is always there.
float roughness(Vec3 p, float cell, std::uint32_t seed) {
    constexpr float kLattice[3]{0.55f, 0.55f * 2.03f, 0.55f * 4.01f};  // points per metre
    constexpr float kWeight[3]{1.0f, 0.5f, 0.25f};
    float sum = 0;
    for (std::uint32_t i = 0; i < 3; ++i) {
        const float carried = i == 0 ? 1.0f : std::clamp(1 / (kLattice[i] * cell) - 2, 0.0f, 1.0f);
        if (carried > 0) sum += kWeight[i] * carried * noise3(p.x * kLattice[i], p.y * kLattice[i], p.z * kLattice[i], seed + i);
    }
    return sum / 1.75f;
}

Box box_of(const Shape& s, float floor) {
    const auto around = [](const std::vector<Vec3>& points) {
        Box b{points.front(), points.front()};
        for (const Vec3& p : points) {
            b.min = {std::min(b.min.x, p.x), std::min(b.min.y, p.y), std::min(b.min.z, p.z)};
            b.max = {std::max(b.max.x, p.x), std::max(b.max.y, p.y), std::max(b.max.z, p.z)};
        }
        return b;
    };
    switch (s.kind) {
        case ShapeKind::ground: return {{s.min.x, floor, s.min.z}, {s.max.x, s.height + std::abs(s.relief), s.max.z}};
        case ShapeKind::box: return {s.min, s.max};
        case ShapeKind::sphere:
            return {{s.center.x - s.radius, s.center.y - s.radius, s.center.z - s.radius}, {s.center.x + s.radius, s.center.y + s.radius, s.center.z + s.radius}};
        case ShapeKind::hill:
            return {{s.center.x - s.radius, std::min(s.center.y, s.center.y + s.height), s.center.z - s.radius},
                    {s.center.x + s.radius, std::max(s.center.y, s.center.y + s.height), s.center.z + s.radius}};
        case ShapeKind::path: {
            float r = s.radius;
            for (const float one : s.radii) r = std::max(r, one);
            Box b = around(s.points);
            return {{b.min.x - r, b.min.y - r, b.min.z - r}, {b.max.x + r, b.max.y + r, b.max.z + r}};
        }
        case ShapeKind::prism: {
            Box b = around(s.points);
            const float out = std::abs(s.wobble) + std::max(0.0f, -s.batter) * std::abs(s.top - s.bottom);
            return {{b.min.x - out, s.bottom, b.min.z - out}, {b.max.x + out, s.top, b.max.z + out}};
        }
        case ShapeKind::trench: {
            Box b = around(s.points);
            const float up = s.height > 0 ? s.height : 64;
            const float r = s.width / 2 + std::max(s.flare, 0.0f) * std::min(up, 16.0f);
            return {{b.min.x - r, b.min.y, b.min.z - r}, {b.max.x + r, b.max.y + up, b.max.z + r}};
        }
    }
    return {};
}

float distance(const Shape& s, Vec3 p, float floor) {
    switch (s.kind) {
        case ShapeKind::ground: {
            const float h = s.height + (s.relief != 0 ? s.relief * fbm3(p.x / s.scale, 0.5f, p.z / s.scale, 7919) : 0.0f);
            return std::max({(p.y - h) * 0.8f, rectangle(s.min, s.max, p.x, p.z), floor - 1 - p.y});
        }
        case ShapeKind::box: {
            const Vec3 c{(s.min.x + s.max.x) / 2, (s.min.y + s.max.y) / 2, (s.min.z + s.max.z) / 2};
            const Vec3 e{(s.max.x - s.min.x) / 2, (s.max.y - s.min.y) / 2, (s.max.z - s.min.z) / 2};
            const float r = std::clamp(s.round, 0.0f, std::min({e.x, e.y, e.z}));
            const float u = std::abs(p.x - c.x) - (e.x - r), v = std::abs(p.y - c.y) - (e.y - r), w = std::abs(p.z - c.z) - (e.z - r);
            return length3(std::max(u, 0.0f), std::max(v, 0.0f), std::max(w, 0.0f)) + std::min(std::max({u, v, w}), 0.0f) - r;
        }
        case ShapeKind::sphere: return length3(p.x - s.center.x, p.y - s.center.y, p.z - s.center.z) - s.radius;
        case ShapeKind::path: {
            float best = std::numeric_limits<float>::max();
            for (std::size_t i = 0; i == 0 || i + 1 < s.points.size(); ++i) {
                const std::size_t j = std::min(i + 1, s.points.size() - 1);
                const Vec3 a = s.points[i], b = s.points[j];
                const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z, len = dx * dx + dy * dy + dz * dz;
                const float px = p.x - a.x, py = p.y - a.y, pz = p.z - a.z;
                const float t = len > 0 ? std::clamp((px * dx + py * dy + pz * dz) / len, 0.0f, 1.0f) : 0.0f;
                const float r = lerp(radius_at(s, i), radius_at(s, j), t);
                float d = length3(px - dx * t, py - dy * t, pz - dz * t) - r;
                if (s.flat) d = std::max(d, a.y + dy * t - r * 0.5f - p.y);
                best = std::min(best, d);
            }
            return best;
        }
        case ShapeKind::hill: {
            const float r = std::max(s.radius, 0.01f), from_axis = length2(p.x - s.center.x, p.z - s.center.z);
            const float plateau = std::clamp(s.plateau, 0.0f, 0.95f), t = from_axis / r;
            const float high = s.center.y + s.height * (1 - smooth01((t - plateau) / (1 - plateau)));
            // Over how steep it is, so that the number stays near the distance.
            const float steep = 1.5f * std::abs(s.height) / (r * (1 - plateau));
            return std::max({(p.y - high) / std::sqrt(1 + steep * steep * 0.5f), s.center.y - p.y, from_axis - r});
        }
        case ShapeKind::prism: {
            const float wander = s.wobble != 0 ? s.wobble * fbm3(p.x * 0.3f, 0.5f, p.z * 0.3f, 104729) : 0.0f;
            const float side = polygon(s.points, p.x, p.z) + wander + s.batter * std::max(0.0f, p.y - s.bottom);
            const float cap = p.y - s.top, e = std::max(0.0f, s.round);
            const float over = length2(std::max(side + e, 0.0f), std::max(cap + e, 0.0f)) + std::min(std::max(side, cap) + e, 0.0f) - e;
            return std::max(over, s.bottom - p.y);
        }
        case ShapeKind::trench: {
            const Near near = nearest_flat(s.points, p.x, p.z);
            const float above = p.y - near.height;
            const float up = s.height > 0 ? above - s.height : -1e9f;
            return std::max({up, near.distance - s.width / 2 - s.flare * std::max(0.0f, above), -above});
        }
    }
    return 0;
}

Level level_of(const Shape& s, Vec3 p) {
    switch (s.kind) {
        case ShapeKind::ground: return {s.height, rectangle(s.min, s.max, p.x, p.z)};
        case ShapeKind::box: return {s.max.y, rectangle(s.min, s.max, p.x, p.z)};
        case ShapeKind::sphere:
        case ShapeKind::hill: return {s.center.y, length2(p.x - s.center.x, p.z - s.center.z) - s.radius};
        case ShapeKind::prism: return {s.top, polygon(s.points, p.x, p.z)};
        case ShapeKind::path:
        case ShapeKind::trench: {
            const Near near = nearest_flat(s.points, p.x, p.z);
            return {near.height, near.distance - (s.kind == ShapeKind::path ? s.radius : s.width / 2)};
        }
    }
    return {};
}

}  // namespace aether::terrain
