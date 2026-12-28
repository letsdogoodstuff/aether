#include "aether/radiance/rt_scene.h"

#include <limits>
#include <memory>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <numbers>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>

#include "alias_table.h"
#include "gpu.h"

namespace aether::radiance {
namespace {

using rhi::Use;
using Buffer = rhi::Owned<rhi::BufferHandle>;
// Of the data of meshes that are wanted ahead, per update: 8 MB, which a CPU copies in about a millisecond.
constexpr std::size_t kAheadWordsPerUpdate = 2u << 20;
using Texture = rhi::Owned<rhi::TextureHandle>;
using Accel = rhi::Owned<rhi::AccelHandle>;

constexpr std::uint32_t kNone = ~0u;
constexpr std::uint64_t kSlotRest = 64;           // updates before a freed slot is used again
constexpr std::size_t kMaxChanges = 4096;         // beyond this, everything counts as changed
constexpr std::uint32_t kMaxSlots = 1u << 24;     // TlasInstance::id
constexpr std::uint32_t kInUse = 1;
constexpr std::uint32_t kHasBaseColor = 1, kHasSurface = 2, kHasEmissive = 4, kOpaque = 8, kOnlySeen = 16, kTintEmission = 32;
constexpr std::uint32_t kVertexColors = 16;  // of RtSceneView::flags

Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(Vec3 a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
float luminance(Vec3 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }

// |new - old| / the larger one, summed over colours and elements: 0 if nothing changed, 1 if one of them is dark.
template <class T, class Light>
float relative_change(std::span<const T> was, std::span<const T> is, Light&& light) {
    const auto size = [](Vec3 v) { return std::abs(v.x) + std::abs(v.y) + std::abs(v.z); };
    float off = 0, before = 0, after = 0;
    for (std::size_t i = 0; i < std::min(was.size(), is.size()); ++i) {
        const Vec3 a = light(was[i]), b = light(is[i]);
        off += size(b - a), before += size(a), after += size(b);
    }
    return off > 0 ? std::min(off / std::max(before, after), 1.0f) : 0;
}
gpu::float4 four(Vec3 v, float w = 0) { return {v.x, v.y, v.z, w}; }
bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
std::array<gpu::float4, 3> rows(const Mat4& m) {
    std::array<gpu::float4, 3> r{};
    for (std::size_t i = 0; i < 3; ++i) r[i] = {m.m[i], m.m[4 + i], m.m[8 + i], m.m[12 + i]};
    return r;
}

struct Box {
    Vec3 min{}, max{};
};
Box merge(const Box& a, const Box& b) {
    return {{std::min(a.min.x, b.min.x), std::min(a.min.y, b.min.y), std::min(a.min.z, b.min.z)},
            {std::max(a.max.x, b.max.x), std::max(a.max.y, b.max.y), std::max(a.max.z, b.max.z)}};
}
Box around(std::span<const Vec3> points) {
    Box box{points.front(), points.front()};
    for (const Vec3& p : points) box = merge(box, {p, p});
    return box;
}
Box transformed(const Mat4& m, const Box& b) {
    const Vec3 center = (b.min + b.max) * 0.5f, half = (b.max - b.min) * 0.5f, at = transform_point(m, center);
    const auto reach = [&](std::size_t r) { return std::fabs(m.m[r]) * half.x + std::fabs(m.m[4 + r]) * half.y + std::fabs(m.m[8 + r]) * half.z; };
    const Vec3 extent{reach(0), reach(1), reach(2)};
    return {at - extent, at + extent};
}

std::uint32_t pack_normal(Vec3 n) {
    const float sum = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z);
    if (!(sum > 1e-20f)) return 32768u | 65535u << 16;  // +Y for a normal without a direction
    n = n * (1 / sum);
    float x = n.x, y = n.y;
    if (n.z < 0) {
        x = (1 - std::fabs(n.y)) * (n.x >= 0 ? 1.0f : -1.0f);
        y = (1 - std::fabs(n.x)) * (n.y >= 0 ? 1.0f : -1.0f);
    }
    const auto quantize = [](float v) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)) + 32768); };
    return quantize(x) | quantize(y) << 16;
}

// A buffer that grows. Its content is undefined after growing.
struct Table {
    Buffer buffer;
    std::uint64_t capacity = 0;
    std::string label;
    std::uint32_t element_size = 0;  // BufferDesc's
};

struct TextureEntry {
    std::uint64_t version = 0;
    rhi::TextureHandle handle{};
    Texture own;
    rhi::Descriptor descriptor{};
    rhi::AddressModes address{};
    float half_log2_texels = 0;
    bool changed = true;
};

// What a surface sends out, on average over its texture. One that lets a part of the light behind it through adds as much less of its own.
Vec3 sent_out(const RtMaterial& m) {
    return m.emissive * ((m.emissive_texture != 0 ? m.emissive_texture_mean : 1) * (m.alpha_cutoff < 0 ? std::clamp(m.opacity, 0.0f, 1.0f) : 1));
}

struct MaterialEntry {
    RtMaterial value;
    std::uint32_t slot = 0;
    bool changed = true;
    bool repainted = false;  // the picture of its light has other texels than before
    bool opaque = true;
    bool emits() const { return value.emissive_lights && luminance(value.emissive) > 0; }  // light
};

struct Resident {
    std::uint64_t version = 0, pose = 0, shape = 0;
    std::uint64_t serial = 0;  // of the build, unique
    Buffer data;
    Accel blas;
    rhi::Descriptor address;
    std::vector<RtPosedGeometry> geometries;  // words of `data`, or of the buffer that the caller wrote
    std::vector<bool> opaque;
    std::vector<std::uint32_t> colors;  // packed, after a word that is not used; empty without
    std::vector<std::uint32_t> color_at;  // by geometry: what pack_colors returned
    Box bounds;
    std::uint64_t triangles = 0;
    bool compacting = false;
    bool refittable = false;
    bool posed = false;
    std::vector<std::vector<Vec3>> corners;  // of geometries that emit, three per triangle; matches the BLAS
};
struct MeshEntry {
    const RtMesh* input = nullptr;  // only during update()
    std::vector<bool> opaque;       // what its instances need this frame
    std::optional<Resident> resident;
    std::uint64_t checked_version = 0;
    std::size_t checked_vertices = 0, checked_indices = 0;
    bool checked = false;
    std::uint64_t last_refit = 0;
    // The data of a mesh that is wanted ahead, on its way to the GPU in pieces; its structure is built when all of it is there.
    struct Ahead {
        std::vector<std::uint32_t> words;
        Buffer data;
        std::size_t sent = 0;  // words
    };
    std::unique_ptr<Ahead> ahead;

    // The BLAS must be replaced, not refitted or compacted: either would then name a BLAS that no longer exists.
    bool stale() const {
        if (!resident || resident->version != input->version) return true;
        if (resident->posed != static_cast<bool>(input->posed.buffer)) return true;
        if (resident->pose != input->pose && !((input->deforming || resident->posed) && resident->refittable)) return true;
        // A geometry that became transparent needs the alpha test; one that became opaque just pays for a needless one.
        for (std::size_t g = 0; g < opaque.size(); ++g)
            if (resident->opaque[g] && !opaque[g]) return true;
        return false;
    }
};

// What a surface sends out and lets through, as it was last told.
struct Shown {
    Vec3 sent{};
    std::uint64_t picture = 0;  // of its light
    float stops = 1;            // the share of the rays
    bool repainted = false;
};
Shown shown_by(const MaterialEntry& m) {
    const RtMaterial& v = m.value;
    return {v.emissive_lights ? sent_out(v) : Vec3{}, v.emissive_texture, v.alpha_cutoff < 0 ? std::clamp(v.opacity, 0.0f, 1.0f) : v.opacity >= v.alpha_cutoff ? 1.0f : 0.0f, m.repainted};
}
bool glows(const std::vector<Shown>& all) { return std::ranges::any_of(all, [](const Shown& s) { return luminance(s.sent) > 0; }); }
struct Edit { float strength = 0, opacity_before = 1, opacity_after = 1; };  // see RtChange
Edit edit_of(const std::vector<Shown>& was, const std::vector<Shown>& is) {
    Edit o;
    bool other = was.size() != is.size() && (glows(was) || glows(is));
    for (std::size_t i = 0; i < std::min(was.size(), is.size()); ++i) {
        const Shown &a = was[i], &b = is[i];
        other |= (a.picture != b.picture || b.repainted) && (luminance(a.sent) > 0 || luminance(b.sent) > 0);
        if (std::abs(b.stops - a.stops) > std::abs(o.opacity_after - o.opacity_before)) o.opacity_before = a.stops, o.opacity_after = b.stops;
    }
    o.strength = other ? 1 : relative_change(std::span(was), std::span(is), [](const Shown& s) { return s.sent; });
    return o;
}

// A triangle that emits, where it is now. Its edges come from those of the mesh and not from its corners in the world, which lose
// digits far from the origin.
struct Placed { Vec3 origin, edge1, edge2; float area = 0; };
Placed place(const Mat4& world, std::span<const Vec3> corners, std::size_t triangle) {
    const auto turned = [&m = world.m](Vec3 v) { return Vec3{m[0] * v.x + m[4] * v.y + m[8] * v.z, m[1] * v.x + m[5] * v.y + m[9] * v.z, m[2] * v.x + m[6] * v.y + m[10] * v.z}; };
    const Vec3 p = corners[triangle * 3], e1 = turned(corners[triangle * 3 + 1] - p), e2 = turned(corners[triangle * 3 + 2] - p);
    return {transform_point(world, p), e1, e2, 0.5f * length(cross(e1, e2))};
}
// So much of its size a triangle may differ from what the table that picks it was made for. The area of a thin one is rounded by up to
// 1.1e-7 of the product of its edges (measured over 999 poses), however small it is itself, so that much and some more is no change.
constexpr float kSameArea = 0.001f, kSameEdges = 1e-6f;

