// The sky against published numbers and against itself.
#include <cmath>
#include <format>
#include <numbers>

#include "gpu.h"

using namespace test;

namespace {
double luminance(Vec3 c) { return static_cast<double>(0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z); }
std::string sun_at(double elevation) { return std::format(R"({{"rotation":{{"deg":[{},0,0]}}}})", -elevation); }
}  // namespace

TEST_CASE("sky light relative to sunlight is that of a clear sky") {
    // IES clear sky (Gillette, Treado): horizontal diffuse 0.8 + 15.5 sqrt(sin e) klx, direct normal 127.5 exp(-0.21 / sin e) klx.
    for (const int elevation : {90, 60, 40, 20}) {
        Stage s;
        const std::string turn = sun_at(elevation);
        s.add({{"DirectionalLight", R"({"cast_shadows":false,"lux":100000})"}, {"Transform", turn}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", R"({"base_color":[1,1,1],"roughness":1})"}});
        const auto scene = s.extract();
        const auto r = draw(scene, look({0, 5, 0}, {0, 0, 0.01f}), {Buffer::direct, Buffer::indirect, Buffer::albedo}, [](auto& q) { q.settings.ambient_occlusion = false; });
        const double e = elevation * 0.01745329252;
        const double expected = (0.8 + 15.5 * std::sqrt(std::sin(e))) / (127.5 * std::exp(-0.21 / std::sin(e)) * std::sin(e));
        const Vec3 sky = mean(r.images[1], 128, 128, 3), sun = mean(r.images[0], 128, 128, 3);
        const double found = luminance(sky) / luminance(sun);
        const auto up = draw(scene, look({0, 5, 0}, {0, 50, 0.01f}), {Buffer::hdr}), low = draw(scene, look({0, 5, 0}, {10, 5 + 10 * std::tan(0.0349f), 0}), {Buffer::hdr}),
                   under = draw(scene, look({0, 600, 0}, {4000, 590, 0}, 10), {Buffer::hdr});
        const Vec3 z = pixel(up.images[0], 128, 128), h = pixel(low.images[0], 128, 128), g = pixel(under.images[0], 128, 250);
        MESSAGE(elevation, " degrees: ", found, " IES ", expected, "; sky/sun rgb ", sky.x / sun.x, " ", sky.y / sun.y, " ", sky.z / sun.z, "; zenith ", z.x, " ", z.y, " ", z.z, "; 2 degrees up ",
                h.x, " ", h.y, " ", h.z, "; ground ", g.x, " ", g.y, " ", g.z);
        CHECK(relative(found, expected) < 0.10);
        if (elevation == 40) {
            // Zenith and 2 degrees above the horizon, across from the sun, as tests/render/sky_reference.py prints them.
            for (const auto& [seen, reference] : {std::pair(z, Vec3{1072, 1808, 4026}), std::pair(h, Vec3{4839, 5854, 7412})}) {
                CHECK(relative(static_cast<double>(seen.x), static_cast<double>(reference.x)) < 0.05);
                CHECK(relative(static_cast<double>(seen.y), static_cast<double>(reference.y)) < 0.05);
                CHECK(relative(static_cast<double>(seen.z), static_cast<double>(reference.z)) < 0.05);
            }
        }
    }
}

TEST_CASE("a mirror shows the sky it reflects") {
    Stage s;
    const std::string turn = sun_at(35);
    s.add({{"DirectionalLight", "{}"}, {"Transform", turn}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[0.5,1,0.5]})"}, {"Material", R"({"base_color":[1,1,1],"metallic":1,"roughness":0})"}});
    const auto scene = s.extract();
    for (const float height : {0.3f, 1.0f, 3.0f}) {
        // Down onto the mirror, and up along the reflected direction.
        const auto down = draw(scene, look({0, height, 1}, {0, 0, 0}, 2), {Buffer::indirect}, [](auto& q) { q.settings.ambient_occlusion = false; });
        const auto up = draw(scene, look({0, 5, 0}, {0, 5 + height, -1}, 2), {Buffer::hdr});
        const Vec3 a = mean(down.images[0], 128, 128, 2), b = mean(up.images[0], 128, 128, 2);
        CHECK(relative(static_cast<double>(a.x), static_cast<double>(b.x)) < 0.02);
        CHECK(relative(static_cast<double>(a.y), static_cast<double>(b.y)) < 0.02);
        CHECK(relative(static_cast<double>(a.z), static_cast<double>(b.z)) < 0.02);
    }
}

namespace {
// Light on level ground in lux, from the sky or directly from the sun. The difference between white and black leaves the
// diffuse part, which is the same share of any light.
struct OnGround { double sky, sun; };
OnGround on_ground(double elevation, std::string_view sky = {}) {
    Vec3 lit[2][2];
    for (const int white : {0, 1}) {
        Stage s;
        const std::string turn = sun_at(elevation);
        s.add({{"DirectionalLight", R"({"cast_shadows":false,"lux":100000})"}, {"Transform", turn}});
        if (!sky.empty()) s.add({{"SkyLight", sky}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", white ? R"({"base_color":[1,1,1],"roughness":1})" : R"({"base_color":[0,0,0],"roughness":1})"}});
        const auto r = draw(s.extract(), look({0, 5, 0}, {0, 0, 0}, 2), {Buffer::indirect, Buffer::direct}, [](auto& q) { q.width = q.height = 32; q.ev100 = {}; q.settings.ambient_occlusion = false; });
        for (const std::size_t i : {0u, 1u}) lit[white][i] = pixel(r.images[i], 16, 16);
    }
    constexpr double kShare = 0.9487;  // what the coat leaves for the base, from straight above; light_test.cpp has the formulas
    const auto lux = [&](std::size_t i) { return (luminance(lit[1][i]) - luminance(lit[0][i])) * std::numbers::pi / kShare; };
    return {lux(0), lux(1)};
}
}  // namespace

TEST_CASE("light falls as published while the sun goes down, without jumps") {
    // Janiczek and DeYoung, Computer Programs for Sun and Moon Illuminance, USNO Circular 171 (1987), routine ATMOS: light on
    // level ground under an average clear sky down to nautical twilight, from measurements by Jones and Condit and by Brown.
    const auto published = [](double elevation) {
        const double h = elevation * std::numbers::pi / 180, u = std::sin(h), x = 753.66156, z = std::asin(x * std::cos(h) / (x + 1));
        const double air = x * (std::cos(z) - u) + std::cos(z);
        return (std::exp(-0.21 * air) * u + 0.0289 * std::exp(-0.042 * air) * (1 + (elevation + 90) * u / 57.29577951)) / std::exp(-0.21) * 100000;
    };
    std::vector<double> elevations;
    for (double e = 60; e > 3; e -= 1) elevations.push_back(e);
    for (double e = 3; e > -2; e -= 0.25) elevations.push_back(e);
    for (double e = -2; e >= -12; e -= 0.5) elevations.push_back(e);
    double last_sun = 1e9, last_red = 0, last_sky = 1e9, last_ev = 99, last = 61;
    for (const double e : elevations) {
        CAPTURE(e);
        Stage s;
        const std::string turn = sun_at(e);
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", turn}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", R"({"base_color":[0.2,0.2,0.2],"roughness":1})"}});
        const auto scene = s.extract();
        const render::RenderLight& sun = *scene->sun();
        const double sun_lux = luminance(sun.color) * static_cast<double>(sun.intensity);
        const OnGround light = on_ground(e);
        // Away from the sun: its glow would come into view as it sinks.
        const double ev = static_cast<double>(draw(scene, look({0, 2, 0}, {0, 1.5f, -5}), {Buffer::final}, [](auto& q) { q.ev100 = {}; }).ev100);
        if (e > 5 ? std::fmod(e, 10) == 0 : std::fmod(e, 2) == 0)
            MESSAGE(e, " degrees: sun ", sun_lux, " lx (", sun.color.x, " ", sun.color.y, " ", sun.color.z, "), sky on level ground ", light.sky, " lx, both ", light.sky + light.sun, ", published ", published(e), ", EV100 ", ev);

        if (e > -0.58) {  // the lower edge of the sky, 0.32 degrees below level, and half a sun
            CHECK(sun_lux < last_sun);
            CHECK(static_cast<double>(sun.color.x / sun.color.y) > last_red);
            last_red = static_cast<double>(sun.color.x / sun.color.y);
        } else if (e < -0.6) {
            CHECK(sun_lux == 0);
            CHECK(light.sun == 0);
        }
        CHECK(light.sky < last_sky);
        CHECK((ev < last_ev || ev == -3));  // where the range of automatic exposure ends
        // The published light falls by at most 0.48 decades or 1.6 stops per degree.
        if (last < 61) {
            CHECK(std::log10(last_sky / light.sky) < 0.6 * (last - e));
            CHECK(last_ev - ev < 2.2 * (last - e));
        }
        // The published sky has up to 70 % clouds and more haze, so ours is brighter. The bounds are set just above what was
        // measured: 1.20 at 20 degrees, 1.35 at 10, and at most 2.06, at -4, which is the light of 0.7 degrees more sun.
        CHECK((light.sky + light.sun) / published(e) > 0.9);
        CHECK((light.sky + light.sun) / published(e) < (e >= 20 ? 1.25 : e >= 10 ? 1.4 : 2.1));
        last_sun = sun_lux, last_sky = light.sky, last_ev = ev, last = e;
    }
}

TEST_CASE("the sun's colour is that of the spectral calculation") {
    // tests/render/sky_reference.py, relative to a sun overhead.
    for (const auto& [e, expected] : {std::pair(60.0, Vec3{0.9777f, 0.9693f, 0.9489f}), std::pair(20.0, Vec3{0.7592f, 0.6801f, 0.5233f}), std::pair(5.0, Vec3{0.2669f, 0.1498f, 0.0359f}), std::pair(2.0, Vec3{0.0668f, 0.0204f, 0})}) {
        CAPTURE(e);
        Stage s;
        const std::string turn = sun_at(e);
        s.add({{"DirectionalLight", R"({"lux":100000,"color":[1,1,1]})"}, {"Transform", turn}});
        const Vec3 c = s.extract()->sun()->color;
        CHECK(std::fabs(c.x - expected.x) < 0.01f);
        CHECK(std::fabs(c.y - expected.y) < 0.01f);
        CHECK(std::fabs(c.z - expected.z) < 0.01f);
    }
}

TEST_CASE("a SkyLight scales the computed sky, or puts a uniform one in its place") {
    // As it comes, it changes nothing at all.
    for (const double e : {60.0, 5.0, -6.0}) {
        const auto drawn = [&](const char* sky) {
            Stage s;
            const std::string turn = sun_at(e);
            s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", turn}});
            if (sky != nullptr) s.add({{"SkyLight", sky}});
            s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Material", R"({"roughness":0.3})"}});
            const auto scene = s.extract();
            CHECK(scene->issues.empty());
            return draw(scene, look({0, 1, 4}, {0, 0.5f, 0}, 60), {Buffer::hdr}, [](auto& q) { q.width = q.height = 64; q.ev100 = {}; }).images[0].values;
        };
        CHECK(drawn("{}") == drawn(nullptr));
    }
    for (const double e : {60.0, -6.0}) {
        CHECK(relative(on_ground(e, R"({"intensity":3})").sky / on_ground(e).sky, 3) < 0.01);
        CHECK(on_ground(e, R"({"intensity":0})").sky == 0);
    }

    // The average above the horizon, from the upper halves of five square views.
    Stage s;
    s.add({{"DirectionalLight", R"({"lux":100000,"angular_diameter":0})"}, {"Transform", R"({"rotation":{"deg":[-90,0,0]}})"}});
    s.add({{"SkyLight", R"({"nits":1500,"intensity":2})"}});
    double sum = 0, total = 0;
    for (const Vec3 to : {Vec3{0, 1, 0}, Vec3{1, 0, 0}, Vec3{-1, 0, 0}, Vec3{0, 0, 1}, Vec3{0, 0, -1}}) {
        const auto r = draw(s.extract(), look({0, 0, 0}, to, 90), {Buffer::hdr});
        for (std::uint32_t y = 0; y < (to.y > 0 ? 256u : 128u); ++y)
            for (std::uint32_t x = 0; x < 256; ++x) {
                const double u = (x + 0.5) / 128 - 1, v = (y + 0.5) / 128 - 1, w = std::pow(1 + u * u + v * v, -1.5);
                sum += w * luminance(pixel(r.images[0], x, y));
                total += w;
            }
    }
    CHECK(relative(sum / total, 3000) < 0.02);

    for (const char* sky : {R"({"nits":3000})", R"({"intensity":0})"}) {
        Stage low;
        low.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-5,0,0]}})"}});
        low.add({{"SkyLight", sky}});
        const auto scene = low.extract();
        CHECK(scene->sky.kind != render::RenderSky::Kind::atmosphere);
        CHECK(scene->sun()->color == Vec3{1, 1, 1});
        CHECK(scene->sun()->intensity == 100000);
    }

    // Without a sun there is no sky to follow, and the scene says so.
    Stage alone;
    alone.add({{"SkyLight", "{}"}});
    const auto dark = alone.extract();
    CHECK(dark->sky.kind == render::RenderSky::Kind::none);
    REQUIRE(dark->issues.size() == 1);
    CHECK(dark->issues[0].message.contains("DirectionalLight"));
    CHECK(dark->issues[0].message.contains("nits"));
}
