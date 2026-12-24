// The sky against published numbers and against itself.
#include <array>
#include <cmath>
#include <format>
#include <memory>
#include <numbers>

#include "gpu.h"

using namespace test;

namespace {
double luminance(Vec3 c) { return static_cast<double>(0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z); }
constexpr const char* kHazy = R"({"visual_range":54000,"clouds":0,"diffuse":1})";  // what the numbers from photons and from measured skies are for
constexpr const char* kNoHaze = R"({"density":0})";  // and that is all of their haze: none near the ground, which a scene has only without a HeightFog
std::string sun_at(double elevation) { return std::format(R"({{"rotation":{{"deg":[{},0,0]}}}})", -elevation); }
}  // namespace

TEST_CASE("sky light relative to sunlight is that of a clear sky") {
    // On level ground. By photons followed through the same air: tests/render/sky_photons.py 90,ground 60,ground 40,ground 20,ground
    // IES clear sky (Gillette, Treado): horizontal diffuse 0.8 + 15.5 sqrt(sin e) klx, direct normal 127.5 exp(-0.21 / sin e) klx.
    // It is an average of measured skies, and the photons are 2 to 6 % below it.
    for (const auto& [elevation, photons] : {std::pair(90, 0.155), std::pair(60, 0.171), std::pair(40, 0.219), std::pair(20, 0.391)}) {
        Stage s;
        const std::string turn = sun_at(elevation);
        s.add({{"DirectionalLight", R"({"cast_shadows":false,"lux":100000})"}, {"Transform", turn}});
        s.add({{"SkyLight", kHazy}});
        s.add({{"HeightFog", kNoHaze}});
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
        MESSAGE(elevation, " degrees: ", found, " photons ", photons, " IES ", expected, "; sky/sun rgb ", sky.x / sun.x, " ", sky.y / sun.y, " ", sky.z / sun.z, "; zenith ", z.x, " ", z.y, " ", z.z, "; 2 degrees up ",
                h.x, " ", h.y, " ", h.z, "; ground ", g.x, " ", g.y, " ", g.z);
        CHECK(relative(found, photons) < 0.05);
        CHECK(relative(found, expected) < 0.15);
        if (elevation == 40) {
            // Zenith and 2 degrees above the horizon, across from the sun, as tests/render/sky_reference.py prints them.
            for (const auto& [seen, reference] : {std::pair(z, Vec3{1069, 1924, 3895}), std::pair(h, Vec3{7106, 8812, 9794})}) {
                CHECK(relative(static_cast<double>(seen.x), static_cast<double>(reference.x)) < 0.05);
                CHECK(relative(static_cast<double>(seen.y), static_cast<double>(reference.y)) < 0.05);
                CHECK(relative(static_cast<double>(seen.z), static_cast<double>(reference.z)) < 0.05);
            }
        }
    }
}