struct InstanceEntry {
    std::uint32_t slot = 0, generation = 0;
    std::uint64_t mesh = 0;
    std::vector<std::uint64_t> materials;
    std::vector<Shown> shown;  // by each of them
    bool cast_shadows = true;
    // As traced after the last update.
    bool visible = false;
    std::uint64_t serial = 0, pose = 0;
    Mat4 transform{}, previous{};
    Box bounds;
    bool emits = false;
    std::uint32_t first_geometry = 0, first_emissive = 0, emissive_count = 0;
    std::uint64_t seen = 0;
};

std::uint32_t geometry_count(const RtMesh& m) { return m.posed.buffer ? static_cast<std::uint32_t>(m.posed.geometries.size()) : m.geometries.empty() ? 1u : static_cast<std::uint32_t>(m.geometries.size()); }
RtGeometry geometry(const RtMesh& m, std::size_t i) {
    if (m.posed.buffer) return {m.posed.geometries[i].indices, m.posed.geometries[i].index_count};
    return m.geometries.empty() ? RtGeometry{0, static_cast<std::uint32_t>(m.indices.size())} : m.geometries[i];
}
std::uint64_t triangle_count(const RtMesh& m) {
    std::uint64_t n = 0;
    for (std::size_t g = 0; g < geometry_count(m); ++g) n += geometry(m, g).index_count / 3;
    return n;
}

Result<void> check_mesh(const RtMesh& m, const std::string& path) {
    const auto bad = [&](std::string message) { return fail(ErrorCode::invalid_value, std::move(message), path); };
    if (m.posed.buffer) {
        std::size_t vertices = 0;
        for (const RtPosedGeometry& g : m.posed.geometries) vertices += g.vertex_count;
        if (!m.colors.empty() && m.colors.size() != vertices) return bad(std::format("{} colors for {} vertices", m.colors.size(), vertices));
        if (!m.positions.empty() || !m.indices.empty()) return bad("a mesh has vertices or a buffer with posed ones, not both");
        if (m.posed.geometries.empty()) return bad("a posed mesh needs geometries");
        for (const RtPosedGeometry& g : m.posed.geometries) {
            if (g.index_count == 0 || g.index_count % 3 != 0 || g.vertex_count == 0) return bad("a posed geometry needs vertices and whole triangles");
            if (!g.rest.empty() && g.rest.size() != g.index_count) return bad(std::format("{} corners at rest for {} indices", g.rest.size(), g.index_count));
        }
        if (!finite(m.posed.min) || !finite(m.posed.max)) return bad("the bounds are not finite");
        return {};
    }
    if (m.positions.empty() || m.indices.empty()) return bad("a mesh needs positions and indices");
    if (m.positions.size() > (1u << 28) || m.indices.size() > (1u << 30)) return fail(ErrorCode::limit_exceeded, "the mesh is too large", path);
    if (m.normals.size() != m.positions.size()) return bad(std::format("{} normals for {} positions", m.normals.size(), m.positions.size()));
    if (!m.uvs.empty() && m.uvs.size() != m.positions.size()) return bad(std::format("{} uvs for {} positions", m.uvs.size(), m.positions.size()));
    if (!m.colors.empty() && m.colors.size() != m.positions.size()) return bad(std::format("{} colors for {} positions", m.colors.size(), m.positions.size()));
    for (std::size_t g = 0; g < geometry_count(m); ++g) {
        const RtGeometry r = geometry(m, g);
        if (r.index_count == 0 || r.index_count % 3 != 0 || std::uint64_t{r.first_index} + r.index_count > m.indices.size())
            return bad(std::format("geometry {} covers indices {}+{} of {}", g, r.first_index, r.index_count, m.indices.size()));
    }
    if (const auto at = std::ranges::find_if(m.indices, [&](std::uint32_t i) { return i >= m.positions.size(); }); at != m.indices.end())
        return bad(std::format("index {} is outside the {} vertices", *at, m.positions.size()));
    if (!std::ranges::all_of(m.positions, finite)) return bad("a position is not finite");
    return {};
}

// Words of the mesh buffer: positions, then packed normal and uv per vertex, then indices.
void fill_vertices(const RtMesh& m, std::vector<std::uint32_t>& out) {
    const std::size_t n = m.positions.size();
    out.resize(n * 6);
    std::memcpy(out.data(), m.positions.data(), n * sizeof(Vec3));
    for (std::size_t i = 0; i < n; ++i) {
        out[n * 3 + i * 3] = pack_normal(m.normals[i]);
        const std::array<float, 2> uv = m.uvs.empty() ? std::array<float, 2>{} : m.uvs[i];
        std::memcpy(&out[n * 3 + i * 3 + 1], uv.data(), 8);
    }
}

}  // namespace

std::uint32_t pack_colors(std::span<const std::array<float, 4>> colors, std::vector<std::uint32_t>& words) {
    const bool wide = !std::ranges::all_of(colors, [](const std::array<float, 4>& c) {
        return std::ranges::all_of(c, [](float v) { return std::fabs(v * 255 - std::round(v * 255)) < 1e-3f; });
    });
    const auto ref = static_cast<std::uint32_t>(words.size() * 2 + (wide ? 1 : 0));
    const float top = wide ? 65535.0f : 255.0f;
    const auto step = [&](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * top + 0.5f); };
    for (const std::array<float, 4>& c : colors) {
        if (wide) words.insert(words.end(), {step(c[0]) | step(c[1]) << 16, step(c[2]) | step(c[3]) << 16});
        else words.push_back(step(c[0]) | step(c[1]) << 8 | step(c[2]) << 16 | step(c[3]) << 24);
    }
    return ref;
}

struct RtScene::State {
    State(rhi::Device& d, const RtSceneDesc& options) : device(&d), desc(options) {}

    rhi::Device* device;
    RtSceneDesc desc;
    std::uint64_t frame = 0;
    std::uint64_t serials = 0;

    std::unordered_map<std::uint64_t, TextureEntry> textures;
    std::unordered_map<std::uint64_t, MaterialEntry> materials;
    std::unordered_map<std::uint64_t, MeshEntry> meshes;
    std::unordered_map<std::uint64_t, InstanceEntry> instances;
    std::vector<RtLight> lights;
    RtSky sky;
    Texture sky_texture;
    rhi::Descriptor sky_descriptor;
    float sky_mean = 0;
    std::vector<Vec3> sky_parts;  // light of the panorama from 32 x 16 directions, before the factor
    float sky_strength = 0, sun_strength = 0, sun_turned = 0;

    std::vector<std::uint32_t> free_materials;
    std::deque<std::pair<std::uint64_t, std::uint32_t>> free_slots;  // update at which it was freed
    std::uint32_t slot_count = 0, material_slots = 0, generations = 0;

    Table instance_table{.label = "rt instances", .element_size = sizeof(gpu::Instance)}, geometry_table{.label = "rt geometries", .element_size = sizeof(gpu::Geometry)},
        material_table{.label = "rt materials", .element_size = sizeof(gpu::Material)}, light_table{.label = "rt lights", .element_size = sizeof(gpu::Light)},
        emissive_table{.label = "rt emissive triangles", .element_size = sizeof(gpu::Emissive)}, change_table{.label = "rt changes", .element_size = sizeof(gpu::Change)},
        sky_table{.label = "rt sky table", .element_size = sizeof(gpu::SkyTexel)}, color_table{.label = "rt vertex colours", .element_size = 4};
    bool colored = false;  // some geometry in color_table has colours
    Buffer alpha_tables;
    std::array<rhi::Owned<rhi::SamplerHandle>, 9> samplers;  // for each mode of u, those of v
    std::array<rhi::Descriptor, 9> sampler_descriptors{};
    Accel tlas, empty_blas;
    Buffer empty_triangle;
    std::uint32_t tlas_capacity = 0;
    bool empty_built = false;

    std::vector<gpu::Emissive> emissive;
    double emissive_power = 0;
    std::vector<RtChange> changes;
    bool all_changed = true, distant_changed = true, needs_alpha = false, has_water = false, resynchronise = true;
    RtStats stats;

    Result<void> create();
    Result<void> check(const RtSceneInput& in) const;
    Result<bool> reserve(Table& table, std::uint64_t bytes);
    template <class T>
    Result<bool> upload_all(rhi::CommandList& c, Table& table, const std::vector<T>& data);
    Result<void> sync_textures(rhi::CommandList& c, const RtSceneInput& in);
    Result<void> sync_materials(rhi::CommandList& c, const RtSceneInput& in);
    Result<void> sync_meshes(rhi::CommandList& c, const RtSceneInput& in);
    Result<void> build(rhi::CommandList& c, MeshEntry& entry);
    // Sends up to `most` words more of a mesh's data. True when the GPU has all of it.
    Result<bool> send_ahead(rhi::CommandList& c, MeshEntry& entry, std::size_t most);
    std::size_t ahead_words = 0;  // that may still be sent in this update
    Result<void> sync_instances(rhi::CommandList& c, const RtSceneInput& in);
    Result<void> sync_lights(rhi::CommandList& c, const RtSceneInput& in);
    Result<void> sync_sky(rhi::CommandList& c, const RtSky& next);
    void collect_corners(MeshEntry& entry, const std::vector<bool>& wanted);
    void change(RtChangeKind kind, std::uint32_t slot, std::uint64_t id, const Box& box, const Edit& edit = {}) {
        changes.push_back({.kind = kind, .slot = slot, .id = id, .min = box.min, .max = box.max, .strength = edit.strength, .opacity_before = edit.opacity_before, .opacity_after = edit.opacity_after});
    }

