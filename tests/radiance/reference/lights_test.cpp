// Direct light on a Lambert plane against closed forms, by each way of sampling.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>

#include "scenes.h"

using namespace test;
namespace {

using Sampling = ReferenceSettings::Sampling;
using D3 = std::array<double, 3>;
constexpr double kPi = std::numbers::pi;
constexpr float kAlbedo = 0.5f;

double dot(D3 a, D3 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
D3 cross(D3 a, D3 b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }

// Irradiance of a polygon of unit radiance above a horizontal plane (Lambert 1760).
double polygon(D3 p, std::vector<D3> corners) {
    double sum = 0;
    for (D3& c : corners) {
        for (std::size_t k = 0; k < 3; ++k) c[k] -= p[k];
        const double l = std::sqrt(dot(c, c));
        for (double& v : c) v /= l;
    }
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const D3 a = corners[i], b = corners[(i + 1) % corners.size()], c = cross(a, b);
        const double s = std::sqrt(dot(c, c));
        sum += std::atan2(s, dot(a, b)) * c[1] / s;
    }
    return std::fabs(sum) / 2;
}

// A plane at y = 0 seen from above by a parallel camera that covers 2 m; irradiance averaged over the same square.
struct Plane {
    SceneData data;
    Plane() { data.add(quad({0, 0, 0}, {20, 0, 0}, {0, 0, -20}), {.base_color = {kAlbedo, kAlbedo, kAlbedo}, .specular = 0}); }

    void check(const std::string& what, const std::function<double(D3)>& irradiance, std::vector<Sampling> ways, std::uint32_t samples) {
        constexpr int n = 128;
        double expected = 0;
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x) expected += irradiance({(x + 0.5) / n * 2 - 1, 0, (y + 0.5) / n * 2 - 1}) / (n * n);
        const RtScene scene = make_scene(data);
        ReferenceTracer tracer = make_tracer(scene);
        for (const Sampling way : ways) {
            const Render r{.settings = {.width = 64, .height = 64, .first_bounce = 1, .last_bounce = 1, .sampling = way},
                           .camera = {.transform = look({0, 0.5f, 0}, {0, 0, 0}, {0, 0, -1}), .orthographic = true, .ortho_height = 2}, .samples = samples};
            check_mean(what + ", " + std::string(name_of(way)), mean(render(tracer, r)), expected * static_cast<double>(kAlbedo) / kPi);
        }
    }
};
const std::vector<Sampling> kAll{Sampling::combined, Sampling::lights_only, Sampling::surfaces_only};

}  // namespace

TEST_CASE("point, sphere and spot lights") {
    const Vec3 at{0.7f, 1.6f, 0.3f};
    const auto inverse_square = [&](D3 p) {
        const D3 to{static_cast<double>(at.x) - p[0], static_cast<double>(at.y), static_cast<double>(at.z) - p[2]};
        return 100 * to[1] / std::pow(dot(to, to), 1.5);
    };
    Plane point;
    point.data.light({.type = RtLightType::point, .position = at, .intensity = 100});
    point.check("point, 100 cd", inverse_square, {Sampling::combined}, 64);
    // A uniform sphere lights like a point at its centre as long as all of it is above the horizon.
    for (const float radius : {0.02f, 0.8f}) {
        Plane ball;
        ball.data.light({.type = RtLightType::point, .position = at, .intensity = 100, .radius = radius});
        const std::vector<Sampling> practical{Sampling::combined, Sampling::lights_only};
        ball.check("sphere of radius " + std::to_string(radius).substr(0, 4), inverse_square, radius < 0.1f ? practical : kAll, 1024);
    }
    Plane spot;
    spot.data.light({.type = RtLightType::spot, .position = at, .direction = {0, -1, 0}, .intensity = 100, .cos_inner = 0.9f, .cos_outer = 0.7f});
    spot.check("spot", [&](D3 p) {
        const D3 to{static_cast<double>(at.x) - p[0], static_cast<double>(at.y), static_cast<double>(at.z) - p[2]};
        const double t = std::clamp((to[1] / std::sqrt(dot(to, to)) - 0.7) / 0.2, 0.0, 1.0);
        return inverse_square(p) * t * t * (3 - 2 * t);
    }, {Sampling::combined}, 64);
    Plane ranged;
    ranged.data.light({.type = RtLightType::point, .position = at, .intensity = 100, .range = 2.4f});
    ranged.check("point with a range", [&](D3 p) {
        const D3 to{static_cast<double>(at.x) - p[0], static_cast<double>(at.y), static_cast<double>(at.z) - p[2]};
        const double t = std::clamp((std::sqrt(dot(to, to)) / 2.4 - 0.75) / 0.25, 0.0, 1.0);
        return inverse_square(p) * (1 - t * t * (3 - 2 * t));
    }, {Sampling::combined}, 64);
}