namespace {
// Nits for a sun that is white above the air and brings 100 klx to the ground from overhead: its elevation, then elevation and
// azimuth from it. tests/render/sky_photons.py prints this: photons followed through the same air with every order of scattering.
// They were followed over a ground of 0.20, 0.18, 0.14. Now it is 0.402: until they have run again, these are their numbers times what the
// ground changes in sky_reference.py, from nothing to 44 %, 13 % on average. The same goes for the light on level ground above.
struct Photons { int sun, elevation, azimuth; Vec3 nits; };
constexpr Photons kPhotons[] = {
    {10, 2, 90, {3542, 3526, 3269}}, {10, 5, 90, {2976, 3751, 3867}},
    {10, 10, 90, {2092, 3073, 4077}}, {10, 20, 90, {1224, 1967, 3266}},
    {10, 45, 90, {612, 1067, 2062}}, {10, 90, 90, {434, 759, 1511}},
    {10, 2, 180, {4913, 4810, 4185}}, {10, 5, 180, {4448, 5251, 5236}},
    {10, 10, 180, {3034, 4382, 5610}}, {10, 45, 180, {709, 1256, 2402}},
    {10, 10, 30, {8583, 8697, 8241}}, {20, 2, 90, {4896, 5681, 6153}},
    {20, 5, 90, {3931, 5512, 6892}}, {20, 10, 90, {2626, 4343, 6662}},
    {20, 20, 90, {1530, 2802, 5086}}, {20, 45, 90, {794, 1510, 3162}},
    {20, 90, 90, {593, 1113, 2398}}, {20, 2, 180, {6123, 7367, 7764}},
    {20, 5, 180, {5188, 7319, 8607}}, {20, 10, 180, {3530, 5764, 8733}},
    {20, 45, 180, {794, 1568, 3320}}, {20, 10, 30, {9430, 11719, 13915}},
    {45, 2, 90, {7134, 8872, 10434}}, {45, 5, 90, {5557, 8022, 11081}},
    {45, 10, 90, {3620, 6115, 10083}}, {45, 20, 90, {2106, 3962, 7683}},
    {45, 45, 90, {1224, 2375, 5048}}, {45, 90, 90, {1180, 2134, 4311}},
    {45, 2, 180, {7658, 9673, 11077}}, {45, 5, 180, {5991, 8852, 12015}},
    {45, 10, 180, {3894, 6751, 11105}}, {45, 45, 180, {958, 1963, 4389}},
    {45, 10, 30, {6538, 9859, 14442}}, {70, 2, 90, {8554, 10399, 12343}},
    {70, 5, 90, {6407, 9441, 12576}}, {70, 10, 90, {4178, 7200, 11567}},
    {70, 20, 90, {2484, 4731, 9081}}, {70, 45, 90, {1676, 3119, 6393}},
    {70, 90, 90, {4220, 6012, 9225}}, {70, 2, 180, {8265, 10376, 12574}},
    {70, 5, 180, {6270, 9437, 12927}}, {70, 10, 180, {4049, 7029, 11666}},
    {70, 45, 180, {1274, 2564, 5428}}, {70, 10, 30, {4832, 8067, 12923}},
};
// The same for suns near the horizon and below it.
constexpr Photons kLowSun[] = {
    {-4, 5, 0, {255, 107, 76.8f}}, {-4, 20, 0, {77.3f, 50.1f, 84}},
    {-4, 90, 0, {10.8f, 7.64f, 18.3f}}, {-4, 20, 180, {23.9f, 12.2f, 25.1f}},
    {0, 5, 0, {8270, 2034, 669}}, {0, 20, 0, {1345, 754, 816}},
    {0, 5, 90, {801, 478, 377}}, {0, 20, 180, {629, 499, 624}},
    {2, 5, 0, {33294, 11384, 2177}}, {2, 20, 0, {4378, 2385, 1757}},
    {2, 90, 0, {234, 285, 491}}, {2, 20, 180, {1038, 1081, 1355}},
    {5, 10, 0, {35595, 21678, 9560}}, {5, 20, 0, {9404, 7003, 4748}},
    {5, 5, 90, {2263, 2253, 1935}}, {5, 20, 180, {1426, 1943, 2711}},
};
// How far the engine's sky is off in red, green and blue: 0.1 is a tenth too bright.
std::array<double, 3> off(const std::shared_ptr<const render::RenderScene>& scene, const Photons& p) {
    const float e = static_cast<float>(p.elevation) * 0.01745329f, a = static_cast<float>(p.azimuth) * 0.01745329f;
    const Vec3 to{100 * std::cos(e) * std::sin(a), 5 + 100 * std::sin(e), 100 * std::cos(e) * std::cos(a) + 0.001f};
    const auto r = draw(scene, look({0, 5, 0}, to, 1), {Buffer::hdr}, [](auto& q) { q.width = q.height = 16; q.frames = 1; });
    const Vec3 seen = mean(r.images[0], 8, 8, 3);
    return {static_cast<double>(seen.x / p.nits.x) - 1, static_cast<double>(seen.y / p.nits.y) - 1, static_cast<double>(seen.z / p.nits.z) - 1};
}
}  // namespace

