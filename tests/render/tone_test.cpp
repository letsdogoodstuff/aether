// From light to the screen: the tone curve against the Academy's published transform, and the shader against its CPU copy.
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <limits>

#include "gpu.h"

using namespace test;

namespace {

// Light with the exposure's middle grey at 0.18, and what ACES 1.3 shows for 2.9 times as much, as 8-bit sRGB. By
// tests/render/tone_reference.py --cpp, which stands under the licence in references/ACES_LICENSE.md.
struct Point {
    const char* color;
    int stops;  // of the strongest channel from 0.18, as ACES sees it
    std::array<float, 3> light;
    std::array<double, 3> shown;
};
constexpr Point kPoints[] = {
    {"white", -8, {0.000242457f, 0.000242457f, 0.000242457f}, {0.0, 0.0, 0.0}},
    {"white", -7, {0.000484914f, 0.000484914f, 0.000484914f}, {0.0, 0.0, 0.0}},
    {"white", -6, {0.000969828f, 0.000969828f, 0.000969828f}, {0.1, 0.1, 0.1}},
    {"white", -5, {0.00193966f, 0.00193966f, 0.00193966f}, {1.2, 1.2, 1.2}},
    {"white", -4, {0.00387931f, 0.00387931f, 0.00387931f}, {4.0, 4.0, 4.0}},
    {"white", -3, {0.00775862f, 0.00775862f, 0.00775862f}, {12.6, 12.6, 12.6}},
    {"white", -2, {0.0155172f, 0.0155172f, 0.0155172f}, {28.6, 28.6, 28.6}},
    {"white", -1, {0.0310345f, 0.0310345f, 0.0310345f}, {53.3, 53.3, 53.3}},
    {"white", 0, {0.062069f, 0.062069f, 0.062069f}, {90.8, 90.8, 90.8}},
    {"white", 1, {0.124138f, 0.124138f, 0.124138f}, {140.3, 140.3, 140.3}},
    {"white", 2, {0.248276f, 0.248276f, 0.248276f}, {190.0, 190.0, 190.0}},
    {"white", 3, {0.496552f, 0.496552f, 0.496552f}, {221.2, 221.2, 221.2}},
    {"white", 4, {0.993103f, 0.993103f, 0.993103f}, {238.3, 238.3, 238.3}},
    {"white", 5, {1.98621f, 1.98621f, 1.98621f}, {248.1, 248.1, 248.1}},
    {"white", 6, {3.97241f, 3.97241f, 3.97241f}, {253.4, 253.4, 253.4}},
    {"white", 7, {7.94483f, 7.94483f, 7.94483f}, {255.0, 255.0, 255.0}},
    {"white", 8, {15.8897f, 15.8897f, 15.8897f}, {255.0, 255.0, 255.0}},
    {"red", -4, {0.00387931f, 0, 0}, {5.1, 0.0, 0.0}},
    {"red", -2, {0.0155172f, 0, 0}, {25.9, 0.0, 0.0}},
    {"red", 0, {0.062069f, 0, 0}, {73.7, 0.0, 0.0}},
    {"red", 2, {0.248276f, 0, 0}, {175.7, 0.0, 3.1}},
    {"red", 4, {0.993103f, 0, 0}, {255.0, 83.5, 34.5}},
    {"red", 6, {3.97241f, 0, 0}, {255.0, 198.0, 119.3}},
    {"green", -4, {0, 0.00387931f, 0}, {0.0, 4.1, 0.0}},
    {"green", -2, {0, 0.0155172f, 0}, {0.0, 28.8, 0.0}},
    {"green", 0, {0, 0.062069f, 0}, {0.0, 88.4, 0.0}},
    {"green", 2, {0, 0.248276f, 0}, {29.4, 190.2, 17.1}},
    {"green", 4, {0, 0.993103f, 0}, {194.0, 239.8, 133.8}},
    {"green", 6, {0, 3.97241f, 0}, {240.2, 254.0, 220.5}},
    {"blue", -4, {0, 0, 0.00387931f}, {0.0, 0.0, 3.7}},
    {"blue", -2, {0, 0, 0.0155172f}, {0.0, 0.0, 27.2}},
    {"blue", 0, {0, 0, 0.062069f}, {0.0, 0.0, 84.9}},
    {"blue", 2, {0, 0, 0.248276f}, {0.0, 0.0, 189.0}},
    {"blue", 4, {0, 0, 0.993103f}, {57.9, 1.6, 247.4}},
    {"blue", 6, {0, 0, 3.97241f}, {195.4, 72.0, 255.0}},
    {"yellow", -4, {0.00387931f, 0.00387931f, 0}, {4.2, 4.3, 0.0}},
    {"yellow", -2, {0.0155172f, 0.0155172f, 0}, {29.3, 29.8, 0.0}},
    {"yellow", 0, {0.062069f, 0.062069f, 0}, {89.2, 90.2, 0.0}},
    {"yellow", 2, {0.248276f, 0.248276f, 0}, {191.4, 189.8, 34.9}},
    {"yellow", 4, {0.993103f, 0.993103f, 0}, {241.6, 238.5, 150.4}},
    {"yellow", 6, {3.97241f, 3.97241f, 0}, {254.8, 253.5, 226.3}},
    {"cyan", -4, {0, 0.00387931f, 0.00387931f}, {0.0, 4.0, 4.1}},
    {"cyan", -2, {0, 0.0155172f, 0.0155172f}, {0.0, 28.5, 28.8}},
    {"cyan", 0, {0, 0.062069f, 0.062069f}, {0.0, 88.8, 89.4}},
    {"cyan", 2, {0, 0.248276f, 0.248276f}, {43.4, 190.3, 189.0}},
    {"cyan", 4, {0, 0.993103f, 0.993103f}, {196.6, 239.2, 238.0}},
    {"cyan", 6, {0, 3.97241f, 3.97241f}, {240.7, 253.8, 253.4}},
    {"magenta", -4, {0.00387931f, 0, 0.00387931f}, {3.1, 0.0, 3.8}},
    {"magenta", -2, {0.0155172f, 0, 0.0155172f}, {24.7, 0.0, 27.6}},
    {"magenta", 0, {0.062069f, 0, 0.062069f}, {79.7, 0.0, 85.5}},
    {"magenta", 2, {0.248276f, 0, 0.248276f}, {191.6, 0.0, 188.4}},
    {"magenta", 4, {0.993103f, 0, 0.993103f}, {255.0, 93.2, 243.0}},
    {"magenta", 6, {3.97241f, 0, 3.97241f}, {255.0, 203.9, 255.0}},
    {"dark skin", -4, {0.00387931f, 0.00190924f, 0.001308f}, {4.4, 1.2, 0.5}},
    {"dark skin", -2, {0.0155172f, 0.00763694f, 0.00523201f}, {27.5, 13.0, 7.8}},
    {"dark skin", 0, {0.062069f, 0.0305478f, 0.020928f}, {84.6, 53.7, 40.5}},
    {"dark skin", 2, {0.248276f, 0.122191f, 0.0837121f}, {187.6, 141.4, 116.4}},
    {"dark skin", 4, {0.993103f, 0.488764f, 0.334848f}, {239.1, 222.1, 209.2}},
    {"dark skin", 6, {3.97241f, 1.95506f, 1.33939f}, {253.9, 248.4, 244.3}},
    {"light skin", -4, {0.00387931f, 0.00219311f, 0.0016052f}, {4.3, 1.5, 0.9}},
    {"light skin", -2, {0.0155172f, 0.00877246f, 0.00642079f}, {27.6, 15.6, 10.5}},
    {"light skin", 0, {0.062069f, 0.0350898f, 0.0256831f}, {85.8, 59.6, 47.6}},
    {"light skin", 2, {0.248276f, 0.140359f, 0.102733f}, {188.1, 151.2, 130.2}},
    {"light skin", 4, {0.993103f, 0.561437f, 0.41093f}, {238.6, 225.8, 216.7}},
    {"light skin", 6, {3.97241f, 2.24575f, 1.64372f}, {253.6, 249.6, 246.6}},
    {"foliage", -4, {0.00246551f, 0.00387931f, 0.00145199f}, {2.0, 4.1, 0.8}},
    {"foliage", -2, {0.00986204f, 0.0155172f, 0.00580795f}, {18.2, 29.2, 9.7}},
    {"foliage", 0, {0.0394481f, 0.062069f, 0.0232318f}, {65.1, 89.9, 45.4}},
    {"foliage", 2, {0.157793f, 0.248276f, 0.0929272f}, {163.3, 189.7, 129.0}},
    {"foliage", 4, {0.63117f, 0.993103f, 0.371709f}, {230.4, 238.3, 217.0}},
    {"foliage", 6, {2.52468f, 3.97241f, 1.48684f}, {251.1, 253.4, 246.7}},
    {"sky", -4, {0.00140529f, 0.00223922f, 0.00387931f}, {0.6, 1.6, 3.9}},
    {"sky", -2, {0.00562118f, 0.00895687f, 0.0155172f}, {7.7, 15.7, 28.1}},
    {"sky", 0, {0.0224847f, 0.0358275f, 0.062069f}, {40.8, 59.6, 88.0}},
    {"sky", 2, {0.0899389f, 0.14331f, 0.248276f}, {121.6, 151.0, 188.4}},
    {"sky", 4, {0.359755f, 0.57324f, 0.993103f}, {214.2, 225.7, 238.0}},
    {"sky", 6, {1.43902f, 2.29296f, 3.97241f}, {245.9, 249.5, 253.4}},
    {"lamp", -4, {0.00387931f, 0.00213362f, 0.000775862f}, {4.0, 1.5, 0.1}},
    {"lamp", -2, {0.0155172f, 0.00853448f, 0.00310345f}, {28.0, 15.4, 3.8}},
    {"lamp", 0, {0.062069f, 0.0341379f, 0.0124138f}, {86.5, 58.2, 26.8}},
    {"lamp", 2, {0.248276f, 0.136552f, 0.0496552f}, {190.1, 148.8, 88.5}},
    {"lamp", 4, {0.993103f, 0.546207f, 0.198621f}, {240.3, 225.0, 191.1}},
    {"lamp", 6, {3.97241f, 2.18483f, 0.794483f}, {254.2, 249.3, 238.7}},
    {"deep sky", -4, {0.000517241f, 0.0012931f, 0.00387931f}, {0.0, 0.4, 3.9}},
    {"deep sky", -2, {0.00206897f, 0.00517241f, 0.0155172f}, {0.4, 6.9, 27.9}},
    {"deep sky", 0, {0.00827586f, 0.0206897f, 0.062069f}, {7.0, 37.5, 86.6}},
    {"deep sky", 2, {0.0331034f, 0.0827586f, 0.248276f}, {59.3, 110.8, 188.3}},
    {"deep sky", 4, {0.132414f, 0.331034f, 0.993103f}, {175.2, 205.9, 238.9}},
    {"deep sky", 6, {0.529655f, 1.32414f, 3.97241f}, {234.1, 243.2, 253.7}},
};

// Exposed so that a stored value of 1 is 1.
const float kEv100 = std::log2(1 / 1.2f);
std::array<int, 3> shown(std::array<float, 3> light, render::ToneCurve curve = render::ToneCurve::filmic) {
    const render::Image image{.buffer = Buffer::hdr, .width = 1, .height = 1, .channels = 3, .values = {light[0], light[1], light[2]}};
    const auto rgba = render::to_display(image, kEv100, curve);
    return {rgba[0], rgba[1], rgba[2]};
}

}  // namespace