TEST_CASE("rect lights and emissive triangles") {
    // Tilted, one-sided, with a second one that faces away.
    const float c = std::cos(0.4f), s = std::sin(0.4f);
    const Vec3 center{-0.5f, 1.2f, 0.2f}, right{c, s, 0}, up{0, 0, -1}, down{s, -c, 0};
    std::vector<D3> corners;
    for (const auto [a, b] : {std::pair{-0.45, -0.25}, {0.45, -0.25}, {0.45, 0.25}, {-0.45, 0.25}})
        corners.push_back({-0.5 + a * static_cast<double>(c), static_cast<double>(center.y) + a * static_cast<double>(s), static_cast<double>(center.z) - b});
    const auto expected = [&](D3 p) { return 700 * polygon(p, corners); };
    Plane rect;
    rect.data.light({.type = RtLightType::rect, .position = center, .direction = down, .right = right, .up = up, .intensity = 700, .half_width = 0.45f, .half_height = 0.25f});
    rect.data.light({.type = RtLightType::rect, .position = {1, 1, 0}, .direction = {0, 1, 0}, .intensity = 9000, .half_width = 0.3f, .half_height = 0.3f});
    rect.check("tilted rect light", expected, kAll, 1024);

    Plane mesh;
    mesh.data.add(quad(center, {right.x * 0.45f, right.y * 0.45f, 0}, {0, 0, 0.25f}), {.base_color = {0, 0, 0}, .emissive = {700, 700, 700}, .specular = 0});
    mesh.check("the same rect as emissive triangles", expected, kAll, 1024);

    // Hidden, black and dark emitters must cost nothing but samples, and a scaled instance must keep its radiance.
    Plane many;
    const auto glow = many.data.material({.base_color = {0, 0, 0}, .emissive = {700, 700, 700}, .specular = 0}), dim = many.data.material({.base_color = {0, 0, 0}, .emissive = {1, 1, 1}, .specular = 0});
    many.data.instance(many.data.mesh(quad({0, 0, 0}, {1, 0, 0}, {0, 0, 1})), {glow}, compose(center, quat_from_euler(0, 0, 0.4f), {0.45f, 1, 0.25f}));
    many.data.instance(many.data.mesh(sphere(0.3f, 12)), {dim}, move({0, -5, 0}));
    many.check("scaled instance among others", expected, kAll, 1024);
}