    // Work found by sync_meshes and recorded by update().
    std::vector<rhi::AccelHandle> to_build, to_refit;
    std::vector<std::pair<Accel, rhi::AccelHandle>> to_compact;  // from (kept until recorded), to
    std::vector<rhi::TlasInstance> tlas_instances;
};

Result<void> RtScene::State::create() {
    constexpr std::array modes{rhi::AddressMode::repeat, rhi::AddressMode::mirror, rhi::AddressMode::clamp};
    for (std::size_t i = 0; i < samplers.size(); ++i) {
        const rhi::AddressModes address{modes[i / 3], modes[i % 3]};
        auto s = device->create_sampler({.address = address, .label = "rt material"});
        if (!s) return std::unexpected(s.error());
        samplers[i] = std::move(*s);
        auto d = device->sampler_descriptor(samplers[i]);
        if (!d) return std::unexpected(d.error());
        sampler_descriptors[i] = *d;
    }
    auto tables = device->create_buffer({.size = sizeof(gpu::AlphaTables), .category = rhi::MemoryCategory::radiance, .label = "rt alpha tables"});
    if (!tables) return std::unexpected(tables.error());
    alpha_tables = std::move(*tables);

    // A TLAS cannot be empty, so an empty scene holds one triangle that no mask meets.
    auto triangle = device->create_buffer({.size = 36, .memory = rhi::MemoryType::upload, .category = rhi::MemoryCategory::geometry, .label = "rt placeholder"});
    if (!triangle) return std::unexpected(triangle.error());
    empty_triangle = std::move(*triangle);
    auto mapped = device->map(empty_triangle);
    if (!mapped) return std::unexpected(mapped.error());
    constexpr std::array<float, 9> corners{0, 0, 0, 1, 0, 0, 0, 1, 0};
    std::memcpy(mapped->data(), corners.data(), sizeof(corners));
    auto blas = device->create_blas({.triangles = {{.vertices = empty_triangle, .vertex_count = 3, .triangle_count = 1}}, .label = "rt placeholder"});
    if (!blas) return std::unexpected(blas.error());
    empty_blas = std::move(*blas);

    for (Table* t : {&instance_table, &geometry_table, &material_table, &light_table, &emissive_table, &change_table, &sky_table, &color_table})
        if (auto r = reserve(*t, 256); !r) return std::unexpected(r.error());
    auto texture = device->create_texture({.format = rhi::Format::rgba32_float, .label = "rt sky"});
    if (!texture) return std::unexpected(texture.error());
    sky_texture = std::move(*texture);
    auto d = device->texture_descriptor(sky_texture);
    if (!d) return std::unexpected(d.error());
    sky_descriptor = *d;
    return {};
}

// True if the buffer was replaced.
Result<bool> RtScene::State::reserve(Table& table, std::uint64_t bytes) {
    if (bytes <= table.capacity) return false;
    const std::uint64_t capacity = std::max(bytes + bytes / 2, std::uint64_t{4096});
    auto buffer = device->create_buffer({.size = capacity, .category = rhi::MemoryCategory::radiance, .element_size = table.element_size, .label = table.label});
    if (!buffer) return std::unexpected(buffer.error());
    table.buffer = std::move(*buffer);
    table.capacity = capacity;
    return true;
}
template <class T>
Result<bool> RtScene::State::upload_all(rhi::CommandList& c, Table& table, const std::vector<T>& data) {
    auto grown = reserve(table, data.size() * sizeof(T));
    if (grown && !data.empty()) c.update_buffer(table.buffer, 0, std::as_bytes(std::span(data)));
    return grown;
}

Result<void> RtScene::State::check(const RtSceneInput& in) const {
    Errors errors;
    const auto bad = [&](std::string path, std::string message, ErrorCode code = ErrorCode::invalid_value) {
        add_error(errors, {.code = code, .message = std::move(message), .path = std::move(path)});
    };
    const auto index = [&](const auto& list, std::string_view name) {
        std::unordered_map<std::uint64_t, std::size_t> ids;
        ids.reserve(list.size());
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (list[i].id == 0) bad(index_path(name, i), "id 0 means none");
            else if (!ids.emplace(list[i].id, i).second) bad(index_path(name, i), std::format("id {} is used twice", list[i].id));
        }
        return ids;
    };
    const auto mesh_ids = index(in.meshes, "meshes"), texture_ids = index(in.textures, "textures"), material_ids = index(in.materials, "materials");
    index(in.instances, "instances");
    index(in.lights, "lights");

    for (std::size_t i = 0; i < in.meshes.size(); ++i) {
        const RtMesh& m = in.meshes[i];
        const auto known = meshes.find(m.id);
        if (known != meshes.end() && known->second.checked && known->second.checked_version == m.version && !m.posed.buffer) {
            // Its pose may differ, but never its size.
            if (known->second.checked_vertices != m.positions.size() || known->second.checked_indices != m.indices.size() || m.normals.size() != m.positions.size() ||
                (!m.uvs.empty() && m.uvs.size() != m.positions.size()))
                bad(index_path("meshes", i), "the size of the mesh changed without a new version");
            continue;
        }
        if (auto ok = check_mesh(m, index_path("meshes", i)); !ok) errors.insert(errors.end(), ok.error().begin(), ok.error().end());
    }
    for (std::size_t i = 0; i < in.textures.size(); ++i) {
        const RtTexture& t = in.textures[i];
        if (t.mips.empty() || t.mips[0].width == 0 || t.mips[0].height == 0) bad(index_path("textures", i), "mips[0] must give the size, even with a handle");
        if (t.handle) continue;
        for (std::size_t k = 0; k < t.mips.size(); ++k) {
            const RtMip& mip = t.mips[k];
            if (mip.width != std::max(1u, t.mips[0].width >> k) || mip.height != std::max(1u, t.mips[0].height >> k)) bad(index_path("textures", i), std::format("mip {} has the wrong size", k));
            else if (mip.texels.size() != std::size_t{mip.width} * mip.height * rhi::bytes_per_pixel(t.format)) bad(index_path("textures", i), std::format("mip {} has {} bytes", k, mip.texels.size()));
        }
    }
    for (std::size_t i = 0; i < in.materials.size(); ++i) {
        const RtMaterial& m = in.materials[i];
        for (const std::uint64_t t : {m.base_color_texture, m.surface_texture, m.emissive_texture})
            if (t != 0 && !texture_ids.contains(t)) bad(index_path("materials", i), std::format("texture {} is not in the scene", t), ErrorCode::not_found);
        if (!finite(m.base_color) || !finite(m.emissive) || std::min({m.emissive.x, m.emissive.y, m.emissive.z}) < 0 || !std::isfinite(m.roughness + m.metallic + m.opacity + m.specular + m.clear_depth))
            bad(index_path("materials", i), "values must be finite, and light not negative");
    }
    for (std::size_t i = 0; i < in.instances.size(); ++i) {
        const RtInstance& n = in.instances[i];
        const auto mesh = mesh_ids.find(n.mesh);
        if (mesh == mesh_ids.end()) {
            bad(index_path("instances", i), std::format("mesh {} is not in the scene", n.mesh), ErrorCode::not_found);
            continue;
        }
        if (n.materials.size() != 1 && n.materials.size() != geometry_count(in.meshes[mesh->second]))
            bad(index_path("instances", i), std::format("{} materials for {} geometries", n.materials.size(), geometry_count(in.meshes[mesh->second])));
        std::size_t wet = 0, dry = 0;
        for (const std::uint64_t m : n.materials)
            if (const auto known = material_ids.find(m); known != material_ids.end()) {
                const RtMaterial& of = in.materials[known->second];
                if (of.clear_depth > 0) ++wet;
                else if (of.opacity > 0) ++dry;
            }
        if (wet > 0 && dry > 0) bad(index_path("instances", i), "water needs an instance of its own: only rays that ask for water meet it");
        for (const std::uint64_t m : n.materials)
            if (!material_ids.contains(m)) bad(index_path("instances", i), std::format("material {} is not in the scene", m), ErrorCode::not_found);
        if (!std::ranges::all_of(n.transform.m, [](float v) { return std::isfinite(v); })) bad(index_path("instances", i), "the transform is not finite");
    }
    if (in.instances.size() >= kMaxSlots / 2) bad("instances", "too many instances", ErrorCode::limit_exceeded);
    for (std::size_t i = 0; i < in.lights.size(); ++i) {
        const RtLight& l = in.lights[i];
        if (!finite(l.position) || !finite(l.color) || !(std::fabs(length(l.direction) - 1) < 1e-2f) || !std::isfinite(l.intensity) || l.intensity < 0)
            bad(index_path("lights", i), "values must be finite, light not negative, and the direction of unit length");
        if (l.pattern != 0 && !texture_ids.contains(l.pattern)) bad(index_path("lights", i), std::format("texture {} is not in the scene", l.pattern), ErrorCode::not_found);
    }
    if (in.sky.kind == RtSky::Kind::panorama) {
        if (in.sky.width == 0 || in.sky.height == 0) bad("sky", "a panorama needs its width and height, even with a handle");
        else if (in.sky.handle && !in.sky.texels.empty()) bad("sky", "a panorama has texels or a handle, not both");
        else if (!in.sky.handle && in.sky.texels.size() != std::size_t{in.sky.width} * in.sky.height) bad("sky", "the panorama's texels do not match its size");
    }
    if (!errors.empty()) return fail(std::move(errors));
    return {};
}

