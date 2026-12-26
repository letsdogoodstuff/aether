#include "aether/assets/mesh.h"
#include "watch.h"

#include <meshoptimizer.h>
#include <mikktspace.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <tuple>

namespace aether::assets {
namespace {

Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 normalized(const Vec3& v, const Vec3& fallback) {
    const float length = std::sqrt(dot(v, v));
    if (!(length > 1e-20f) || !std::isfinite(length)) return fallback;
    return {v.x / length, v.y / length, v.z / length};
}
// Any unit vector perpendicular to n.
Vec3 perpendicular(const Vec3& n) {
    return normalized(cross(n, std::abs(n.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0}), {1, 0, 0});
}

// Calls fn(member, default) for every optional stream of two streams-holders.
template <class A, class B, class F>
void each_stream(A& a, B& b, F&& fn) {
    fn(a.tangents, b.tangents, Float4{1, 0, 0, 1});
    fn(a.uv0, b.uv0, Vec2{});
    fn(a.uv1, b.uv1, Vec2{});
    fn(a.colors, b.colors, Float4{1, 1, 1, 1});
    fn(a.joints, b.joints, std::array<std::uint16_t, 4>{});
    fn(a.weights, b.weights, Float4{1, 0, 0, 0});
}

// Exporters write a seam twice, and often not quite alike: an angle of 0 and one of a full turn give positions some
// 1e-17 apart. The simplifier knows two vertices for one place only when their positions are bit for bit the same, and
// would pull such a seam open in the coarser levels. So positions within a millionth of the primitive's size become one.
void join_positions(PrimitiveInput& p) {
    Vec3 low = p.positions.front(), high = low;
    for (const Vec3& v : p.positions) {
        low = {std::min(low.x, v.x), std::min(low.y, v.y), std::min(low.z, v.z)};
        high = {std::max(high.x, v.x), std::max(high.y, v.y), std::max(high.z, v.z)};
    }
    const float near = 1e-6f * std::max({high.x - low.x, high.y - low.y, high.z - low.z});
    // Sorted along a slanted line, on which the rows and columns of a grid do not fall together: positions that are near
    // each other are then few places apart. How far back one is looked for is bounded, whatever the file holds.
    struct Placed { double along; Vec3 at; std::uint32_t vertex; };
    LargeVector<Placed> order;
    order.reserve(p.positions.size());
    for (std::uint32_t i = 0; i < p.positions.size(); ++i) {
        const Vec3& v = p.positions[i];
        order.push_back({static_cast<double>(v.x) + 0.7548776662 * static_cast<double>(v.y) + 0.5698402909 * static_cast<double>(v.z), v, i});
    }
    std::ranges::sort(order, {}, [](const Placed& a) { return std::tuple{a.along, a.at.x, a.at.y, a.at.z}; });
    constexpr std::size_t kBack = 64;
    for (std::size_t i = 1; i < order.size(); ++i) {
        Vec3& v = p.positions[order[i].vertex];
        for (std::size_t j = i; j-- > 0 && i - j <= kBack && order[i].along - order[j].along <= 2.4 * static_cast<double>(near);) {
            const Vec3& u = p.positions[order[j].vertex];
            if (std::abs(u.x - v.x) <= near && std::abs(u.y - v.y) <= near && std::abs(u.z - v.z) <= near) {
                v = u;
                break;
            }
        }
    }
}

void unweld(PrimitiveInput& p) {
    const auto expand = [&](auto& stream) {
        if (stream.empty()) return;
        std::remove_reference_t<decltype(stream)> out;
        out.reserve(p.indices.size());
        for (const std::uint32_t i : p.indices) out.push_back(stream[i]);
        stream = std::move(out);
    };
    expand(p.positions);
    expand(p.normals);
    expand(p.tangents);
    expand(p.uv0);
    expand(p.uv1);
    expand(p.colors);
    expand(p.joints);
    expand(p.weights);
    for (std::size_t i = 0; i < p.indices.size(); ++i) p.indices[i] = static_cast<std::uint32_t>(i);
}

void flat_normals(PrimitiveInput& p) {
    p.normals.resize(p.positions.size());
    for (std::size_t i = 0; i + 2 < p.positions.size(); i += 3) {
        const Vec3 n = normalized(cross(sub(p.positions[i + 1], p.positions[i]), sub(p.positions[i + 2], p.positions[i])),
                                  {0, 1, 0});
        p.normals[i] = p.normals[i + 1] = p.normals[i + 2] = n;
    }
}

struct Mikk {
    PrimitiveInput* p;
    static PrimitiveInput& get(const SMikkTSpaceContext* c) { return *static_cast<Mikk*>(c->m_pUserData)->p; }
    static std::size_t at(int face, int vertex) { return static_cast<std::size_t>(face) * 3 + static_cast<std::size_t>(vertex); }
};

// The input must be unwelded: MikkTSpace results are per corner. glTF's UV origin is at the top left,
// and its tangent w is defined for that, so V is flipped for MikkTSpace, which assumes bottom left.
bool mikk_tangents(PrimitiveInput& p) {
    p.tangents.assign(p.positions.size(), Float4{1, 0, 0, 1});
    SMikkTSpaceInterface iface{};
    iface.m_getNumFaces = [](const SMikkTSpaceContext* c) { return static_cast<int>(Mikk::get(c).positions.size() / 3); };
    iface.m_getNumVerticesOfFace = [](const SMikkTSpaceContext*, int) { return 3; };
    iface.m_getPosition = [](const SMikkTSpaceContext* c, float out[], int f, int v) {
        const Vec3& x = Mikk::get(c).positions[Mikk::at(f, v)];
        out[0] = x.x, out[1] = x.y, out[2] = x.z;
    };
    iface.m_getNormal = [](const SMikkTSpaceContext* c, float out[], int f, int v) {
        const Vec3& x = Mikk::get(c).normals[Mikk::at(f, v)];
        out[0] = x.x, out[1] = x.y, out[2] = x.z;
    };
    iface.m_getTexCoord = [](const SMikkTSpaceContext* c, float out[], int f, int v) {
        const Vec2& x = Mikk::get(c).uv0[Mikk::at(f, v)];
        out[0] = x.x, out[1] = 1.0f - x.y;
    };
    iface.m_setTSpaceBasic = [](const SMikkTSpaceContext* c, const float t[], float sign, int f, int v) {
        Mikk::get(c).tangents[Mikk::at(f, v)] = {t[0], t[1], t[2], sign};
    };
    Mikk user{&p};
    const SMikkTSpaceContext context{&iface, &user};
    return genTangSpaceDefault(&context) != 0;
}

struct Scratch {
    LargeVector<std::uint32_t> remap;
    std::size_t unique = 0;
};

// Merges bit-identical vertices over all streams.
void weld(PrimitiveInput& p) {
    // -0 and +0 differ in bits only; computed normals and tangents produce both.
    const auto unsign_zeros = [](auto& stream) {
        for (auto& value : stream) {
            float parts[sizeof(value) / sizeof(float)];
            std::memcpy(parts, &value, sizeof value);
            for (float& f : parts) f += 0.0f;
            std::memcpy(&value, parts, sizeof value);
        }
    };
    unsign_zeros(p.positions);
    unsign_zeros(p.normals);
    unsign_zeros(p.tangents);
    unsign_zeros(p.uv0);
    unsign_zeros(p.uv1);
    unsign_zeros(p.colors);
    unsign_zeros(p.weights);
    LargeVector<meshopt_Stream> streams;
    const auto add = [&](const auto& stream) {
        if (!stream.empty()) streams.push_back({stream.data(), sizeof(stream[0]), sizeof(stream[0])});
    };
    add(p.positions);
    add(p.normals);
    add(p.tangents);
    add(p.uv0);
    add(p.uv1);
    add(p.colors);
    add(p.joints);
    add(p.weights);
    LargeVector<std::uint32_t> remap(p.positions.size());
    const std::size_t unique = meshopt_generateVertexRemapMulti(remap.data(), p.indices.data(), p.indices.size(),
                                                               p.positions.size(), streams.data(), streams.size());
    meshopt_remapIndexBuffer(p.indices.data(), p.indices.data(), p.indices.size(), remap.data());
    const auto apply = [&](auto& stream) {
        if (stream.empty()) return;
        std::remove_reference_t<decltype(stream)> out(unique);
        meshopt_remapVertexBuffer(out.data(), stream.data(), stream.size(), sizeof(stream[0]), remap.data());
        stream = std::move(out);
    };
    apply(p.positions);
    apply(p.normals);
    apply(p.tangents);
    apply(p.uv0);
    apply(p.uv1);
    apply(p.colors);
    apply(p.joints);
    apply(p.weights);
}

void reorder(PrimitiveInput& p) {
    const std::size_t vertices = p.positions.size();
    meshopt_optimizeVertexCache(p.indices.data(), p.indices.data(), p.indices.size(), vertices);
    meshopt_optimizeOverdraw(p.indices.data(), p.indices.data(), p.indices.size(), &p.positions[0].x, vertices,
                             sizeof(Vec3), 1.05f);
    LargeVector<std::uint32_t> remap(vertices);
    const std::size_t unique = meshopt_optimizeVertexFetchRemap(remap.data(), p.indices.data(), p.indices.size(), vertices);
    meshopt_remapIndexBuffer(p.indices.data(), p.indices.data(), p.indices.size(), remap.data());
    const auto apply = [&](auto& stream) {
        if (stream.empty()) return;
        std::remove_reference_t<decltype(stream)> out(unique);
        meshopt_remapVertexBuffer(out.data(), stream.data(), stream.size(), sizeof(stream[0]), remap.data());
        stream = std::move(out);
    };
    apply(p.positions);
    apply(p.normals);
    apply(p.tangents);
    apply(p.uv0);
    apply(p.uv1);
    apply(p.colors);
    apply(p.joints);
    apply(p.weights);
}

struct Simplified {
    LargeVector<std::uint32_t> indices;
    float error = 0;  // metres
};

// Normals and UVs take part in the error, so seams and shading survive.
Simplified simplify(const PrimitiveInput& p, std::size_t target, float max_error, unsigned int options) {
    LargeVector<float> attributes;
    attributes.reserve(p.positions.size() * 5);
    for (std::size_t i = 0; i < p.positions.size(); ++i) {
        const Vec3& n = p.normals[i];
        const Vec2 uv = p.uv0.empty() ? Vec2{} : p.uv0[i];
        attributes.insert(attributes.end(), {n.x, n.y, n.z, uv.x, uv.y});
    }
    const float weights[5] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f};
    Simplified out;
    out.indices.resize(p.indices.size());
    float relative = 0;
    out.indices.resize(meshopt_simplifyWithAttributes(
        out.indices.data(), p.indices.data(), p.indices.size(), &p.positions[0].x, p.positions.size(), sizeof(Vec3),
        attributes.data(), 5 * sizeof(float), weights, 5, nullptr, target, max_error, options, &relative));
    out.error = relative * meshopt_simplifyScale(&p.positions[0].x, p.positions.size(), sizeof(Vec3));
    return out;
}

Bounds bounds_of(std::span<const Vec3> points) {
    Bounds b{points.front(), points.front()};
    for (const Vec3& p : points) {
        b.min = {std::min(b.min.x, p.x), std::min(b.min.y, p.y), std::min(b.min.z, p.z)};
        b.max = {std::max(b.max.x, p.x), std::max(b.max.y, p.y), std::max(b.max.z, p.z)};
    }
    return b;
}

void add_meshlets(MeshData& mesh, Lod& lod, const PrimitiveInput& p, std::span<const std::uint32_t> indices,
                  std::uint32_t base_vertex, const ImportSettings& s) {
    const std::size_t bound = meshopt_buildMeshletsBound(indices.size(), s.meshlet_max_vertices, s.meshlet_max_triangles);
    LargeVector<meshopt_Meshlet> meshlets(bound);
    LargeVector<std::uint32_t> vertices(indices.size());
    LargeVector<std::uint8_t> triangles(indices.size());
    meshlets.resize(meshopt_buildMeshlets(meshlets.data(), vertices.data(), triangles.data(), indices.data(),
                                          indices.size(), &p.positions[0].x, p.positions.size(), sizeof(Vec3),
                                          s.meshlet_max_vertices, s.meshlet_max_triangles, s.meshlet_cone_weight));
    lod.meshlet_offset = static_cast<std::uint32_t>(mesh.meshlets.size());
    lod.meshlet_count = static_cast<std::uint32_t>(meshlets.size());
    for (const meshopt_Meshlet& m : meshlets) {
        meshopt_optimizeMeshlet(&vertices[m.vertex_offset], &triangles[m.triangle_offset], m.triangle_count,
                                m.vertex_count);
        const meshopt_Bounds b = meshopt_computeMeshletBounds(&vertices[m.vertex_offset], &triangles[m.triangle_offset],
                                                              m.triangle_count, &p.positions[0].x, p.positions.size(),
                                                              sizeof(Vec3));
        mesh.meshlets.push_back({static_cast<std::uint32_t>(mesh.meshlet_vertices.size()),
                                 static_cast<std::uint32_t>(mesh.meshlet_triangles.size()), m.vertex_count,
                                 m.triangle_count, {b.center[0], b.center[1], b.center[2]}, b.radius,
                                 {b.cone_axis[0], b.cone_axis[1], b.cone_axis[2]}, b.cone_cutoff});
        for (std::size_t i = 0; i < m.vertex_count; ++i) {
            mesh.meshlet_vertices.push_back(vertices[m.vertex_offset + i] + base_vertex);
        }
        const auto first = triangles.begin() + m.triangle_offset;
        mesh.meshlet_triangles.insert(mesh.meshlet_triangles.end(), first, first + std::ptrdiff_t{m.triangle_count} * 3);
    }
}

void append_indices(MeshData& mesh, Lod& lod, std::span<const std::uint32_t> indices, std::uint32_t base_vertex) {
    lod.index_offset = static_cast<std::uint32_t>(mesh.indices.size());
    lod.index_count = static_cast<std::uint32_t>(indices.size());
    for (const std::uint32_t i : indices) mesh.indices.push_back(i + base_vertex);
}

}  // namespace

