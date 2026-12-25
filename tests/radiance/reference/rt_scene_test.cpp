// RtScene against a brute-force tracer on the CPU, and its behaviour from frame to frame.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>

#include "scenes.h"

using namespace test;
namespace {

struct Ray {
    Vec3 origin;
    float t_min = 0;
    Vec3 direction;
    float t_max = 1e6f;
};
struct Found {
    std::array<float, 4> position, previous, geometric, normal, base_color, emissive;
    std::array<float, 2> uv;
    float metallic;
    std::uint32_t instance, geometry, primitive, any, opaque_primitive;
};

class Probe {
public:
    explicit Probe(const RtScene& scene) : scene_(scene), pipeline_(compute_pipeline(compile_radiance(shader_path("probe.slang")), "probe", scene.intersection())) {}
    std::vector<Found> trace(const std::vector<Ray>& rays, float cone_width = 0) const {
        const Buffer in = upload(rays), out = readback(rays.size() * sizeof(Found));
        struct { RtSceneView scene; rhi::Descriptor rays, found; std::uint32_t count; float cone_width; std::array<std::uint32_t, 2> pad{}; } block{
            ok(scene_.view(pipeline_)), {address(in)}, {address(out)}, static_cast<std::uint32_t>(rays.size()), cone_width};
        run([&](rhi::CommandList& c) {
            c.bind_pipeline(pipeline_);
            c.bind_block(0, block);
            c.dispatch((block.count + 63) / 64);
        });
        const auto found = mapped<Found>(out);
        return {found.begin(), found.end()};
    }

private:
    const RtScene& scene_;
    Pipeline pipeline_;
};

using D3 = std::array<double, 3>;
D3 d3(Vec3 v) { return {static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)}; }
D3 sub(D3 a, D3 b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
D3 cross(D3 a, D3 b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double dot(D3 a, D3 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
D3 unit(D3 a) { const double l = std::sqrt(dot(a, a)); return {a[0] / l, a[1] / l, a[2] / l}; }
D3 apply(const Mat4& m, D3 p) {
    D3 r{};
    for (std::size_t i = 0; i < 3; ++i) r[i] = static_cast<double>(m.m[i]) * p[0] + static_cast<double>(m.m[4 + i]) * p[1] + static_cast<double>(m.m[8 + i]) * p[2] + static_cast<double>(m.m[12 + i]);
    return r;
}
float distance(const std::array<float, 4>& a, D3 b) {
    return static_cast<float>(std::hypot(static_cast<double>(a[0]) - b[0], static_cast<double>(a[1]) - b[1], static_cast<double>(a[2]) - b[2]));
}

struct Expected {
    double t = 1e30;
    std::uint32_t instance = 0, geometry = 0, primitive = 0;
    D3 position{}, geometric{}, normal{};
    std::array<double, 2> uv{};
};
// Every triangle of every instance, in double precision.
Expected brute_force(const SceneData& data, const RtScene& scene, const Ray& ray) {
    Expected best;
    const D3 o = d3(ray.origin), d = d3(ray.direction);
    for (const auto& object : data.objects) {
        const Mesh& m = std::ranges::find(data.meshes, object.mesh, &SceneData::Geometry::id)->data;
        const std::vector<RtGeometry> whole{{0, static_cast<std::uint32_t>(m.indices.size())}};
        const auto& geometries = m.geometries.empty() ? whole : m.geometries;
        for (std::uint32_t g = 0; g < geometries.size(); ++g)
            for (std::uint32_t t = 0; t < geometries[g].index_count / 3; ++t) {
                const std::uint32_t* v = &m.indices[geometries[g].first_index + t * 3];
                const D3 p0 = apply(object.transform, d3(m.positions[v[0]])), e1 = sub(apply(object.transform, d3(m.positions[v[1]])), p0), e2 = sub(apply(object.transform, d3(m.positions[v[2]])), p0);
                const D3 p = cross(d, e2);
                const double det = dot(e1, p);
                if (std::fabs(det) < 1e-14) continue;
                const D3 s = sub(o, p0), q = cross(s, e1);
                const double u = dot(s, p) / det, w = dot(d, q) / det, at = dot(e2, q) / det;
                if (u < 0 || w < 0 || u + w > 1 || at < 0 || at >= best.t) continue;
                best = {.t = at, .instance = scene.slot(object.id), .geometry = g, .primitive = t};
                for (std::size_t k = 0; k < 3; ++k) best.position[k] = p0[k] + e1[k] * u + e2[k] * w;
                D3 face = unit(cross(e1, e2));
                if (dot(face, d) > 0) face = {-face[0], -face[1], -face[2]};
                best.geometric = face;
                // The interpolated normal by two transformed tangents, which needs no inverse matrix.
                D3 n{};
                for (std::size_t c = 0; c < 3; ++c) {
                    const D3 local = d3(m.normals[v[c]]);
                    const double weight = c == 0 ? 1 - u - w : c == 1 ? u : w;
                    for (std::size_t k = 0; k < 3; ++k) n[k] += local[k] * weight;
                }
                const D3 helper = std::fabs(n[0]) < 0.5 ? D3{1, 0, 0} : D3{0, 1, 0}, a = cross(n, helper), b = cross(n, a), zero = apply(object.transform, {});
                n = unit(cross(sub(apply(object.transform, a), zero), sub(apply(object.transform, b), zero)));
                if (dot(n, face) < 0) n = {-n[0], -n[1], -n[2]};
                best.normal = n;
                for (std::size_t k = 0; k < 2; ++k)
                    best.uv[k] = static_cast<double>(m.uvs[v[0]][k]) * (1 - u - w) + static_cast<double>(m.uvs[v[1]][k]) * u + static_cast<double>(m.uvs[v[2]][k]) * w;
            }
    }
    return best;
}

std::vector<Ray> rays_through(float extent, std::uint32_t count, unsigned seed) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> at(-extent, extent);
    std::vector<Ray> rays(count);
    for (Ray& r : rays) {
        r.origin = {at(random), at(random), at(random)};
        const Vec3 to{at(random), at(random), at(random)};
        const float x = to.x - r.origin.x, y = to.y - r.origin.y, z = to.z - r.origin.z, l = std::sqrt(x * x + y * y + z * z);
        r.direction = {x / l, y / l, z / l};
    }
    return rays;
}
Ray down(float x, float z) { return {.origin = {x, 10, z}, .direction = {0, -1, 0}}; }
const RtChange* change_of(const RtFrame& frame, std::uint64_t id) {
    const auto at = std::ranges::find(frame.changes, id, &RtChange::id);
    return at == frame.changes.end() ? nullptr : &*at;
}

struct SkySeen {
    std::array<float, 4> sky;      // [3]: rt_sky_density
    std::array<float, 4> sampled;  // rt_sample_sky: light, [3]: density
};
class SkyProbe {
public:
    explicit SkyProbe(std::uint32_t count) : pipeline_(compute_pipeline(compile_radiance(shader_path("sky.slang")), "sky")) {
        std::vector<std::array<float, 4>> directions;
        for (const Ray& r : rays_through(5, count, 3)) directions.push_back({r.direction.x, r.direction.y, r.direction.z, 0});
        directions_ = upload(directions);
        count_ = count;
    }
    void record(rhi::CommandList& c, const RtScene& scene, const Buffer& out) const {
        struct { RtSceneView scene; rhi::Descriptor directions, seen; std::uint32_t count; std::array<std::uint32_t, 3> pad{}; } const block{ok(scene.view()), {address(directions_)}, {address(out)}, count_};
        c.bind_pipeline(pipeline_);
        c.bind_block(0, block);
        c.dispatch((count_ + 63) / 64);
    }
    Buffer output() const { return readback(count_ * sizeof(SkySeen)); }
    std::vector<SkySeen> look(const RtScene& scene) const {
        const Buffer out = output();
        run([&](rhi::CommandList& c) { record(c, scene, out); });
        const auto seen = mapped<SkySeen>(out);
        return {seen.begin(), seen.end()};
    }

private:
    Pipeline pipeline_;
    Buffer directions_;
    std::uint32_t count_ = 0;
};
Texture sky_texture(std::uint32_t width, std::uint32_t height) { return texture({.format = rhi::Format::rgba32_float, .width = width, .height = height, .label = "the caller's sky"}); }
void write_sky(rhi::CommandList& c, const Texture& to, Use before, const std::vector<std::array<float, 4>>& texels) {
    c.barrier(to, before, Use::copy_write);
    c.upload_texture(to, 0, 0, std::as_bytes(std::span(texels)));
    c.barrier(to, Use::copy_write, Use::compute_read);
}

Mesh floor_tile() { return quad({0, 0, 0}, {0.5f, 0, 0}, {0, 0, -0.5f}); }  // faces up

// A panel of four quarters, facing up: each coloured by its vertices, or by the texel of `texture_of` it is all mapped to.
Mesh quartered(const std::array<std::array<float, 4>, 4>& colors, bool by_vertices) {
    Mesh m;
    for (std::size_t q = 0; q < 4; ++q) {
        Mesh part = quad({q % 2 == 0 ? -0.25f : 0.25f, 0, q < 2 ? -0.25f : 0.25f}, {0.25f, 0, 0}, {0, 0, -0.25f});
        for (auto& uv : part.uvs) uv = {q % 2 == 0 ? 0.25f : 0.75f, q < 2 ? 0.25f : 0.75f};
        if (by_vertices) part.colors.assign(part.positions.size(), colors[q]);
        m.append(part);
    }
    m.geometries.clear();
    return m;
}

TEST_CASE("vertex colours reach rays and the path tracer like the texels of a texture, alpha included") {
    constexpr auto step = [](int v) { return static_cast<float>(v) / 255; };
    const std::array<std::array<float, 4>, 4> colors{{{step(230), step(40), step(20), 1}, {step(30), step(128), step(230), 1}, {step(128), step(128), step(128), 1}, {step(20), step(230), step(40), 0}}};
    std::vector<std::uint8_t> texels;
    for (const auto& c : colors)
        for (const float v : c) texels.push_back(static_cast<std::uint8_t>(std::lround(v * 255)));
    const auto make = [&](bool by_vertices) {
        SceneData data;
        data.textures.push_back({.id = 900, .version = 1, .mips = {{2, 2, std::as_bytes(std::span(texels))}}});
        const RtMaterial panel{.base_color = {1, 1, 1}, .roughness = 1, .alpha_cutoff = 0.5f, .reads_alpha = true, .base_color_texture = by_vertices ? 0u : 900u};
        data.instance(data.mesh(quartered(colors, by_vertices)), {data.material(panel)});
        data.add(quad({0, -0.4f, 0}, {1.5f, 0, 0}, {0, 0, -1.5f}), {.base_color = {0.8f, 0.8f, 0.8f}, .roughness = 1});
        data.light({.type = RtLightType::directional, .direction = {0.282216f, -0.940721f, -0.188144f}, .intensity = 10});
        data.uniform_sky(2);
        return data;
    };
    SceneData textured = make(false), coloured = make(true);
    // A nearest texel: all uvs of a quarter are its middle, so no filter mixes them.
    std::vector<Ray> rays;
    for (std::size_t q = 0; q < 4; ++q) rays.push_back(down(q % 2 == 0 ? -0.2f : 0.2f, q < 2 ? -0.2f : 0.2f));
    const RtScene a = make_scene(textured), b = make_scene(coloured);
    const auto of_texels = Probe(a).trace(rays), of_vertices = Probe(b).trace(rays);
    for (std::size_t q = 0; q < 4; ++q) {
        CAPTURE(q);
        for (std::size_t c = 0; c < 3; ++c) CHECK(of_vertices[q].base_color[c] == doctest::Approx(of_texels[q].base_color[c]).epsilon(0.002));
        CHECK(of_vertices[q].position[1] == doctest::Approx(of_texels[q].position[1]));  // the last quarter is a hole: the floor
    }
    CHECK(of_vertices[3].position[1] == doctest::Approx(-0.4f));
    const Render view{.settings = {.width = 64, .height = 64}, .camera = {.transform = look({0.2f, 1.6f, 1.0f}, {0, -0.1f, 0}), .fov_y = 0.8f}, .samples = 512};
    const ReferenceImage x = render(textured, view), y = render(coloured, view);
    for (std::size_t c = 0; c < 3; ++c) {
        CAPTURE(c);
        double albedo_x = 0, albedo_y = 0, light_x = 0, light_y = 0;
        for (std::size_t p = 0; p < x.albedo.size(); ++p) {
            albedo_x += static_cast<double>(x.albedo[p][c]), albedo_y += static_cast<double>(y.albedo[p][c]);
            light_x += static_cast<double>(x.total(p)[c]), light_y += static_cast<double>(y.total(p)[c]);
        }
        CHECK(albedo_y == doctest::Approx(albedo_x).epsilon(0.005));
        CHECK(light_y == doctest::Approx(light_x).epsilon(0.005));
    }
}

TEST_CASE("a colour in the middle stays in the middle, with more than 8 bits too") {
    SceneData data;
    Mesh tile = floor_tile();
    tile.colors.assign(tile.positions.size(), {0.5f, 0.2501f, 1, 1});
    data.add(std::move(tile), {.base_color = {1, 1, 1}});
    const RtScene scene = make_scene(data);
    const auto found = Probe(scene).trace({down(0.1f, 0.1f)});
    CHECK(found[0].base_color[0] == doctest::Approx(0.5f).epsilon(0.0001));  // linear, not sRGB
    CHECK(found[0].base_color[1] == doctest::Approx(0.2501f).epsilon(0.0001));
}

}  // namespace

TEST_CASE("the shader block matches RtSceneView") {
    const rhi::ShaderProgram program = compile_radiance(shader_path("probe.slang"));
    const auto* binding = program.binding("params");
    REQUIRE(binding != nullptr);
    struct Host { RtSceneView scene; rhi::Descriptor rays, found; std::uint32_t count; float cone_width; std::array<std::uint32_t, 2> pad; };
    ok(rhi::check_block(*binding, sizeof(Host), {AETHER_HOST_FIELD(Host, scene), AETHER_HOST_FIELD(Host, rays), AETHER_HOST_FIELD(Host, found), AETHER_HOST_FIELD(Host, count),
                                                 AETHER_HOST_FIELD(Host, cone_width), AETHER_HOST_FIELD(Host, pad)}));
}

TEST_CASE("hits, surfaces and materials agree with a brute-force tracer") {
    SceneData data;
    Mesh two = sphere(0.5f, 8);
    two.append(box({-0.4f, -0.4f, 0.6f}, {0.4f, 0.4f, 1.2f}));
    const auto a = data.mesh(two), b = data.mesh(box({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}));
    std::vector<std::uint64_t> materials;
    for (int i = 0; i < 6; ++i) {
        const float f = static_cast<float>(i);
        materials.push_back(data.material({.base_color = {0.1f * f, 0.5f, 0.9f - 0.1f * f}, .emissive = {f, 0, 2}, .roughness = 0.1f + 0.1f * f, .metallic = 0.15f * f}));
    }
    std::mt19937 random(4);
    std::uniform_real_distribution<float> at(-3, 3), angle(-3, 3), size(0.4f, 1.6f);
    for (int i = 0; i < 40; ++i) {
        // Uneven and mirrored scales, where wrong normal transforms show.
        const Vec3 scale{size(random), size(random) * (i % 3 == 0 ? -1.0f : 1.0f), size(random)};
        const Mat4 m = compose({at(random), at(random), at(random)}, quat_from_euler(angle(random), angle(random), angle(random)), scale);
        const auto pick = [&] { return materials[random() % 6]; };
        if (i % 2 == 0) data.instance(a, {pick(), pick()}, m);
        else data.instance(b, {pick()}, m);
    }
    const RtScene scene = make_scene(data);
    const auto rays = rays_through(4, 4000, 5);
    const auto found = Probe(scene).trace(rays);
    std::uint32_t hits = 0, wrong_hit = 0, ties = 0, wrong_place = 0, wrong_normal = 0, wrong_uv = 0, wrong_material = 0, wrong_any = 0;
    for (std::size_t i = 0; i < rays.size(); ++i) {
        const Expected e = brute_force(data, scene, rays[i]);
        const Found& f = found[i];
        const bool hit = e.t < 1e30;
        wrong_any += (f.any != 0) != hit;
        if ((f.position[3] >= 0) != hit) { ++wrong_hit; continue; }
        if (!hit) continue;
        ++hits;
        if (f.instance != e.instance || f.geometry != e.geometry || f.primitive != e.primitive) {
            std::fabs(static_cast<double>(f.position[3]) - e.t) < 1e-4 ? ++ties : ++wrong_hit;
            continue;
        }
        wrong_place += distance(f.position, e.position) > 2e-5f || distance(f.previous, e.position) > 2e-5f;
        wrong_normal += distance(f.geometric, e.geometric) > 1e-4f || distance(f.normal, e.normal) > 2e-4f;
        wrong_uv += std::hypot(static_cast<double>(f.uv[0]) - e.uv[0], static_cast<double>(f.uv[1]) - e.uv[1]) > 1e-4;
        const auto& object = *std::ranges::find_if(data.objects, [&](const auto& o) { return scene.slot(o.id) == f.instance; });
        const RtMaterial& m = *std::ranges::find(data.materials, object.materials[object.materials.size() == 1 ? 0 : f.geometry], &RtMaterial::id);
        wrong_material += f.base_color[0] != m.base_color.x || f.emissive[0] != m.emissive.x || f.emissive[3] != m.roughness || f.metallic != m.metallic;
    }
    MESSAGE(hits, " hits, ", ties, " ties, ", wrong_hit, " wrong hits, ", wrong_place, " wrong positions, ", wrong_normal, " wrong normals");
    CHECK(hits > 1500);
    CHECK(wrong_hit <= 1);  // a ray along an edge may fall on either side
    CHECK(wrong_any <= 1);
    CHECK(ties < 5);
    CHECK(wrong_place == 0);
    CHECK(wrong_normal == 0);
    CHECK(wrong_uv == 0);
    CHECK(wrong_material == 0);
}

TEST_CASE("slots, motion and change regions") {
    SceneData data;
    const auto tile = data.mesh(floor_tile());
    const auto grey = data.material({}), red = data.material({.base_color = {1, 0, 0}});
    const auto still = data.instance(tile, {grey}), mover = data.instance(tile, {grey}, move({2, 0, 0}));
    RtScene scene = make_scene(data);
    const Probe probe(scene);
    const std::uint32_t slot = scene.slot(mover);
    CHECK(slot != scene.slot(still));

    RtFrame f = update(scene, data);
    CHECK_FALSE(f.all_changed);
    CHECK(f.changes.empty());
    CHECK_FALSE(f.distant_light_changed);

    data.objects[1].transform = move({3, 1, 0});
    f = update(scene, data);
    REQUIRE(f.changes.size() == 1);
    CHECK(f.changes[0].kind == RtChangeKind::moved);
    CHECK(f.changes[0].slot == slot);
    CHECK(f.changes[0].min == Vec3{1.5f, 0, -0.5f});
    CHECK(f.changes[0].max == Vec3{3.5f, 1, 0.5f});
    auto found = probe.trace({down(3, 0), down(0, 0)});
    CHECK(found[0].position[1] == doctest::Approx(1));
    CHECK(found[0].previous[0] == doctest::Approx(2));
    CHECK(found[0].previous[1] == doctest::Approx(0));
    CHECK(found[1].previous[0] == doctest::Approx(0));
    f = update(scene, data);  // it stopped, so its motion ends
    CHECK(f.changes.empty());
    found = probe.trace({down(3, 0)});
    CHECK(found[0].previous[0] == doctest::Approx(3));

    data.objects[0].materials = {red};
    f = update(scene, data);
    REQUIRE(f.changes.size() == 1);
    CHECK(f.changes[0].kind == RtChangeKind::material);
    CHECK(probe.trace({down(0, 0)})[0].base_color[1] == 0);
    data.materials[1].base_color = {0, 1, 0};
    CHECK(update(scene, data).changes.size() == 1);
    CHECK(probe.trace({down(0, 0)})[0].base_color[1] == 1);

    // A slot rests before it is used again.
    data.objects.pop_back();
    f = update(scene, data);
    REQUIRE(f.changes.size() == 1);
    CHECK(f.changes[0].kind == RtChangeKind::removed);
    CHECK(probe.trace({down(3, 0)})[0].position[3] < 0);
    CHECK(scene.slot(mover) == ~0u);
    const auto early = data.instance(tile, {grey}, move({5, 0, 0}));
    f = update(scene, data);
    REQUIRE(change_of(f, early) != nullptr);
    CHECK(change_of(f, early)->kind == RtChangeKind::added);
    CHECK(scene.slot(early) != slot);
    for (int i = 0; i < 64; ++i) update(scene, data);
    const auto late = data.instance(tile, {grey}, move({7, 0, 0}));
    update(scene, data);
    CHECK(scene.slot(late) == slot);

    const auto lamp = data.light({.type = RtLightType::point, .position = {1, 2, 3}, .intensity = 10, .range = 4});
    f = update(scene, data);
    REQUIRE(change_of(f, lamp) != nullptr);
    CHECK(change_of(f, lamp)->min == Vec3{-3, -2, -1});
    CHECK_FALSE(f.distant_light_changed);
    CHECK(change_of(f, lamp)->strength == 1);  // it is new
    data.lights.back().intensity = 7;
    f = update(scene, data);
    REQUIRE(change_of(f, lamp) != nullptr);
    CHECK(change_of(f, lamp)->strength == doctest::Approx(0.3));
    CHECK(change_of(f, lamp)->turned == 0);
    data.lights.back().position = {1, 2.5f, 3};
    f = update(scene, data);
    REQUIRE(f.changes.size() == 2);
    CHECK(f.changes[0].strength == 0);  // it only moved, as the bounds before and after tell
    CHECK(f.changes[1].min.y - f.changes[0].min.y == doctest::Approx(0.5));
    data.lights.back().range = 5;
    CHECK(update(scene, data).changes[0].strength == 1);

    const auto spot = data.light({.type = RtLightType::spot, .position = {0, 3, 0}, .direction = {0, -1, 0}, .intensity = 10, .range = 4});
    update(scene, data);
    data.lights.back().direction = {std::sin(0.001f), -std::cos(0.001f), 0};
    f = update(scene, data);
    REQUIRE(change_of(f, spot) != nullptr);
    CHECK(change_of(f, spot)->turned == doctest::Approx(0.001).epsilon(0.01));
    CHECK(change_of(f, spot)->strength == 0);

    data.uniform_sky(10);
    f = update(scene, data);
    CHECK(f.distant_light_changed);
    CHECK(f.sky_strength == 1);
    data.uniform_sky(9);
    CHECK(update(scene, data).sky_strength == doctest::Approx(0.1));
    data.light({.type = RtLightType::directional, .direction = {0, -1, 0}, .intensity = 100});
    f = update(scene, data);
    CHECK(f.sky_strength == 0);
    CHECK(f.sun_strength == 1);
    data.lights.back().direction = {std::sin(0.002f), -std::cos(0.002f), 0};
    f = update(scene, data);
    CHECK(f.sun_strength == 0);
    CHECK(f.sun_turned == doctest::Approx(0.002).epsilon(0.01));
    f = update(scene, data);
    CHECK_FALSE(f.distant_light_changed);
    CHECK(f.sun_turned == 0);
    data.reset_history = true;
    CHECK(update(scene, data).all_changed);
}

TEST_CASE("builds and refits stay within the triangle budget") {
    SceneData data;
    const auto grey = data.material({});
    const auto tile = data.mesh(floor_tile());
    data.instance(tile, {grey});
    std::vector<std::uint64_t> spheres;
    for (int i = 0; i < 5; ++i) spheres.push_back(data.instance(data.mesh(sphere(0.4f, 16)), {grey}, move({static_cast<float>(i) * 2 + 2, 0, 0})));
    const std::uint32_t each = static_cast<std::uint32_t>(data.meshes[1].data.indices.size() / 3);
    RtScene scene = ok(RtScene::create(device(), {.build_triangles_per_frame = each * 2 + 2}));
    const Probe* probe = nullptr;
    std::uint32_t frames = 0;
    for (std::uint32_t waiting = 1; waiting > 0; ++frames) {
        const RtFrame f = update(scene, data);
        waiting = f.stats.waiting_meshes;
        CHECK(f.stats.triangles_built <= each * 2 + 2);
        if (frames == 1) {
            // Only now can the third and fourth sphere be hit, so only now do they change the light.
            REQUIRE(f.changes.size() == 2);
            CHECK(f.changes[0].id == spheres[2]);
            CHECK(f.changes[0].kind == RtChangeKind::added);
        }
    }
    CHECK(frames == 3);
    static_cast<void>(probe);

    // Deforming meshes: the BLAS and the hit data move together, also while a pose waits.
    SceneData moving;
    const auto m = moving.material({});
    for (int i = 0; i < 2; ++i) moving.instance(moving.mesh(sphere(0.4f, 16), true), {m}, move({static_cast<float>(i) * 2, 0, 0}));
    RtScene bodies = ok(RtScene::create(device(), {.build_triangles_per_frame = each / 4}));
    while (update(bodies, moving).stats.waiting_meshes > 0) {}
    const Probe look(bodies);
    for (auto& g : moving.meshes) {
        for (Vec3& p : g.data.positions) p.y += 1;
        ++g.pose;
    }
    RtFrame f = update(bodies, moving);
    CHECK(f.stats.refitted == 1);
    CHECK(f.stats.waiting_poses == 1);
    REQUIRE(f.changes.size() == 1);
    CHECK(f.changes[0].kind == RtChangeKind::deformed);
    CHECK(f.changes[0].max.y == doctest::Approx(1.4));
    CHECK(f.changes[0].min.y == doctest::Approx(-0.4));
    auto found = look.trace({down(0.05f, 0.02f), down(2.05f, 0.02f)});
    CHECK(close(static_cast<double>(found[0].position[1]), 1.4, 0.02));
    CHECK(close(static_cast<double>(found[1].position[1]), 0.4, 0.02));
    f = update(bodies, moving);
    CHECK(f.stats.waiting_poses == 0);
    found = look.trace({down(2.05f, 0.02f)});
    CHECK(close(static_cast<double>(found[0].position[1]), 1.4, 0.02));
}

TEST_CASE("compaction frees memory and changes no hit") {
    SceneData data;
    data.instance(data.mesh(sphere(1, 128)), {data.material({})});
    RtScene scene = ok(RtScene::create(device()));
    update(scene, data);
    const Probe probe(scene);
    const auto rays = rays_through(2, 4000, 9);
    const auto before = probe.trace(rays);
    const std::uint64_t full = device().memory()[rhi::MemoryCategory::acceleration_structure].bytes;
    CHECK(update(scene, data).stats.compacted == 1);
    CHECK(update(scene, data).stats.compacted == 0);
    ok(device().wait_idle());
    const std::uint64_t reduced = device().memory()[rhi::MemoryCategory::acceleration_structure].bytes;
    MESSAGE("65,024 triangles: ", full, " bytes of acceleration structures, ", reduced, " after compaction");
    CHECK(reduced < full * 3 / 4);
    const auto after = probe.trace(rays);
    std::uint32_t different = 0;
    for (std::size_t i = 0; i < rays.size(); ++i) different += after[i].position[3] != before[i].position[3];
    CHECK(different == 0);
}

TEST_CASE("neighbours that show the same coloured mesh have its colours") {
    SceneData data;
    Mesh tile = floor_tile();
    tile.colors.assign(tile.positions.size(), {0.2f, 0.4f, 0.8f, 1});
    const std::uint64_t mesh = data.mesh(tile), material = data.material({.base_color = {1, 1, 1}});
    std::vector<Ray> rays;
    for (int i = 0; i < 40; ++i) {
        data.instance(mesh, {material}, move({static_cast<float>(2 * i), 0, 0}));
        rays.push_back(down(static_cast<float>(2 * i) + 0.1f, 0.1f));
    }
    const RtScene scene = make_scene(data);
    std::uint32_t wrong = 0;
    for (const Found& f : Probe(scene).trace(rays)) wrong += std::fabs(f.base_color[0] - 0.2f) < 1e-3f && std::fabs(f.base_color[1] - 0.4f) < 1e-3f && std::fabs(f.base_color[2] - 0.8f) < 1e-3f ? 0 : 1;
    CHECK(wrong == 0);
}

TEST_CASE("a mesh that must be rebuilt when it could be compacted") {
    // Each change makes the BLAS stale in the very update that learns its compacted size, and keeps the mesh's version.
    bool transparent = false, deforming = false;
    SUBCASE("a material becomes transparent") { transparent = true; }
    SUBCASE("a new pose without `deforming`") {}
    SUBCASE("a new pose and `deforming` from now on") { deforming = true; }
    SceneData data;
    data.instance(data.mesh(sphere(1, 32)), {data.material({})});
    RtScene scene = ok(RtScene::create(device()));
    CHECK(update(scene, data).stats.built == 1);  // waits for the GPU, so the next update knows the size
    if (transparent) data.materials[0].opacity = 0.25f;
    else {
        for (Vec3& p : data.meshes[0].data.positions) p.y += 1;
        ++data.meshes[0].pose;
        data.meshes[0].deforming = deforming;
    }
    const RtFrame f = update(scene, data);  // submits, which is where a stale handle is reported
    CHECK(f.stats.compacted == 0);
    CHECK(f.stats.built == 1);
    CHECK(f.stats.refitted == 0);
    // The new BLAS is compacted in its turn, unless it deforms.
    CHECK(update(scene, data).stats.compacted == (deforming ? 0 : 1));
    CHECK(update(scene, data).stats.compacted == 0);
    const Probe probe(scene);
    if (transparent) {
        // From inside, each ray meets the sphere once and is stopped by a quarter of it.
        constexpr std::uint32_t n = 20000;
        std::uint32_t stopped = 0;
        for (const Found& hit : probe.trace(rays_through(0.5f, n, 11))) stopped += hit.position[3] >= 0;
        CHECK(std::fabs(static_cast<double>(stopped) / n - 0.25) < 4 * std::sqrt(0.25 * 0.75 / n));
    } else {
        CHECK(close(static_cast<double>(probe.trace({down(0.05f, 0.02f)})[0].position[1]), 2, 0.01));
    }
    if (deforming) {
        for (Vec3& p : data.meshes[0].data.positions) p.y += 1;
        ++data.meshes[0].pose;
        CHECK(update(scene, data).stats.refitted == 1);
        CHECK(close(static_cast<double>(probe.trace({down(0.05f, 0.02f)})[0].position[1]), 3, 0.01));
    }
}

TEST_CASE("a deforming mesh that moves and becomes transparent at once") {
    SceneData data;
    data.instance(data.mesh(sphere(1, 32), true), {data.material({})});
    RtScene scene = make_scene(data);
    for (Vec3& p : data.meshes[0].data.positions) p.y += 1;
    ++data.meshes[0].pose;
    data.materials[0].opacity = 0.999f;
    const RtFrame f = update(scene, data);
    CHECK(f.stats.built == 1);  // which takes the new pose along
    CHECK(f.stats.refitted == 0);
    CHECK(close(static_cast<double>(Probe(scene).trace({down(0.05f, 0.02f)})[0].position[1]), 2, 0.01));
}

TEST_CASE("alpha tests, transparency and texture mips") {
    SceneData data;
    // Left half of the texture opaque, right half clear. Each mip has its own red value.
    constexpr std::uint32_t size = 64;
    std::vector<std::vector<std::uint8_t>> pixels;
    std::vector<RtMip> mips;
    for (std::uint32_t level = 0, w = size; w > 0; ++level, w /= 2) {
        auto& p = pixels.emplace_back();
        for (std::uint32_t y = 0; y < w; ++y)
            for (std::uint32_t x = 0; x < w; ++x) p.insert(p.end(), {static_cast<std::uint8_t>(level * 30), 255, 255, static_cast<std::uint8_t>(w > 1 ? (x < w / 2 ? 255 : 0) : 128)});
    }
    for (std::uint32_t level = 0; level < pixels.size(); ++level) mips.push_back({size >> level, size >> level, std::as_bytes(std::span(pixels[level]))});
    data.textures.push_back({.id = 900, .version = 1, .mips = mips});
    const auto tile = data.mesh(floor_tile());
    data.instance(tile, {data.material({.base_color = {1, 1, 1}, .alpha_cutoff = 0.5f, .base_color_texture = 900})});
    data.instance(tile, {data.material({.opacity = 0.3f})}, move({5, 0, 0}));
    data.instance(tile, {data.material({.base_color = {1, 1, 1}, .base_color_texture = 900})}, move({10, 0, 0}));
    const RtScene scene = make_scene(data);
    const Probe probe(scene);
    std::vector<Ray> rays;
    std::mt19937 random(3);
    std::uniform_real_distribution<float> at(-0.49f, 0.49f);
    constexpr std::uint32_t n = 20000;
    for (std::uint32_t i = 0; i < n; ++i) rays.push_back(down(at(random), at(random)));
    for (std::uint32_t i = 0; i < n; ++i) rays.push_back(down(5 + at(random), at(random)));
    const auto found = probe.trace(rays);
    std::uint32_t wrong = 0, stopped = 0, any = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        if (std::fabs(rays[i].origin.x) < 0.02f) continue;  // the filtered edge
        wrong += (found[i].position[3] >= 0) != (rays[i].origin.x < 0) || (found[i].any != 0) != (rays[i].origin.x < 0) || found[i].opaque_primitive == ~0u;
    }
    for (std::uint32_t i = n; i < 2 * n; ++i) {
        stopped += found[i].position[3] >= 0;
        any += found[i].any;
    }
    CHECK(wrong == 0);
    CHECK(std::fabs(static_cast<double>(stopped) / n - 0.3) < 4 * std::sqrt(0.3 * 0.7 / n));
    CHECK(any == stopped);

    // 64 texels per metre, so a cone as wide as 2^k texels reads mip k.
    for (const float level : {0.0f, 1.0f, 2.5f, 4.0f}) {
        const auto f = probe.trace({down(9.8f, 0.1f)}, std::exp2(level) / 64);
        CHECK(std::fabs(f[0].base_color[0] * 255 - level * 30) < 0.5f);
    }
}

