// What the air does to the picture: aerial perspective and height fog.
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <numbers>
#include <optional>

#include "gpu.h"

using namespace test;

namespace {

constexpr double kFar = 60000;

render::RenderCamera far_camera(Vec3 from, Vec3 at, float fov = 40) {
    render::RenderCamera camera = look(from, at, fov);
    camera.far_plane = static_cast<float>(kFar);
    return camera;
}

// Leaves no haze near the ground: a scene has it only without a HeightFog.
constexpr const char* kNoHaze = R"({"density":0})";

struct Air {
    std::optional<double> sun = 45;  // elevation in degrees
    const char* fog = nullptr;       // HeightFog
    float aerial = 1;
    double base = 0;  // of the fog
    const char* sky = R"({"visual_range":54000,"cloud_cover":0})";  // SkyLight: air in which there is something to see
};
void add_air(Stage& s, const Air& air) {
    if (air.sun) s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", std::format(R"({{"rotation":{{"deg":[{},30,0]}}}})", -*air.sun)}});
    if (air.sun) s.add({{"SkyLight", air.sky}});
    if (air.fog != nullptr) s.add({{"HeightFog", air.fog}, {"Transform", std::format(R"({{"position":[0,{},0]}})", air.base)}});
}

// Two degrees, so that all rays are as good as level: a degree up, fog of 500 m is noticeably thinner after 8 km.
constexpr float kLevel = 2;

// A card that sends out this much light, straight ahead at eye height, 20 degrees wide. Black ones still reflect 4 %.
Vec3 card(double distance, double nits, const Air& air, double eye = 1.7, float ev100 = 14) {
    Stage s;
    add_air(s, air);
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[0,{},{}],"scale":[{},{},0.01]}})", eye, -distance, distance / 3, distance / 3)},
           {"Material", std::format(R"({{"base_color":[0,0,0],"roughness":1,"emissive_nits":{}}})", nits)}});
    const auto scene = s.extract();
    CHECK(scene->issues.empty());
    const float y = static_cast<float>(eye);
    const auto r = draw(scene, far_camera({0, y, 0}, {0, y, -1}, kLevel), {Buffer::hdr}, [&](auto& q) {
        q.width = q.height = 64;
        q.ev100 = ev100;
        q.settings.aerial_perspective = air.aerial;
        q.settings.sky_visibility = false;
    });
    return mean(r.images[0], 32, 32, 4);
}
// What passes, from two cards: whatever the air adds is the same for both.
Vec3 passes(double distance, const Air& air, double eye = 1.7) {
    const Vec3 dark = card(distance, 0, air, eye), bright = card(distance, 100000, air, eye);
    return {(bright.x - dark.x) / 100000, (bright.y - dark.y) / 100000, (bright.z - dark.z) / 100000};
}
double brightness(const Vec3& c) { return 0.2126 * static_cast<double>(c.x) + 0.7152 * static_cast<double>(c.y) + 0.0722 * static_cast<double>(c.z); }

}  // namespace

TEST_CASE("the air lets through what its density says") {
    // Level ways 100 m up, where the haze is at exp(-0.1 / 1.2) and clean air at exp(-0.1 / 8) of the ground's. See atmosphere.slang.
    const std::array<double, 3> haze{0.759, 1, 1.337}, clean{5.802e-3, 13.558e-3, 33.1e-3};
    for (const double distance : {10.0, 100.0, 1000.0, 10000.0}) {
        const Vec3 found = passes(distance, {.fog = kNoHaze});
        const double way = std::max(distance / 1000 - 0.1, 0.0);
        for (std::size_t c = 0; c < 3; ++c) {
            const double expected = std::exp(-way * ((3.912 / 54 - 13.558e-3) * haze[c] * std::exp(-0.1 / 1.2) + clean[c] * std::exp(-0.1 / 8)));
            CAPTURE(distance);
            CAPTURE(c);
            CHECK(relative(static_cast<double>((&found.x)[c]), expected) < 0.02);
        }
        MESSAGE(distance, " m of air let ", found.x, " ", found.y, " ", found.z, " through");
    }
    // Fog alone, level at its base and 200 m above it, which is 0.4 of its falloff; none of it in the first 100 m.
    for (const double height : {0.0, 200.0}) {
        const Air fog{.fog = R"({"visual_range":8000})", .aerial = 0};
        for (const double distance : {50.0, 1000.0, 8000.0}) {
            const double expected = std::exp(-3.912 / 8 * std::exp(-height / 500) * std::max(distance / 1000 - 0.1, 0.0));
            const Vec3 found = passes(distance, fog, height);
            CAPTURE(height);
            CAPTURE(distance);
            CHECK(relative(static_cast<double>(found.y), expected) < 0.02);
            CHECK(relative(static_cast<double>(found.x), static_cast<double>(found.z)) < 0.01);
        }
    }
}

