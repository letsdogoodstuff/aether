#include "aether/render/mesh.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <functional>
#include <map>
#include <numbers>

namespace aether::render {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

void quad(MeshData& m, Vec3 center, Vec3 right, Vec3 up, Vec3 normal) {
    const auto base = static_cast<std::uint32_t>(m.positions.size());
    for (const auto& [x, y] : {std::pair{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}}) {
        m.positions.push_back({center.x + right.x * x + up.x * y, center.y + right.y * x + up.y * y, center.z + right.z * x + up.z * y});
        m.normals.push_back(normal);
        m.uvs.push_back({x * 0.5f + 0.5f, 0.5f - y * 0.5f});
        const float s = 2;  // the half extents are 0.5
        m.tangents.push_back({right.x * s, right.y * s, right.z * s, 1});
    }
    for (const std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) m.indices.push_back(base + i);
}

MeshData box() {
    MeshData m;
    const float h = 0.5f;
    quad(m, {h, 0, 0}, {0, 0, -h}, {0, h, 0}, {1, 0, 0});
    quad(m, {-h, 0, 0}, {0, 0, h}, {0, h, 0}, {-1, 0, 0});
    quad(m, {0, h, 0}, {h, 0, 0}, {0, 0, -h}, {0, 1, 0});
    quad(m, {0, -h, 0}, {h, 0, 0}, {0, 0, h}, {0, -1, 0});
    quad(m, {0, 0, h}, {h, 0, 0}, {0, h, 0}, {0, 0, 1});
    quad(m, {0, 0, -h}, {-h, 0, 0}, {0, h, 0}, {0, 0, -1});
    return m;
}

MeshData plane() {
    MeshData m;
    quad(m, {0, 0, 0}, {0.5f, 0, 0}, {0, 0, -0.5f}, {0, 1, 0});
    return m;
}

struct Ring {
    float radius, y;          // of the profile
    float normal_r, normal_y;
    float v;
};
// Surface of revolution around Y. Neighbouring rings at the same place make a hard edge.
MeshData revolve(const std::vector<Ring>& rings, std::uint32_t segments) {
    MeshData m;
    for (const Ring& ring : rings) {
        for (std::uint32_t s = 0; s <= segments; ++s) {
            const float u = static_cast<float>(s) / static_cast<float>(segments), phi = 2 * kPi * u;
            // The seam uses exactly the first column's values, so there is no crack.
            const float c = s == segments ? 1.0f : std::cos(phi), n = s == segments ? 0.0f : std::sin(phi);
            m.positions.push_back({ring.radius * c, ring.y, -ring.radius * n});
            m.normals.push_back({ring.normal_r * c, ring.normal_y, -ring.normal_r * n});
            m.uvs.push_back({u, ring.v});
            m.tangents.push_back({-n, 0, -c, 1});
        }
    }
    const std::uint32_t row = segments + 1;
    const auto same = [&](std::uint32_t a, std::uint32_t b) {
        return m.positions[a] == m.positions[b];
    };
    for (std::uint32_t r = 0; r + 1 < rings.size(); ++r) {
        if (rings[r].radius == rings[r + 1].radius && rings[r].y == rings[r + 1].y) continue;
        for (std::uint32_t s = 0; s < segments; ++s) {
            const std::uint32_t a = r * row + s, b = a + 1, c = a + row, d = c + 1;  // rings go from top to bottom
            if (!same(a, b)) m.indices.insert(m.indices.end(), {a, c, b});
            if (!same(c, d)) m.indices.insert(m.indices.end(), {b, c, d});
        }
    }
    return m;
}

constexpr std::uint32_t kSegments = 128;

MeshData sphere() {
    std::vector<Ring> rings;
    constexpr std::uint32_t count = kSegments / 2;
    for (std::uint32_t i = 0; i <= count; ++i) {
        const float t = static_cast<float>(i) / count, a = kPi * t;
        const float s = i == 0 || i == count ? 0.0f : std::sin(a), c = std::cos(a);
        rings.push_back({0.5f * s, 0.5f * c, s, c, t});
    }
    return revolve(rings, kSegments);
}

MeshData cylinder() {
    const float h = 0.5f;
    return revolve({{0, h, 0, 1, 0}, {h, h, 0, 1, 0}, {h, h, 1, 0, 0}, {h, -h, 1, 0, 1}, {h, -h, 0, -1, 1}, {0, -h, 0, -1, 1}}, kSegments);
}

MeshData cone() {
    const float h = 0.5f, r = 2 / std::sqrt(5.0f), y = 1 / std::sqrt(5.0f);  // the slope of a unit cone
    std::vector<Ring> rings;
    // Several rings, since normals cannot interpolate across the triangles that meet in the tip.
    for (int i = 0; i <= 16; ++i) {
        const float t = static_cast<float>(i) / 16;
        rings.push_back({h * t, h - t, r, y, t});
    }
    rings.push_back({h, -h, 0, -1, 1});
    rings.push_back({0, -h, 0, -1, 1});
    return revolve(rings, kSegments);
}

MeshData capsule() {
    const float radius = 0.25f;
    std::vector<Ring> rings;
    constexpr std::uint32_t count = kSegments / 4;
    for (std::uint32_t half = 0; half < 2; ++half) {
        for (std::uint32_t i = 0; i <= count; ++i) {
            const float a = kPi / 2 * (static_cast<float>(i) / count + static_cast<float>(half));
            const bool pole = (half == 0 && i == 0) || (half == 1 && i == count);
            const float s = pole ? 0.0f : std::sin(a), c = std::cos(a);
            const float y = (half == 0 ? 0.25f : -0.25f) + radius * c;
            rings.push_back({radius * s, y, s, c, 0.5f - y});
        }
    }
    return revolve(rings, kSegments);
}

}  // namespace