TEST_CASE("invalid input is refused and changes nothing") {
    SceneData data;
    const auto tile = data.mesh(floor_tile()), grey = data.material({});
    data.instance(tile, {grey});
    RtScene scene = make_scene(data);
    SceneData bad = data;
    bad.objects[0].mesh = 77;
    bad.lights.push_back({.id = 5, .direction = {0, 0, -2}});
    auto list = ok(device().begin_commands());
    const Errors e = errors(scene.update(list, bad.input()));
    CHECK(has_path(e, "instances[0]"));
    CHECK(has_path(e, "lights[0]"));
    bad = data;
    bad.meshes[0].version = 2;
    bad.meshes[0].data.indices[0] = 99;
    CHECK(has_path(errors(scene.update(list, bad.input())), "meshes[0]"));
    CHECK(update(scene, data).changes.empty());
    // An empty scene is a scene.
    SceneData none;
    CHECK(update(scene, none).changes.size() == 1);
    CHECK(Probe(scene).trace({down(0, 0)})[0].position[3] < 0);
}

TEST_CASE("a sky in a texture of the caller looks the same to rays, and whoever samples it by a table is told that there is none") {
    SceneData data;
    data.add(floor_tile(), {});
    data.panorama(64, 32, [](Vec3 d) { return Vec3{100 + 90 * d.x, 100 + 90 * d.y, 3000.0f * (d.z > 0.9f ? 1.0f : 0.01f)}; });
    Texture mine = sky_texture(64, 32), other = sky_texture(64, 32);
    run([&](rhi::CommandList& c) { write_sky(c, mine, Use::none, data.sky_texels), write_sky(c, other, Use::none, data.sky_texels); });
    SceneData shared = data;
    shared.sky_texels.clear();
    shared.sky.handle = mine;

    RtScene copied = make_scene(data), direct = make_scene(shared);
    const SkyProbe probe(1000);
    const auto a = probe.look(copied), b = probe.look(direct);
    std::size_t differing = 0, unsampled = 0, silent = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        differing += std::memcmp(a[i].sky.data(), b[i].sky.data(), 3 * sizeof(float)) != 0;
        unsampled += !(a[i].sky[3] > 0 && a[i].sampled[3] > 0 && a[i].sampled[0] > 0 && std::isfinite(a[i].sampled[0]));
        silent += !(std::isnan(b[i].sky[3]) && std::isnan(b[i].sampled[0]) && std::isnan(b[i].sampled[1]) && std::isnan(b[i].sampled[2]) && std::isnan(b[i].sampled[3]));
    }
    CHECK(differing == 0);
    CHECK(unsampled == 0);
    CHECK(silent == 0);
    CHECK((ok(copied.view()).flags & kRtNoSkyTable) == 0);
    CHECK((ok(direct.view()).flags & kRtNoSkyTable) != 0);

    // The path tracer refuses it, also when the scene changes under its hands.
    const ReferenceSettings small{.width = 16, .height = 16};
    ReferenceTracer refused = make_tracer(direct), surprised = make_tracer(copied);
    CHECK(has_path(errors(refused.start(small, kView)), "sky"));
    ok(surprised.start(small, kView));
    CHECK(update(copied, shared).distant_light_changed);
    CHECK(has_path(errors(surprised.advance(1)), "sky"));
    CHECK(update(copied, data).distant_light_changed);
    ok(surprised.start(small, kView));
    ok(surprised.advance(1));

    CHECK_FALSE(update(direct, shared).distant_light_changed);
    ++shared.sky.version;
    CHECK(update(direct, shared).distant_light_changed);
    CHECK_FALSE(update(direct, shared).distant_light_changed);
    shared.sky.handle = other;
    CHECK(update(direct, shared).distant_light_changed);

    auto list = ok(device().begin_commands());
    SceneData bad = shared;
    bad.sky_texels = data.sky_texels;
    CHECK(has_path(errors(direct.update(list, bad.input())), "sky"));  // both
    bad = shared;
    bad.sky.width = 0;
    CHECK(has_path(errors(direct.update(list, bad.input())), "sky"));

    // Once the scene names it no longer, the texture may go.
    shared.uniform_sky(5);
    CHECK(update(direct, shared).distant_light_changed);
    mine = {}, other = {};
    for (const SkySeen& s : probe.look(direct)) REQUIRE(s.sky[0] == 5);
}