TEST_CASE("what is far away takes the colour of the sky behind it") {
    // Black cards against the sky just above the horizon.
    const auto differs = [](double distance, const Air& air) {
        // What the air adds, without what the card reflects.
        Air none = air;
        none.fog = nullptr;
        none.aerial = 0;
        const Vec3 through = passes(distance, air), clear = card(distance, 0, none), seen = card(distance, 0, air);
        const Vec3 dark{seen.x - clear.x * through.x, seen.y - clear.y * through.y, seen.z - clear.z * through.z};
        Stage s;
        add_air(s, air);
        const auto r = draw(s.extract(), far_camera({0, 1.7f, 0}, {0, 1.7f, -1}, kLevel), {Buffer::hdr}, [&](auto& q) { q.width = q.height = 64; q.ev100 = 14.0f; q.settings.aerial_perspective = air.aerial; });
        const double sky = brightness(mean(r.images[0], 32, 29, 1));
        MESSAGE("a black card at ", distance, " m has ", brightness(dark) / sky, " of the light of the sky above it; the air lets ", brightness(through), " through");
        return brightness(dark) / sky;
    };
    for (const char* fog : {kNoHaze, static_cast<const char*>(nullptr), R"({"visual_range":20000})"}) {
        const Air air{.fog = fog};
        const double near = differs(100, air), middle = differs(1000, air), distant = differs(10000, air), beyond = differs(50000, air);
        CHECK(std::fabs(near) < (fog == nullptr ? 0.08 : 0.001));  // the haze near the ground has begun there
        CHECK(middle > near + 0.03);
        CHECK(distant > middle);
        CHECK(beyond > 0.9);  // some light of the sky comes from still farther away
        CHECK(beyond < 1.08);
    }
}

TEST_CASE("white things in white fog under an even sky cannot be seen") {
    Stage s;
    s.add({{"SkyLight", R"({"nits":100})"}});
    s.add({{"HeightFog", R"({"visual_range":300,"falloff":50,"start":0})"}});
    for (const double z : {-5.0, -60.0, -400.0, -3000.0})
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},1,{}],"scale":[{},{},0.01]}})", z / 8, z, -z / 6, -z / 6)},
               {"Material", R"({"base_color":[0,0,0],"roughness":1,"emissive_nits":100})"}});
    const auto r = draw(s.extract(), far_camera({0, 2, 5}, {0, 2, -10}, 60), {Buffer::hdr}, [](auto& q) { q.width = 256; q.height = 144; q.ev100 = 8.0f; q.settings.ambient_occlusion = q.settings.sky_visibility = false; });
    const auto [least, most] = std::ranges::minmax(r.images[0].values);
    MESSAGE("between ", least, " and ", most, " nits, for 100");
    CHECK(least > 98.0f);
    CHECK(most < 105.0f);  // surfaces reflect a little of the sky on top of what they send out
}

TEST_CASE("at night the air does not glow") {
    for (const char* fog : {static_cast<const char*>(nullptr), R"({"visual_range":500,"start":0})"}) {
        CHECK(brightness(card(3000, 0, {.sun = std::nullopt, .fog = fog}, 1.7, 0)) == 0);
        const double day = brightness(card(3000, 0, {.fog = fog})), night = brightness(card(3000, 0, {.sun = -18, .fog = fog}, 1.7, 0));
        MESSAGE("a black card at 3 km: ", day, " nits by day, ", night, " with the sun 18 degrees below the horizon");
        CHECK(night < 1e-5 * day);
    }
}