TEST_CASE("a glowing surface that lets light through lights as much as it shows") {
    const std::vector<D3> corners{{-0.6, 1, -0.3}, {0.4, 1, -0.3}, {0.4, 1, 0.5}, {-0.6, 1, 0.5}}, left{{-0.6, 1, -0.3}, {-0.1, 1, -0.3}, {-0.1, 1, 0.5}, {-0.6, 1, 0.5}};
    const Mesh sheet = quad({-0.1f, 1, 0.1f}, {0.5f, 0, 0}, {0, 0, -0.4f});
    const RtMaterial glow{.base_color = {0, 0, 0}, .emissive = {700, 700, 700}, .specular = 0};
    // The left half is there, the right half is clear.
    std::vector<std::uint8_t> texels;
    constexpr std::uint32_t size = 64;
    for (std::uint32_t i = 0; i < size * size; ++i) texels.insert(texels.end(), {0, 0, 0, static_cast<std::uint8_t>(i % size < size / 2 ? 255 : 0)});
    const auto add_texture = [&](Plane& p) { p.data.textures.push_back({.id = 900, .version = 1, .mips = {{size, size, std::as_bytes(std::span(texels))}}, .address = rhi::AddressMode::clamp}); };

    Plane half;
    RtMaterial m = glow;
    m.opacity = 0.5f;
    half.data.add(sheet, m);
    half.check("opacity 0.5", [&](D3 p) { return 350 * polygon(p, corners); }, kAll, 1024);

    Plane blended;
    add_texture(blended);
    m.opacity = 0.9999f, m.base_color_texture = 900;
    blended.data.add(sheet, m);
    blended.check("half of it clear, by texture", [&](D3 p) { return 700 * 0.9999 * polygon(p, left); }, kAll, 1024);

    Plane cut;
    add_texture(cut);
    m.opacity = 1, m.alpha_cutoff = 0.5f;
    cut.data.add(sheet, m);
    cut.check("half of it cut out", [&](D3 p) { return 700 * polygon(p, left); }, kAll, 1024);

    // Beside an opaque one: each must be chosen, and weighed, by what it sends out.
    Plane both;
    m = glow, m.opacity = 0.1f;
    both.data.add(sheet, m);
    both.data.add(quad({0.7f, 0.8f, -0.4f}, {0.2f, 0, 0}, {0, 0, -0.2f}), glow);
    const std::vector<D3> other{{0.5, 0.8, -0.6}, {0.9, 0.8, -0.6}, {0.9, 0.8, -0.2}, {0.5, 0.8, -0.2}};
    both.check("opacity 0.1 beside an opaque one", [&](D3 p) { return 70 * polygon(p, corners) + 700 * polygon(p, other); }, kAll, 2048);
}