TEST_CASE("the tone curve comes close to ACES, 1.54 stops brighter") {
    double greys = 0, natural = 0, strong = 0, weak = 0;
    for (const Point& p : kPoints) {
        const std::string name = p.color;
        const auto is = shown(p.light);
        double off = 0;
        for (std::size_t c = 0; c < 3; ++c) off = std::max(off, std::fabs(static_cast<double>(is[c]) - p.shown[c]));
        CAPTURE(name);
        CAPTURE(p.stops);
        if (name == "white") {
            greys = std::max(greys, off);
            CHECK(off <= 2.5);
            CHECK(is[0] == is[1]);
            CHECK(is[1] == is[2]);
        } else if (name.contains("skin") || name == "foliage" || name == "sky" || name == "lamp") {
            natural = std::max(natural, off);
            CHECK(off <= 6);
        } else if (name != "blue" && name != "deep sky") {  // these keep their hue instead, see below
            // Weak channels that ACES clips at 0 come back earlier here, so such colours fade to white a little sooner.
            for (std::size_t c = 0; c < 3; ++c) {
                double& most = p.shown[c] > 64 ? strong : weak;
                most = std::max(most, std::fabs(static_cast<double>(is[c]) - p.shown[c]));
            }
        }
    }
    MESSAGE("largest difference, of 255: greys ", greys, ", skin, foliage, sky and lamplight ", natural, ", saturated colours ", strong, ", their channels below a quarter of white ", weak);
    CHECK(strong <= 12);
    CHECK(weak <= 32);
}

