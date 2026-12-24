// Haze and mist that fill a part of the scene: FogVolume.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <numbers>
#include <utility>

#include "gpu.h"

using namespace test;

namespace {

constexpr double kPi = std::numbers::pi, kContrast = 3.912;

struct V { double x = 0, y = 0, z = 0; };
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double length(V a) { return std::sqrt(dot(a, a)); }

// How much of the light that comes from direction `light` goes on to `eye`, per unit of solid angle: Henyey-Greenstein with g = 0.3.
double phase(V light, V eye) {
    const double g = 0.3, k = 1 + g * g + 2 * g * dot(light, eye);
    return (1 - g * g) / (4 * kPi * std::pow(k, 1.5));
}

constexpr std::uint32_t kSide = 128;
constexpr float kFov = 60;
// The unit direction through the middle of a pixel, for a camera that looks along -Z.
V through(std::uint32_t x, std::uint32_t y) {
    const double t = std::tan(static_cast<double>(kFov) * kPi / 360), u = (x + 0.5) / kSide * 2 - 1, v = 1 - (y + 0.5) / kSide * 2;
    const V d{u * t, v * t, -1};
    return d * (1 / length(d));
}
render::RenderResult shoot(const std::shared_ptr<const render::RenderScene>& scene, const std::function<void(render::RenderRequest&)>& change = {}, const render::RenderCamera& camera = look({0, 0, 0}, {0, 0, -1}, kFov)) {
    return draw(scene, camera, {Buffer::hdr}, [&](auto& q) {
        q.width = q.height = kSide;
        q.ev100 = 4;
        q.frames = 32;
        if (change) change(q);
    });
}
bool same(const render::RenderResult& a, const render::RenderResult& b) {
    REQUIRE(!a.images[0].values.empty());
    return a.images[0].values == b.images[0].values;
}
double green(const render::Image& image, std::uint32_t x, std::uint32_t y) { return static_cast<double>(mean(image, x, y, 1).y); }
double all(const render::Image& image) { return static_cast<double>(mean(image, kSide / 2, kSide / 2, kSide / 2 - 1).y); }

}  // namespace

TEST_CASE("even air sends as much light to the eye as is calculated") {
    // 20 m across, with the eye in its middle.
    const double range = 40, thick = kContrast / range;
    const V lamp{1.5, 1, -4};
    Stage s;
    s.add({{"FogVolume", std::format(R"({{"visual_range":{},"softness":0,"color":[1,0.5,0.25]}})", range)}, {"Transform", R"({"scale":[20,20,20]})"}});
    const EntityId light = s.add({{"PointLight", R"({"lumens":1000,"range":10000,"source_radius":0})"}, {"Transform", std::format(R"({{"position":[{},{},{}]}})", lamp.x, lamp.y, lamp.z)}});
    const auto by_lamp = shoot(s.extract());
    save(by_lamp.images[0], "mist_even", 4);
    const auto end = [](V d) { return 10 / std::max({std::fabs(d.x), std::fabs(d.y), std::fabs(d.z)}); };
    double most = 0;
    for (const auto& [x, y] : std::initializer_list<std::pair<std::uint32_t, std::uint32_t>>{{20, 100}, {64, 100}, {30, 40}, {64, 64}, {110, 90}, {10, 10}, {120, 120}}) {
        const V d = through(x, y);
        double right = 0;
        constexpr int kSteps = 4000;
        for (int i = 0; i < kSteps; ++i) {
            const double t = (i + 0.5) / kSteps * end(d);
            const V to = lamp - d * t;
            right += 1000 / (4 * kPi) / dot(to, to) * phase(to * (1 / length(to)), d * -1) * thick * std::exp(-thick * t) * end(d) / kSteps;
        }
        const double found = green(by_lamp.images[0], x, y) / 0.5;
        CAPTURE(x);
        CAPTURE(y);
        CHECK(relative(found, right) < 0.03);
        CHECK(relative(static_cast<double>(mean(by_lamp.images[0], x, y, 1).z), found * 0.25) < 0.01);
        most = std::max(most, relative(found, right));
    }
    MESSAGE("by a lamp, the largest difference from the calculated light is ", most * 100, " %");
    // The sun, from the side.
    s.patch(light, "PointLight", R"({"lumens":0})");
    s.add({{"SkyLight", R"({"intensity":0})"}});
    s.add({{"DirectionalLight", R"({"lux":500,"color":[1,1,1]})"}, {"Transform", R"({"rotation":{"deg":[0,90,0]}})"}});
    const auto by_sun = shoot(s.extract());
    for (const std::uint32_t x : {10u, 64u, 118u}) {
        const V d = through(x, 64);
        const double right = 500 * phase({1, 0, 0}, d * -1) * (1 - std::exp(-thick * end(d)));
        CHECK(relative(green(by_sun.images[0], x, 64) / 0.5, right) < 0.03);
    }
}