TEST_CASE("the glowing parts of a figure light as they show, wherever their bone takes them and however large it makes them") {
    // On one bone: a dark body, two plates that rays are sent to, one that only rays by chance find, as if it bent, and one that is
    // hidden, so all of its corners are one point.
    const std::array plates{quad({0, 3, 0}, {0.2f, 0, 0}, {0, 0, -0.2f}), quad({-0.5f, 1, 0.1f}, {0.25f, 0, 0}, {0, 0, -0.2f}), quad({0.45f, 1.1f, -0.2f}, {0.15f, 0, 0}, {0, 0, -0.3f}),
                            quad({0.05f, 1.05f, 0.5f}, {0.1f, 0, 0}, {0, 0, -0.1f}), quad({0, 1, 0}, {0, 0, 0}, {0, 0, 0})};
    std::vector<std::vector<Vec3>> rest;
    for (const Mesh& m : plates) {
        auto& corners = rest.emplace_back();
        for (const std::uint32_t i : m.indices) corners.push_back(m.positions[i]);
    }
    constexpr std::uint32_t kVertices = 4, kIndices = 6, kWords = kVertices * 6 + kIndices;  // positions, normal and uv, indices
    SceneData floor;
    floor.add(quad({0, 0, 0}, {20, 0, 0}, {0, 0, -20}), {.base_color = {kAlbedo, kAlbedo, kAlbedo}, .specular = 0});
    const auto body = floor.material({.specular = 0}), glow = floor.material({.base_color = {0, 0, 0}, .emissive = {700, 700, 700}, .specular = 0});
    const std::array materials{body, glow, glow, glow, glow};
    const auto buffer = ok(device().create_buffer({.size = plates.size() * kWords * 4, .label = "posed"}));
    const Mat4 stands = compose({0.05f, 0.02f, -0.05f}, quat_from_euler(0, 0.2f, 0), {1, 1, 1});
    RtScene scene = ok(RtScene::create(device()));
    std::uint64_t pose = 0;
    bool there = true;
    const auto show = [&](const Mat4& bone) {
        std::vector<std::uint32_t> words;
        std::vector<RtPosedGeometry> geometries;
        for (std::size_t g = 0; g < plates.size(); ++g) {
            const auto first = static_cast<std::uint32_t>(words.size());
            for (const Vec3& at : plates[g].positions)
                for (const Vec3 v = transform_point(bone, at); const float x : {v.x, v.y, v.z}) words.push_back(std::bit_cast<std::uint32_t>(x));
            words.resize(first + kVertices * 6);
            words.insert(words.end(), plates[g].indices.begin(), plates[g].indices.end());
            geometries.push_back({.positions = first, .previous = first, .attributes = first + kVertices * 3, .vertex_count = kVertices, .indices = first + kVertices * 6, .index_count = kIndices});
            if (g == 1 || g == 2) geometries.back().rest = rest[g], geometries.back().bone = bone;
        }
        RtSceneInput in = floor.input();
        std::vector<RtMesh> meshes(in.meshes.begin(), in.meshes.end());
        std::vector<RtInstance> instances(in.instances.begin(), in.instances.end());
        if (there) {
            meshes.push_back({.id = 500, .version = 1, .pose = ++pose, .deforming = true, .posed = {.buffer = buffer, .geometries = geometries, .min = {-9, -9, -9}, .max = {9, 9, 9}}});
            instances.push_back({.id = 500, .mesh = 500, .materials = materials, .transform = stands});
        }
        in.meshes = meshes, in.instances = instances;
        RtFrame f;
        run([&](rhi::CommandList& c) {
            using rhi::Use;
            c.barrier(Use::accel_input | Use::compute_read, Use::copy_write);
            c.update_buffer(buffer, 0, std::as_bytes(std::span(words)));
            c.barrier(Use::copy_write, Use::accel_input | Use::compute_read);
            f = ok(scene.update(c, in));
        });
        return f;
    };
    const Mat4 moved = compose({0.2f, 0.15f, -0.1f}, quat_from_euler(0.3f, 0.2f, -0.25f), {1, 1, 1});
    RtFrame first = show({});
    CHECK(first.stats.emissive_triangles == 4);
    ReferenceTracer tracer = make_tracer(scene);
    Mat4 was;
    for (const auto& [what, bone] : {std::pair<std::string, Mat4>{"at rest", {}}, {"moved and turned", moved}, {"twice as large", compose({0, -0.4f, 0}, {}, {2, 2, 2})},
                                     {"stretched", compose({0.1f, 0, 0}, quat_from_euler(0, 0.5f, 0), {1.5f, 1, 0.6f})}, {"back", {}}}) {
        if (what != "at rest") {
            const RtFrame f = show(bone);
            REQUIRE(f.changes.size() == 1);
            CHECK(f.changes[0].strength == 0);
            CHECK(f.stats.emissive_triangles == 4);
            // The first corners of the triangles tell how far.
            double far = 0;
            for (const std::size_t g : {1u, 2u})
                for (const std::size_t i : {0u, 3u}) {
                    const Vec3 a = transform_point(was, rest[g][i]), b = transform_point(bone, rest[g][i]);
                    far = std::max(far, std::hypot(static_cast<double>(a.x - b.x), static_cast<double>(a.y - b.y), static_cast<double>(a.z - b.z)));
                }
            CHECK(static_cast<double>(f.changes[0].glow_moved) == doctest::Approx(far).epsilon(1e-3));
        }
        was = bone;
        std::array<std::vector<D3>, 3> shapes;
        for (std::size_t g = 1; g <= 3; ++g)
            for (const Vec3& at : plates[g].positions) {
                const Vec3 v = transform_point(stands * bone, at);
                shapes[g - 1].push_back({static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)});
            }
        constexpr int n = 128;
        std::array<double, 3> each{};
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x)
                for (std::size_t g = 0; g < 3; ++g) each[g] += 700 * polygon({(x + 0.5) / n * 2 - 1, 0, (y + 0.5) / n * 2 - 1}, shapes[g]) / (n * n);
        for (const Sampling way : kAll) {
            const Render r{.settings = {.width = 64, .height = 64, .first_bounce = 1, .last_bounce = 1, .sampling = way},
                           .camera = {.transform = look({0, 0.5f, 0}, {0, 0, 0}, {0, 0, -1}), .orthographic = true, .ortho_height = 2}, .samples = 2048};
            check_mean(what + ", " + std::string(name_of(way)), mean(render(tracer, r)), (each[0] + each[1] + (way == Sampling::lights_only ? 0 : each[2])) * static_cast<double>(kAlbedo) / kPi);
        }
    }
    there = false;
    RtFrame gone = show({});
    REQUIRE(gone.changes.size() == 1);
    CHECK(gone.changes[0].strength == 1);
    CHECK(gone.stats.emissive_triangles == 0);
    there = true;
    const RtFrame again = show({});
    REQUIRE(again.changes.size() == 1);
    CHECK(again.changes[0].strength == 1);
    CHECK(again.stats.emissive_triangles == 4);
}