Result<void> RtScene::State::sync_textures(rhi::CommandList& c, const RtSceneInput& in) {
    for (auto& [id, t] : textures) t.changed = false;
    if (textures.size() > in.textures.size() || !in.textures.empty()) {
        std::unordered_map<std::uint64_t, bool> wanted;
        for (const RtTexture& t : in.textures) wanted.emplace(t.id, true);
        std::erase_if(textures, [&](const auto& entry) { return !wanted.contains(entry.first); });
    }
    for (const RtTexture& t : in.textures) {
        const auto [at, added] = textures.try_emplace(t.id);
        TextureEntry& e = at->second;
        if (!added && e.version == t.version && e.handle == t.handle && e.address == t.address) continue;
        e.changed = true;
        e.version = t.version;
        e.handle = t.handle;
        e.address = t.address;
        e.half_log2_texels = 0.5f * std::log2(static_cast<float>(t.mips[0].width) * static_cast<float>(t.mips[0].height));
        rhi::TextureHandle shown = t.handle;
        if (!t.handle) {
            auto texture = device->create_texture({.format = t.format, .width = t.mips[0].width, .height = t.mips[0].height, .mips = static_cast<std::uint32_t>(t.mips.size()), .label = "rt material"});
            if (!texture) return std::unexpected(texture.error());
            c.barrier(*texture, Use::none, Use::copy_write);
            for (std::size_t k = 0; k < t.mips.size(); ++k) c.upload_texture(*texture, static_cast<std::uint32_t>(k), 0, t.mips[k].texels);
            c.barrier(*texture, Use::copy_write, Use::compute_read);
            e.own = std::move(*texture);
            shown = e.own;
        } else {
            e.own.reset();
        }
        auto descriptor = device->texture_descriptor(shown);
        if (!descriptor) return std::unexpected(descriptor.error());
        e.descriptor = *descriptor;
    }
    return {};
}

Result<void> RtScene::State::sync_materials(rhi::CommandList& c, const RtSceneInput& in) {
    std::unordered_map<std::uint64_t, bool> wanted;
    wanted.reserve(in.materials.size());
    for (const RtMaterial& m : in.materials) wanted.emplace(m.id, true);
    // An edited material may come under another id. It then takes the place of the one before it, since the GI remembers surfaces by
    // that place: if two were edited at once and changed places, each would have the light of the other for a while.
    std::unordered_map<std::uint64_t, std::uint32_t> places;
    if (std::ranges::any_of(in.materials, [&](const RtMaterial& m) { return !materials.contains(m.id); }))
        for (const RtInstance& n : in.instances) {
            const auto known = instances.find(n.id);
            if (known == instances.end() || known->second.materials.size() != n.materials.size()) continue;
            for (std::size_t i = 0; i < n.materials.size(); ++i) {
                const std::uint64_t was = known->second.materials[i], is = n.materials[i];
                if (was == is || wanted.contains(was) || materials.contains(is)) continue;
                if (const auto old = materials.find(was); old != materials.end()) places.try_emplace(is, old->second.slot);
            }
        }
    std::erase_if(materials, [&](const auto& entry) {
        if (wanted.contains(entry.first)) return false;
        free_materials.push_back(entry.second.slot);
        return true;
    });
    std::erase_if(places, [&](const auto& p) { return std::erase(free_materials, p.second) == 0; });  // two may want the same one
    const auto texture_changed = [&](std::uint64_t id) { return id != 0 && textures.at(id).changed; };
    std::vector<std::uint32_t> dirty;
    for (const RtMaterial& m : in.materials) {
        const auto [at, added] = materials.try_emplace(m.id);
        MaterialEntry& e = at->second;
        e.repainted = texture_changed(m.emissive_texture);
        e.changed = added || !(e.value == m) || texture_changed(m.base_color_texture) || texture_changed(m.surface_texture) || texture_changed(m.emissive_texture);
        if (!e.changed) continue;
        if (added) {
            if (const auto place = places.find(m.id); place != places.end()) e.slot = place->second;
            else if (free_materials.empty()) e.slot = material_slots++;
            else {
                e.slot = free_materials.back();
                free_materials.pop_back();
            }
        }
        e.value = m;
        // A texture's alpha is not looked at, so a textured cutout must say so through its cutoff.
        e.opaque = m.opacity >= 1 && !(m.alpha_cutoff >= 0 && (m.base_color_texture != 0 || m.reads_alpha));
    }
    auto grown = reserve(material_table, std::uint64_t{material_slots} * sizeof(gpu::Material));
    if (!grown) return std::unexpected(grown.error());
    const auto record = [&](const MaterialEntry& e) {
        const RtMaterial& m = e.value;
        gpu::Material g;
        g.base_color = four(m.base_color, m.opacity);
        g.emissive = four(m.emissive, luminance(sent_out(m)));
        g.roughness = m.roughness;
        g.metallic = m.metallic;
        g.specular = m.specular;
        g.alpha_cutoff = m.alpha_cutoff;
        g.clear_depth = m.clear_depth;
        g.uv_u = {m.uv_transform[0], m.uv_transform[1], m.uv_transform[2], 0};
        g.uv_v = {m.uv_transform[3], m.uv_transform[4], m.uv_transform[5], 0};
        g.flags = (e.opaque ? kOpaque : 0) | (m.emissive_lights ? 0 : kOnlySeen) | (m.emission_tint ? kTintEmission : 0);
        const auto attach = [&](std::uint64_t id, rhi::Descriptor& descriptor, float& texels, std::uint32_t flag) {
            if (id == 0) return;
            const TextureEntry& t = textures.at(id);
            descriptor = t.descriptor;
            texels = t.half_log2_texels;
            // One sampler per material: that of the first texture.
            if ((g.flags & 7) == 0) g.sampler = sampler_descriptors[static_cast<std::size_t>(t.address.u) * 3 + static_cast<std::size_t>(t.address.v)];
            g.flags |= flag;
        };
        attach(m.base_color_texture, g.base_color_texture, g.uv_u[3], kHasBaseColor);
        attach(m.surface_texture, g.surface_texture, g.uv_v[3], kHasSurface);
        attach(m.emissive_texture, g.emissive_texture, g.emissive_texels, kHasEmissive);
        return g;
    };
    if (*grown || resynchronise) {
        std::vector<gpu::Material> all(material_slots);
        for (const auto& [id, e] : materials) all[e.slot] = record(e);
        if (!all.empty()) c.update_buffer(material_table.buffer, 0, std::as_bytes(std::span(all)));
    } else {
        for (const auto& [id, e] : materials) {
            if (!e.changed) continue;
            const gpu::Material g = record(e);
            c.update_buffer(material_table.buffer, std::uint64_t{e.slot} * sizeof(g), std::as_bytes(std::span(&g, 1)));
        }
    }
    return {};
}

void RtScene::State::collect_corners(MeshEntry& entry, const std::vector<bool>& wanted) {
    Resident& r = *entry.resident;
    const RtMesh& m = *entry.input;
    r.corners.resize(r.geometries.size());
    // Input newer than the BLAS would put the light where no surface is; keep what matches then.
    if (r.posed || r.version != m.version || r.pose != m.pose) return;
    for (std::size_t g = 0; g < r.geometries.size(); ++g) {
        if (!wanted[g]) {
            r.corners[g] = {};
            continue;
        }
        if (!r.corners[g].empty()) continue;
        r.corners[g].resize(r.geometries[g].index_count);
        for (std::uint32_t i = 0; i < r.geometries[g].index_count; ++i) r.corners[g][i] = m.positions[m.indices[geometry(m, g).first_index + i]];
    }
}

Result<bool> RtScene::State::send_ahead(rhi::CommandList& c, MeshEntry& entry, std::size_t most) {
    const RtMesh& m = *entry.input;
    if (!entry.ahead) {
        auto made = std::make_unique<MeshEntry::Ahead>();
        fill_vertices(m, made->words);
        made->words.insert(made->words.end(), m.indices.begin(), m.indices.end());
        auto data = device->create_buffer({.size = made->words.size() * 4, .category = rhi::MemoryCategory::geometry, .element_size = 4, .label = "rt mesh"});
        if (!data) return std::unexpected(data.error());
        made->data = std::move(*data);
        entry.ahead = std::move(made);
    }
    MeshEntry::Ahead& a = *entry.ahead;
    const std::size_t count = std::min(most, a.words.size() - a.sent);
    if (count != 0) c.update_buffer(a.data, a.sent * 4, std::as_bytes(std::span(a.words).subspan(a.sent, count)));
    a.sent += count;
    return a.sent == a.words.size();
}