Bounds merge(const Bounds& a, const Bounds& b) {
    return {{std::min(a.min.x, b.min.x), std::min(a.min.y, b.min.y), std::min(a.min.z, b.min.z)},
            {std::max(a.max.x, b.max.x), std::max(a.max.y, b.max.y), std::max(a.max.z, b.max.z)}};
}

Bounds transform_bounds(const Mat4& m, const Bounds& b) {
    const Vec3 center = transform_point(m, {(b.min.x + b.max.x) / 2, (b.min.y + b.max.y) / 2, (b.min.z + b.max.z) / 2});
    const Vec3 half{(b.max.x - b.min.x) / 2, (b.max.y - b.min.y) / 2, (b.max.z - b.min.z) / 2};
    const auto extent = [&](std::size_t row) {
        return std::fabs(m.m[row]) * half.x + std::fabs(m.m[4 + row]) * half.y + std::fabs(m.m[8 + row]) * half.z;
    };
    const Vec3 e{extent(0), extent(1), extent(2)};
    return {{center.x - e.x, center.y - e.y, center.z - e.z}, {center.x + e.x, center.y + e.y, center.z + e.z}};
}

SkinVertex skin_vertex(const std::array<std::uint16_t, 4>& joints, const std::array<float, 4>& weights) {
    SkinVertex out{.joints = joints};
    std::array<float, 4> w{};
    float sum = 0;
    for (std::size_t i = 0; i < 4; ++i) sum += w[i] = std::isfinite(weights[i]) ? std::max(weights[i], 0.0f) : 0.0f;
    if (!(sum > 0)) return {.joints = {joints[0], 0, 0, 0}};
    std::uint32_t left = 65535;
    std::size_t most = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        const auto part = std::min(static_cast<std::uint32_t>(w[i] / sum * 65535.0f), left);
        out.weights[i] = static_cast<std::uint16_t>(part);
        left -= part;
        if (w[i] > w[most]) most = i;
        if (part == 0) out.joints[i] = 0;  // no reason to read it
    }
    out.joints[most] = joints[most];
    out.weights[most] = static_cast<std::uint16_t>(out.weights[most] + left);
    return out;
}

