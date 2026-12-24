#include "scenes.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace test {
namespace {
Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 unit(Vec3 a) { return a * (1 / std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z)); }
}  // namespace

void Mesh::append(const Mesh& other) {
    if (geometries.empty() && !indices.empty()) geometries.push_back({0, static_cast<std::uint32_t>(indices.size())});
    const auto base = static_cast<std::uint32_t>(positions.size());
    geometries.push_back({static_cast<std::uint32_t>(indices.size()), static_cast<std::uint32_t>(other.indices.size())});
    positions.insert(positions.end(), other.positions.begin(), other.positions.end());
    normals.insert(normals.end(), other.normals.begin(), other.normals.end());
    uvs.insert(uvs.end(), other.uvs.begin(), other.uvs.end());
    colors.insert(colors.end(), other.colors.begin(), other.colors.end());
    for (const std::uint32_t i : other.indices) indices.push_back(base + i);
}

Mesh quad(Vec3 c, Vec3 x, Vec3 y) {
    const Vec3 n = unit(cross(x, y));
    return {{c - x - y, c + x - y, c + x + y, c - x + y}, {n, n, n, n}, {{0, 0}, {1, 0}, {1, 1}, {0, 1}}, {0, 1, 2, 0, 2, 3}};
}

Mesh box(Vec3 lo, Vec3 hi, bool inward) {
    const Vec3 c = (lo + hi) * 0.5f, h = (hi - lo) * 0.5f;
    Mesh m;
    const float s = inward ? -1.0f : 1.0f;
    const Vec3 axes[3]{{h.x, 0, 0}, {0, h.y, 0}, {0, 0, h.z}};
    for (std::size_t a = 0; a < 3; ++a)
        for (const float side : {-1.0f, 1.0f}) {
            const Vec3 x = axes[(a + 1) % 3] * (side * s), y = axes[(a + 2) % 3];
            const Mesh face = quad(c + axes[a] * side, x, y);
            const auto base = static_cast<std::uint32_t>(m.positions.size());
            m.positions.insert(m.positions.end(), face.positions.begin(), face.positions.end());
            m.normals.insert(m.normals.end(), face.normals.begin(), face.normals.end());
            m.uvs.insert(m.uvs.end(), face.uvs.begin(), face.uvs.end());
            for (const std::uint32_t i : face.indices) m.indices.push_back(base + i);
        }
    return m;
}

Mesh sphere(float radius, std::uint32_t rings, bool flat) {
    Mesh m;
    const std::uint32_t segments = rings * 2;
    for (std::uint32_t r = 0; r <= rings; ++r)
        for (std::uint32_t s = 0; s <= segments; ++s) {
            const float theta = std::numbers::pi_v<float> * static_cast<float>(r) / static_cast<float>(rings), phi = 2 * std::numbers::pi_v<float> * static_cast<float>(s) / static_cast<float>(segments);
            const Vec3 n{std::sin(theta) * std::cos(phi), std::cos(theta), -std::sin(theta) * std::sin(phi)};
            m.normals.push_back(n);
            m.positions.push_back(n * radius);
            m.uvs.push_back({static_cast<float>(s) / static_cast<float>(segments), static_cast<float>(r) / static_cast<float>(rings)});
        }
    for (std::uint32_t r = 0; r < rings; ++r)
        for (std::uint32_t s = 0; s < segments; ++s) {
            const std::uint32_t a = r * (segments + 1) + s, b = a + segments + 1;
            if (r > 0) m.indices.insert(m.indices.end(), {a, b, a + 1});
            if (r + 1 < rings) m.indices.insert(m.indices.end(), {a + 1, b, b + 1});
        }
    if (!flat) return m;
    Mesh f;
    for (std::size_t i = 0; i < m.indices.size(); i += 3) {
        const Vec3 p0 = m.positions[m.indices[i]], p1 = m.positions[m.indices[i + 1]], p2 = m.positions[m.indices[i + 2]], n = unit(cross(p1 - p0, p2 - p0));
        for (std::size_t k = 0; k < 3; ++k) {
            f.indices.push_back(static_cast<std::uint32_t>(f.positions.size()));
            f.positions.push_back(m.positions[m.indices[i + k]]);
            f.normals.push_back(n);
            f.uvs.push_back(m.uvs[m.indices[i + k]]);
        }
    }
    return f;
}

