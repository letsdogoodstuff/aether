// What a game asks of the ground: read from the samples, without a mesh.

#include <algorithm>
#include <limits>

#include "field_impl.h"

namespace aether::terrain {
namespace {

// The eight samples around p, and where p is between them.
struct Around {
    int x, y, z;
    float u, v, w;
};
Around around(const Field::Impl& f, Vec3 p) {
    const auto one = [&](float at, float origin, int samples, int& i, float& t) {
        const float c = std::clamp((at - origin) / f.settings.cell, -2.0f, static_cast<float>(samples + 1));
        const float whole = std::floor(c);
        i = static_cast<int>(whole);
        t = c - whole;
    };
    Around a{};
    one(p.x, f.settings.min.x, f.samples[0], a.x, a.u);
    one(p.y, f.settings.min.y, f.samples[1], a.y, a.v);
    one(p.z, f.settings.min.z, f.samples[2], a.z, a.w);
    return a;
}

}  // namespace

float Field::density(Vec3 p) const {
    const Impl& f = *impl_;
    if (!(p.x == p.x && p.y == p.y && p.z == p.z)) return f.far;
    const Around a = around(f, p);
    float out = 0;
    for (int i = 0; i < 8; ++i) {
        const float w = ((i & 1) ? a.u : 1 - a.u) * ((i >> 1 & 1) ? a.v : 1 - a.v) * ((i >> 2) ? a.w : 1 - a.w);
        out += w * f.d(a.x + (i & 1), a.y + (i >> 1 & 1), a.z + (i >> 2));
    }
    return out;
}

int Field::material_at(Vec3 p) const {
    const Impl& f = *impl_;
    if (!(p.x == p.x && p.y == p.y && p.z == p.z)) return 0;
    const Around a = around(f, p);
    int best = 0;
    float most = -1;
    for (int i = 0; i < 8; ++i) {
        const int x = a.x + (i & 1), y = a.y + (i >> 1 & 1), z = a.z + (i >> 2);
        const float w = ((i & 1) ? a.u : 1 - a.u) * ((i >> 1 & 1) ? a.v : 1 - a.v) * ((i >> 2) ? a.w : 1 - a.w) + (f.d(x, y, z) < 0 ? 1.0f : 0.0f);
        if (w > most) most = w, best = f.m(x, y, z);
    }
    return best;
}

Vec3 Field::normal(Vec3 p) const {
    const float h = impl_->settings.cell;
    const Vec3 g{density({p.x + h, p.y, p.z}) - density({p.x - h, p.y, p.z}), density({p.x, p.y + h, p.z}) - density({p.x, p.y - h, p.z}),
                 density({p.x, p.y, p.z + h}) - density({p.x, p.y, p.z - h})};
    const float length = std::sqrt(g.x * g.x + g.y * g.y + g.z * g.z);
    return length > 1e-6f ? Vec3{g.x / length, g.y / length, g.z / length} : Vec3{0, 1, 0};
}

std::vector<float> Field::surfaces(float x, float z) const {
    const Impl& f = *impl_;
    std::vector<float> out;
    if (!(x == x && z == z)) return out;
    const Around a = around(f, {x, f.settings.min.y, z});
    if (a.x < -1 || a.z < -1 || a.x >= f.samples[0] || a.z >= f.samples[2]) return out;
    const auto at = [&](int y) {
        const float near = f.d(a.x, y, a.z) * (1 - a.u) + f.d(a.x + 1, y, a.z) * a.u;
        const float far = f.d(a.x, y, a.z + 1) * (1 - a.u) + f.d(a.x + 1, y, a.z + 1) * a.u;
        return near * (1 - a.w) + far * a.w;
    };
    float above = f.far;
    for (int y = f.samples[1] - 1; y >= 0; --y) {
        const float here = at(y);
        if (here < 0 && above >= 0) out.push_back(f.position(0, y, 0).y + f.settings.cell * (here / (here - above)));
        above = here;
    }
    return out;
}

std::optional<float> Field::height_below(Vec3 p) const {
    for (const float h : surfaces(p.x, p.z))
        if (h <= p.y + 0.001f) return h;
    return std::nullopt;
}

std::optional<Hit> Field::ray(Vec3 origin, Vec3 direction, float max_distance) const {
    const Impl& f = *impl_;
    const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (!(length > 0) || !(max_distance > 0)) return std::nullopt;
    const Vec3 d{direction.x / length, direction.y / length, direction.z / length};
    // Only the part of the ray inside the bounds.
    const Vec3 top = f.position(f.samples[0] - 1, f.samples[1] - 1, f.samples[2] - 1);
    float enter = 0, leave = max_distance;
    const float o[3]{origin.x, origin.y, origin.z}, v[3]{d.x, d.y, d.z}, lo[3]{f.settings.min.x, f.settings.min.y, f.settings.min.z},
        hi[3]{top.x, top.y, top.z};
    for (int a = 0; a < 3; ++a) {
        if (v[a] == 0) {
            if (o[a] < lo[a] || o[a] > hi[a]) return std::nullopt;
            continue;
        }
        float one = (lo[a] - o[a]) / v[a], two = (hi[a] - o[a]) / v[a];
        if (one > two) std::swap(one, two);
        enter = std::max(enter, one);
        leave = std::min(leave, two);
    }
    if (!(enter <= leave)) return std::nullopt;
    const auto point = [&](float t) { return Vec3{origin.x + d.x * t, origin.y + d.y * t, origin.z + d.z * t}; };
    const float step = f.settings.cell / 2;
    float before = enter, value = density(point(enter));
    for (float t = enter; t < leave && value >= 0;) {
        t = std::min(t + step, leave);
        value = density(point(t));
        if (value >= 0) before = t;
        else {
            float a = before, b = t;
            for (int i = 0; i < 12; ++i) {
                const float middle = (a + b) / 2;
                (density(point(middle)) < 0 ? b : a) = middle;
            }
            const Vec3 p = point(b);
            return Hit{b, p, normal(p), material_at(p)};
        }
    }
    if (value < 0) return Hit{enter, point(enter), normal(point(enter)), material_at(point(enter))};
    return std::nullopt;
}

void Field::heights_below(std::span<const Vec3> points, std::span<float> out) const {
    for (std::size_t i = 0; i < std::min(points.size(), out.size()); ++i) out[i] = height_below(points[i]).value_or(std::numeric_limits<float>::quiet_NaN());
}

void Field::solid(std::span<const Vec3> points, std::span<std::uint8_t> out) const {
    for (std::size_t i = 0; i < std::min(points.size(), out.size()); ++i) out[i] = solid(points[i]) ? 1 : 0;
}

void Field::materials_at(std::span<const Vec3> points, std::span<std::int32_t> out) const {
    for (std::size_t i = 0; i < std::min(points.size(), out.size()); ++i) out[i] = material_at(points[i]);
}

void Field::rays(std::span<const Ray> rays, float max_distance, std::span<std::optional<Hit>> out) const {
    for (std::size_t i = 0; i < std::min(rays.size(), out.size()); ++i) out[i] = ray(rays[i].origin, rays[i].direction, max_distance);
}

std::optional<int> Field::material(std::string_view name) const {
    const auto at = std::ranges::find(impl_->materials, name, &Material::name);
    if (at == impl_->materials.end()) return std::nullopt;
    return static_cast<int>(at - impl_->materials.begin());
}

}  // namespace aether::terrain
