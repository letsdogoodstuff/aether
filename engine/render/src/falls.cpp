#include "falls.h"

#include <algorithm>
#include <map>
#include <numeric>
#include <span>
#include <tuple>
#include <utility>

#include "vec.h"

namespace aether::render {

std::vector<Foot> feet_of(const MeshData& mesh, const MeshPart& part, const Mat4& transform) {
    constexpr float kSteep = 0.8f, kLeast = 0.3f;  // the first is the middle of `level` in glass_pass.slang
    // Corners at the same place are one point, whatever else a mesh says there.
    std::map<std::tuple<float, float, float>, std::uint32_t> numbers;
    std::vector<Vec3> points;
    std::vector<std::uint32_t> group;
    const auto point = [&](std::uint32_t i) {
        const Vec3 p = mesh.positions[i];
        const auto [at, added] = numbers.try_emplace({p.x, p.y, p.z}, static_cast<std::uint32_t>(points.size()));
        if (added) {
            points.push_back(column(transform, 0) * p.x + column(transform, 1) * p.y + column(transform, 2) * p.z + column(transform, 3));
            group.push_back(at->second);
        }
        return at->second;
    };
    const auto leader = [&](std::uint32_t i) {
        while (group[i] != i) i = group[i] = group[group[i]];
        return i;
    };
    std::vector<bool> steep;
    const auto indices = std::span(mesh.indices).subspan(part.first_index, part.index_count);
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        const std::array<std::uint32_t, 3> t{point(indices[i]), point(indices[i + 1]), point(indices[i + 2])};
        steep.resize(points.size());
        const Vec3 n = cross(points[t[1]] - points[t[0]], points[t[2]] - points[t[0]]);
        if (std::fabs(n.y) >= kSteep * length(n)) continue;
        for (const std::uint32_t c : t) {
            group[leader(c)] = leader(t[0]);
            steep[c] = true;
        }
    }
    std::map<std::uint32_t, std::vector<Vec3>> stretches;
    for (std::uint32_t i = 0; i < points.size(); ++i)
        if (steep[i]) stretches[leader(i)].push_back(points[i]);
    std::vector<Foot> feet;
    for (const auto& [first, stretch] : stretches) {
        const auto [low, high] = std::ranges::minmax_element(stretch, {}, &Vec3::y);
        const float height = high->y - low->y;
        if (height < kLeast) continue;
        // The ends of its lower edge, near enough: two points of the lowest tenth, far apart on the map. What lies higher counts as twice that
        // much nearer, or a corner further up the sheet, a little farther away, would do for an end.
        const auto farthest = [&](Vec3 from) {
            Vec3 best = from;
            float most = 0;
            for (const Vec3 p : stretch) {
                const float up = p.y - low->y, apart = std::hypot(p.x - from.x, p.z - from.z) - 2 * up;
                if (up <= 0.1f * height && apart > most) best = p, most = apart;
            }
            return best;
        };
        const Vec3 a = farthest(*low);
        feet.push_back({a, farthest(a), height});
    }
    return feet;
}

namespace {
// How much of a sheet `width` metres wide is left at a vertex `at` metres across it, whose neighbours are `reach` away: its sides are torn (see
// falling_sheet in shaders/water.slang), kTorn metres on average. Weighted as triangles mix their corners, so that the whole width is right.
float left_of_sides(float at, float width, float reach) {
    constexpr float kTorn = 0.21f;
    reach = std::max(reach, 1e-3f);
    const auto until = [&](float x) {
        const float s = std::clamp((x - at) / reach, -1.0f, 1.0f);
        return s < 0 ? (1 + s) * (1 + s) / 2 : 1 - (1 - s) * (1 - s) / 2;
    };
    return std::max(until(width - kTorn) - until(kTorn), 0.0f) / std::max(until(width) - until(0), 1e-6f);
}
}  // namespace