TEST_CASE("in even light from all around mist sends on as much as it takes away") {
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        const auto dark_card = [&](bool mist) {
            Stage s;
            s.add({{"SkyLight", R"({"nits":100})"}});
            if (mist) s.add({{"FogVolume", R"({"visual_range":10,"softness":0})"}, {"Transform", R"({"position":[0,0,-3],"scale":[8,8,4]})"}});
            s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0,-8],"scale":[1.2,1.2,0.01]})"}, {"Material", R"({"base_color":[0,0,0],"roughness":1})"}});
            return static_cast<double>(mean(shoot(s.extract(), [&](auto& q) { q.settings.mode = mode; }).images[0], 64, 64, 4).y);
        };
        const double passes = std::exp(-kContrast / 10 * 4), right = 100 * (1 - passes) + dark_card(false) * passes, found = dark_card(true);
        MESSAGE(render::to_string(mode), ": ", found, " nits in front of a dark card, right is ", right);
        CHECK(relative(found, right) < 0.03);
    }
}

TEST_CASE("mist lets through what its visual range says, also of specks") {
    const auto card = [](double range, double nits, bool specks) {
        Stage s;
        if (range > 0) s.add({{"FogVolume", std::format(R"({{"visual_range":{},"softness":0,"color":[0,0,0]}})", range)}, {"Transform", R"({"position":[0,0,-3],"scale":[8,8,4]})"}});
        if (specks) s.add({{"Particles", R"({"rate":4000,"lifetime":1,"area":[0.5,0.5,0.01],"velocity":[0,0,0],"turbulence":0,"size":0.05,"color":[1,1,1],"emissive_nits":100})"}, {"Transform", R"({"position":[0,0,-4]})"}});
        else s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0,-8],"scale":[6,6,0.01]})"}, {"Material", std::format(R"({{"base_color":[0,0,0],"emissive_nits":{}}})", nits)}});
        return static_cast<double>(mean(shoot(s.extract()).images[0], 64, 64, 6).y);
    };
    for (const double range : {40.0, 10.0, 3.0}) {
        CHECK(relative(card(range, 100, false) / 100, std::exp(-kContrast / range * 4)) < 0.02);
        CHECK(relative(card(range, 0, true) / card(0, 0, true), std::exp(-kContrast / range * 3)) < 0.02);
    }
}