TEST_CASE("a grey card, bright colours and extreme light look as they should") {
    CHECK(std::abs(shown({0.18f, 0.18f, 0.18f})[0] - 168) <= 1);  // what the default look promises
    CHECK(std::abs(shown({0.18f, 0.18f, 0.18f}, render::ToneCurve::linear)[0] - 118) <= 1);
    CHECK(shown({0, 0, 0}) == std::array{0, 0, 0});
    // Blue light never turns violet: red stays below green once either is seen.
    for (float light = 0.1f; light < 1000; light *= 1.2f) {
        const auto is = shown({0, 0, light});
        CAPTURE(light);
        CHECK((is[0] <= is[1] || is[0] <= 30));
    }
    // More light never makes any channel darker, except that a channel at 0 may wait there.
    for (const auto& c : {std::array{1.0f, 1.0f, 1.0f}, std::array{1.0f, 0.0f, 0.0f}, std::array{0.0f, 1.0f, 0.0f}, std::array{0.0f, 0.0f, 1.0f}, std::array{1.0f, 0.55f, 0.2f}, std::array{0.12f, 0.3f, 0.9f}}) {
        std::array<int, 3> before{};
        for (float light = 1e-3f; light < 1e5f; light *= 1.1f) {
            const auto is = shown({c[0] * light, c[1] * light, c[2] * light});
            CAPTURE(light);
            for (std::size_t i = 0; i < 3; ++i) CHECK((is[i] >= before[i] - 1 || is[i] <= 30));
            before = is;
        }
        CHECK(std::ranges::min(before) >= 250);  // white in the end
    }
    for (const float huge : {1e6f, 1e20f, std::numeric_limits<float>::max(), std::numeric_limits<float>::infinity()}) CHECK(shown({huge, huge, huge}) == std::array{255, 255, 255});
    CHECK(std::ranges::min(shown({0, 0, std::numeric_limits<float>::infinity()})) >= 250);
}