void mean_colors(const MeshData& mesh, const MeshPart& part, const Mat4& transform, std::span<const Foot> feet, const SurfaceMaterial& water, std::span<std::array<float, 4>> sheet,
                 std::span<std::array<float, 4>> level) {
    // As in shaders/water.slang and sheet_at of shaders/glass_pass.slang.
    constexpr float kFoam = 0.8f, kSheet = 0.1f, kMilky = 0.7f, kGravity = 9.81f;
    const auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
    const Vec3 x = column(transform, 0), y = column(transform, 1), z = column(transform, 2);
    const std::array deep{water.base_color.x, water.base_color.y, water.base_color.z};
    const float most = std::max(std::ranges::max(deep), 1e-6f), speed = std::max(std::fabs(water.flow), 0.05f);
    const auto indices = std::span(mesh.indices).subspan(part.first_index, part.index_count);
    const auto placed = [&](std::uint32_t i) { return x * mesh.positions[i].x + y * mesh.positions[i].y + z * mesh.positions[i].z + column(transform, 3); };
    for (std::size_t corner = 0; corner < indices.size(); ++corner) {
        const std::uint32_t i = indices[corner];
        const std::size_t first = corner - corner % 3;
        const Vec3 m = mesh.normals[i], at = placed(i), others[]{placed(indices[first + (corner + 1) % 3]), placed(indices[first + (corner + 2) % 3])};
        const Vec3 up = unit(cross(y, z) * m.x + cross(z, x) * m.y + cross(x, y) * m.z, {0, 1, 0});
        const float t = std::clamp((std::fabs(up.y) - 0.7f) / 0.2f, 0.0f, 1.0f), falls = 1 - t * t * (3 - 2 * t);
        float foam = 0, now = speed, nearest = 1e9f, left = 1;
        for (const Foot& f : feet) {
            const float dx = f.b.x - f.a.x, dz = f.b.z - f.a.z, along = std::clamp(((at.x - f.a.x) * dx + (at.z - f.a.z) * dz) / std::max(dx * dx + dz * dz, 1e-6f), 0.0f, 1.0f);
            const float above = at.y - mix(f.a.y, f.b.y, along), far = std::hypot(at.x - f.a.x - dx * along, at.z - f.a.z - dz * along);
            if (above < -0.5f || above > f.height + 0.5f || far > 1 + std::max(above, 0.0f) || far >= nearest) continue;
            nearest = far;
            now = std::sqrt(speed * speed + 2 * kGravity * std::max(f.height - above, 0.0f));
            const float width = std::hypot(dx, dz), cx = dx / std::max(width, 1e-6f), cz = dz / std::max(width, 1e-6f);
            const auto beside = [&](Vec3 o) { return std::fabs((o.x - at.x) * cx + (o.z - at.z) * cz); };
            left = left_of_sides(along * width, width, std::max(beside(others[0]), beside(others[1])));
            foam = water.foam * std::exp(-std::max(above, 0.0f) / (0.1f + 0.1f * f.height));
        }
        const float fast = std::min(now / 8, 1.0f), white = std::max(mix(0.5f, 1, fast) * mix(0.06f, 0.84f, fast), foam), there = left * (1 - 0.083f * fast * fast * fast * fast);
        std::array<float, 3> sent{};
        float through = 0;  // of the light, by how bright it looks
        for (std::size_t k = 0; k < 3; ++k) {
            const float passes = std::exp(-3.912f / water.clear_depth * kSheet * speed / now / std::max(deep[k] / most, 0.05f)) * (1 - kMilky);
            sent[k] = there * mix(deep[k] * (1 - passes), kFoam, white);
            through += std::array{0.2126f, 0.7152f, 0.0722f}[k] * (1 - there * (1 - passes * (1 - white)));
        }
        const float stops = 1 - through;
        for (std::size_t k = 0; k < 3; ++k) sheet[i][k] = std::clamp(sent[k] / std::max(stops, 1e-3f), 0.0f, 1.0f);
        sheet[i][3] = std::clamp(stops * falls, 0.0f, 1.0f);
        level[i] = {deep[0], deep[1], deep[2], 1 - falls};
    }
}

void Falls::find(const RenderScene& scene) {
    std::vector<Known> before = std::exchange(known_, {});
    falls_.clear();
    for (const RenderInstance& i : scene.instances) {
        const SurfaceMaterial& material = scene.materials[i.material];
        if (!material.water() || material.flow == 0) continue;
        const std::shared_ptr<const Mesh>& mesh = scene.meshes[i.mesh];
        const auto same = std::ranges::find_if(before, [&](const Known& k) { return k.mesh == mesh && k.part == i.part && k.transform == i.transform; });
        if (same != before.end()) known_.push_back(*same);
        else known_.push_back({mesh, i.part, i.transform, feet_of(mesh->data(), mesh->data().parts[i.part], i.transform)});
        if (!i.camera_visible) continue;
        for (const Foot& foot : known_.back().feet) falls_.push_back({foot, material.foam});
    }
}

std::span<const Foot> Falls::feet(const RenderScene& scene, const RenderInstance& i) const {
    const SurfaceMaterial& material = scene.materials[i.material];
    if (!material.water() || material.flow == 0) return {};
    const auto at = std::ranges::find_if(known_, [&](const Known& k) { return k.mesh == scene.meshes[i.mesh] && k.part == i.part && k.transform == i.transform; });
    return at != known_.end() ? std::span<const Foot>(at->feet) : std::span<const Foot>();
}

std::span<const Falls::Fall> Falls::nearest_first(Vec3 eye) {
    std::ranges::stable_sort(falls_, {}, [&](const Fall& f) { return length((f.foot.a + f.foot.b) * 0.5f - eye); });
    return falls_;
}

}  // namespace aether::render