TEST_CASE("the sky is that of photons followed through the same air") {
    double all = 0, blue = 0;
    int low = 0;
    for (const int sun : {10, 20, 45, 70}) {
        Stage s;
        const std::string turn = sun_at(sun);
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", turn}});
        s.add({{"SkyLight", kHazy}});
        s.add({{"HeightFog", kNoHaze}});
        const auto scene = s.extract();
        double sum = 0, worst = 0;
        int n = 0;
        for (const Photons& p : kPhotons) {
            if (p.sun != sun) continue;
            const auto miss = off(scene, p);
            for (const double o : miss) sum += o * o, worst = std::max(worst, std::fabs(o)), ++n;
            if (p.elevation <= 5) blue += miss[2], ++low;
        }
        MESSAGE("sun at ", sun, ": off by ", 100 * std::sqrt(sum / n), " % on average (rms), ", 100 * worst, " % at most");
        all += sum / n / 4;
    }
    MESSAGE("all: ", 100 * std::sqrt(all), " %, blue near the horizon ", 100 * blue / low, " %");
    // Without what counts as not scattered in atmosphere.slang: 11.6 % off and 18 % of the blue missing.
    CHECK(std::sqrt(all) < 0.08);
    CHECK(std::fabs(blue / low) < 0.08);
}

TEST_CASE("the sky around a low sun is that of photons too") {
    for (const Photons& p : kLowSun) {
        Stage s;
        const std::string turn = sun_at(p.sun);
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", turn}});
        s.add({{"SkyLight", kHazy}});
        s.add({{"HeightFog", kNoHaze}});
        const auto miss = off(s.extract(), p);
        MESSAGE("sun at ", p.sun, ", ", p.elevation, " up, ", p.azimuth, " beside it: off by ", 100 * miss[0], " ", 100 * miss[1], " ", 100 * miss[2], " %");
        // Up to 53 % if the peak of haze's pattern does not lose what is scattered forwards: mie_peak in atmosphere.slang.
        // 17 % at most was measured with the sun at -4, 13 % in the air by the spectrum that was the default before, and 11 % with it at 0 or higher.
        for (const double o : miss) CHECK(std::fabs(o) < (p.sun < 0 ? 0.2 : 0.15));
    }
}