Result<std::shared_ptr<const Mesh>> Mesh::create(std::string name, MeshData data) {
    const std::size_t count = data.positions.size();
    const auto bad = [&](std::string what) { return fail(ErrorCode::invalid_value, std::format("mesh {}: {}", name, what)); };
    if (count == 0 || data.indices.empty()) return bad("it has no triangles");
    if (count > 0xFFFFFFFFu || data.indices.size() > 0xFFFFFFFFu) return bad("it is too large");
    if (data.indices.size() % 3 != 0) return bad("the number of indices is not a multiple of three");
    if (data.normals.size() != count) return bad("there must be one normal per position");
    if (!data.uvs.empty() && data.uvs.size() != count) return bad("there must be one uv per position, or none");
    if (!data.tangents.empty() && data.tangents.size() != count) return bad("there must be one tangent per position, or none");
    if (!data.skin.empty() && data.skin.size() != count) return bad("there must be joints for every position, or none");
    if (!data.colors.empty() && data.colors.size() != count) return bad("there must be one colour per position, or none");
    if (!data.layer_weights.empty() && data.layer_weights.size() != count) return bad("there must be weights of layers for every position, or none");
    bool alpha = false;
    for (auto& colour : data.colors)
        for (std::size_t c = 0; c < 4; ++c) {
            colour[c] = colour[c] > 0 ? std::min(colour[c], 1.0f) : 0;  // not a number: 0
            alpha |= c == 3 && colour[c] < 1;
        }
    if (std::ranges::any_of(data.indices, [&](std::uint32_t i) { return i >= count; })) return bad("an index is out of range");
    if (!std::ranges::all_of(data.positions, finite) || !std::ranges::all_of(data.normals, finite)) return bad("a position or normal is not finite");
    if (data.parts.empty()) data.parts.push_back({0, static_cast<std::uint32_t>(data.indices.size())});
    std::uint64_t covered = 0;
    for (const MeshPart& p : data.parts) {
        if (p.first_index != covered || p.index_count == 0 || p.index_count % 3 != 0) return bad("its parts must cover the indices in order");
        covered += p.index_count;
    }
    if (covered != data.indices.size()) return bad("its parts must cover the indices in order");
    float error = 0;
    for (const MeshLevel& level : data.levels) {
        if (!(level.error >= error)) return bad("the errors of its levels must not fall");
        error = level.error;
        if (level.parts.size() != data.parts.size()) return bad("each level must have as many parts as the mesh");
        std::uint64_t end = 0;
        for (const MeshPart& p : level.parts) {
            if (p.first_index != end || p.index_count == 0 || p.index_count % 3 != 0) return bad("the parts of a level must cover its indices in order");
            end += p.index_count;
        }
        if (end != level.indices.size()) return bad("the parts of a level must cover its indices in order");
        if (std::ranges::any_of(level.indices, [&](std::uint32_t i) { return i >= count; })) return bad("an index of a level is out of range");
    }
    Bounds bounds{data.positions.front(), data.positions.front()};
    for (const Vec3& p : data.positions) bounds = merge(bounds, {p, p});
    std::map<std::uint32_t, Bounds> by_joint;
    for (std::size_t v = 0; v < data.skin.size(); ++v)
        for (std::size_t i = 0; i < 4; ++i) {
            if (data.skin[v].weights[i] == 0) continue;
            const Bounds point{data.positions[v], data.positions[v]};
            const auto [at, fresh] = by_joint.try_emplace(data.skin[v].joints[i], point);
            if (!fresh) at->second = merge(at->second, point);
        }

    static std::atomic<std::uint64_t> next{1};
    std::shared_ptr<Mesh> mesh(new Mesh());
    mesh->id_ = next.fetch_add(1);
    mesh->name_ = std::move(name);
    mesh->data_ = std::move(data);
    mesh->bounds_ = bounds;
    mesh->vertex_alpha_ = alpha;
    for (const auto& [joint, box] : by_joint) mesh->joint_bounds_.push_back({joint, box});
    return mesh;
}

std::size_t SurfaceMaterialHash::operator()(const SurfaceMaterial& m) const {
    std::size_t h = 0;
    const auto add = [&](std::size_t v) { h = h * 1099511628211u + v; };
    for (const float f : {m.base_color.x, m.base_color.y, m.base_color.z, m.opacity, m.emissive.x, m.emissive.y, m.emissive.z, m.roughness, m.metallic, m.double_sided ? 1.0f : 0.0f,
                          m.reads_alpha ? 1.0f : 0.0f, m.alpha_cutoff, m.normal_scale, m.occlusion_strength, m.emissive_texture_mean, m.clear_depth, m.wave_height, m.foam, m.flow,
                          m.blends ? 1.0f : 0.0f, m.mask_at, m.mask_opacity})
        add(std::hash<float>{}(f));
    for (const auto& t : m.uv_transforms)
        for (const float f : t) add(std::hash<float>{}(f));
    add((m.wants_second_uvs ? 1u : 0u) | (m.emissive_lights ? 2u : 0u) | (m.tiles ? 4u : 0u) | (m.unlit ? 8u : 0u) | (m.ray_emission_tint ? 16u : 0u) | (m.ray_base_average ? 32u : 0u));
    for (const SurfaceTexture& t : m.textures) add(static_cast<std::size_t>(t.model * 31 + t.index));
    for (const terrain::GroundLayer& l : m.layers)
        for (const float f : {l.color[0], l.color[1], l.color[2], l.second[0], l.second[1], l.second[2], l.roughness, l.scale, l.grain, l.strata, l.bump, l.patches, l.emissive[0], l.emissive[1], l.emissive[2], static_cast<float>(l.id), m.border})
            add(std::hash<float>{}(f));
    return h;
}

const std::vector<std::string>& builtin_mesh_names() {
    static const std::vector<std::string> names{"asset:box", "asset:sphere", "asset:plane", "asset:cylinder", "asset:cone", "asset:capsule"};
    return names;
}

std::shared_ptr<const Mesh> builtin_mesh(std::string_view reference) {
    static const auto meshes = [] {
        std::map<std::string, std::shared_ptr<const Mesh>, std::less<>> out;
        constexpr std::array kMake{box, sphere, plane, cylinder, cone, capsule};
        for (std::size_t i = 0; i < kMake.size(); ++i) {
            const std::string& name = builtin_mesh_names()[i];
            if (auto mesh = Mesh::create(name, kMake[i]())) out.emplace(name, std::move(*mesh));
        }
        return out;
    }();
    const auto it = meshes.find(reference);
    return it == meshes.end() ? nullptr : it->second;
}

}  // namespace aether::render