TEST_CASE("mist lies in front of water and glass as in front of what is solid") {
    const auto below = [](double range, std::string_view material) {
        Stage s;
        s.add({{"SkyLight", R"({"nits":100})"}});  // no haze lies in the way of its light, only in that of the eye
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}, {"Material", material}});
        if (range > 0) s.add({{"FogVolume", std::format(R"({{"visual_range":{},"softness":0,"color":[0,0,0]}})", range)}, {"Transform", R"({"position":[0,2.5,0],"scale":[20,3,20]})"}});
        return static_cast<double>(mean(shoot(s.extract(), {}, look({0, 5, 0.01f}, {0, 0, 0}, 3)).images[0], 64, 64, 6).y);
    };
    for (const std::string_view material : {R"({"base_color":[0.5,0.5,0.5],"roughness":1})", R"({"base_color":[0.1,0.3,0.4],"clear_depth":4})", R"({"base_color":[0.5,0.5,0.5],"opacity":0.5,"alpha_mode":"blend"})"}) {
        CAPTURE(std::string(material));
        const double clear = below(0, material), hazy = below(10, material);
        CAPTURE(clear);
        CAPTURE(hazy);
        CHECK(clear > 1);
        CHECK(relative(hazy / clear, std::exp(-kContrast / 10 * 3)) < 0.02);
    }
}

TEST_CASE("a lamp behind a wall lights no mist in front of it") {
    const auto light = [](bool wall, render::Mode mode) {
        Stage s;
        s.add({{"FogVolume", R"({"visual_range":15,"softness":0})"}, {"Transform", R"({"position":[0,0,-4],"scale":[5,5,6]})"}});
        s.add({{"PointLight", R"({"lumens":3000})"}, {"Transform", R"({"position":[0,0.5,-5.5]})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[0,0,{}],"scale":[30,30,0.2]}})", wall ? -4.5 : 60)}, {"Material", R"({"base_color":[0,0,0],"roughness":1})"}});
        const auto r = shoot(s.extract(), [&](auto& q) { q.settings.mode = mode; });
        save(r.images[0], std::format("mist_wall_{}_{}", wall ? 1 : 0, mode == render::Mode::fast ? "fast" : "radiance"), 4);
        return all(r.images[0]);
    };
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        const double open = light(false, mode), hidden = light(true, mode);
        MESSAGE(render::to_string(mode), ": ", hidden / open * 100, " % of the light without the wall");
        CHECK(hidden < 0.01 * open);
    }
}

TEST_CASE("in radiance mode mist takes the light that walls send") {
    const auto light = [](const char* wall) {
        Stage s;
        s.add({{"FogVolume", R"({"visual_range":15,"softness":0})"}, {"Transform", R"({"position":[0,0,-4],"scale":[5,5,5]})"}});
        s.add({{"PointLight", R"({"lumens":3000})"}, {"Transform", R"({"position":[0,2,-4]})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-3,0,-4],"scale":[0.1,8,8]})"}, {"Material", wall}});
        const auto r = shoot(s.extract(), [&](auto& q) { q.settings.mode = render::Mode::radiance; }, look({2, 0, 0}, {2, 0, -1}, 30));
        return all(r.images[0]);
    };
    const double red = light(R"({"base_color":[0.9,0.9,0.9],"roughness":1})"), black = light(R"({"base_color":[0,0,0],"roughness":1})");
    MESSAGE("beside a white wall ", red / black, " times as bright as beside a black one");
    CHECK(red > 1.1 * black);  // 1.16 is right
}