TEST_CASE("without any settings a grey card looks the same by day and in a room, and darker at night") {
    // Level ground of albedo 0.18 under the sun at 45 degrees and its sky, with a camera as it comes.
    const auto card = [](float lux, float local = render::Settings{}.local_exposure) {
        Stage s;
        s.add({{"DirectionalLight", lux < 0 ? std::string("{}") : std::format(R"({{"lux":{}}})", lux)}, {"Transform", R"({"rotation":{"deg":[-45,30,0]}})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", R"({"base_color":[0.18,0.18,0.18],"roughness":1})"}});
        s.add({{"Camera", "{}"}, {"Transform", R"({"position":[0,1.7,0],"rotation":{"deg":[-8,0,0]}})"}});
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        CHECK_FALSE(scene->default_camera()->ev100);
        const auto r = draw(scene, *scene->default_camera(), {Buffer::final}, [&](auto& q) { q.width = 320; q.height = 180; q.frames = 8; q.ev100 = q.camera.ev100; q.settings.local_exposure = local; });
        const auto& b = r.images[0].bytes;
        double sum = 0;  // near the lower edge
        for (std::size_t y = 150; y < 170; ++y)
            for (std::size_t x = 100; x < 220; ++x)
                for (std::size_t c = 0; c < 3; ++c) sum += b[(y * 320 + x) * 4 + c] / (20.0 * 120 * 3);
        MESSAGE(lux, " lux: EV100 ", r.ev100, ", the card is ", sum, " of 255");
        return sum;
    };
    const double usual = card(-1), day = card(100000), room = card(150), street = card(10), moon = card(0.25f), stars = card(0.001f);
    CHECK(usual == day);  // the sun as it comes
    CHECK(std::fabs(day - 165) <= 12);  // 0.06 stops below middle grey, which is 168
    CHECK(room <= day + 1);
    CHECK(room > day - 8);  // 100 lux on the card: a tenth of a stop darker
    CHECK(street < day - 12);
    CHECK(street > 80);
    CHECK(moon < street - 20);
    CHECK(moon > 20);
    CHECK(stars < 5);
    CHECK(std::fabs(card(0.25f, 0) - moon) <= 2);  // local exposure knows that night is meant to be dark
}