Result<void> RtScene::State::build(rhi::CommandList& c, MeshEntry& entry) {
    const RtMesh& m = *entry.input;
    const auto n = static_cast<std::uint32_t>(m.positions.size());
    Resident r;
    r.posed = static_cast<bool>(m.posed.buffer);
    r.version = m.version;
    r.pose = m.pose;
    r.serial = ++serials;
    r.shape = m.posed.shape;
    r.opaque = entry.opaque;
    rhi::BufferHandle from = m.posed.buffer;
    if (r.posed) {
        r.bounds = {m.posed.min, m.posed.max};
        r.geometries.assign(m.posed.geometries.begin(), m.posed.geometries.end());
        for (RtPosedGeometry& g : r.geometries) g.rest = {};  // the caller's, and read during this update only
    } else {
        r.bounds = around(m.positions);
        if (auto sent = send_ahead(c, entry, std::numeric_limits<std::size_t>::max()); !sent) return std::unexpected(sent.error());
        r.data = std::move(entry.ahead->data);
        from = r.data;
        entry.ahead.reset();
        for (std::size_t g = 0; g < geometry_count(m); ++g)
            r.geometries.push_back({.attributes = n * 3, .vertex_count = n, .indices = n * 6 + geometry(m, g).first_index, .index_count = geometry(m, g).index_count});
    }
    if (!m.colors.empty()) {
        r.colors = {0};
        if (!r.posed) r.color_at.assign(r.geometries.size(), pack_colors(m.colors, r.colors));
        else
            for (std::size_t first = 0; const RtPosedGeometry& part : r.geometries) {
                r.color_at.push_back(pack_colors(m.colors.subspan(first, part.vertex_count), r.colors));
                first += part.vertex_count;
            }
    }
    const bool bends = m.deforming || r.posed;
    rhi::BlasDesc d{.allow_refit = bends, .label = "rt mesh"};
    for (std::size_t g = 0; g < r.geometries.size(); ++g) {
        const RtPosedGeometry& x = r.geometries[g];
        r.triangles += x.index_count / 3;
        d.triangles.push_back({.vertices = from, .vertex_offset = std::uint64_t{x.positions} * 4, .vertex_count = x.vertex_count, .indices = from,
                               .index_offset = std::uint64_t{x.indices} * 4, .triangle_count = x.index_count / 3, .opaque = entry.opaque[g]});
    }
    auto blas = device->create_blas(d);
    if (!blas) return std::unexpected(blas.error());
    r.blas = std::move(*blas);
    auto address = device->buffer_descriptor(from, 0, 4);  // RtGeometry::data: words
    if (!address) return std::unexpected(address.error());
    r.address = *address;
    r.compacting = desc.compact && !bends;
    r.refittable = bends;
    to_build.push_back(r.blas);
    ++stats.built;
    stats.triangles_built += r.triangles;
    entry.resident = std::move(r);
    return {};
}

Result<void> RtScene::State::sync_meshes(rhi::CommandList& c, const RtSceneInput& in) {
    for (auto& [id, m] : meshes) m.input = nullptr;
    for (const RtMesh& m : in.meshes) {
        MeshEntry& e = meshes[m.id];
        e.input = &m;
        e.checked = true;
        e.checked_version = m.version;
        e.checked_vertices = m.positions.size();
        e.checked_indices = m.indices.size();
        e.opaque.assign(geometry_count(m), true);
    }
    std::erase_if(meshes, [](const auto& entry) { return entry.second.input == nullptr; });
    std::unordered_map<std::uint64_t, bool> used;
    for (const RtInstance& n : in.instances) {
        MeshEntry& e = meshes.at(n.mesh);
        used[n.mesh] = true;
        for (std::size_t g = 0; g < e.opaque.size(); ++g)
            if (!materials.at(n.materials.size() == 1 ? n.materials[0] : n.materials[g]).opaque) e.opaque[g] = false;
    }

    for (auto& [id, m] : meshes) {
        if (!m.resident || !m.resident->compacting || m.stale()) continue;
        if (!device->compacted_size(m.resident->blas)) continue;  // the GPU has not written it yet
        m.resident->compacting = false;
        auto compact = device->create_compacted_blas(m.resident->blas);
        if (!compact) return std::unexpected(compact.error());
        to_compact.emplace_back(std::move(m.resident->blas), *compact);
        m.resident->blas = std::move(*compact);
        ++stats.compacted;
    }

    // Input order, so that the caller decides what comes first. Poses wait at most as long as all others.
    std::uint64_t quarters = std::uint64_t{desc.build_triangles_per_frame} * 4;
    bool first = true;
    const auto afford = [&](std::uint64_t cost) {
        if (!first && cost > quarters) return false;
        first = false;
        quarters -= std::min(cost, quarters);
        return true;
    };
    std::vector<std::uint32_t> words;
    ahead_words = kAheadWordsPerUpdate;
    std::vector<MeshEntry*> poses;
    for (const RtMesh& m : in.meshes)
        if (MeshEntry& e = meshes.at(m.id); used.contains(m.id) && !e.stale() && e.resident->pose != m.pose) poses.push_back(&e);
    std::ranges::stable_sort(poses, {}, &MeshEntry::last_refit);
    for (MeshEntry* e : poses) {
        if (e->resident->posed) {
            Resident& r = *e->resident;
            const RtPosed& now = e->input->posed;
            r.pose = e->input->pose;
            r.bounds = {now.min, now.max};
            const bool again = std::exchange(r.shape, now.shape) != now.shape;
            (void)afford(r.triangles * (again ? 4 : 1));  // it takes its share, and never waits
            (again ? to_build : to_refit).push_back(r.blas);
            stats.rebuilt += again ? 1 : 0;
            ++stats.refitted;
            stats.triangles_refitted += r.triangles;
            continue;
        }
        if (!afford(e->resident->triangles)) {
            ++stats.waiting_poses;
            continue;
        }
        fill_vertices(*e->input, words);
        c.update_buffer(e->resident->data, 0, std::as_bytes(std::span(words)));
        e->resident->pose = e->input->pose;
        e->resident->bounds = around(e->input->positions);
        e->resident->corners.clear();
        e->last_refit = frame;
        to_refit.push_back(e->resident->blas);
        ++stats.refitted;
        stats.triangles_refitted += e->resident->triangles;
    }
    for (const RtMesh& m : in.meshes) {
        MeshEntry& e = meshes.at(m.id);
        if ((!used.contains(m.id) && !m.wanted) || !e.stale()) continue;  // one that nobody shows or wants can wait at no cost
        if (!used.contains(m.id) && !m.posed.buffer) {
            const std::size_t before = e.ahead ? e.ahead->sent : 0;
            auto sent = send_ahead(c, e, ahead_words);
            if (!sent) return std::unexpected(sent.error());
            ahead_words -= std::min(ahead_words, e.ahead->sent - before);
            if (!*sent) {
                ++stats.waiting_meshes;
                continue;
            }
        }
        if (!afford(triangle_count(m) * 4) && !m.posed.buffer) {
            ++stats.waiting_meshes;
            continue;
        }
        if (auto built = build(c, e); !built) return built;
    }
    needs_alpha = false;
    for (const auto& [id, m] : meshes) {
        if (!m.resident) continue;
        ++stats.meshes;
        stats.unique_triangles += m.resident->triangles;
        needs_alpha |= !std::ranges::all_of(m.resident->opaque, [](bool b) { return b; });
    }
    return {};
}