TEST_CASE("sun and sky") {
    const float elevation = 0.9f;
    const Vec3 down{-std::cos(elevation), -std::sin(elevation), 0};
    const double sine = std::sin(static_cast<double>(elevation));
    for (const float radius : {0.0f, 0.00465f, 0.2f}) {
        Plane sun;
        sun.data.light({.type = RtLightType::directional, .direction = down, .intensity = 1000, .radius = radius});
        std::vector<Sampling> ways{Sampling::combined};
        if (radius > 0) ways.push_back(Sampling::lights_only);
        if (radius > 0.1f) ways.push_back(Sampling::surfaces_only);
        sun.check("sun of angular radius " + std::to_string(radius).substr(0, 6), [&](D3) { return 1000 * sine; }, ways, 1024);
    }
    Plane uniform;
    uniform.data.uniform_sky(50);
    uniform.check("uniform sky", [](D3) { return 50 * kPi; }, kAll, 256);
    Plane gradient;
    gradient.data.panorama(256, 128, [](Vec3 d) { const float l = d.y > 0 ? 10 + 90 * d.y : 0; return Vec3{l, l, l}; });
    gradient.check("panorama 10 + 90 sin(elevation)", [](D3) { return 10 * kPi + 90 * 2 * kPi / 3; }, kAll, 1024);
    // One bright texel at 45 degrees: its solid angle and place are known.
    Plane spot;
    spot.data.panorama(256, 128, [](Vec3 d) { const float l = std::fabs(d.y - 0.7f) < 0.01f && std::fabs(d.x) < 0.01f && d.z < 0 ? 1e5f : 0.0f; return Vec3{l, l, l}; });
    double lit = 0;
    for (std::size_t i = 0; i < spot.data.sky_texels.size(); ++i) {
        // Filtering spreads a texel as a tent over its neighbours; integrate that numerically.
        if (spot.data.sky_texels[i][0] == 0) continue;
        const double y = static_cast<double>(i / 256);
        for (int a = 0; a < 64; ++a)
            for (int b = 0; b < 64; ++b) {
                const double u = (a + 0.5) / 32 - 1, v = (b + 0.5) / 32 - 1, theta = (y + 0.5 + v) / 128 * kPi;
                lit += 1e5 * (1 - std::fabs(u)) * (1 - std::fabs(v)) * std::sin(theta) * std::cos(theta) * (2 * kPi / 256) * (kPi / 128) / (32 * 32);
            }
    }
    REQUIRE(lit > 0);
    spot.check("panorama with one bright spot", [&](D3) { return lit; }, {Sampling::combined, Sampling::lights_only}, 1024);
}

TEST_CASE("surfaces do not shade themselves, whatever their size and place") {
    // Direct light only: in a white furnace a ray that hits its own surface bounces on and loses nothing, so it cannot tell.
    std::uint32_t cases = 0;
    for (const bool solid : {false, true})
        for (const float half : {0.01f, 1.0f, 60.0f, 1000.0f})
            for (const float place : {0.3f * std::min(half, 1.0f), 0.4f * half})
                for (const float height : {0.0f, 0.03f, -0.05f, 0.4f, 3.0f, 700.0f}) {
                    Mesh mesh = solid ? box({-half, -0.45f * half, -half}, {half, 0, half}) : quad({0, 0, 0}, {half, 0, 0}, {0, 0, -half});
                    // Placed by the vertices and by the instance, which round differently.
                    const bool baked = cases++ % 2 == 0;
                    if (baked) for (Vec3& p : mesh.positions) p.y += height;
                    SceneData data;
                    data.add(std::move(mesh), {.base_color = {1, 1, 1}, .specular = 0}, move({0, baked ? 0 : height, 0}));
                    data.uniform_sky(100);
                    const float size = 0.1f * half < 0.5f ? 0.1f * half : 0.5f;
                    const Render r{.settings = {.width = 64, .height = 64, .first_bounce = 1, .last_bounce = 1},
                                   .camera = {.transform = look({place, height + 1, place * 0.7f}, {place, height, place * 0.7f}, {0, 0, -1}), .orthographic = true, .ortho_height = size}, .samples = 256};
                    const double value = mean(render(data, r)).value;
                    INFO((solid ? "box" : "quad"), ", half size ", half, ", height ", height, ", at ", place);
                    CHECK(close(value, 100, 1e-5));
                }
}