TEST_CASE("night looks darker than day only under a sky, or as far as the camera says") {
    // Ground under a lamp that gives it 10 lux. The sun is too weak to see, but it makes a sky, unless that is turned off.
    const auto seen = [](bool sky, std::string_view camera) {
        Stage s;
        s.add({{"DirectionalLight", R"({"lux":0.0001})"}, {"Transform", R"({"rotation":{"deg":[-45,30,0]}})"}, {"SkyLight", sky ? "{}" : R"({"intensity":0})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[100,1,100]})"}, {"Material", R"({"base_color":[0.18,0.18,0.18],"roughness":1})"}});
        s.add({{"PointLight", R"({"lumens":4524})"}, {"Transform", R"({"position":[0,6,0]})"}});
        s.add({{"Camera", camera}, {"Transform", R"({"position":[0,3,0],"rotation":{"deg":[-90,0,0]}})"}});
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        return draw(scene, *scene->default_camera(), {Buffer::final}, [](auto& q) { q.width = 160; q.height = 90; q.frames = 4; q.ev100 = {}; });
    };
    const std::string_view automatic = "{}", none = R"({"night_darkness":0})", half = R"({"night_darkness":0.5})", all = R"({"night_darkness":1})";
    const auto cellar = seen(false, automatic), street = seen(true, automatic);
    const float taken = street.ev100 - cellar.ev100;
    MESSAGE("10 lux: EV100 ", cellar.ev100, " without a sky, ", street.ev100, " under one");
    CHECK(taken > 0.9f);
    CHECK(taken < 1.4f);
    CHECK(cellar.images[0].bytes == seen(false, none).images[0].bytes);
    CHECK(street.images[0].bytes == seen(true, all).images[0].bytes);
    CHECK(std::fabs(seen(true, none).ev100 - cellar.ev100) < 0.02f);
    CHECK(std::fabs(seen(false, all).ev100 - street.ev100) < 0.02f);
    CHECK(std::fabs(seen(false, half).ev100 - cellar.ev100 - taken / 2) < 0.02f);
}