Result<void> RtScene::State::sync_instances(rhi::CommandList& c, const RtSceneInput& in) {
    bool structure = resynchronise, emissive_dirty = resynchronise;
    has_water = false;
    std::vector<std::uint32_t> dirty;  // indices into in.instances
    std::vector<std::pair<std::uint32_t, std::size_t>> carried;  // of those whose glow only moved, and where `changes` tells it
    // The corners of a geometry's triangles as they are in its mesh, or for a figure as they are without a pose. None: no ray is sent there.
    const auto corners_of = [](const MeshEntry& mesh, std::size_t g) -> std::span<const Vec3> {
        if (mesh.resident->posed) return mesh.input->posed.geometries[g].rest;
        return g < mesh.resident->corners.size() ? std::span<const Vec3>(mesh.resident->corners[g]) : std::span<const Vec3>{};
    };
    const auto to_world = [](const MeshEntry& mesh, const RtInstance& n, std::size_t g) { return mesh.resident->posed ? n.transform * mesh.input->posed.geometries[g].bone : n.transform; };
    const auto material_of = [&](const RtInstance& n, std::size_t g) -> const MaterialEntry& { return materials.at(n.materials.size() == 1 ? n.materials[0] : n.materials[g]); };
    std::vector<InstanceEntry*> entries(in.instances.size());

    for (std::size_t i = 0; i < in.instances.size(); ++i) {
        const RtInstance& n = in.instances[i];
        const auto [at, added] = instances.try_emplace(n.id);
        InstanceEntry& e = at->second;
        entries[i] = &e;
        e.seen = frame;
        if (added) {
            if (!free_slots.empty() && free_slots.front().first + kSlotRest <= frame) {
                e.slot = free_slots.front().second;
                free_slots.pop_front();
            } else {
                e.slot = slot_count++;
            }
            e.generation = ++generations;
        }
        const MeshEntry& mesh = meshes.at(n.mesh);
        const bool same_materials = std::ranges::equal(e.materials, n.materials);
        const bool visible = mesh.resident && mesh.resident->geometries.size() == mesh.opaque.size();
        if (!visible) {
            // Waiting for a first BLAS, or for one that fits its new materials. Gone from the TLAS until then.
            if (e.visible) {
                change(RtChangeKind::removed, e.slot, n.id, e.bounds, edit_of(e.shown, {}));
                structure = true;
                emissive_dirty |= e.emits;
            }
            e.visible = false;
            e.materials.assign(n.materials.begin(), n.materials.end());
            e.mesh = n.mesh;
            continue;
        }
        const Resident& r = *mesh.resident;
        bool material_changed = !same_materials, emits = false, water = false;
        for (const std::uint64_t m : n.materials) {
            const MaterialEntry& value = materials.at(m);
            material_changed |= value.changed;
            emits |= value.emits() && !r.posed;
            water |= value.value.clear_depth > 0;
        }
        if (r.posed)
            for (std::size_t g = 0; g < r.geometries.size(); ++g) emits |= !corners_of(mesh, g).empty() && material_of(n, g).emits();
        const bool new_mesh = e.serial != r.serial, moved = !(e.transform == n.transform), deformed = e.pose != r.pose;
        const Box box = !e.visible || new_mesh || moved || deformed ? transformed(n.transform, r.bounds) : e.bounds;
        const bool was_moving = !(e.previous == e.transform);
        Edit edit;
        if (!e.visible || material_changed) {
            std::vector<Shown> now;
            now.reserve(n.materials.size());
            for (const std::uint64_t m : n.materials) now.push_back(shown_by(materials.at(m)));
            edit = edit_of(e.visible ? e.shown : std::vector<Shown>{}, now);
            e.shown = std::move(now);
        }
        if (!e.visible) change(RtChangeKind::added, e.slot, n.id, box, edit);
        else if (moved || new_mesh || deformed) change(moved ? RtChangeKind::moved : RtChangeKind::deformed, e.slot, n.id, merge(e.bounds, box), edit);
        else if (material_changed) change(RtChangeKind::material, e.slot, n.id, box, edit);

        if (!e.visible || new_mesh || !same_materials) structure = true;
        if (e.visible && !new_mesh && !material_changed && e.emits && emits && (moved || deformed) && (r.posed || !deformed)) carried.emplace_back(static_cast<std::uint32_t>(i), changes.size() - 1);
        else if ((e.emits || emits) && (!e.visible || new_mesh || moved || deformed || material_changed)) emissive_dirty = true;
        if (moved || was_moving) dirty.push_back(static_cast<std::uint32_t>(i));
        e.previous = e.visible && !in.reset_history ? e.transform : n.transform;
        e.transform = n.transform;
        e.visible = true;
        e.serial = r.serial;
        e.pose = r.pose;
        e.bounds = box;
        e.emits = emits;
        e.cast_shadows = n.cast_shadows;
        e.mesh = n.mesh;
        if (!same_materials) e.materials.assign(n.materials.begin(), n.materials.end());
        ++stats.instances;
        stats.instanced_triangles += r.triangles;
        tlas_instances.push_back({.transform = {}, .blas = r.blas, .id = e.slot, .mask = water ? kRtMaskWater : static_cast<std::uint8_t>(kRtMaskVisible | (n.cast_shadows ? kRtMaskShadow : 0) | (n.camera_visible ? kRtMaskCamera : 0))});
        has_water |= water;
        const auto t = rows(n.transform);
        for (std::size_t k = 0; k < 12; ++k) tlas_instances.back().transform[k] = t[k / 4][k % 4];
    }
    if (instances.size() != in.instances.size())
        std::erase_if(instances, [&](const auto& entry) {
            const InstanceEntry& e = entry.second;
            if (e.seen == frame) return false;
            if (e.visible) {
                change(RtChangeKind::removed, e.slot, entry.first, e.bounds, edit_of(e.shown, {}));
                structure = true;
                emissive_dirty |= e.emits;
            }
            free_slots.emplace_back(frame, e.slot);
            return true;
        });
    if (in.reset_history) structure = true;  // every previous transform

    // What glows and only moved is put where it is now. The table that picks among the triangles goes by their size and light, so it
    // stays as it is, unless one has grown or shrunk.
    for (const auto& [i, told] : carried) {
        const InstanceEntry& e = *entries[i];
        const MeshEntry& mesh = meshes.at(in.instances[i].mesh);
        std::size_t at = e.first_emissive;
        const std::size_t end = at + e.emissive_count;
        for (std::size_t g = 0; g < mesh.resident->geometries.size(); ++g) {
            const std::span<const Vec3> corners = corners_of(mesh, g);
            if (corners.empty() || !material_of(in.instances[i], g).emits()) continue;
            if (at + corners.size() / 3 > end) break;  // not what the list was made of
            const Mat4 world = to_world(mesh, in.instances[i], g);
            for (std::size_t t = 0; t < corners.size() / 3; ++t, ++at) {
                gpu::Emissive& x = emissive[at];
                const Placed p = place(world, corners, t);
                changes[told].glow_moved = std::max(changes[told].glow_moved, length(p.origin - Vec3{x.origin[0], x.origin[1], x.origin[2]}));
                emissive_dirty |= !(std::abs(p.area - x.origin[3]) <= kSameArea * x.origin[3] + kSameEdges * length(p.edge1) * length(p.edge2));
                x.origin = four(p.origin, x.origin[3]), x.edge1 = four(p.edge1, x.edge1[3]), x.edge2 = four(p.edge2, x.edge2[3]);
            }
        }
        emissive_dirty |= at != end;
    }

    if (emissive_dirty || structure) {
        // Which geometries emit, per mesh; then the triangles in world space.
        std::unordered_map<std::uint64_t, std::vector<bool>> wanted;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (!entries[i]->visible || !entries[i]->emits) continue;
            auto& w = wanted[in.instances[i].mesh];
            w.resize(meshes.at(in.instances[i].mesh).opaque.size());
            for (std::size_t g = 0; g < w.size(); ++g)
                if (material_of(in.instances[i], g).emits()) w[g] = true;
        }
        for (const auto& [id, w] : wanted) collect_corners(meshes.at(id), w);

        emissive.clear();
        std::vector<double> weights;
        double all_power = 0;
        std::vector<gpu::Geometry> geometries;
        std::vector<gpu::Instance> table(slot_count);
        // For each geometry where its colours are, then the colours, each mesh's once.
        std::vector<std::pair<const Resident*, std::size_t>> of_geometry;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            InstanceEntry& e = *entries[i];
            if (!e.visible) continue;
            const RtInstance& n = in.instances[i];
            const MeshEntry& mesh = meshes.at(n.mesh);
            const Resident& r = *mesh.resident;
            e.first_geometry = static_cast<std::uint32_t>(geometries.size());
            e.first_emissive = static_cast<std::uint32_t>(emissive.size());
            table[e.slot] = {.world = rows(e.transform), .previous = rows(e.previous), .first_geometry = e.first_geometry, .flags = kInUse, .generation = e.generation};
            for (std::size_t g = 0; g < r.geometries.size(); ++g) {
                const MaterialEntry& m = material_of(n, g);
                gpu::Geometry record{.data = r.address, .indices = r.geometries[g].indices, .positions = r.geometries[g].positions, .attributes = r.geometries[g].attributes,
                                     .material = m.slot, .first_emissive = kNone, .previous = r.geometries[g].previous};
                if (const std::span<const Vec3> corners = corners_of(mesh, g); m.emits() && !corners.empty()) {
                    record.first_emissive = static_cast<std::uint32_t>(emissive.size());
                    const float mean = luminance(sent_out(m.value));
                    const Vec3 radiance = m.value.emissive * (m.value.emissive_texture != 0 ? m.value.emissive_texture_mean : 1);
                    const Mat4 world = to_world(mesh, n, g);
                    double area = 0;
                    for (std::uint32_t t = 0; t < r.geometries[g].index_count / 3; ++t) {
                        const Placed p = place(world, corners, t);
                        area += static_cast<double>(p.area);
                        emissive.push_back({.origin = four(p.origin, p.area), .edge1 = four(p.edge1), .edge2 = four(p.edge2), .radiance = four(radiance),
                                            .instance = e.slot, .geometry = static_cast<std::uint32_t>(g), .primitive = t});
                    }
                    // Picked by the root of its power: by the power itself, a panel behind a wall took nearly all rays from a small lamp nearby.
                    const double power = area * static_cast<double>(mean), per_area = area > 0 ? std::sqrt(power) / area : 0;
                    all_power += power;
                    for (std::size_t t = record.first_emissive; t < emissive.size(); ++t) {
                        emissive[t].edge2[3] = static_cast<float>(per_area);
                        weights.push_back(static_cast<double>(emissive[t].origin[3]) * per_area);
                    }
                }
                geometries.push_back(record);
                of_geometry.emplace_back(&r, g);
            }
            e.emissive_count = static_cast<std::uint32_t>(emissive.size()) - e.first_emissive;
        }
        std::vector<std::uint32_t> colors;
        colored = std::ranges::any_of(of_geometry, [](const auto& x) { return !x.first->colors.empty(); });
        if (colored) {
            colors.assign(of_geometry.size(), 0);
            std::unordered_map<const Resident*, std::uint32_t> placed;  // word of the mesh's word 0
            for (std::size_t i = 0; i < of_geometry.size(); ++i) {
                const Resident& r = *of_geometry[i].first;
                if (r.colors.empty()) continue;
                const auto [at, fresh] = placed.try_emplace(&r, static_cast<std::uint32_t>(colors.size()) - 1);
                if (fresh) colors.insert(colors.end(), r.colors.begin() + 1, r.colors.end());
                colors[i] = r.color_at[of_geometry[i].second] + at->second * 2;
            }
        }
        if (auto r = upload_all(c, color_table, colors); !r) return std::unexpected(r.error());
        const AliasTable picks = make_alias_table(weights);
        emissive_power = all_power;
        for (std::size_t i = 0; i < picks.keep.size(); ++i) {
            emissive[i].edge1[3] = picks.keep[i];
            emissive[i].edge2[3] /= static_cast<float>(picks.total);
            emissive[i].alias = picks.alias[i];
        }
        if (auto r = upload_all(c, instance_table, table); !r) return std::unexpected(r.error());
        if (auto r = upload_all(c, geometry_table, geometries); !r) return std::unexpected(r.error());
        if (auto r = upload_all(c, emissive_table, emissive); !r) return std::unexpected(r.error());
    } else {
        for (const std::uint32_t i : dirty) {
            const InstanceEntry& e = *entries[i];
            const gpu::Instance g{.world = rows(e.transform), .previous = rows(e.previous), .first_geometry = e.first_geometry, .flags = kInUse, .generation = e.generation};
            c.update_buffer(instance_table.buffer, std::uint64_t{e.slot} * sizeof(g), std::as_bytes(std::span(&g, 1)));
        }
        for (const auto& [i, told] : carried) {
            const InstanceEntry& e = *entries[i];
            c.update_buffer(emissive_table.buffer, std::uint64_t{e.first_emissive} * sizeof(gpu::Emissive), std::as_bytes(std::span(emissive).subspan(e.first_emissive, e.emissive_count)));
        }
    }
    stats.emissive_triangles = static_cast<std::uint32_t>(emissive.size());
    return {};
}