TEST_CASE("rays see a sky that changes every frame as it is in that frame, without anybody waiting") {
    SceneData data;
    data.add(floor_tile(), {});
    const Texture mine = sky_texture(256, 128);
    data.sky = {.kind = RtSky::Kind::panorama, .width = 256, .height = 128, .handle = mine};
    const SkyProbe probe(64);
    auto made = RtScene::create(device());
    RtScene scene = ok(std::move(made));
    constexpr std::uint32_t kFrames = 240;
    std::vector<Buffer> seen;
    std::deque<rhi::Submission> running;
    std::uint32_t untold = 0, false_alarms = 0;
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        // Every fourth frame keeps the sky. One submission writes it and the next one traces, as in the renderer.
        const bool changes = i % 4 != 3;
        if (changes) {
            const float value = static_cast<float>(i + 1);
            auto prepare = ok(device().begin_commands());
            write_sky(prepare, mine, i == 0 ? Use::none : Use::compute_read, std::vector<std::array<float, 4>>(std::size_t{256} * 128, {value, value, value, 1}));
            ++data.sky.version;
            ok(device().submit(std::move(prepare)));
        }
        auto list = ok(device().begin_commands());
        const RtFrame frame = ok(scene.update(list, data.input()));
        untold += changes && !frame.distant_light_changed;
        false_alarms += !changes && frame.distant_light_changed;
        seen.push_back(probe.output());
        probe.record(list, scene, seen.back());
        running.push_back(ok(device().submit(std::move(list))));
        if (running.size() > 2) {
            ok(device().wait(running.front()));
            running.pop_front();
        }
    }
    ok(device().wait(running.back()));
    CHECK(untold == 0);
    CHECK(false_alarms == 0);
    std::uint32_t wrong = 0;
    for (std::uint32_t i = 0; i < kFrames; ++i)
        for (const SkySeen& s : mapped<SkySeen>(seen[i])) wrong += s.sky[0] != static_cast<float>(i % 4 == 3 ? i : i + 1);
    CHECK(wrong == 0);
}

