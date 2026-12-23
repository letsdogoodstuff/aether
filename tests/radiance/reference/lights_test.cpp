// Direct light on a Lambert plane against closed forms, by each way of sampling.
#include <cmath>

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