TEST_CASE("white rooms are bright, dark ones dark, and a lamp in the dark looks like a lamp") {
    // Ground of one colour in even light, and lamps in a black room: in fast mode they light nothing.
    const auto seen = [](const std::function<void(Stage&)>& build, std::array<std::size_t, 2> at) {
        Stage s;
        build(s);
        const auto r = draw(s.extract(), look({0, 2, 4}, {0, 0, 0}), {Buffer::final}, [&](auto& q) { q.width = 320; q.height = 180; q.frames = 8; q.ev100 = {}; });
        std::array<int, 3> out{};
        for (std::size_t c = 0; c < 3; ++c) out[c] = r.images[0].bytes[(at[1] * 320 + at[0]) * 4 + c];
        MESSAGE("EV100 ", r.ev100, " shows ", out[0], " ", out[1], " ", out[2]);
        return out;
    };
    const auto ground = [&](double albedo) {
        return seen([&](Stage& s) {
            s.add({{"SkyLight", R"({"nits":100})"}});
            s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", std::format(R"({{"base_color":[{0},{0},{0}],"roughness":1}})", albedo)}});
        }, {160, 90})[1];
    };
    const int white = ground(0.8), grey = ground(0.18), black = ground(0.04);
    CHECK(std::abs(grey - 165) <= 6);
    CHECK(white > grey + 12);
    CHECK(white < 215);  // room for shape
    CHECK(black < grey - 15);
    CHECK(black > 50);
    const auto lamp = [&](const char* color) {
        return seen([&](Stage& s) {
            s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"scale":[2,2,2]})"}, {"Material", std::format(R"({{"base_color":[0.1,0.1,0.1],"emissive_color":{},"emissive_nits":3000}})", color)}});
        }, {160, 90});
    };
    CHECK(std::ranges::min(lamp("[1,1,1]")) > 225);
    const auto blue = lamp("[0.05,0.5,1]");
    CHECK(blue[2] > 235);
    CHECK(blue[0] < blue[2] - 40);  // and still blue
}

TEST_CASE("automatic exposure of an even picture stays near or between two rules, and has no step where night begins") {
    // Ground straight below the camera under a uniform sky, which is no night by itself.
    const auto ev = [](double albedo, double nits) {
        render::RenderCamera camera = look({0, 2, 0.01f}, {0, 0, 0});
        camera.night_darkness = 1;
        Stage s;
        s.add({{"SkyLight", std::format(R"({{"nits":{}}})", nits)}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[100,1,100]})"}, {"Material", std::format(R"({{"base_color":[{0},{0},{0}],"roughness":1}})", albedo)}});
        return static_cast<double>(draw(s.extract(), camera, {Buffer::final}, [](auto& q) { q.width = 128; q.height = 72; q.ev100 = {}; }).ev100);
    };
    const double grey = ev(0.18, 1000);
    double darker = -10;
    for (const double albedo : {0.04, 0.06, 0.1, 0.18, 0.4, 0.8, 0.9}) {
        // Stops above 141 of 255 at which the ground is shown; a grey card is 0.48 above it. Half-way between light and picture was our rule before; the picture
        // alone, 0.68 stops brighter, is what Unreal's default pictures follow (docs/research/default-look.md).
        const double stops = std::log2(albedo / 0.18), shown = stops - (ev(albedo, 1000) - grey) + 0.48;
        MESSAGE("albedo ", albedo, " is shown ", shown, " stops above 141 of 255; half-way ", stops / 2, ", the picture alone 0.68");
        // Black ground in daylight may lie between the two, 0.7 from the nearer one: they are 1.76 stops apart at albedo 0.04, so
        // nothing between them is within half a stop of both. A known limit, see docs/architecture/overview.md.
        if (albedo < 0.1) { CHECK(shown > stops / 2); CHECK(shown < 0.68); }
        else CHECK(std::min(std::fabs(shown - stops / 2), std::fabs(shown - 0.68)) <= 0.5);
        CHECK(shown > darker);  // what is brighter looks brighter
        darker = shown;
    }
    double last = ev(0.18, 80);
    for (double nits = 80 / std::exp2(0.125); nits > 10; nits /= std::exp2(0.125)) {
        const double now = ev(0.18, nits);
        CAPTURE(nits);
        CHECK((last - now) / 0.125 > 0.65);
        CHECK((last - now) / 0.125 < 1.05);
        last = now;
    }
}