TEST_CASE("how much a sky in a texture of the caller changed is known only for its factor") {
    SceneData data;
    data.add(floor_tile(), {});
    const Texture mine = sky_texture(64, 32);
    const std::vector<std::array<float, 4>> texels(std::size_t{64} * 32, {100, 100, 100, 1});
    run([&](rhi::CommandList& c) { write_sky(c, mine, Use::none, texels); });
    data.sky = {.kind = RtSky::Kind::panorama, .width = 64, .height = 32, .handle = mine};
    RtScene scene = make_scene(data);
    CHECK(update(scene, data).sky_strength == 0);
    ++data.sky.version;
    CHECK(update(scene, data).sky_strength == 1);
    data.sky.radiance = {0.9f, 0.9f, 0.9f};
    CHECK(update(scene, data).sky_strength == doctest::Approx(0.1));
    data.uniform_sky(5);
    CHECK(update(scene, data).sky_strength == 1);
    CHECK(update(scene, data).sky_strength == 0);
}

TEST_CASE("an edited material tells how much light and how much opacity changed, whether it keeps its id or not") {
    for (const bool new_ids : {false, true}) {
        CAPTURE(new_ids);
        SceneData data;
        const auto shape = data.mesh(box({0, 0, 0}, {1, 1, 1}));
        data.instance(shape, {data.material({.opacity = 0.9f, .emissive = {100, 50, 0}})});
        data.instance(shape, {data.material({.opacity = 0.9f})}, move({3, 0, 0}));
        RtScene scene = make_scene(data);
        std::uint64_t fresh = 1000;
        const auto edit = [&](std::size_t object, const std::function<void(RtMaterial&)>& how) {
            std::uint64_t& used = data.objects[object].materials[0];
            RtMaterial& m = *std::ranges::find(data.materials, used, &RtMaterial::id);
            how(m);
            if (new_ids) used = m.id = fresh++;
            const RtFrame f = update(scene, data);
            REQUIRE(f.changes.size() == 1);
            CHECK(f.changes[0].kind == RtChangeKind::material);
            CHECK(f.changes[0].id == data.objects[object].id);
            return f.changes[0];
        };
        for (const std::size_t object : {0u, 1u}) {
            const RtChange painted = edit(object, [](RtMaterial& m) { m.base_color = {1, 0, 0}, m.roughness = 0.2f, m.metallic = 1; });
            CHECK(painted.strength == 0);
            CHECK(painted.opacity_before == painted.opacity_after);
        }
        CHECK(edit(0, [](RtMaterial& m) { m.emissive = {95, 47.5f, 0}; }).strength == doctest::Approx(0.05));
        const RtChange glow = edit(0, [](RtMaterial& m) { m.opacity = 0.3f; }), wall = edit(1, [](RtMaterial& m) { m.opacity = 0.3f; });
        CHECK(glow.strength == doctest::Approx(2.0 / 3));
        CHECK(wall.strength == 0);
        for (const RtChange& c : {glow, wall}) {
            CHECK(c.opacity_before == 0.9f);
            CHECK(c.opacity_after == 0.3f);
        }
        // What comes or goes is a change of light if it glows.
        for (const std::size_t object : {1u, 0u}) {
            const auto gone = data.objects[object];
            data.objects.erase(data.objects.begin() + static_cast<std::ptrdiff_t>(object));
            RtFrame f = update(scene, data);
            REQUIRE(f.changes.size() == 1);
            CHECK(f.changes[0].kind == RtChangeKind::removed);
            CHECK(f.changes[0].strength == (object == 0 ? 1 : 0));
            data.objects.insert(data.objects.begin() + static_cast<std::ptrdiff_t>(object), gone);
            f = update(scene, data);
            REQUIRE(f.changes.size() == 1);
            CHECK(f.changes[0].kind == RtChangeKind::added);
            CHECK(f.changes[0].strength == (object == 0 ? 1 : 0));
        }
    }
}

TEST_CASE("a glow that lights nothing any more is a full change of light") {
    SceneData data;
    const auto globe = data.add(box({0, 0, 0}, {1, 1, 1}), {.emissive = {100, 100, 100}});
    RtScene scene = make_scene(data);
    const auto strength = [&] {
        const RtFrame f = update(scene, data);
        REQUIRE(f.changes.size() == 1);
        CHECK(f.changes[0].id == globe);
        CHECK(f.changes[0].kind == RtChangeKind::material);
        return f.changes[0].strength;
    };
    data.materials.back().emissive_lights = false;
    CHECK(strength() == 1);
    data.materials.back().roughness = 0.3f;
    CHECK(strength() == 0);
    data.materials.back().emissive_lights = true;
    CHECK(strength() == 1);
    data.materials.back().opacity = 0.8f;
    update(scene, data);  // the mesh is built anew, since rays now test it
    data.materials.back().opacity = 0.4f;
    CHECK(strength() == doctest::Approx(0.5));  // half of what it sent out
    data.materials.back().opacity = 0;
    CHECK(strength() == 1);
}