TEST_CASE("rooms by day hold no haze from outside") {
    // A closed, dark room of 12 m with a lamp, in full sun. What is nearer than `start` stays as it is, byte for byte.
    const auto room = [](const char* fog, float aerial, const char* sky = R"({"visual_range":54000,"cloud_cover":0})") {
        Stage s;
        add_air(s, {.fog = fog, .aerial = aerial, .sky = sky});
        const auto wall = [&](double x, double y, double z, double w, double h, double d) {
            s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},{},{}],"scale":[{},{},{}]}})", x, y, z, w, h, d)}, {"Material", R"({"base_color":[0.05,0.05,0.05]})"}});
        };
        wall(0, -0.5, 0, 14, 1, 14), wall(0, 3.5, 0, 14, 1, 14), wall(-6.5, 1.5, 0, 1, 5, 14), wall(6.5, 1.5, 0, 1, 5, 14), wall(0, 1.5, -6.5, 14, 5, 1), wall(0, 1.5, 6.5, 14, 5, 1);
        s.add({{"PointLight", R"({"lumens":400})"}, {"Transform", R"({"position":[3,2.5,-3]})"}});
        return draw(s.extract(), look({-4, 1.6f, 4}, {3, 1, -4}, 60), {Buffer::hdr}, [&](auto& q) { q.width = 160; q.height = 90; q.ev100 = 3.0f; q.settings.aerial_perspective = aerial; q.settings.sky_visibility = false; }).images[0].values;
    };
    // Sky visibility is off, as it goes on improving from picture to picture.
    const auto clear = room(nullptr, 0);
    REQUIRE(room(nullptr, 0) == clear);
    const auto largest = [&](const std::vector<float>& other) {
        double most = 0;
        for (std::size_t i = 0; i < clear.size(); ++i) most = std::max(most, static_cast<double>(std::fabs(other[i] - clear[i])));
        return most;
    };
    // The haze near the ground also changes the sky, and with sky visibility off that lights the room: so under a black sky.
    constexpr const char* kBlack = R"({"color":[0,0,0],"cloud_cover":0})";
    CHECK(room(nullptr, 1, kBlack) == room(nullptr, 0, kBlack));
    CHECK(largest(room(R"({"visual_range":8000})", 1)) == 0);
    // Told to start at the eye, fog adds what the distance gives, and no more: 10 m of 8 km are 0.5 % of its light.
    const auto foggy = room(R"({"visual_range":8000,"start":0})", 0);
    const double sent = brightness(card(50000, 0, {.fog = R"({"visual_range":8000,"start":0})", .aerial = 0}));
    const double most = largest(foggy);
    MESSAGE("fog from the eye on adds at most ", most, " nits in the room, of ", sent);
    CHECK(most < 0.02 * sent);
    CHECK(most > 0);
}

TEST_CASE("without a ground there is haze in the colour of the sky below the horizon") {
    const auto toward = [](double azimuth, double elevation, const char* fog) {
        Stage s;
        add_air(s, {.fog = fog, .sky = R"({"cloud_cover":0})"});
        const double a = azimuth * std::numbers::pi / 180, e = elevation * std::numbers::pi / 180;
        const Vec3 at{static_cast<float>(std::cos(e) * std::sin(a)), 1.7f + static_cast<float>(std::sin(e)), static_cast<float>(-std::cos(e) * std::cos(a))};
        return mean(draw(s.extract(), far_camera({0, 1.7f, 0}, at, kLevel), {Buffer::hdr}, [](auto& q) { q.width = q.height = 64; q.ev100 = 14.0f; }).images[0], 32, 32, 4);
    };
    const Vec3 below = toward(0, -5, nullptr);
    MESSAGE("below the horizon: ", below.x, " ", below.y, " ", below.z, " nits");
    CHECK(below.z > 1.5f * below.y);
    CHECK(below.x < 0.7f * below.y);
    for (const double azimuth : {0.0, 90.0, 210.0})
        for (const double elevation : {-2.0, -20.0, -60.0}) CHECK(brightness(toward(azimuth, elevation, nullptr)) == doctest::Approx(brightness(below)).epsilon(0.03));
    // High up it is thin: 0.8 per km over 70 m. What it hides, it replaces by its own light, which is what one sees below the horizon.
    const double passes = std::exp(-0.8 * 0.07 * std::exp(-1.7 / 70) / std::sin(60 * std::numbers::pi / 180));
    CHECK(brightness(toward(0, 60, nullptr)) == doctest::Approx(brightness(toward(0, 60, kNoHaze)) * passes + brightness(below) * (1 - passes)).epsilon(0.01));
    const Vec3 ground = toward(0, -20, kNoHaze);
    CHECK(ground.x > ground.z);
}

