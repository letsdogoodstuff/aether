// Surface nets (S. Gibson, "Constrained Elastic Surface Nets", MICCAI 1998; MERL TR99-24): one vertex in each cell that
// the surface goes through, at the middle of where it crosses the cell's edges, and one quad across each grid edge that
// it crosses. A piece owns the edges that start in it and reads the cells before them, so two pieces compute the vertices
// of their common border from the same samples: the same bits, and no seam.

#include "field_impl.h"

namespace aether::terrain {

Piece Field::mesh(std::uint32_t piece) const {
    const Impl& f = *impl_;
    Piece out;
    const std::array<std::uint32_t, 3> n = pieces();
    if (piece >= n[0] * n[1] * n[2]) return out;
    const int at[3]{static_cast<int>(piece % n[0]), static_cast<int>(piece / n[0] % n[1]), static_cast<int>(piece / (n[0] * n[1]))};
    int from[3], to[3], base[3], size[3];  // cells [from, to); samples kept from `base`
    for (int a = 0; a < 3; ++a) {
        from[a] = at[a] * kPiece;
        to[a] = std::min(from[a] + kPiece, f.samples[a] - 1);
        base[a] = from[a] - 2;
        size[a] = to[a] - from[a] + 5;
    }
    const std::size_t total = static_cast<std::size_t>(size[0]) * static_cast<std::size_t>(size[1]) * static_cast<std::size_t>(size[2]);
    std::vector<float> d(total);
    std::vector<std::uint8_t> m(total);
    const auto index = [&](int x, int y, int z) {
        return static_cast<std::size_t>(x - base[0]) +
               static_cast<std::size_t>(size[0]) * (static_cast<std::size_t>(y - base[1]) + static_cast<std::size_t>(size[1]) * static_cast<std::size_t>(z - base[2]));
    };
    bool solid = false, air = false;
    for (int z = base[2]; z < base[2] + size[2]; ++z)
        for (int y = base[1]; y < base[1] + size[1]; ++y)
            for (int x = base[0]; x < base[0] + size[0]; ++x) {
                const float v = f.d(x, y, z);
                d[index(x, y, z)] = v;
                m[index(x, y, z)] = f.m(x, y, z);
                (v < 0 ? solid : air) = true;
            }
    if (!solid || !air) return out;

    constexpr std::uint32_t kNone = 0xFFFFFFFFu;
    std::vector<std::uint32_t> vertex(total, kNone);
    std::vector<std::uint8_t> mains;
    const bool patterned = std::ranges::any_of(f.materials, [](const Material& m) { return m.pattern.has_value(); });
    std::vector<std::array<float, kMostMaterials>> every;  // of each vertex, for a terrain with a pattern
    const auto gradient = [&](int x, int y, int z) {
        return Vec3{d[index(x + 1, y, z)] - d[index(x - 1, y, z)], d[index(x, y + 1, z)] - d[index(x, y - 1, z)], d[index(x, y, z + 1)] - d[index(x, y, z - 1)]};
    };
    const auto vertex_of = [&](int x, int y, int z) {
        std::uint32_t& slot = vertex[index(x, y, z)];
        if (slot != kNone) return slot;
        float c[8];
        for (int i = 0; i < 8; ++i) c[i] = d[index(x + (i & 1), y + (i >> 1 & 1), z + (i >> 2))];
        float sum[3]{};
        int crossings = 0;
        for (int a = 0; a < 3; ++a)
            for (int i = 0; i < 8; ++i) {
                const int j = i | (1 << a);
                if (i == j || (c[i] < 0) == (c[j] < 0)) continue;
                const float t = c[i] / (c[i] - c[j]);
                for (int k = 0; k < 3; ++k) sum[k] += static_cast<float>(i >> k & 1) + (k == a ? t : 0.0f);
                ++crossings;
            }
        float u[3];
        for (int k = 0; k < 3; ++k) u[k] = crossings ? sum[k] / static_cast<float>(crossings) : 0.5f;
        const Vec3 corner = f.position(x, y, z);
        const Vec3 p{corner.x + u[0] * f.settings.cell, corner.y + u[1] * f.settings.cell, corner.z + u[2] * f.settings.cell};

        Vec3 normal{};
        float weights[kMostMaterials]{};
        for (int i = 0; i < 8; ++i) {
            const int cx = x + (i & 1), cy = y + (i >> 1 & 1), cz = z + (i >> 2);
            const float w = ((i & 1) ? u[0] : 1 - u[0]) * ((i >> 1 & 1) ? u[1] : 1 - u[1]) * ((i >> 2) ? u[2] : 1 - u[2]);
            const Vec3 g = gradient(cx, cy, cz);
            normal = {normal.x + g.x * w, normal.y + g.y * w, normal.z + g.z * w};
            if (c[i] < 0) weights[std::min<std::size_t>(m[index(cx, cy, cz)], kMostMaterials - 1)] += w + 0.01f;
        }
        const float length = std::sqrt(normal.x * normal.x + normal.y * normal.y + normal.z * normal.z);
        normal = length > 1e-6f ? Vec3{normal.x / length, normal.y / length, normal.z / length} : Vec3{0, 1, 0};

        const float t = smooth01(0.5f + 1.2f * noise3(p.x * 0.7f, p.y * 0.7f, p.z * 0.7f, f.settings.seed + 17));
        std::array<float, 4> color{0, 0, 0, 1};
        float all = 0;
        std::size_t main = 0;
        for (std::size_t i = 0; i < f.materials.size(); ++i) {
            if (weights[i] <= 0) continue;
            for (std::size_t k = 0; k < 3; ++k) color[k] += weights[i] * (f.materials[i].color[k] + (f.materials[i].color2[k] - f.materials[i].color[k]) * t);
            all += weights[i];
            if (weights[i] > weights[main]) main = i;
        }
        for (std::size_t k = 0; k < 3; ++k) color[k] = all > 0 ? color[k] / all : f.materials[0].color[k];

        slot = static_cast<std::uint32_t>(out.positions.size());
        out.positions.push_back(p);
        out.normals.push_back(normal);
        out.colors.push_back(color);
        if (patterned) {
            auto& one = every.emplace_back();
            std::copy(std::begin(weights), std::end(weights), one.begin());
        }
        mains.push_back(static_cast<std::uint8_t>(main));
        return slot;
    };

    std::vector<std::vector<std::uint32_t>> of_material(f.materials.size());
    for (int z = from[2]; z < to[2]; ++z)
        for (int y = from[1]; y < to[1]; ++y)
            for (int x = from[0]; x < to[0]; ++x) {
                const float here = d[index(x, y, z)];
                for (int a = 0; a < 3; ++a) {
                    int next[3]{x, y, z};
                    ++next[a];
                    const float there = d[index(next[0], next[1], next[2])];
                    if ((here < 0) == (there < 0)) continue;
                    const int u = (a + 1) % 3, v = (a + 2) % 3;
                    if ((u == 0 ? x : u == 1 ? y : z) == 0 || (v == 0 ? x : v == 1 ? y : z) == 0) continue;  // no cell there
                    std::uint32_t q[4];
                    constexpr int step[4][2]{{-1, -1}, {0, -1}, {0, 0}, {-1, 0}};
                    for (int i = 0; i < 4; ++i) {
                        int cell[3]{x, y, z};
                        cell[u] += step[i][0];
                        cell[v] += step[i][1];
                        q[i] = vertex_of(cell[0], cell[1], cell[2]);
                    }
                    if (here >= 0) std::swap(q[1], q[3]);  // counterclockwise seen from the air
                    const auto gap = [&](std::uint32_t i, std::uint32_t j) {
                        const Vec3 &s = out.positions[i], &t = out.positions[j];
                        return (s.x - t.x) * (s.x - t.x) + (s.y - t.y) * (s.y - t.y) + (s.z - t.z) * (s.z - t.z);
                    };
                    const auto triangle = [&](std::uint32_t i, std::uint32_t j, std::uint32_t k) {
                        const std::uint8_t main = mains[j] == mains[k] ? mains[j] : mains[i];
                        of_material[main].insert(of_material[main].end(), {i, j, k});
                    };
                    if (gap(q[0], q[2]) <= gap(q[1], q[3])) triangle(q[0], q[1], q[2]), triangle(q[0], q[2], q[3]);
                    else triangle(q[0], q[1], q[3]), triangle(q[1], q[2], q[3]);
                }
            }
    if (patterned && !out.positions.empty()) {
        // The layers that weigh most in this piece; what a vertex has of others goes to none, and the rest is scaled up.
        std::array<float, kMostMaterials> sum{};
        for (const auto& one : every) {
            float all = 0;
            for (const float w : one) all += w;
            for (std::size_t i = 0; i < kMostMaterials; ++i) sum[i] += all > 0 ? one[i] / all : 0;
        }
        std::vector<int> order;
        for (std::size_t i = 0; i < f.materials.size(); ++i)
            if (sum[i] > 0) order.push_back(static_cast<int>(i));
        std::ranges::stable_sort(order, [&](int a, int b) { return sum[static_cast<std::size_t>(a)] > sum[static_cast<std::size_t>(b)]; });
        order.resize(std::min(order.size(), kMostLayers));
        std::ranges::sort(order);
        for (const auto& one : every) {
            float all = 0;
            for (const int i : order) all += one[static_cast<std::size_t>(i)];
            std::array<std::uint8_t, kMostLayers> w{};
            for (std::size_t k = 0; k < order.size(); ++k) w[k] = static_cast<std::uint8_t>(all > 0 ? one[static_cast<std::size_t>(order[k])] / all * 255 + 0.5f : 0);
            out.weights.push_back(w);
        }
        out.colors.assign(out.positions.size(), {1, 1, 1, 1});
        out.layers = std::move(order);
        for (std::size_t i = 1; i < of_material.size(); ++i) of_material[0].insert(of_material[0].end(), of_material[i].begin(), of_material[i].end()), of_material[i].clear();
    }
    for (std::size_t i = 0; i < of_material.size(); ++i) {
        if (of_material[i].empty()) continue;
        out.groups.push_back({static_cast<std::uint32_t>(out.indices.size()), static_cast<std::uint32_t>(of_material[i].size()), static_cast<int>(i)});
        out.indices.insert(out.indices.end(), of_material[i].begin(), of_material[i].end());
    }
    return out;
}

}  // namespace aether::terrain