TEST_CASE("the light in mist has the colors of the lamps, up to the edges of the picture") {
    // All light is a sum of these two on grey walls, so green is a fifth of red and blue. From a lit room to one with next to no light:
    // there the steps of half floats once grew into blocks of pure colors, beside what is dark and close to the eye.
    for (const double lumens : {1e3, 1e-1, 1e-2, 1e-3, 1e-4, 1e-5}) {
        Stage s;
        s.add({{"SkyLight", R"({"nits":0})"}});
        s.add({{"FogVolume", R"({"visual_range":20,"softness":0})"}, {"Transform", R"({"position":[0,0,0],"scale":[7,5,9]})"}});
        const auto box = [&](const char* place, const char* look) { s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", place}, {"Material", look}}); };
        const char *grey = R"({"base_color":[0.5,0.5,0.5],"roughness":1})", *black = R"({"base_color":[0.002,0.002,0.002],"roughness":1})";
        for (const char* wall : {R"({"position":[0,-2.6,0],"scale":[7,0.2,9]})", R"({"position":[0,2.6,0],"scale":[7,0.2,9]})", R"({"position":[-3.6,0,0],"scale":[0.2,5,9]})",
                                 R"({"position":[3.6,0,0],"scale":[0.2,5,9]})", R"({"position":[0,0,-4.6],"scale":[7,5,0.2]})", R"({"position":[0,0,4.6],"scale":[7,5,0.2]})"}) box(wall, grey);
        box(R"({"position":[1.2,0,2],"scale":[1.6,5,2.4]})", black);
        s.add({{"PointLight", std::format(R"({{"lumens":{},"range":30,"color":[1,0.2,0]}})", lumens)}, {"Transform", R"({"position":[-2,1.5,-3]})"}});
        s.add({{"PointLight", std::format(R"({{"lumens":{},"range":30,"color":[0,0.2,1]}})", lumens)}, {"Transform", R"({"position":[2,-1,-3]})"}});
        const auto r = shoot(s.extract(), [&](auto& q) { q.settings.mode = render::Mode::radiance; q.frames = 160; q.ev100 = static_cast<float>(std::max(4 + std::log2(lumens / 1e3), -16.0)); }, look({0, 0, 3}, {0, 0, -1}, 70));
        double most = 0, wrong = 0;
        std::uint32_t at_x = 0, at_y = 0;
        for (std::uint32_t y = 0; y < kSide; ++y)
            for (std::uint32_t x = 0; x < kSide; ++x) {
                const auto c = mean(r.images[0], x, y, 0);
                const double both = static_cast<double>(c.x) + static_cast<double>(c.z), off = std::abs(static_cast<double>(c.y) - 0.2 * both) / (both + 1e-4 + 1e-3 * lumens);
                most = std::max(most, both);
                if (!(off <= wrong)) { wrong = off; at_x = x; at_y = y; }
            }
        MESSAGE("lamps of ", lumens, " lm: at most ", most, " nits; green is off by ", wrong, " of red and blue, most at ", at_x, ", ", at_y);
        CHECK(wrong < 0.05);
        CHECK(most < lumens + 1e-3);
    }
}

TEST_CASE("the same moment of drifting mist looks the same, and there is nothing to pay where there is none") {
    const char* puffs = R"({"visual_range":4,"noise":1,"noise_size":0.8,"wind":[0.5,0,0.2]})";
    Stage walked, jumped, empty;
    for (Stage* s : {&walked, &jumped, &empty}) room_at_night(*s);
    for (Stage* s : {&walked, &jumped}) s->add({{"FogVolume", puffs}, {"Transform", R"({"position":[0,1,0],"scale":[4,2,4]})"}});
    const auto camera = look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48);
    for (std::uint64_t tick = 0; tick < 120; tick += 40) (void)shoot(walked.running(tick), {}, camera);
    const auto a = shoot(walked.running(120), {}, camera), b = shoot(jumped.running(120), {}, camera), later = shoot(jumped.running(150), {}, camera);
    save(a.images[0], "mist_puffs", 4);
    CHECK(same(a, b));
    CHECK_FALSE(same(a, later));
    const auto without = shoot(empty.extract(), {}, camera);
    empty.add({{"FogVolume", puffs}, {"Transform", R"({"position":[0,1,40]})"}});  // behind the eye
    const auto unseen = shoot(empty.extract(), {}, camera);
    CHECK(same(unseen, without));
    CHECK(std::ranges::none_of(unseen.passes, [](const auto& p) { return p.name == "local air"; }));
    CHECK(std::ranges::any_of(a.passes, [](const auto& p) { return p.name == "local air"; }));
}