TEST_CASE("a camera keeps its own exposure only if it is told to") {
    Stage s;
    const EntityId id = s.add({{"Camera", R"({"exposure_ev100":9})"}});
    const auto ignored = s.extract();
    CHECK_FALSE(ignored->default_camera()->ev100);
    REQUIRE(ignored->issues.size() == 1);
    CHECK(ignored->issues[0].message.contains("manual_exposure"));
    s.patch(id, "Camera", R"({"manual_exposure":true})");
    const auto kept = s.extract();
    CHECK(kept->issues.empty());
    CHECK(kept->default_camera()->ev100 == 9.0f);
}

TEST_CASE("the shader shows what the CPU copy of the curve computes") {
    // Glowing boxes in the dark, each with a colour of its own.
    constexpr int kColumns = 24, kRows = 12;
    constexpr std::array<std::array<float, 3>, kRows> kColors{{{1, 1, 1}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {0, 1, 1}, {1, 0, 1}, {1, 0.25f, 0.02f}, {0.17f, 0.08f, 0.05f}, {0.54f, 0.3f, 0.22f}, {0.12f, 0.2f, 0.33f}, {0.12f, 0.3f, 0.9f}}};
    Stage s;
    for (int y = 0; y < kRows; ++y)
        for (int x = 0; x < kColumns; ++x) {
            const auto& c = kColors[static_cast<std::size_t>(y)];
            s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},{},0],"scale":[1,1,0.1]}})", x + 0.5 - kColumns / 2, y + 0.5 - kRows / 2)},
                   {"Material", std::format(R"({{"base_color":[0,0,0],"emissive_color":[{},{},{}],"emissive_nits":{}}})", c[0], c[1], c[2], 1000 * std::exp2(x * 0.6 - 8))}});
        }
    render::RenderCamera camera = look({0, 0, 5}, {0, 0, 0});
    camera.orthographic = true;
    camera.ortho_height = kRows;
    const auto scene = s.extract();
    for (const auto curve : {render::ToneCurve::filmic, render::ToneCurve::linear}) {
        const auto r = draw(scene, camera, {Buffer::final, Buffer::hdr}, [&](auto& q) { q.width = kColumns * 16; q.height = kRows * 16; q.ev100 = 10.0f; q.settings.tone_curve = curve; q.settings.bloom = q.settings.local_exposure = q.settings.vignette = 0; });
        const auto expected = render::to_display(r.images[1], r.ev100, curve);
        double sum = 0;
        int most = 0;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const int d = int{r.images[0].bytes[i]} - int{expected[i]};
            most = std::max(most, std::abs(d));
            sum += d;
        }
        CAPTURE(render::to_string(curve));
        CHECK(most <= 1);  // the shader's dither
        CHECK(std::fabs(sum / static_cast<double>(expected.size())) < 0.05);
        CHECK(std::ranges::max(expected) == 255);
    }
}

TEST_CASE("extreme light and exposure leave no broken pixels") {
    Stage s;
    s.add({{"DirectionalLight", R"({"lux":10000000})"}, {"Transform", R"({"rotation":{"deg":[-60,20,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[0,1,0]})"}, {"Material", R"({"emissive_nits":1000000000,"emissive_color":[1,0.2,0]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[1.5,1,0]})"}, {"Material", R"({"metallic":1,"roughness":0})"}});
    const auto scene = s.extract();
    for (const std::optional<float> ev100 : {std::optional<float>(-20.0f), std::optional<float>(30.0f), std::optional<float>()}) {
        const auto r = draw(scene, look({0, 2, 5}, {0, 1, 0}), {Buffer::final, Buffer::hdr}, [&](auto& q) { q.ev100 = ev100; q.frames = 4; });
        const auto numbers = render::statistics(r.images[1]);
        CAPTURE(r.ev100);
        CHECK(numbers.nan_count + numbers.infinite_count == 0);
        const auto& b = r.images[0].bytes;  // the glowing sphere in the middle
        const std::size_t at = (std::size_t{128} * 256 + 128) * 4;
        if (!ev100 || *ev100 < 0) CHECK(b[at] >= 250);
        if (ev100 == -20.0f) CHECK(std::ranges::min(b) >= 250);
    }
}