Result<void> RtScene::State::sync_lights(rhi::CommandList& c, const RtSceneInput& in) {
    std::vector<RtLight> next(in.lights.begin(), in.lights.end());
    std::ranges::stable_partition(next, [](const RtLight& l) { return l.type == RtLightType::directional; });
    const auto report = [&](const RtLight& l, std::uint32_t index, float strength, float turned) {
        if (l.type == RtLightType::directional) {
            distant_changed = true;
            sun_strength = std::max(sun_strength, strength);
            sun_turned = std::max(sun_turned, turned);
            return;
        }
        const Vec3 reach{l.range, l.range, l.range};
        change(RtChangeKind::light, index, l.id, {l.position - reach, l.position + reach});
        changes.back().strength = strength;
        changes.back().turned = turned;
    };
    const bool repainted = std::ranges::any_of(next, [&](const RtLight& l) { return l.pattern != 0 && textures.at(l.pattern).changed; });
    if (next == lights && !resynchronise && !repainted) return {};
    std::unordered_map<std::uint64_t, const RtLight*> before;
    for (const RtLight& l : lights) before.emplace(l.id, &l);
    std::vector<gpu::Light> table;
    for (std::uint32_t i = 0; i < next.size(); ++i) {
        const RtLight& l = next[i];
        const auto old = before.find(l.id);
        if (old == before.end()) report(l, i, 1, 0);
        else {
            RtLight drifted = l;  // cloud shadows that only drifted on are no change of the light: everything follows them as it goes
            if (l.type == RtLightType::directional && l.pattern != 0) drifted.right = old->second->right;
            if (const RtLight& was = *old->second; !(was == drifted)) {
                RtLight same = l;  // but for what the two numbers tell, and the place
                same.position = was.position, same.direction = was.direction, same.right = was.right, same.up = was.up, same.color = was.color, same.intensity = was.intensity;
                const float strength = same == was ? relative_change(std::span(&was, 1), std::span(&l, 1), [](const RtLight& x) { return x.color * x.intensity; }) : 1;
                // From the chord, which stays exact where the cosine is all but 1. An area light also turns around its own axis.
                const auto between = [](Vec3 a, Vec3 b) { return 2 * std::asin(std::min(length(b - a) / 2, 1.0f)); };
                float turned = l.type == RtLightType::point ? 0 : between(was.direction, l.direction);
                if (l.type == RtLightType::rect) turned = std::max({turned, between(was.right, l.right), between(was.up, l.up)});
                report(was, i, strength, turned);
                report(l, i, strength, turned);
            }
            before.erase(old);
        }
        gpu::Light g{.position = four(l.position, l.range), .direction = four(l.direction, l.radius), .color = four(l.color * l.intensity), .type = static_cast<std::uint32_t>(l.type),
                     .casts_shadows = l.cast_shadows ? 1u : 0u, .two_sided = l.two_sided ? 1u : 0u, .camera_visible = l.camera_visible ? 1u : 0u};
        g.right = four(l.right * l.half_width, l.cos_outer);
        g.up = four(l.up * l.half_height, 1 / std::max(l.cos_inner - l.cos_outer, 1e-5f));
        if (l.pattern != 0 && (l.type == RtLightType::point || l.type == RtLightType::spot)) {
            const TextureEntry& t = textures.at(l.pattern);
            g.two_sided = 1;
            g.right = four(l.right, l.cos_outer);
            g.up = four(l.up, 1 / std::max(l.cos_inner - l.cos_outer, 1e-5f));
            g.pattern = t.descriptor;
            g.pattern_sampler = sampler_descriptors[static_cast<std::size_t>(t.address.u) * 3 + static_cast<std::size_t>(t.address.v)];
        }
        if (l.pattern != 0 && l.type == RtLightType::directional) {  // cloud shadows: right is where, up the strength and the cover
            const TextureEntry& t = textures.at(l.pattern);
            g.two_sided = 1;
            g.right = four(l.right, l.up.x);
            g.up = four({l.up.y, 0, 0}, 0);
            g.pattern = t.descriptor;
            g.pattern_sampler = sampler_descriptors[static_cast<std::size_t>(t.address.u) * 3 + static_cast<std::size_t>(t.address.v)];
        }
        table.push_back(g);
    }
    for (const auto& [id, l] : before) report(*l, kNone, 1, 0);
    lights = std::move(next);
    if (auto r = upload_all(c, light_table, table); !r) return std::unexpected(r.error());
    return {};
}

Result<void> RtScene::State::sync_sky(rhi::CommandList& c, const RtSky& next) {
    const bool image = next.kind != sky.kind || next.version != sky.version || next.width != sky.width || next.height != sky.height || next.handle != sky.handle || resynchronise;
    const bool changed = image || !(next.radiance == sky.radiance) || next.diffuse != sky.diffuse;
    if (changed) distant_changed = true;
    constexpr std::uint32_t kAcross = 32, kDown = 16;
    std::vector<Vec3> parts = sky_parts;
    if (image && next.kind == RtSky::Kind::panorama && next.handle) {
        auto descriptor = device->texture_descriptor(next.handle);
        if (!descriptor) return std::unexpected(descriptor.error());
        sky_descriptor = *descriptor;
        sky_mean = 0;
        parts.clear();  // only the GPU knows them
    } else if (image && next.kind != RtSky::Kind::panorama) {
        // Not that of a handle, which may be gone now.
        auto descriptor = device->texture_descriptor(sky_texture);
        if (!descriptor) return std::unexpected(descriptor.error());
        sky_descriptor = *descriptor;
    } else if (image) {
        const std::uint32_t w = next.width, h = next.height;
        auto texture = device->create_texture({.format = rhi::Format::rgba32_float, .width = w, .height = h, .label = "rt sky"});
        if (!texture) return std::unexpected(texture.error());
        c.barrier(*texture, Use::none, Use::copy_write);
        c.upload_texture(*texture, 0, 0, std::as_bytes(next.texels));
        c.barrier(*texture, Use::copy_write, Use::compute_read);
        auto descriptor = device->texture_descriptor(*texture);
        if (!descriptor) return std::unexpected(descriptor.error());

        // Weights average each texel with its neighbours, so that no direction that filtering gives light has none.
        std::vector<double> solid(h), weights(std::size_t{w} * h);
        for (std::uint32_t y = 0; y < h; ++y) solid[y] = (std::cos(std::numbers::pi * y / h) - std::cos(std::numbers::pi * (y + 1) / h)) * 2 * std::numbers::pi / w;
        const auto at = [&](std::uint32_t x, std::uint32_t y) {
            const auto& t = next.texels[std::size_t{y} * w + x];
            return std::max(0.0, static_cast<double>(luminance({t[0], t[1], t[2]})));
        };
        double sum = 0;
        parts.assign(std::size_t{kAcross} * kDown, {});
        for (std::uint32_t y = 0; y < h; ++y)
            for (std::uint32_t x = 0; x < w; ++x) {
                const auto& t = next.texels[std::size_t{y} * w + x];
                Vec3& part = parts[std::size_t{y * kDown / h} * kAcross + x * kAcross / w];
                part = part + Vec3{t[0], t[1], t[2]} * static_cast<float>(solid[y]);
                double around_texel = 0;
                for (const std::uint32_t v : {y == 0 ? 0 : y - 1, y, std::min(y + 1, h - 1)})
                    for (const std::uint32_t u : {x == 0 ? w - 1 : x - 1, x, x + 1 == w ? 0 : x + 1}) around_texel += at(u, v) / 9;
                weights[std::size_t{y} * w + x] = around_texel * solid[y];
                sum += at(x, y) * solid[y];
            }
        const AliasTable picks = make_alias_table(weights);
        std::vector<gpu::SkyTexel> table(picks.keep.size());
        for (std::size_t i = 0; i < table.size(); ++i)
            table[i] = {.keep = picks.keep[i], .alias = picks.alias[i], .density = static_cast<float>(weights[i] / picks.total * static_cast<double>(weights.size()))};
        if (auto r = upload_all(c, sky_table, table); !r) return std::unexpected(r.error());
        sky_texture = std::move(*texture);
        sky_descriptor = *descriptor;
        sky_mean = static_cast<float>(sum);
    }
    if (changed) {
        const auto light = [&](const RtSky& s, const std::vector<Vec3>& p) {
            std::vector<Vec3> out(std::size_t{kAcross} * kDown);
            for (std::size_t i = 0; i < out.size(); ++i) {
                if (s.kind == RtSky::Kind::panorama && i < p.size()) out[i] = Vec3{p[i].x * s.radiance.x, p[i].y * s.radiance.y, p[i].z * s.radiance.z} * s.diffuse;
                else if (s.kind == RtSky::Kind::uniform) {
                    const auto y = static_cast<double>(i / kAcross);
                    out[i] = s.radiance * s.diffuse * static_cast<float>((std::cos(std::numbers::pi * y / kDown) - std::cos(std::numbers::pi * (y + 1) / kDown)) * 2 * std::numbers::pi / kAcross);
                }
            }
            return out;
        };
        const auto itself = [](const Vec3& v) { return v; };
        const auto unknown = [](const RtSky& s, const std::vector<Vec3>& p) { return s.kind == RtSky::Kind::panorama && p.empty(); };
        if (unknown(sky, sky_parts) || unknown(next, parts)) {
            const Vec3 was = sky.radiance * sky.diffuse, is = next.radiance * next.diffuse;
            sky_strength = image ? 1 : relative_change(std::span<const Vec3>(&was, 1), std::span<const Vec3>(&is, 1), itself);
        } else {
            const std::vector<Vec3> was = light(sky, sky_parts), is = light(next, parts);
            sky_strength = relative_change(std::span(was), std::span(is), itself);
        }
    }
    sky_parts = std::move(parts);
    sky = next;
    sky.texels = {};  // the caller's memory
    return {};
}