Mat4 move(Vec3 by) { return compose(by, {}, {1, 1, 1}); }
Mat4 look(Vec3 eye, Vec3 target, Vec3 up) {
    const Vec3 back = unit(eye - target), right = unit(cross(up, back)), above = cross(back, right);
    return {{right.x, right.y, right.z, 0, above.x, above.y, above.z, 0, back.x, back.y, back.z, 0, eye.x, eye.y, eye.z, 1}};
}

std::uint64_t SceneData::mesh(Mesh m, bool deforming) {
    meshes.push_back({.id = next_, .data = std::move(m), .deforming = deforming});
    return next_++;
}
std::uint64_t SceneData::material(RtMaterial m) {
    m.id = next_;
    materials.push_back(m);
    return next_++;
}
std::uint64_t SceneData::instance(std::uint64_t mesh, std::vector<std::uint64_t> used, Mat4 transform) {
    objects.push_back({.id = next_, .mesh = mesh, .materials = std::move(used), .transform = transform});
    return next_++;
}
std::uint64_t SceneData::light(RtLight l) {
    l.id = next_;
    lights.push_back(l);
    return next_++;
}
void SceneData::panorama(std::uint32_t width, std::uint32_t height, const std::function<Vec3(Vec3)>& radiance) {
    sky_texels.clear();
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            const float phi = ((static_cast<float>(x) + 0.5f) / static_cast<float>(width) - 0.5f) * 2 * std::numbers::pi_v<float>, theta = (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * std::numbers::pi_v<float>;
            const Vec3 c = radiance({std::sin(theta) * std::sin(phi), std::cos(theta), -std::sin(theta) * std::cos(phi)});
            sky_texels.push_back({c.x, c.y, c.z, 1});
        }
    sky = {.kind = RtSky::Kind::panorama, .version = sky.version + 1, .width = width, .height = height};
}

RtSceneInput SceneData::input() {
    mesh_views_.clear();
    for (const Geometry& g : meshes)
        mesh_views_.push_back({.id = g.id, .version = g.version, .pose = g.pose, .deforming = g.deforming, .positions = g.data.positions, .normals = g.data.normals, .uvs = g.data.uvs,
                               .colors = g.data.colors, .indices = g.data.indices, .geometries = g.data.geometries});
    instance_views_.clear();
    for (const Object& o : objects) instance_views_.push_back({.id = o.id, .mesh = o.mesh, .materials = o.materials, .transform = o.transform, .cast_shadows = o.cast_shadows});
    sky.texels = sky_texels;
    return {.meshes = mesh_views_, .textures = textures, .materials = materials, .instances = instance_views_, .lights = lights, .sky = sky, .reset_history = reset_history};
}

rhi::ShaderProgram compile_radiance(const std::filesystem::path& source) {
    const std::filesystem::path root = AETHER_SHADER_ROOT;
    auto out = compiler().compile({.source = source, .include_dirs = {root, root / "radiance/rt_scene", root / "radiance/reference"}});
    for (const auto& d : out.diagnostics) MESSAGE(d.file, ":", d.line, ": ", d.message);
    REQUIRE(out.program.has_value());
    return std::move(*out.program);
}

RtFrame update(RtScene& scene, SceneData& data) {
    RtFrame frame;
    run([&](rhi::CommandList& c) { frame = ok(scene.update(c, data.input())); });
    return frame;
}
RtScene make_scene(SceneData& data, RtSceneDesc desc) {
    RtScene scene = ok(RtScene::create(device(), desc));
    while (update(scene, data).stats.waiting_meshes > 0) {}
    return scene;
}

ReferenceTracer make_tracer(const RtScene& scene) {
    const std::filesystem::path root = AETHER_SHADER_ROOT;
    static const rhi::ShaderProgram path_trace = compile_radiance(root / "radiance/reference/path_trace.slang"), table = compile_radiance(root / "brdf_table.slang");
    return ok(ReferenceTracer::create(device(), scene, {.path_trace = path_trace, .brdf_table = table}));
}
ReferenceImage render(ReferenceTracer& tracer, const Render& r) {
    ok(tracer.start(r.settings, r.camera));
    REQUIRE(ok(tracer.advance(r.samples)).done);
    return ok(tracer.image());
}
ReferenceImage render(SceneData& data, const Render& r) {
    const RtScene scene = make_scene(data);
    ReferenceTracer tracer = make_tracer(scene);
    return render(tracer, r);
}