TEST_CASE("puffs are as dense as even mist on average") {
    const auto light = [](double noise) {
        Stage s;
        s.add({{"FogVolume", std::format(R"({{"visual_range":200,"softness":0,"noise":{},"noise_size":0.5}})", noise)}, {"Transform", R"({"position":[0,0,-10],"scale":[16,16,16]})"}});
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"DirectionalLight", R"({"lux":1000})"}});
        return all(shoot(s.extract()).images[0]);
    };
    const double even = light(0), torn = light(1);
    MESSAGE("torn mist sends ", torn / even, " of the light of even mist");
    CHECK(relative(torn, even) < 0.05);
}

TEST_CASE("a standing picture of mist flickers no more than one without") {
    constexpr std::uint32_t w = 640, h = 360;
    const auto change = [&](bool mist, render::Mode mode) {
        Stage s;
        room_at_night(s);
        if (mist) s.add({{"FogVolume", R"({"visual_range":20})"}, {"Transform", R"({"position":[0,1.5,0],"scale":[8,3,8]})"}});
        const auto scene = s.extract();
        std::vector<std::vector<std::uint8_t>> pictures;
        const auto take = [&](const render::LiveResult& r) {
            for (const auto& p : r.pictures) {
                auto& tight = pictures.emplace_back(std::size_t{w} * h * 4);
                for (std::size_t y = 0; y < h; ++y) std::memcpy(&tight[y * w * 4], p.rgba.data() + y * p.pitch, std::size_t{w} * 4);
            }
        };
        for (int i = 0; i < 96; ++i)
            take(ok(renderer().live({.scene = scene, .camera = look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48), .width = w, .height = h, .ev100 = 5.0f, .settings = {.mode = mode}, .cut = i == 0, .read_back = i >= 64})));
        take(ok(renderer().finish_live()));
        REQUIRE(pictures.size() == 32);
        if (mist) save(render::Image{.buffer = Buffer::final, .width = w, .height = h, .channels = 4, .bytes = pictures.back()}, std::format("mist_room_{}", render::to_string(mode)));
        double sum = 0;
        for (std::size_t i = 1; i < pictures.size(); ++i)
            for (std::size_t k = 0; k < pictures[i].size(); ++k)
                if (k % 4 != 3) sum += std::abs(int{pictures[i][k]} - int{pictures[i - 1][k]});
        return sum / (31.0 * w * h * 3);
    };
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        const double with = change(true, mode), without = change(false, mode);
        MESSAGE(render::to_string(mode), ": from picture to picture ", with, " of 255, without mist ", without);
        CHECK(with < without + 0.5);
    }
}

TEST_CASE("measure: a room full of haze with 7 lamps" * doctest::skip()) {
    const auto camera = look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48);
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        auto cost = [&, tick = std::uint64_t{0}, told = false](const char* mist) mutable {
            Stage s;
            room_at_night(s);  // three lamps
            for (const float x : {-2.0f, 2.0f})
                for (const float z : {-1.5f, 1.5f}) s.add({{"PointLight", R"({"lumens":150,"range":10})"}, {"Transform", std::format(R"({{"position":[{},2,{}]}})", x, z)}});
            if (mist != nullptr) s.add({{"FogVolume", mist}, {"Transform", R"({"position":[0,1.5,1.5],"scale":[6,3,9]})"}});
            if (mist != nullptr && !std::exchange(told, true))
                for (const auto& p : draw(s.running(100), camera, {Buffer::final}, [&](auto& q) { q.width = 1920; q.height = 1080; q.frames = 64; q.ev100 = 5.0f; q.settings.mode = mode; }).passes) MESSAGE("  ", p.name, " ", p.ms);
            return live_ms(s, camera, {.mode = mode}, tick += 100);
        };
        for (int i = 0; i < 3; ++i) {
            const double without = cost(nullptr), even = cost(R"({"visual_range":40})"), puffs = cost(R"({"visual_range":40,"noise":1,"wind":[0.2,0,0]})");
            MESSAGE(render::to_string(mode), " at 1920 x 1080, ms a picture: ", without, ", haze adds ", even - without, ", puffs ", puffs - without);
        }
    }
}