TEST_CASE("the haze near the ground takes hold of far things and leaves near ones") {
    const Air plain{.fog = kNoHaze}, hazy{};
    for (const double distance : {10.0, 100.0, 300.0}) {
        const double through = brightness(passes(distance, hazy)) / brightness(passes(distance, plain));
        MESSAGE("at ", distance, " m the haze lets ", through, " through");
        CHECK(through == doctest::Approx(distance < 15 ? 1 : std::exp(-0.8 * std::exp(-1.7 / 70) * distance / 1000)).epsilon(0.005));
    }
    Air none = hazy;
    none.aerial = 0;
    CHECK(brightness(passes(300, none)) == doctest::Approx(1).epsilon(0.001));
    // Without the haze the clear air of the sky is still there.
    const double air = brightness(passes(10000, plain));
    CHECK(air < 0.6);
    CHECK(air > 0.3);
}

TEST_CASE("what faces the horizon is lit by the haze below it") {
    const auto wall = [](const char* fog) {
        Stage s;
        add_air(s, {.fog = fog, .sky = R"({"cloud_cover":0})"});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,5,-5],"scale":[4,4,0.1]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
        return mean(draw(s.extract(), look({0, 5, 5}, {0, 5, -5}, 20), {Buffer::indirect}, [](auto& q) { q.width = q.height = 64; q.ev100 = 14.0f; q.settings.sky_visibility = q.settings.ambient_occlusion = false; }).images[0], 32, 32, 4);
    };
    const Vec3 with = wall(nullptr), without = wall(kNoHaze);
    MESSAGE("a wall gets ", brightness(with) / brightness(without), " of the light, blue to red ", with.z / with.x, " instead of ", without.z / without.x);
    CHECK(brightness(with) < 0.95 * brightness(without));
    CHECK(with.z / with.x > 1.1f * without.z / without.x);
}

TEST_CASE("haze has no steps, in the picture or as the camera moves") {
    // Even ground out to 50 km from 300 m up. The haze must rise smoothly from row to row and from picture to picture.
    Stage s;
    add_air(s, {.fog = R"({"visual_range":20000})"});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[100000,1,100000]})"}, {"Material", R"({"base_color":[0,0,0],"roughness":1})"}});
    const auto scene = s.extract();
    const auto rows = [&](float moved) {
        const auto r = draw(scene, far_camera({0, 300, moved}, {0, 260, moved - 1000}, 30), {Buffer::hdr}, [](auto& q) { q.width = 16; q.height = 720; q.ev100 = 14.0f; q.settings.sky_visibility = q.settings.ambient_occlusion = false; });
        std::vector<double> out;
        for (std::uint32_t y = 0; y < 720; ++y) out.push_back(brightness(pixel(r.images[0], 8, y)));
        return out;
    };
    const auto here = rows(0), next = rows(-5);
    double bend = 0, moved = 0;
    // From well below the horizon, which lies near row 312, to the lower edge.
    for (std::size_t y = 340; y + 1 < 720; ++y) {
        bend = std::max(bend, std::fabs(here[y + 1] - 2 * here[y] + here[y - 1]) / here[y]);
        moved = std::max(moved, std::fabs(next[y] - here[y]) / here[y]);
    }
    MESSAGE("largest bend from row to row ", bend * 100, " %, largest change over 5 m ", moved * 100, " %");
    CHECK(bend < 0.004);  // one step of 255
    CHECK(moved < 0.004);
    CHECK(here[719] < 0.9 * here[340]);  // there is haze to look at
}
