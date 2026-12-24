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

void Falls::find(const RenderScene& scene) {
    std::vector<Known> before = std::exchange(known_, {});
    falls_.clear();
    for (const RenderInstance& i : scene.instances) {
        const SurfaceMaterial& material = scene.materials[i.material];
        if (!material.water() || material.flow == 0 || !i.camera_visible) continue;
        const std::shared_ptr<const Mesh>& mesh = scene.meshes[i.mesh];
        const auto same = std::ranges::find_if(before, [&](const Known& k) { return k.mesh == mesh && k.part == i.part && k.transform == i.transform; });
        if (same != before.end()) known_.push_back(*same);
        else known_.push_back({mesh, i.part, i.transform, feet_of(mesh->data(), mesh->data().parts[i.part], i.transform)});
        for (const Foot& foot : known_.back().feet) falls_.push_back({foot, material.foam});
    }
}

std::span<const Falls::Fall> Falls::nearest_first(Vec3 eye) {
    std::ranges::stable_sort(falls_, {}, [&](const Fall& f) { return length((f.foot.a + f.foot.b) * 0.5f - eye); });
    return falls_;
}

}  // namespace aether::render