TEST_CASE("a mirror shows the sky it reflects") {
    Stage s;
    const std::string turn = sun_at(35);
    s.add({{"DirectionalLight", "{}"}, {"Transform", turn}});
    s.add({{"SkyLight", R"({"clouds":0})"}});  // for clouds see cloud_test.cpp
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
        s.add({{"HeightFog", kNoHaze}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", white ? R"({"base_color":[1,1,1],"roughness":1})" : R"({"base_color":[0,0,0],"roughness":1})"}});
        const auto r = draw(s.extract(), look({0, 5, 0}, {0, 0, 0}, 2), {Buffer::indirect, Buffer::direct}, [](auto& q) { q.width = q.height = 32; q.ev100 = {}; q.settings.ambient_occlusion = false; });
        for (const std::size_t i : {0u, 1u}) lit[white][i] = pixel(r.images[i], 16, 16);
    }
    constexpr double kShare = 0.9863;  // what the coat leaves for the base, from straight above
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
        s.add({{"SkyLight", kHazy}});
        s.add({{"HeightFog", kNoHaze}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", R"({"base_color":[0.2,0.2,0.2],"roughness":1})"}});
        const auto scene = s.extract();
        const render::RenderLight& sun = *scene->sun();
        const double sun_lux = luminance(sun.color) * static_cast<double>(sun.intensity);
        const OnGround light = on_ground(e, kHazy);
        // Away from the sun: its glow would come into view as it sinks.
        const double ev = static_cast<double>(draw(scene, look({0, 2, 0}, {0, 1.5f, -5}), {Buffer::final}, [](auto& q) { q.ev100 = {}; }).ev100);
        if (e > 5 ? std::fmod(e, 10) == 0 : std::fmod(e, 2) == 0)
            MESSAGE(e, " degrees: sun ", sun_lux, " lx (", sun.color.x, " ", sun.color.y, " ", sun.color.z, "), sky on level ground ", light.sky, " lx, both ", light.sky + light.sun, ", published ", published(e), ", EV100 ", ev);

        if (e >= 5) CHECK(relative(light.sun, sun_lux * std::sin(e * std::numbers::pi / 180)) < 0.01);
        if (e > -0.58) {  // the lower edge of the sky, 0.32 degrees below level, and half a sun
            CHECK(sun_lux < last_sun);
            CHECK(static_cast<double>(sun.color.x / sun.color.y) > last_red);
            last_red = static_cast<double>(sun.color.x / sun.color.y);
        } else if (e < -0.6) {
            CHECK(sun_lux == 0);
            CHECK(light.sun == 0);
        }
        CHECK(light.sky < last_sky);
        CHECK((ev < last_ev || std::fabs(ev + 2.766) < 0.001));  // where the range of automatic exposure ends
        // The published light falls by at most 0.48 decades or 1.6 stops per degree.
        if (last < 61) {
            CHECK(std::log10(last_sky / light.sky) < 0.6 * (last - e));
            CHECK(last_ev - ev < 2.2 * (last - e));
        }
        // The published sky has up to 70 % clouds and more haze, so ours is brighter. The bounds are set just above what was
        // measured: 1.17 at 20 degrees, 1.35 at 10, and at most 2.40, at -4.5, which is the light of 0.9 degrees more sun.
        CHECK((light.sky + light.sun) / published(e) > 0.9);
        CHECK((light.sky + light.sun) / published(e) < (e >= 20 ? 1.2 : e >= 10 ? 1.4 : 2.45));
        last_sun = sun_lux, last_sky = light.sky, last_ev = ev, last = e;
    }
}

TEST_CASE("the sun's colour is that of the published air") {
    // tests/render/sky_reference.py, three channels: a sun that is white above the air, relative to its luminance on the ground from
    // overhead. By the spectrum it would be less red: 0.972, 0.891 and 0.719 at 40 degrees, 0.280, 0.149 and 0.031 at 5.
    for (const auto& [e, expected] : {std::pair(90.0, Vec3{1.0879f, 0.9889f, 0.8517f}), std::pair(60.0, Vec3{1.0704f, 0.9588f, 0.8069f}), std::pair(45.0, Vec3{1.0417f, 0.9104f, 0.7372f}),
                                      std::pair(20.0, Vec3{0.8910f, 0.6763f, 0.4379f}), std::pair(10.0, Vec3{0.6717f, 0.3973f, 0.1709f}), std::pair(5.0, Vec3{0.4033f, 0.1565f, 0.0318f}), std::pair(2.0, Vec3{0.1317f, 0.0231f, 0.0010f})}) {
        CAPTURE(e);
        Stage s;
        const std::string turn = sun_at(e);
        s.add({{"DirectionalLight", R"({"lux":100000,"color":[1,1,1]})"}, {"Transform", turn}});
        s.add({{"SkyLight", kHazy}});
        s.add({{"HeightFog", kNoHaze}});
        const auto scene = s.extract();
        const Vec3 c = scene->sun()->color, above = scene->sky.above_air;
        MESSAGE(e, " degrees: ", c.x, " ", c.y, " ", c.z, ", luminance ", luminance(c), ", above the air ", above.x, " ", above.y, " ", above.z);
        CHECK(above.x == above.y);
        CHECK(above.y == above.z);
        CHECK(relative(static_cast<double>(above.y), 120820) < 0.005);
        if (e == 90) CHECK(relative(luminance(c) * static_cast<double>(scene->sun()->intensity), 100000) < 0.001);
        CHECK(std::fabs(c.x - expected.x) < 0.01f);
        CHECK(std::fabs(c.y - expected.y) < 0.01f);
        CHECK(std::fabs(c.z - expected.z) < 0.01f);
    }
}

TEST_CASE("the visual range clears the air of the sky, of the sunlight and in front of things, and back again") {
    const auto under = [](double elevation, const char* sky, Stage& s) {
        const std::string turn = sun_at(elevation);
        s.add({{"DirectionalLight", R"({"lux":100000,"cast_shadows":false})"}, {"Transform", turn}});
        if (sky != nullptr) s.add({{"SkyLight", sky}});
        s.add({{"HeightFog", kNoHaze}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", R"({"base_color":[0.2,0.18,0.14],"roughness":1})"}});
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        return scene;
    };
    // tests/render/sky_reference.py 100, three channels: sunlight, and the sky with the sun at 40 degrees.
    constexpr const char* kClear = R"({"visual_range":100000,"clouds":0})";
    for (const auto& [e, expected] : {std::pair(90.0, Vec3{1.0796f, 0.9901f, 0.8634f}), std::pair(45.0, Vec3{1.0459f, 0.9256f, 0.7627f}), std::pair(20.0, Vec3{0.9329f, 0.7267f, 0.4879f}),
                                      std::pair(10.0, Vec3{0.7606f, 0.4734f, 0.2186f}), std::pair(5.0, Vec3{0.5323f, 0.2281f, 0.0533f}), std::pair(2.0, Vec3{0.2588f, 0.0569f, 0.0033f})}) {
        Stage s;
        const Vec3 c = under(e, kClear, s)->sun()->color;
        MESSAGE("100 km: ", e, " degrees: ", c.x, " ", c.y, " ", c.z);
        CHECK(std::fabs(c.x - expected.x) < 0.01f);
        CHECK(std::fabs(c.y - expected.y) < 0.01f);
        CHECK(std::fabs(c.z - expected.z) < 0.01f);
    }
    for (const char* range : {R"({"visual_range":5000})", R"({"visual_range":300000})"}) {
        Stage s;
        CHECK(relative(luminance(under(90, range, s)->sun()->color), 1) < 0.001);  // lux keeps its meaning
    }
    const auto seen = [&](const char* sky) {
        Stage s;
        const auto scene = under(40, sky, s);
        std::vector<render::Image> out;
        for (const auto& camera : {look({0, 5, 0}, {0, 50, 0.01f}), look({0, 5, 0}, {10, 5 + 10 * std::tan(0.0349f), 0}), look({0, 5, 0}, {400, 0, 0}, 60)}) out.push_back(draw(scene, camera, {Buffer::hdr}).images[0]);
        return out;
    };
    const auto usual = seen(nullptr), clear = seen(kClear), again = seen(R"({"visual_range":215000})");
    for (std::size_t i = 0; i < usual.size(); ++i) CHECK(usual[i].values == again[i].values);
    for (const auto& [at, reference] : {std::pair(0, Vec3{817, 1613, 3504}), std::pair(1, Vec3{6798, 9140, 10415})}) {
        const Vec3 c = pixel(clear[static_cast<std::size_t>(at)], 128, 128);
        MESSAGE("100 km: ", at == 0 ? "zenith " : "2 degrees up ", c.x, " ", c.y, " ", c.z);
        CHECK(relative(static_cast<double>(c.x), static_cast<double>(reference.x)) < 0.05);
        CHECK(relative(static_cast<double>(c.y), static_cast<double>(reference.y)) < 0.05);
        CHECK(relative(static_cast<double>(c.z), static_cast<double>(reference.z)) < 0.05);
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
