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
constexpr const char* kHazy = R"({"visual_range":54000,"clouds":0})";  // what the numbers from photons and from measured skies are for
std::string sun_at(double elevation) { return std::format(R"({{"rotation":{{"deg":[{},0,0]}}}})", -elevation); }
}  // namespace

TEST_CASE("sky light relative to sunlight is that of a clear sky") {
    // On level ground. By photons followed through the same air: tests/render/sky_photons.py 90,ground 60,ground 40,ground 20,ground
    // IES clear sky (Gillette, Treado): horizontal diffuse 0.8 + 15.5 sqrt(sin e) klx, direct normal 127.5 exp(-0.21 / sin e) klx.
    // It is an average of measured skies, and our air is 8 to 14 % below it.
    for (const auto& [elevation, photons] : {std::pair(90, 0.137), std::pair(60, 0.154), std::pair(40, 0.204), std::pair(20, 0.386)}) {
        Stage s;
        const std::string turn = sun_at(elevation);
        s.add({{"DirectionalLight", R"({"cast_shadows":false,"lux":100000})"}, {"Transform", turn}});
        s.add({{"SkyLight", kHazy}});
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
            for (const auto& [seen, reference] : {std::pair(z, Vec3{1045, 1699, 3348}), std::pair(h, Vec3{5776, 6932, 7566})}) {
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
struct Photons { int sun, elevation, azimuth; Vec3 nits; };
constexpr Photons kPhotons[] = {
    {10, 2, 90, {2991, 3291, 3154}}, {10, 5, 90, {2674, 3569, 3779}},
    {10, 10, 90, {1961, 2965, 4002}}, {10, 20, 90, {1175, 1913, 3192}},
    {10, 45, 90, {597, 1043, 2008}}, {10, 90, 90, {423, 741, 1469}},
    {10, 2, 180, {4242, 4687, 4127}}, {10, 5, 180, {4073, 5107, 5242}},
    {10, 10, 180, {2911, 4311, 5600}}, {10, 45, 180, {701, 1238, 2351}},
    {10, 10, 30, {7743, 8758, 8313}}, {20, 2, 90, {4202, 4924, 5407}},
    {20, 5, 90, {3566, 4907, 6192}}, {20, 10, 90, {2484, 3928, 6055}},
    {20, 20, 90, {1482, 2560, 4639}}, {20, 45, 90, {785, 1393, 2888}},
    {20, 90, 90, {590, 1032, 2197}}, {20, 2, 180, {5490, 6625, 7084}},
    {20, 5, 180, {4932, 6760, 8049}}, {20, 10, 180, {3478, 5391, 8182}},
    {20, 45, 180, {792, 1446, 3046}}, {20, 10, 30, {9126, 11541, 13429}},
    {45, 2, 90, {5711, 6838, 7863}}, {45, 5, 90, {4736, 6376, 8676}},
    {45, 10, 90, {3206, 4953, 8045}}, {45, 20, 90, {1938, 3266, 6226}},
    {45, 45, 90, {1175, 2030, 4192}}, {45, 90, 90, {1164, 1904, 3692}},
    {45, 2, 180, {6331, 7674, 8625}}, {45, 5, 180, {5284, 7247, 9710}},
    {45, 10, 180, {3552, 5598, 9088}}, {45, 45, 180, {887, 1606, 3533}},
    {45, 10, 30, {6263, 8805, 12448}}, {70, 2, 90, {6558, 7581, 8676}},
    {70, 5, 90, {5230, 7110, 9210}}, {70, 10, 90, {3576, 5546, 8694}},
    {70, 20, 90, {2215, 3736, 6966}}, {70, 45, 90, {1600, 2640, 5167}},
    {70, 90, 90, {4281, 5808, 8335}}, {70, 2, 180, {6333, 7560, 8811}},
    {70, 5, 180, {5116, 7106, 9483}}, {70, 10, 180, {3439, 5374, 8723}},
    {70, 45, 180, {1170, 2062, 4221}}, {70, 10, 30, {4265, 6458, 10013}},
};
// The same for suns near the horizon and below it. Those at -4 are from before the haze's green rose from 1.010 to 1.044.
constexpr Photons kLowSun[] = {
    {-4, 5, 0, {129, 116, 81.5f}}, {-4, 20, 0, {40.6f, 53.1f, 88}},
    {-4, 90, 0, {5.47f, 7.91f, 19.2f}}, {-4, 20, 180, {10.2f, 12.7f, 25.2f}},
    {0, 5, 0, {4615, 2030, 718}}, {0, 20, 0, {854, 772, 853}},
    {0, 5, 90, {516, 483, 400}}, {0, 20, 180, {426, 513, 656}},
    {2, 5, 0, {21283, 11405, 2397}}, {2, 20, 0, {3014, 2436, 1836}},
    {2, 90, 0, {191, 293, 502}}, {2, 20, 180, {815, 1106, 1409}},
    {5, 10, 0, {27318, 22139, 10164}}, {5, 20, 0, {7423, 7168, 4937}},
    {5, 5, 90, {1874, 2220, 1990}}, {5, 20, 180, {1279, 1965, 2765}},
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
        const auto miss = off(s.extract(), p);
        MESSAGE("sun at ", p.sun, ", ", p.elevation, " up, ", p.azimuth, " beside it: off by ", 100 * miss[0], " ", 100 * miss[1], " ", 100 * miss[2], " %");
        // Up to 53 % if the peak of haze's pattern does not lose what is scattered forwards: mie_peak in atmosphere.slang.
        for (const double o : miss) CHECK(std::fabs(o) < 0.15);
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
        // measured: 1.22 at 20 degrees, 1.40 at 10, and at most 2.20, at -4, which is the light of 0.7 degrees more sun.
        CHECK((light.sky + light.sun) / published(e) > 0.9);
        CHECK((light.sky + light.sun) / published(e) < (e >= 20 ? 1.25 : e >= 10 ? 1.45 : 2.25));
        last_sun = sun_lux, last_sky = light.sky, last_ev = ev, last = e;
    }
}

TEST_CASE("the sun's colour is that of the spectral calculation") {
    // tests/render/sky_reference.py: a sun that is white above the air, relative to its luminance on the ground from overhead.
    for (const auto& [e, expected] : {std::pair(90.0, Vec3{1.0536f, 0.9974f, 0.8684f}), std::pair(60.0, Vec3{1.0301f, 0.9667f, 0.8241f}), std::pair(45.0, Vec3{0.9921f, 0.9175f, 0.7548f}),
                                      std::pair(20.0, Vec3{0.7999f, 0.6783f, 0.4544f}), std::pair(10.0, Vec3{0.5461f, 0.3930f, 0.1800f}), std::pair(5.0, Vec3{0.2812f, 0.1494f, 0.0312f}), std::pair(2.0, Vec3{0.0704f, 0.0203f, 0})}) {
        CAPTURE(e);
        Stage s;
        const std::string turn = sun_at(e);
        s.add({{"DirectionalLight", R"({"lux":100000,"color":[1,1,1]})"}, {"Transform", turn}});
        s.add({{"SkyLight", kHazy}});
        const auto scene = s.extract();
        const Vec3 c = scene->sun()->color, above = scene->sky.above_air;
        MESSAGE(e, " degrees: ", c.x, " ", c.y, " ", c.z, ", luminance ", luminance(c), ", above the air ", above.x, " ", above.y, " ", above.z);
        CHECK(above.x == above.y);
        CHECK(above.y == above.z);
        CHECK(relative(static_cast<double>(above.y), 121920) < 0.005);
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
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", R"({"base_color":[0.2,0.18,0.14],"roughness":1})"}});
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        return scene;
    };
    // tests/render/sky_reference.py 100: sunlight by the spectral calculation, and the sky with the sun at 40 degrees.
    constexpr const char* kClear = R"({"visual_range":100000,"clouds":0})";
    for (const auto& [e, expected] : {std::pair(90.0, Vec3{1.0470f, 0.9982f, 0.8794f}), std::pair(45.0, Vec3{0.9983f, 0.9326f, 0.7799f}), std::pair(20.0, Vec3{0.8423f, 0.7294f, 0.5058f}),
                                      std::pair(10.0, Vec3{0.6264f, 0.4695f, 0.2307f}), std::pair(5.0, Vec3{0.3821f, 0.2194f, 0.0545f}), std::pair(2.0, Vec3{0.1494f, 0.0510f, 0})}) {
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
    for (const auto& [at, reference] : {std::pair(0, Vec3{809, 1408, 2977}), std::pair(1, Vec3{5754, 7303, 8136})}) {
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