double luminance(const std::array<float, 3>& c) { return 0.2126 * static_cast<double>(c[0]) + 0.7152 * static_cast<double>(c[1]) + 0.0722 * static_cast<double>(c[2]); }
Mean mean(const ReferenceImage& image, std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1) {
    Mean m;
    double variance = 0, count = 0;
    for (std::uint32_t y = y0; y < std::min(y1, image.height); ++y)
        for (std::uint32_t x = x0; x < std::min(x1, image.width); ++x) {
            const std::size_t i = std::size_t{y} * image.width + x;
            m.value += luminance(image.total(i));
            variance += static_cast<double>(image.error[i]) * static_cast<double>(image.error[i]);
            ++count;
        }
    return {m.value / count, std::sqrt(variance) / count};
}

void check_mean(const std::string& what, const Mean& m, double expected, double bias, double needed_precision) {
    const double off = m.value / expected - 1, sigma = m.error / expected;
    std::printf("  %-58s %11.5f, expected %11.5f: %+.4f%% (1 sigma %.4f%%)\n", what.c_str(), m.value, expected, off * 100, sigma * 100);
    INFO(what);
    CHECK(std::fabs(off) <= 4 * sigma + bias);
    CHECK(sigma <= needed_precision);
}

void write_image(const std::string& name, const ReferenceImage& image, float gain) {
    std::vector<std::uint8_t> rgba;
    for (std::size_t i = 0; i < std::size_t{image.width} * image.height; ++i) {
        for (const float c : image.total(i)) {
            const float v = std::clamp(c * gain, 0.0f, 1.0f);
            rgba.push_back(static_cast<std::uint8_t>(std::lround(255 * (v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f))));
        }
        rgba.push_back(255);
    }
    std::filesystem::create_directories(AETHER_TEST_OUTPUT_DIR);
    write_png(name, image.width, image.height, rgba);
}

SceneData mixed_room() {
    SceneData data;
    Mesh room = box({-2, 0, -2}, {2, 2.5f, 2}, true);
    room.indices.resize(room.indices.size() - 6);  // open towards +Z
    data.add(room, {.base_color = {0.7f, 0.65f, 0.6f}, .roughness = 0.6f});
    data.add(sphere(0.5f, 32), {.base_color = {0.9f, 0.7f, 0.3f}, .roughness = 0.15f, .metallic = 1}, move({-0.9f, 0.5f, -0.6f}));
    data.add(sphere(0.4f, 32), {.base_color = {0.2f, 0.4f, 0.8f}, .roughness = 0.3f}, move({0.3f, 0.4f, 0.3f}));
    data.add(box({0.7f, 0, -1.4f}, {1.5f, 1.3f, -0.6f}), {.base_color = {0.8f, 0.8f, 0.8f}, .roughness = 0.9f});
    data.add(quad({-1.95f, 1.2f, 0}, {0, 0, -0.4f}, {0, 0.4f, 0}), {.base_color = {0, 0, 0}, .emissive = {60, 20, 15}});
    data.light({.type = RtLightType::rect, .position = {0, 2.4f, -0.5f}, .direction = {0, -1, 0}, .right = {1, 0, 0}, .up = {0, 0, -1}, .intensity = 80, .half_width = 0.4f, .half_height = 0.3f});
    data.light({.type = RtLightType::point, .position = {1.2f, 1.9f, 0.6f}, .color = {0.4f, 0.6f, 1}, .intensity = 6, .radius = 0.2f});
    data.light({.type = RtLightType::directional, .direction = {-0.3713907f, -0.557086f, -0.7427814f}, .intensity = 60, .radius = 0.15f});
    data.panorama(64, 32, [](Vec3 d) { return Vec3{2 + 3 * std::max(d.y, 0.0f), 3 + 3 * std::max(d.y, 0.0f), 5 + 4 * std::max(d.y, 0.0f)}; });
    return data;
}

}  // namespace test