// ---- interface

RtScene::RtScene(std::unique_ptr<State> state) : state_(std::move(state)) {}
RtScene::RtScene(RtScene&&) noexcept = default;
RtScene& RtScene::operator=(RtScene&&) noexcept = default;
RtScene::~RtScene() = default;

Result<RtScene> RtScene::create(rhi::Device& device, const RtSceneDesc& desc) {
    if (!device.has(rhi::Capability::ray_query)) return fail(ErrorCode::capability_missing, "ray tracing is not supported by this device");
    auto state = std::make_unique<State>(device, desc);
    if (auto ok = state->create(); !ok) return std::unexpected(ok.error());
    return RtScene(std::move(state));
}

bool RtScene::built(std::uint64_t mesh) const {
    const auto it = state_->meshes.find(mesh);
    return it != state_->meshes.end() && it->second.resident.has_value();
}

Result<RtFrame> RtScene::update(rhi::CommandList& c, const RtSceneInput& in) {
    State& s = *state_;
    if (auto ok = s.check(in); !ok) return std::unexpected(ok.error());
    const auto scope = c.pass("rt scene");
    ++s.frame;
    s.stats = {};
    s.changes.clear();
    s.to_build.clear();
    s.to_refit.clear();
    s.to_compact.clear();
    s.tlas_instances.clear();
    s.distant_changed = false;
    s.sky_strength = s.sun_strength = s.sun_turned = 0;

    c.barrier(Use::compute_read | Use::fragment_read | Use::accel_read | Use::accel_input, Use::copy_write | Use::accel_write);  // glass traces in fragments
    const rhi::BufferHandle tables_before[]{s.instance_table.buffer, s.geometry_table.buffer, s.material_table.buffer, s.color_table.buffer};
    const bool colored_before = s.colored;
    // A failure in the middle (out of memory) makes the next update start from scratch.
    const auto sync = [&]() -> Result<void> {
        if (auto r = s.sync_textures(c, in); !r) return r;
        if (auto r = s.sync_materials(c, in); !r) return r;
        if (auto r = s.sync_meshes(c, in); !r) return r;
        if (auto r = s.sync_instances(c, in); !r) return r;
        if (auto r = s.sync_lights(c, in); !r) return r;
        return s.sync_sky(c, in.sky);
    };
    const bool everything = s.resynchronise || in.reset_history;
    if (auto r = sync(); !r) {
        s.resynchronise = true;
        return std::unexpected(r.error());
    }
    s.stats.lights = static_cast<std::uint32_t>(s.lights.size());
    s.stats.materials = static_cast<std::uint32_t>(s.materials.size());
    s.stats.textures = static_cast<std::uint32_t>(s.textures.size());

    s.all_changed = everything || s.changes.size() > kMaxChanges;
    if (s.all_changed) s.changes.clear();
    s.distant_changed |= everything;
    if (everything) s.sky_strength = s.sun_strength = 1;
    std::vector<gpu::Change> changes;
    for (const RtChange& x : s.changes) changes.push_back({.low = four(x.min), .high = four(x.max), .kind = static_cast<std::uint32_t>(x.kind), .slot = x.slot});
    if (auto r = s.upload_all(c, s.change_table, changes); !r) {
        s.resynchronise = true;
        return std::unexpected(r.error());
    }
    const rhi::BufferHandle tables_after[]{s.instance_table.buffer, s.geometry_table.buffer, s.material_table.buffer, s.color_table.buffer};
    if (s.resynchronise || colored_before != s.colored || !std::ranges::equal(tables_before, tables_after)) {
        gpu::AlphaTables tables;
        for (auto [handle, out] : {std::pair{tables_after[0], &tables.instances}, {tables_after[1], &tables.geometries}, {tables_after[2], &tables.materials}}) {
            auto d = s.device->buffer_descriptor(handle);
            if (!d) return std::unexpected(d.error());
            *out = *d;
        }
        if (s.colored) {
            auto d = s.device->buffer_descriptor(tables_after[3]);
            if (!d) return std::unexpected(d.error());
            tables.colors = *d;
        }
        c.update_buffer(s.alpha_tables, 0, std::as_bytes(std::span(&tables, 1)));
    }

    c.barrier(Use::copy_write, Use::accel_input | Use::compute_read);
    if (!s.empty_built) c.build_blas(s.empty_blas);
    s.empty_built = true;
    for (const rhi::AccelHandle b : s.to_build) c.build_blas(b);
    for (const rhi::AccelHandle b : s.to_refit) c.refit_blas(b);
    for (const auto& [from, to] : s.to_compact) c.compact_blas(from, to);
    c.barrier(Use::accel_write, Use::accel_read | Use::accel_write);
    for (const auto& [id, m] : s.meshes)
        if (m.resident && m.resident->compacting && std::ranges::find(s.to_build, m.resident->blas.get()) != s.to_build.end()) c.query_compacted_size(m.resident->blas);
    s.to_compact.clear();

    if (s.tlas_instances.empty()) s.tlas_instances.push_back({.blas = s.empty_blas, .mask = 0});
    const auto count = static_cast<std::uint32_t>(s.tlas_instances.size());
    if (count > s.tlas_capacity) {
        const std::uint32_t capacity = std::max(count + count / 2, 64u);
        auto tlas = s.device->create_tlas({.max_instances = capacity, .label = "rt scene"});
        if (!tlas) {
            s.resynchronise = true;
            return std::unexpected(tlas.error());
        }
        s.tlas = std::move(*tlas);
        s.tlas_capacity = capacity;
    }
    c.build_tlas(s.tlas, s.tlas_instances);
    c.barrier(Use::accel_write, Use::accel_read);
    s.resynchronise = false;
    return RtFrame{.number = s.frame, .changes = s.changes, .all_changed = s.all_changed, .distant_light_changed = s.distant_changed, .stats = s.stats, .sky_strength = s.sky_strength, .sun_strength = s.sun_strength, .sun_turned = s.sun_turned};
}

// Metal runs the alpha test as a function within the ray. Elsewhere the loop of the shader does it (trace_tested), without one.
#if defined(__APPLE__)
rhi::IntersectionDesc RtScene::intersection() const { return {.function = "aether_alpha_intersection", .arguments = state_->alpha_tables}; }
Result<rhi::Descriptor> RtScene::table(rhi::PipelineHandle pipeline) const { return state_->device->intersection_table(pipeline); }
#else
rhi::IntersectionDesc RtScene::intersection() const { return {}; }
Result<rhi::Descriptor> RtScene::table(rhi::PipelineHandle) const { return rhi::Descriptor{}; }
#endif

Result<RtSceneView> RtScene::view(rhi::PipelineHandle pipeline) const {
    const State& s = *state_;
    if (s.frame == 0 || !s.tlas) return fail(ErrorCode::conflict, "update the scene before viewing it");
    RtSceneView v;
    Errors errors;
    const auto take = [&](Result<rhi::Descriptor> d) {
        if (d) return *d;
        errors = d.error();
        return rhi::Descriptor{};
    };
    v.tlas = take(s.device->tlas_descriptor(s.tlas));
    if (pipeline) v.table = take(table(pipeline));
    v.instances = take(s.device->buffer_descriptor(s.instance_table.buffer));
    v.geometries = take(s.device->buffer_descriptor(s.geometry_table.buffer));
    v.materials = take(s.device->buffer_descriptor(s.material_table.buffer));
    v.lights = take(s.device->buffer_descriptor(s.light_table.buffer));
    v.emissive = take(s.device->buffer_descriptor(s.emissive_table.buffer));
    v.changes = take(s.device->buffer_descriptor(s.change_table.buffer));
    v.sky = s.sky_descriptor;
    v.sky_sampler = s.sampler_descriptors[0];
    v.sky_table = take(s.device->buffer_descriptor(s.sky_table.buffer));
    v.colors = take(s.device->buffer_descriptor(s.color_table.buffer, 0, 4));  // words, through a DescriptorHandle
    if (!errors.empty()) return fail(std::move(errors));
    v.sky_radiance = four(s.sky.radiance, s.sky_mean);
    v.sky_diffuse = s.sky.diffuse;
    v.sky_kind = static_cast<std::uint32_t>(s.sky.kind);
    v.sky_width = s.sky.width;
    v.sky_height = s.sky.height;
    v.frame = static_cast<std::uint32_t>(s.frame);
    v.instance_slots = s.slot_count;
    v.light_count = static_cast<std::uint32_t>(s.lights.size());
    v.emissive_count = s.emissive_power > 0 ? static_cast<std::uint32_t>(s.emissive.size()) : 0;
    v.change_count = static_cast<std::uint32_t>(s.changes.size());
    v.emissive_power = static_cast<float>(s.emissive_power);
    v.flags = (s.colored ? kVertexColors : 0u) | (s.all_changed ? 1u : 0u) | (s.distant_changed ? 2u : 0u) | (s.needs_alpha ? 4u : 0u) | (s.has_water ? kRtHasWater : 0u) | (s.sky.kind == RtSky::Kind::panorama && s.sky.handle ? kRtNoSkyTable : 0u);
    return v;
}

std::uint32_t RtScene::slot(std::uint64_t instance_id) const {
    const auto at = state_->instances.find(instance_id);
    return at == state_->instances.end() ? kNone : at->second.slot;
}

}  // namespace aether::radiance