TEST_CASE("a surface that only looks bright is seen, also in mirrors, and lights nothing") {
    SceneData data;
    data.add(box({-2, -2, -2}, {2, 2, 2}, true), {.base_color = {0.5f, 0.5f, 0.5f}, .specular = 0});
    const auto glass = data.material({.base_color = {0, 0, 0}, .emissive = {100, 100, 100}, .emissive_lights = false, .specular = 0});
    data.instance(data.mesh(sphere(0.3f, 32)), {glass}, move({0, 0.2f, 0}));
    const auto floor = data.add(quad({0, -1, 0}, {0, 0, 1.5f}, {1.5f, 0, 0}), {.base_color = {1, 1, 1}, .roughness = 0.02f, .metallic = 1});
    RtScene scene = make_scene(data);
    ReferenceTracer tracer = make_tracer(scene);
    const Render r{.settings = {.width = 96, .height = 96}, .camera = {.transform = look({0, 0.6f, 1.9f}, {0, -0.4f, 0}), .fov_y = 1.3f}, .samples = 256};
    const auto brightest = [](const std::vector<ReferenceImage::Rgb>& layer) {
        double most = 0;
        for (const auto& c : layer) most = std::max<double>(most, luminance(c));
        return most;
    };
    CHECK(floor != 0);
    CHECK(ok(scene.view()).emissive_count == 0);
    const ReferenceImage only_seen = render(tracer, r);
    CHECK(brightest(only_seen.emission) == doctest::Approx(100).epsilon(1e-3));
    CHECK(brightest(only_seen.direct_specular) == doctest::Approx(100).epsilon(0.05));  // in the mirror
    CHECK(brightest(only_seen.direct_diffuse) == 0);
    CHECK(brightest(only_seen.indirect_diffuse) == 0);  // nor by way of the mirror
    CHECK(brightest(only_seen.indirect_specular) == 0);

    // Rough surfaces do not mirror it: the highlight of the lamp that it belongs to stands for it.
    const auto mirrored = [&](float roughness) {
        for (RtMaterial& m : data.materials)
            if (m.metallic == 1) m.roughness = roughness;
        update(scene, data);
        double sum = 0;
        for (const auto& c : render(tracer, r).direct_specular) sum += luminance(c);
        return sum;
    };
    const double smooth = mirrored(0.02f), half = mirrored(0.425f), rough = mirrored(0.5f);
    MESSAGE("mirrored glow at roughness 0.425 over that at 0.02: ", half / smooth, ", at 0.5: ", rough / smooth);
    CHECK(half > 0.25 * smooth);
    CHECK(half < 0.75 * smooth);
    CHECK(rough == 0);
    mirrored(0.02f);

    // Changed in place, it is a light like any other.
    for (RtMaterial& m : data.materials)
        if (m.id == glass) m.emissive_lights = true;
    update(scene, data);
    CHECK(ok(scene.view()).emissive_count > 0);
    const ReferenceImage lights = render(tracer, r);
    CHECK(brightest(lights.emission) == doctest::Approx(100).epsilon(1e-3));
    CHECK(brightest(lights.direct_diffuse) > 1);
    CHECK(brightest(lights.indirect_diffuse) > 0.1);
}