std::size_t MeshData::triangles() const {
    std::size_t n = 0;
    for (const Submesh& s : submeshes) n += s.lods.front().index_count / 3;
    return n;
}
std::size_t MeshData::ray_triangles() const {
    std::size_t n = 0;
    for (const Submesh& s : submeshes) n += s.ray_proxy.index_count / 3;
    return n;
}
std::size_t MeshData::byte_size() const {
    const auto size = [](const auto& v) { return v.size() * sizeof(v[0]); };
    return size(positions) + size(normals) + size(tangents) + size(uv0) + size(uv1) + size(colors) + size(joints) +
           size(weights) + size(indices) + size(meshlets) + size(meshlet_vertices) + size(meshlet_triangles);
}

Result<MeshData> build_mesh(std::string name, std::span<PrimitiveInput> primitives, const ImportSettings& settings,
                            std::vector<Warning>& warnings) {
    MeshData mesh;
    mesh.name = std::move(name);
    // Tangents serve normal maps, which need UVs: a mesh without any does without them (an STL file's would be a
    // third of what is cooked). The shaders make their own where a material asks all the same.
    const bool textured = std::ranges::any_of(primitives, [](const PrimitiveInput& p) { return !p.uv0.empty() || !p.uv1.empty() || !p.tangents.empty(); });

    std::size_t prepared = 0;
    for (std::size_t n = 0; n < primitives.size(); ++n) {
        if (!carry_on()) return fail(ErrorCode::limit_exceeded, "the import was ended");
        PrimitiveInput& p = primitives[n];
        const std::string path = index_path("primitives", n);
        const std::size_t count = p.positions.size();
        const auto sized = [&](std::size_t size) { return size == 0 || size == count; };
        if (!sized(p.normals.size()) || !sized(p.tangents.size()) || !sized(p.uv0.size()) || !sized(p.uv1.size()) ||
            !sized(p.colors.size()) || !sized(p.joints.size()) || !sized(p.weights.size())) {
            return fail(ErrorCode::invalid_value, "vertex attributes differ in length", path);
        }
        if (p.indices.size() % 3 != 0) return fail(ErrorCode::invalid_value, "index count is not a multiple of 3", path);
        if (std::ranges::any_of(p.indices, [&](std::uint32_t i) { return i >= count; })) {
            return fail(ErrorCode::invalid_value, "a vertex index is out of range", path);
        }
        for (const Vec3& v : p.positions) {
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) || std::abs(v.x) > 1e9f ||
                std::abs(v.y) > 1e9f || std::abs(v.z) > 1e9f) {
                return fail(ErrorCode::invalid_value, "a position is not a finite number within 1e9", path);
            }
        }
        // Other attributes must be finite for the welding and simplification below; repair them.
        bool repaired = false;
        const auto scrub = [&](auto& stream) {
            for (auto& value : stream) {
                float parts[sizeof(value) / sizeof(float)];
                std::memcpy(parts, &value, sizeof value);
                for (float& f : parts) {
                    if (!std::isfinite(f) || std::abs(f) > 1e9f) f = 0, repaired = true;
                }
                std::memcpy(&value, parts, sizeof value);
            }
        };
        scrub(p.normals);
        scrub(p.tangents);
        scrub(p.uv0);
        scrub(p.uv1);
        scrub(p.colors);
        scrub(p.weights);
        if (repaired) warnings.push_back({"non_finite_attribute", "non-finite vertex values were replaced by 0", path});
        if (p.indices.empty()) {
            warnings.push_back({"empty_primitive", "primitive has no triangles and was dropped", path});
            p.positions.clear();
            continue;
        }

        join_positions(p);
        const bool need_normals = p.normals.empty();
        const bool need_tangents = p.tangents.empty() && !p.uv0.empty();
        if (need_normals || need_tangents) unweld(p);
        if (need_normals) {
            flat_normals(p);
            p.tangents.clear();  // glTF: supplied tangents are ignored without normals
        }
        for (Vec3& normal : p.normals) normal = normalized(normal, {0, 1, 0});
        if (p.tangents.empty() && !p.uv0.empty()) {
            if (!mikk_tangents(p)) return fail(ErrorCode::internal, "tangent generation failed", path);
        }
        if (p.tangents.empty() && textured) {
            p.tangents.reserve(p.normals.size());
            for (const Vec3& normal : p.normals) {
                const Vec3 t = perpendicular(normal);
                p.tangents.push_back({t.x, t.y, t.z, 1});
            }
        }
        if (!carry_on()) return fail(ErrorCode::limit_exceeded, "the import was ended");
        weld(p);
        if (!carry_on()) return fail(ErrorCode::limit_exceeded, "the import was ended");
        reorder(p);
        ++prepared;
    }
    if (prepared == 0) return mesh;

    // The optional streams the mesh as a whole needs.
    PrimitiveInput has;
    for (const PrimitiveInput& p : primitives) {
        each_stream(has, p, [](auto& out, const auto& in, auto fill) {
            if (!in.empty()) out.assign(1, fill);
        });
    }

    // Submesh borders must not move apart, or cracks open between materials.
    const unsigned int options = prepared > 1 ? static_cast<unsigned int>(meshopt_SimplifyLockBorder) : 0u;
    std::size_t total_vertices = 0;
    for (const PrimitiveInput& p : primitives) total_vertices += p.positions.size();
    if (total_vertices > std::numeric_limits<std::uint32_t>::max() / 4) {
        return fail(ErrorCode::limit_exceeded, "mesh has too many vertices");
    }

    for (PrimitiveInput& p : primitives) {
        if (p.positions.empty()) continue;
        const auto base = static_cast<std::uint32_t>(mesh.positions.size());
        Submesh sub;
        sub.material = p.material;
        sub.bounds = bounds_of(p.positions);

        Lod full;
        append_indices(mesh, full, p.indices, base);
        add_meshlets(mesh, full, p, p.indices, base, settings);
        sub.lods.push_back(full);

        std::size_t previous = p.indices.size();
        double target = static_cast<double>(p.indices.size());
        for (std::uint32_t level = 1; level < settings.max_lods && previous > 64 * 3 && carry_on(); ++level) {
            target *= static_cast<double>(settings.lod_ratio);
            Simplified s = simplify(p, static_cast<std::size_t>(target) / 3 * 3, settings.lod_max_error, options);
            // Each level is simplified from full detail, so its error is against the source surface.
            if (s.indices.empty() || s.indices.size() > previous - previous / 8) break;
            previous = s.indices.size();
            meshopt_optimizeVertexCache(s.indices.data(), s.indices.data(), s.indices.size(), p.positions.size());
            Lod lod;
            lod.error = std::max(s.error, sub.lods.back().error);
            append_indices(mesh, lod, s.indices, base);
            add_meshlets(mesh, lod, p, s.indices, base, settings);
            sub.lods.push_back(lod);
        }

        sub.ray_proxy = {full.index_offset, full.index_count, 0, 0, 0};
        if (!carry_on()) return fail(ErrorCode::limit_exceeded, "the import was ended");
        if (settings.ray_proxy_ratio < 1 && p.indices.size() > 64 * 3) {
            const auto want = static_cast<std::size_t>(static_cast<double>(p.indices.size()) *
                                                       static_cast<double>(settings.ray_proxy_ratio));
            Simplified s = simplify(p, want / 3 * 3, settings.ray_proxy_max_error, options);
            if (!s.indices.empty() && s.indices.size() < p.indices.size()) {
                meshopt_optimizeVertexCache(s.indices.data(), s.indices.data(), s.indices.size(), p.positions.size());
                append_indices(mesh, sub.ray_proxy, s.indices, base);
                sub.ray_proxy.error = s.error;
            }
        }
        mesh.submeshes.push_back(std::move(sub));

        const std::size_t added = p.positions.size();
        mesh.positions.insert(mesh.positions.end(), p.positions.begin(), p.positions.end());
        mesh.normals.insert(mesh.normals.end(), p.normals.begin(), p.normals.end());
        // `has` is a set of flags; a stream present anywhere is filled everywhere.
        const auto append = [&](auto& out, const auto& in, const auto& present, auto fill) {
            if (present.empty()) return;
            if (in.empty()) out.insert(out.end(), added, fill);
            else out.insert(out.end(), in.begin(), in.end());
        };
        append(mesh.tangents, p.tangents, has.tangents, Float4{1, 0, 0, 1});
        append(mesh.uv0, p.uv0, has.uv0, Vec2{});
        append(mesh.uv1, p.uv1, has.uv1, Vec2{});
        append(mesh.colors, p.colors, has.colors, Float4{1, 1, 1, 1});
        append(mesh.joints, p.joints, has.joints, std::array<std::uint16_t, 4>{});
        append(mesh.weights, p.weights, has.weights, Float4{1, 0, 0, 0});
        p = PrimitiveInput{};  // release
    }
    mesh.bounds = bounds_of(mesh.positions);
    return mesh;
}

}  // namespace aether::assets