// How much a lamp's glass adds to what its own light does: a floor 1 m below a lamp of 1500 lm in a glass sphere of 0.42 m.
TEST_CASE("a lamp shines through what casts no shadow, and through nothing else") {
    struct Around { const char* what; bool sphere, casts_shadows, lights; };
    std::array<ReferenceImage, 4> images;
    constexpr std::array<Around, 4> kCases{{{"nothing", false, false, false}, {"its glass", true, false, false}, {"a sphere that casts shadows", true, true, false}, {"a sphere that lights", true, false, true}}};
    for (std::size_t i = 0; i < kCases.size(); ++i) {
        SceneData data;
        data.add(quad({0, 0, 0}, {20, 0, 0}, {0, 0, -20}), {.base_color = {0.5f, 0.5f, 0.5f}, .roughness = 0.3f});
        data.light({.type = RtLightType::point, .position = {0, 1.21f, 0}, .intensity = 100, .radius = 0.1f});
        data.uniform_sky(20);
        if (kCases[i].sphere) {
            data.add(sphere(0.21f, 32), {.base_color = {0, 0, 0}, .emissive = {850, 850, 850}, .emissive_lights = kCases[i].lights, .specular = 0}, move({0, 1.21f, 0}));
            data.objects.back().cast_shadows = kCases[i].casts_shadows;
        }
        const Render r{.settings = {.width = 32, .height = 32, .first_bounce = 1, .last_bounce = 1}, .camera = {.transform = look({1.5f, 1.5f, 0}, {0.67f, 0, 0}), .fov_y = 0.3f}, .samples = 1024};
        images[i] = render(data, r);
    }
    const auto average = [](const std::vector<ReferenceImage::Rgb>& layer) {
        double sum = 0;
        for (const auto& c : layer) sum += luminance(c);
        return sum / static_cast<double>(layer.size());
    };
    const auto light = [&](std::size_t i) { return std::array{average(images[i].analytic_diffuse), average(images[i].analytic_specular)}; };
    const auto sky = [&](std::size_t i) { return average(images[i].direct_diffuse) - light(i)[0]; };
    const auto free = light(0), glass = light(1);
    MESSAGE("the lamp alone: ", free[0], " and ", free[1], ", in its glass: ", glass[0], " and ", glass[1]);
    CHECK(free[0] > 1);
    for (const std::size_t i : {1u, 3u}) {
        CAPTURE(kCases[i].what);
        CHECK(std::fabs(light(i)[0] / free[0] - 1) < 0.01);
        CHECK(std::fabs(light(i)[1] / free[1] - 1) < 0.02);  // by both ways to sample it, or a part would be missing
    }
    MESSAGE("light of the sky: ", sky(0), ", behind the glass ", sky(1), ", behind a sphere that casts shadows ", sky(2));
    CHECK(sky(1) < 0.995 * sky(0));  // only the lamp shines through
    CHECK(std::fabs(sky(1) / sky(2) - 1) < 0.001);
    CHECK(light(2)[0] == 0);
    CHECK(light(2)[1] == 0);
}

TEST_CASE("measure: glass around a lamp" * doctest::skip()) {
    for (const auto& [what, metallic] : {std::pair{"rough metal", 1.0f}, {"plastic", 0.0f}})
        for (const float roughness : {0.1f, 0.3f, 0.5f, 0.8f}) {
            std::array<double, 3> light{};
            for (int glass = 0; glass < 3; ++glass) {  // none, only seen, a light
                SceneData data;
                data.add(quad({0, 0, 0}, {20, 0, 0}, {0, 0, -20}), {.base_color = {0.5f, 0.5f, 0.5f}, .roughness = roughness, .metallic = metallic});
                data.light({.type = RtLightType::point, .position = {0, 1.21f, 0}, .intensity = static_cast<float>(1500 / (4 * kPi)), .radius = 0.05f});
                if (glass > 0) {
                    data.add(sphere(0.21f, 48), {.base_color = {0, 0, 0}, .emissive = {850, 850, 850}, .emissive_lights = glass == 2, .specular = 0}, move({0, 1.21f, 0}));
                    data.objects.back().cast_shadows = false;
                }
                // From beside it, at 45 degrees onto the place where it is mirrored.
                const Render r{.settings = {.width = 64, .height = 64, .first_bounce = 1}, .camera = {.transform = look({1.5f, 1.5f, 0}, {0.67f, 0, 0}), .fov_y = 0.1f}, .samples = 1024};
                light[static_cast<std::size_t>(glass)] = mean(render(data, r)).value;
            }
            std::printf("  %-12s roughness %.1f: %8.2f nits by the light alone, with glass that is only seen x %.2f, with glass that lights x %.2f\n", what, static_cast<double>(roughness), light[0], light[1] / light[0], light[2] / light[0]);
        }
}
