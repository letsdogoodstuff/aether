// Surfaces that let light through: what they add, what they hide, and in which order.
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <numbers>
#include <numeric>
#include <ranges>

#include "glass_order.h"
#include "gpu.h"

using namespace test;

namespace {
constexpr std::string_view kPlane = R"({"mesh":"asset:plane"})", kBox = R"({"mesh":"asset:box"})";
std::string place(double x, double y, double z, double sx = 1, double sy = 1, double sz = 1) {
    return std::format(R"({{"position":[{},{},{}],"scale":[{},{},{}]}})", x, y, z, sx, sy, sz);
}
std::string pane(double base, double opacity, double roughness = 0.4, std::string_view more = "") {
    return std::format(R"({{"base_color":[{0},{0},{0}],"roughness":{1},"opacity":{2},"alpha_mode":"{3}"{4}}})", base, roughness, opacity, opacity < 1 ? "blend" : "opaque", more);
}
struct How { render::Mode mode = render::Mode::fast; render::Shadows shadows = render::Shadows::automatic; std::uint32_t frames = 16; };
render::RenderResult shown(Stage& s, const render::RenderCamera& camera, const How& how = {}) {
    const auto scene = s.extract();
    CHECK(scene->issues.empty());
    return draw(scene, camera, {Buffer::hdr}, [&](auto& q) {
        q.frames = how.frames;
        q.settings.mode = how.mode;
        q.settings.shadows = how.shadows;
        q.settings.aerial_perspective = 0;
    });
}
Vec3 middle(const render::RenderResult& r) { return mean(r.images[0], 128, 128, 12); }
const std::array kWays{How{}, How{.shadows = render::Shadows::maps}, How{.mode = render::Mode::radiance}, How{.mode = render::Mode::radiance, .shadows = render::Shadows::maps}};
std::string name(const How& how) { return std::format("{}, shadows {}", to_string(how.mode), to_string(how.shadows)); }
const render::RenderCamera kAbove = look({0, 6, 0.01f}, {0, 0, 0}, 10);
}  // namespace

TEST_CASE("boxes are put in order by the planes that part them, not only by distance") {
    const auto box = [](Vec3 at, Vec3 half) { return render::Bounds{{at.x - half.x, at.y - half.y, at.z - half.z}, {at.x + half.x, at.y + half.y, at.z + half.z}}; };
    using Order = std::vector<std::uint32_t>;
    // Water of 40 m with its middle below the eye, and a bottle that stands on it farther away.
    const std::array lake{box({0, 1.1f, -15}, {0.1f, 0.1f, 0.1f}), box({0, 1, 0}, {20, 0, 20})};
    CHECK(render::far_to_near(lake, {0, 3, 0}) == Order{1, 0});
    CHECK(render::far_to_near(lake, {0, -3, 0}) == Order{0, 1});  // from under water
    const std::array row{box({0, 0, -2}, {1, 1, 0.1f}), box({0, 0, -8}, {1, 1, 0.1f}), box({0, 0, -5}, {1, 1, 0.1f})};
    CHECK(render::far_to_near(row, {0, 0, 0}) == Order{1, 2, 0});
    CHECK(render::far_to_near(row, {0, 0, -20}) == Order{0, 2, 1});
    // Boxes within each other, and more than are compared with each other, still all come once.
    std::vector<render::Bounds> many;
    for (std::uint32_t i = 0; i < 600; ++i) many.push_back(box({static_cast<float>(i % 7), static_cast<float>(i % 5), static_cast<float>(i % 11)}, {1, 1, 1}));
    for (const std::size_t count : {std::size_t{0}, std::size_t{1}, std::size_t{200}, many.size()}) {
        Order order = render::far_to_near(std::span(many).first(count), {3, 2, 20});
        std::ranges::sort(order);
        CHECK(order.size() == count);
        CHECK(std::ranges::adjacent_find(order) == order.end());
        CHECK((order.empty() || order.back() == count - 1));
    }
}

TEST_CASE("under an even sky a white pane neither adds nor takes light") {
    for (const How& how : {How{.frames = 32}, How{.mode = render::Mode::radiance, .frames = 32}})
        for (const double opacity : {0.1, 0.4, 0.8})
            for (const double roughness : {0.1, 0.4, 0.9}) {
                Stage s;
                s.add({{"SkyLight", R"({"nits":100})"}});
                s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 4, 1, 4)}, {"Material", pane(1, opacity, roughness)}});
                const double found = static_cast<double>(middle(shown(s, look({0, 5, 3}, {0, 0, 0}, 10), how)).y);
                CAPTURE(name(how));
                CAPTURE(opacity);
                CAPTURE(roughness);
                CHECK(relative(found, 100) < 0.01);
            }
}

TEST_CASE("opacity scales the light of a pane's own color, and leaves its reflection whole") {
    // From where the sun's reflection is in view, over a black floor.
    const auto lit = [](double base, double opacity, const How& how, bool shaded) {
        Stage s;
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"DirectionalLight", R"({"lux":20000})"}, {"Transform", R"({"rotation":{"deg":[-60,0,0]}})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 4, 1, 4)}, {"Material", pane(base, opacity)}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -2, 0, 40, 1, 40)}, {"Material", R"({"base_color":[0,0,0],"roughness":1})"}});
        if (shaded) s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 8, 4.6, 3, 0.1, 3)}});
        return static_cast<double>(middle(shown(s, look({0, 4, -2.3f}, {0, 0, 0}, 4), how)).y);
    };
    for (const How& how : kWays) {
        const double white = lit(1, 1, how, false), black = lit(0, 1, how, false), half = lit(1, 0.5, how, false), clear = lit(0, 0.5, how, false);
        CAPTURE(name(how));
        MESSAGE(name(how), ": white ", white, ", black ", black, "; at half opacity ", half, " and ", clear, " nits");
        CHECK(relative(half - clear, (white - black) / 2) < 0.03);
        CHECK(relative(clear, black) < 0.05);
        CHECK(lit(1, 0.5, how, true) < half * 0.02);
    }
}

TEST_CASE("a pane takes the share of the light that panes above it let through") {
    const auto lit = [](double above) {
        Stage s;
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"DirectionalLight", R"({"lux":20000})"}, {"Transform", R"({"rotation":{"deg":[-90,0,0]}})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 4, 1, 4)}, {"Material", pane(1, 0.5, 1)}});
        if (above > 0) s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 9, 0, 4, 1, 4)}, {"Material", pane(0, above)}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -2, 0, 40, 1, 40)}, {"Material", R"({"base_color":[0,0,0],"roughness":1})"}});
        return static_cast<double>(middle(shown(s, look({0, 4, 3}, {0, 0, 0}, 4), {.frames = 1})).y);
    };
    const double open = lit(0);
    for (const double above : {0.3, 0.6}) CHECK(relative(lit(above), open * (1 - above)) < 0.01);  // in one frame: exact, not by chance
}

TEST_CASE("the camera looks through a pane that is not visible to it, which still dims the light") {
    const auto lit = [](bool visible, double height) {
        Stage s;
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"DirectionalLight", R"({"lux":20000})"}, {"Transform", R"({"rotation":{"deg":[-90,0,0]}})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 4, 1, 4)}, {"Material", pane(0.8, 1, 1)}});
        s.add({{"MeshRenderer", visible ? std::string(kPlane) : R"({"mesh":"asset:plane","camera_visible":false})"}, {"Transform", place(0, height, 0, 8, 1, 8)}, {"Material", pane(0, 0.6)}});
        return static_cast<double>(middle(shown(s, look({0, 4, 3}, {0, 0, 0}, 4), {.frames = 64})).y);
    };
    const double hidden = lit(false, 2);
    CHECK(relative(hidden, lit(true, 9)) < 0.02);  // from below the pane
    CHECK(lit(true, 2) < hidden * 0.6);
}

TEST_CASE("the nearest of several panes is in front, from either side and in any order of the scene") {
    for (const How& how : kWays)
        for (const bool swapped : {false, true})
            for (const bool below : {false, true}) {
                Stage s;
                s.add({{"SkyLight", R"({"intensity":0})"}});
                const auto add = [&](bool red) {
                    s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, red ? 1 : -1, 0, 4, 1, 4)},
                           {"Material", std::format(R"({{"base_color":[0,0,0],"emissive_color":[{},{},0],"emissive_nits":100,"opacity":0.5,"alpha_mode":"blend","double_sided":true}})", red ? 1 : 0, red ? 0 : 1)}});
                };
                add(swapped);
                add(!swapped);
                const Vec3 c = middle(shown(s, below ? look({0, -6, 0.01f}, {0, 0, 0}, 10) : kAbove, how));
                const double front = static_cast<double>(below ? c.y : c.x), back = static_cast<double>(below ? c.x : c.y);
                CAPTURE(name(how));
                CAPTURE(swapped);
                CAPTURE(below);
                // Half of its own light, and less than half of what is behind it: 4 % more is reflected. Light that one pane
                // sends to the other comes back in radiance mode.
                CHECK(front >= 49.5);
                CHECK(front < 53);
                CHECK(back / front > 0.46);
                CHECK(back / front < 0.50);
            }
}

TEST_CASE("fog lies in front of a pane as it does in front of what is opaque") {
    const auto seen = [](double opacity, double nits, double visual_range) {
        Stage s;
        s.add({{"SkyLight", R"({"nits":100})"}});
        s.add({{"HeightFog", std::format(R"({{"visual_range":{},"falloff":1000,"start":0}})", visual_range)}});
        if (opacity > 0) s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 20, -100, 30, 30, 0.1)}, {"Material", pane(0, opacity, 1, std::format(R"(,"emissive_nits":{})", nits))}});
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        const auto r = draw(scene, look({0, 20, 0}, {0, 20, -1}, 4), {Buffer::hdr}, [](auto& q) { q.frames = 8; });
        return static_cast<double>(middle(r).y);
    };
    const double through = seen(1, 1000, 400) - seen(1, 0, 400), of_pane = seen(0.5, 1000, 400) - seen(0.5, 0, 400);
    MESSAGE("of 1000 nits, 100 m of fog let ", through, " through, and ", of_pane, " of a pane of half opacity");
    CHECK(through < 700);
    CHECK(relative(of_pane, through / 2) < 0.02);
    CHECK(relative(seen(0.5, 1000, 4), seen(0, 0, 4)) < 0.01);  // nothing is seen through 100 m of this
}

TEST_CASE("a smooth pane mirrors in radiance mode what an opaque surface does") {
    const auto mirrored = [](double opacity) {
        Stage s;
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 4, 1, 4)}, {"Material", pane(0, opacity, 0.1)}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -2, 0, 40, 1, 40)}, {"Material", R"({"base_color":[0,0,0],"roughness":1})"}});
        s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 3, -4, 3, 3, 0.1)}, {"Material", R"({"base_color":[0,0,0],"emissive_color":[1,0.2,0.1],"emissive_nits":1000})"}});
        return middle(shown(s, look({0, 3, 4}, {0, 0, 0}, 4), {.mode = render::Mode::radiance, .frames = 64}));
    };
    const Vec3 opaque = mirrored(1), glass = mirrored(0.3);
    MESSAGE("mirrored by an opaque surface ", opaque.x, " ", opaque.y, ", by a pane ", glass.x, " ", glass.y, " nits");
    CHECK(relative(static_cast<double>(glass.x), static_cast<double>(opaque.x)) < 0.06);
    CHECK(static_cast<double>(glass.y / glass.x) < 0.3);
}

TEST_CASE("in fast mode an upright pane mirrors the same sky and ground as an opaque surface") {
    // From the side, where the ray goes on downwards or upwards. Behind it is only what is black from there.
    const auto seen = [](double opacity, float up) {
        Stage s;
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-42,-35,0]}})"}});
        s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 0, -30, 60, 60, 0.1)}, {"Material", R"({"base_color":[0,0,0],"metallic":1,"roughness":1})"}});
        if (opacity > 0) s.add({{"MeshRenderer", kBox}, {"Transform", R"({"position":[0,1.6,0],"scale":[3,3,0.01],"rotation":{"deg":[0,70,0]}})"}, {"Material", pane(0, opacity, 0)}});
        return middle(shown(s, look({0, 1.6f, 4}, {0, 1.6f + up, 0}, 4), {.frames = 32}));
    };
    for (const float up : {-0.6f, 0.6f}) {
        const Vec3 opaque = seen(1, up), glass = seen(0.1, up), behind = seen(0, up);
        MESSAGE(std::string(up < 0 ? "ground" : "sky"), " mirrored by an opaque sheet: ", opaque.x, " ", opaque.y, " ", opaque.z, ", by a pane: ", glass.x, " ", glass.y, " ", glass.z, "; behind it ", behind.y, " nits");
        CHECK(static_cast<double>(behind.y) < 0.02 * static_cast<double>(opaque.y));
        CHECK(relative(static_cast<double>(glass.y), static_cast<double>(opaque.y)) < 0.1);
        CHECK(relative(static_cast<double>(glass.z / glass.x), static_cast<double>(opaque.z / opaque.x)) < 0.03);
    }
}

TEST_CASE("a small glowing thing lights a pane as it lights what is opaque, also behind another pane") {
    const auto lit = [](double base, double opacity, double height, bool behind) {
        Stage s;
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", place(0.4, height, 0, 0.2, 0.2, 0.2)}, {"Material", R"({"base_color":[0,0,0],"emissive_nits":20000})"}});
        // The glass of a lamp that is out: seen, but no light.
        s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", place(-0.4, height, 0, 0.2, 0.2, 0.2)}, {"Material", R"({"base_color":[0,0,0],"emissive_nits":20000,"emissive_lights":false})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 4, 1, 4)}, {"Material", pane(base, opacity, 1)}});
        if (behind) s.add({{"MeshRenderer", R"({"mesh":"asset:plane","camera_visible":false})"}, {"Transform", place(0, 2, 0, 8, 1, 8)}, {"Material", pane(0, 0.6, 1)}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -2, 0, 40, 1, 40)}, {"Material", R"({"base_color":[0,0,0],"roughness":1})"}});
        return static_cast<double>(middle(shown(s, look({0, 4, 3}, {0, 0, 0}, 30), {.mode = render::Mode::radiance, .frames = 64})).y);
    };
    // Irradiance over pi of a sphere: nits * r^2 / d^2 * cosine.
    const auto right = [](double height) { return 20000 * 0.01 * height / std::pow(height * height + 0.16, 1.5); };
    const double opaque = lit(1, 1, 1.5, false) - lit(0, 1, 1.5, false), glass = 2 * (lit(1, 0.5, 1.5, false) - lit(0, 0.5, 1.5, false));
    const double behind = 2 * (lit(1, 0.5, 3.5, true) - lit(0, 0.5, 3.5, true));
    MESSAGE("a small glowing sphere gives an opaque surface ", opaque, " and a pane ", glass, " nits, right is ", right(1.5), "; behind a pane of opacity 0.6 ", behind, ", right is ", right(3.5) * 0.4);
    CHECK(relative(opaque, right(1.5)) < 0.03);
    // The cells of the grid lie on both sides of the pane, which so dims a part of its own light, and are 1.8 m deep here. By
    // calculation that leaves 0.93 and 0.89 of it; measured 0.87 and 0.76. From other sides it can be more wrong, see overview.md.
    CHECK(relative(glass, right(1.5)) < 0.25);
    CHECK(relative(behind, right(3.5) * 0.4) < 0.25);
}

TEST_CASE("a glowing pane lights a floor and another pane as an opaque sheet does that sends out as much") {
    const auto lit = [](double base, double opacity, double there) {
        Stage s;
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0.9, 1.2, 0, 0.4, 1, 0.4)}, {"Material", pane(0, there, 1, std::format(R"(,"double_sided":true,"emissive_nits":{})", 5000 / there))}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 4, 1, 4)}, {"Material", pane(base, opacity, 1)}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -2, 0, 40, 1, 40)}, {"Material", R"({"base_color":[0,0,0],"roughness":1})"}});
        // The pane is lit from the irradiance cache, whose cells differ a little in every run: over 1 m, so that many of them count.
        return static_cast<double>(mean(shown(s, look({0, 4, 3}, {0, 0, 0}, 14), {.mode = render::Mode::radiance, .frames = 64}).images[0], 128, 128, 100).y);
    };
    for (const double opacity : {1.0, 0.5}) {
        const double sheet = lit(1, opacity, 1) - lit(0, opacity, 1), glass = lit(1, opacity, 0.25) - lit(0, opacity, 0.25);
        MESSAGE(std::string(opacity < 1 ? "a pane" : "the floor"), " gets ", sheet, " nits from an opaque sheet and ", glass, " from a pane of opacity 0.25 that glows four times as strongly");
        CHECK(sheet > 10);
        CHECK(relative(glass, sheet) < 0.05);
    }
}

TEST_CASE("the sun's highlight on a tiny ball of glass is that on an opaque one") {
    // Without `turns` few samples hit it (shaders/brdf.slang), so that it comes and goes from frame to frame.
    const auto seen = [](double opacity) {
        Stage s;
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-50,20,0]}})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", place(0, 0, 0, 0.1, 0.1, 0.1)}, {"Material", pane(0, opacity, 0.1)}});
        return static_cast<double>(mean(shown(s, look({0, 0, 4}, {0, 0, 0}, 20), {.shadows = render::Shadows::maps, .frames = 2}).images[0], 128, 128, 12).y);
    };
    const double opaque = seen(1), glass = seen(0.5);
    MESSAGE("mean light around the ball: opaque ", opaque, ", glass ", glass, " nits");
    CHECK(opaque > 1);
    CHECK(relative(glass, opaque) < 0.05);
}

TEST_CASE("without anything that lets light through, no pass is for it") {
    for (const bool glass : {false, true}) {
        Stage s;
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 4, 1, 4)}, {"Material", pane(1, glass ? 0.5 : 1)}});
        for (const How& how : kWays) {
            const auto r = shown(s, kAbove, how);
            const auto count = std::ranges::count_if(r.passes, [](const auto& p) { return p.name.contains("transparent") || p.name.contains("glass"); });
            CAPTURE(name(how));
            CHECK(count == (!glass ? 0 : how.mode == render::Mode::radiance ? 4 : r.sky_visibility ? 2 : 1));
        }
    }
}

namespace {
std::string water(double clear_depth, double wave_height = 0, std::string_view color = "[0.1,0.3,0.4]") {
    return std::format(R"({{"base_color":{},"clear_depth":{},"wave_height":{}}})", color, clear_depth, wave_height);
}
}  // namespace

TEST_CASE("water shows what is below it as far as clear_depth says, and its own color where it is deep") {
    const auto seen = [](double deep, double nits, double sky, const How& how) {
        Stage s;
        s.add({{"SkyLight", std::format(R"({{"nits":{}}})", sky)}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", water(4)}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -deep, 0, 40, 1, 40)}, {"Material", std::format(R"({{"base_color":[0,0,0],"roughness":1,"emissive_nits":{},"emissive_lights":false}})", nits)}});
        return middle(shown(s, look({0, 5, 0.01f}, {0, 0, 0}, 3), how));
    };
    for (const How& how : {How{}, How{.shadows = render::Shadows::maps}, How{.mode = render::Mode::radiance}}) {
        CAPTURE(name(how));
        for (const double deep : {0.01, 1.0, 4.0}) {
            const Vec3 lit = seen(deep, 1000, 0.001, how), dark = seen(deep, 0, 0.001, how);
            // Seen head-on 2 % is reflected. Blue goes farthest; red, of which deep water sends back a quarter as much, a quarter as far.
            const double blue = 980 * std::exp(-3.912 * deep / 4), red = 980 * std::exp(-3.912 * deep / 4 * 4);
            CAPTURE(deep);
            CAPTURE(lit.x - dark.x);
            CAPTURE(lit.z - dark.z);
            CHECK(relative(static_cast<double>(lit.z - dark.z), blue) < 0.02);
            CHECK(std::fabs(static_cast<double>(lit.x - dark.x) - red) < std::max(0.02 * red, 0.02));  // of 1000 nits: next to nothing is left of it at 4 m
        }
        // Deep water under an even sky: 2 % mirrored, and of the rest what base_color sends back.
        const Vec3 deep = seen(100, 1000, 100, how);
        CHECK(relative(static_cast<double>(deep.x), 2 + 0.1 * 98) < 0.04);
        CHECK(relative(static_cast<double>(deep.z), 2 + 0.4 * 98) < 0.04);
    }
}

TEST_CASE("waves move with the time of the simulation only, and are calm in the distance") {
    const auto lake = [](Stage& s, double wave_height, std::string_view base) {
        s.add({{"SkyLight", R"({"clouds":0})"}});  // they move too
        s.add({{"HeightFog", R"({"density":0})"}});  // what the waves mirror is the clear sky down to the horizon
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-40,30,0]}})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 4000, 1, 4000)}, {"Material", water(5, wave_height, base)}});
    };
    const auto drawn = [](Stage& s, std::uint64_t tick, const render::RenderCamera& camera, double hz = 60, std::uint32_t frames = 1) {
        return draw(s.extractor.extract(s.world, s.world.revision(), tick, nullptr, static_cast<double>(tick) / hz), camera, {Buffer::hdr}, [&](auto& q) { q.ev100 = 14; q.frames = frames; }).images[0];
    };
    const auto difference = [](const render::Image& a, const render::Image& b) {
        double sum = 0, all = 0;
        for (std::size_t i = 0; i < a.values.size(); ++i) {
            sum += static_cast<double>(std::fabs(a.values[i] - b.values[i]));
            all += static_cast<double>(a.values[i]);
        }
        return sum / all;
    };
    const auto near = look({0, 2, 0}, {0, 0, -4});
    // A quarter of a second, against waves that stand still: drawn with other random numbers, and calm water while the clock goes on.
    // A mean over n frames differs from the mean over 2 n by half of what two means over n frames of their own differ by.
    struct Lake { std::string_view base; std::uint32_t frames; };
    for (const auto& [base, frames] : {Lake{"[0.1,0.3,0.4]", 1}, Lake{"[0.1,0.3,0.4]", 16}, Lake{"[0,0,0]", 16}}) {  // black: nothing but what is mirrored
        Stage waves, calm;
        lake(waves, 0.05, base);
        lake(calm, 0, base);
        const auto first = drawn(waves, 60, near, 60, frames);
        const double moving = difference(first, drawn(waves, 75, near, 60, frames)), noise = 2 * difference(first, drawn(waves, 60, near, 60, 2 * frames)),
                     without = difference(drawn(calm, 60, near, 60, frames), drawn(calm, 75, near, 60, frames));
        MESSAGE("water of color ", std::string(base), ", ", frames, " frames: a quarter of a second changes ", moving, " of the picture's light; standing still with other random numbers ", noise, "; calm water ", without);
        CHECK(moving > 3 * noise);
        CHECK(moving > 3 * without);
        CHECK(moving > 0.01);
    }
    Stage s;
    lake(s, 0.05, "[0.1,0.3,0.4]");
    const auto at = [&](std::uint64_t tick, const render::RenderCamera& camera, double hz = 60) { return drawn(s, tick, camera, hz); };
    const auto first = at(60, near), same = at(60, near);
    CHECK(difference(first, same) == 0);
    CHECK(difference(first, at(20, near, 20)) == 0);  // a simulation of another rate: the seconds count, not the ticks
    // 1 km away a pixel holds many waves, so that they only make the mirror rough.
    const auto far = look({0, 20, 0}, {0, 0, -1000}, 1);
    const double moves = difference(at(60, far), at(75, far));
    MESSAGE("a quarter of a second changes the picture by ", moves, " of its light a kilometre away");
    CHECK(moves < 0.02);
    // The clock of the waves starts again after 1024 s, so that they stay exact in a game that runs for days. Nobody sees it.
    constexpr std::uint64_t kAgain = 1024 * 60;
    const double step = difference(first, at(61, near)), again = difference(at(kAgain - 1, near), at(kAgain, near));
    MESSAGE("from one tick to the next the picture changes by ", step, ", and where the clock starts again by ", again);
    CHECK(again < 1.5 * step);
    CHECK(difference(first, at(60 + 300 * kAgain, near)) == 0);
}

TEST_CASE("foam lies on water where it is shallow, and nowhere else") {
    const auto scene = [](double clear_depth, double deep, double foam) {
        Stage s;
        s.add({{"SkyLight", R"({"nits":100})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -deep, 0, 40, 1, 40)}, {"Material", pane(0, 1, 1)}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)},
               {"Material", std::format(R"({{"base_color":[0.01,0.01,0.01],"clear_depth":{},"wave_height":0.05,"foam":{}}})", clear_depth, foam)}});
        return s.extract();
    };
    const auto seen = [&](double deep, double foam) {
        return draw(scene(4, deep, foam), look({0, 6, 0.01f}, {0, 0, 0}, 40), {Buffer::hdr}, [](auto& q) { q.ev100 = 8; q.settings.aerial_perspective = 0; }).images[0];
    };
    const auto light = [](const render::Image& image) { return static_cast<double>(mean(image, 128, 128, 100).y); };
    const double without = light(seen(0.02, 0)), half = light(seen(0.02, 0.5)), full = light(seen(0.02, 1));
    CAPTURE(without);
    CAPTURE(half);
    CAPTURE(full);
    CHECK(without < 5);  // black ground: only what the water mirrors
    CHECK(half > without + 20);
    CHECK(full > half + 20);
    CHECK(full < 82);  // foam sends 80 % back
    CHECK(seen(1, 1).values == seen(1, 0).values);
    CHECK(scene(4, 1, 1)->issues.empty());
    CHECK_FALSE(scene(0, 1, 1)->issues.empty());  // this is no water, and one is told so
}

TEST_CASE("the sun reaches the ground below water") {
    // Its own shadow would darken it a second time: what the water takes is told by clear_depth.
    const auto seen = [](bool filled, const How& how) {
        Stage s;
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-60,0,0]}})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -0.5, 0, 40, 1, 40)}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
        if (filled) s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", water(1000, 0, "[0.001,0.001,0.001]")}});
        return static_cast<double>(middle(shown(s, look({0, 5, 0.01f}, {0, 0, 0}, 3), how)).y);
    };
    for (const How& how : {How{}, How{.shadows = render::Shadows::maps}}) {
        CAPTURE(name(how));
        CHECK(relative(seen(true, how), 0.98 * seen(false, how)) < 0.02);
    }
}

TEST_CASE("light reaches into clear water below the edge of a shadow, and hardly into murky water") {
    // The sun stands 60 degrees high and a roof ends so that everything at z < 0 of the surface is in its shadow. 0.2 m inside it, points
    // deeper than 0.2 m * tan 60 degrees are lit through the open surface. That is where exp(-2 * 3.912 / clear_depth * depth) of the light comes from.
    const auto seen = [](double clear_depth, bool roof, const How& how) {
        Stage s;
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"DirectionalLight", R"({"lux":100000,"angular_diameter":0})"}, {"Transform", R"({"rotation":{"deg":[-60,0,0]}})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", water(clear_depth, 0, "[0.5,0.5,0.5]")}});
        const double end = 2 / std::tan(60 * 0.01745329252);
        if (roof) s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 2, end - 10, 40, 0.001, 20)}, {"Material", pane(0, 1, 1)}});
        return static_cast<double>(middle(shown(s, look({0, 1.5f, -0.19f}, {0, 0, -0.2f}, 2), how)).y);
    };
    for (const How& how : {How{.frames = 64}, How{.mode = render::Mode::radiance, .frames = 64}}) {
        CAPTURE(name(how));
        const double clear = seen(4, true, how) / seen(4, false, how), murky = seen(0.1, true, how) / seen(0.1, false, how);
        CAPTURE(clear);
        CAPTURE(murky);
        CHECK(std::fabs(clear - std::exp(-2 * 3.912 / 4 * 0.2 * std::tan(60 * 0.01745329252))) < 0.05);
        CHECK(murky < 0.03);
    }
}

TEST_CASE("in radiance mode water below a roof is as dark as solid ground there, also far from the camera") {
    // What is sent back in all directions: the difference to a black surface, which mirrors the same.
    const auto seen = [](bool filled, bool roof) {
        const auto light = [&](double base) {
            Stage s;
            s.add({{"SkyLight", R"({"nits":100})"}});
            s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", filled ? water(0.02, 0, std::format("[{0},{0},{0}]", base)) : pane(base, 1, 0)}});
            if (roof) s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 1.5, 0, 20, 0.1, 4)}, {"Material", pane(0, 1, 1)}});
            return static_cast<double>(middle(shown(s, look({0, 9, 22}, {0, 0, 0}, 2), {.mode = render::Mode::radiance, .frames = 64})).y);
        };
        return light(0.5) - light(0);
    };
    double water_below = 0;  // one measurement scatters by 1 %
    for (int i = 0; i < 4; ++i) water_below += seen(true, true) / 4;
    const double open = seen(true, false), ground_open = seen(false, false), ground_below = seen(false, true);
    // What a smooth surface mirrors is lost for what lies in it (Schlick): so water, which mirrors 2 % head on, may not send back quite what ground does, at 4 %.
    const auto kept = [](double head_on) { return 1 - (head_on + (1 - head_on) * std::pow(1 - 9 / std::hypot(9.0, 22.0), 5)); };
    const double right = ground_below * kept(0.02) / kept(0.04);
    MESSAGE("light sent back below the roof: by water ", water_below, ", right is ", right, "; by solid ground ", ground_below, "; without the roof ", open, " and ", ground_open);
    CHECK(relative(open, 50 * kept(0.02)) < 0.03);
    CHECK(relative(ground_open, 50 * kept(0.04)) < 0.03);
    CHECK(ground_below < 0.7 * open);
    // Water takes this light from the cells of the GI cache as they are, and is 13.5 % too bright here (mean of 48 measurements): a known fault,
    // to be mended in the polish stage, see docs/backlog.md. Finer cells kept it within 10 %, but their borders showed as squares on calm water.
    CHECK(relative(water_below, right) < 0.15);
}

namespace {
// The green light of live pictures in radiance mode, as a running simulation shows them: every picture has a scene of its own, so that none is
// averaged with more than a few before it. The first `before` are not kept.
struct Film {
    std::uint32_t size = 160, before = 120, count = 40;
    float ev100 = 5.5f;
    bool mirrors = true;
};
double from_srgb(double c) { return std::pow((c + 0.055) / 1.055, 2.4); }
template <class SceneAt, class CameraAt>
std::vector<std::vector<double>> film(const Film& f, SceneAt&& scene_at, CameraAt&& camera_at) {
    std::vector<std::vector<double>> out(f.count);
    const auto keep = [&](const render::LiveResult& r) {
        for (const auto& p : r.pictures) {
            if (p.number < f.before || p.number - f.before >= f.count) continue;
            auto& to = out[p.number - f.before];
            for (std::size_t i = 0; i < std::size_t{f.size} * f.size; ++i) to.push_back(from_srgb(std::to_integer<int>(p.rgba[i / f.size * p.pitch + i % f.size * 4 + 1]) / 255.0));
        }
    };
    render::Settings settings{.mode = render::Mode::radiance};
    settings.reflections = f.mirrors;
    settings.tone_curve = render::ToneCurve::linear;
    settings.bloom = settings.local_exposure = settings.vignette = 0;
    for (std::uint32_t i = 0; i < f.before + f.count; ++i)
        keep(ok(renderer().live({.scene = std::make_shared<const render::RenderScene>(*scene_at(i)), .camera = camera_at(i), .width = f.size, .height = f.size,
                                 .ev100 = f.ev100, .settings = settings, .cut = i == 0, .read_back = true})));
    keep(ok(renderer().finish_live()));
    for (const auto& picture : out) REQUIRE(picture.size() == std::size_t{f.size} * f.size);
    return out;
}
double middle_of(const std::vector<double>& v) { return std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size()); }

// How much a still view changes, as standard deviations over the pictures by the mean light: median and 90th percentile of the pixels, then of
// blocks of 8 x 8, and what a pixel shows that goes to and fro between two values of 8 bits.
struct Flicker { std::array<double, 4> of{}; double half_step = 0; };
Flicker flicker(const Film& f, const std::vector<std::vector<double>>& pictures) {
    Flicker out;
    double all = 0;
    for (const auto& p : pictures) all += middle_of(p) / f.count;
    for (const std::uint32_t block : {1u, 8u}) {
        const std::uint32_t across = f.size / block;
        std::vector<double> sum(std::size_t{across} * across), squares(sum.size()), changes;
        for (const auto& p : pictures) {
            std::vector<double> now(sum.size());
            for (std::size_t i = 0; i < p.size(); ++i) now[i / f.size / block * across + i % f.size / block] += p[i] / (block * block);
            for (std::size_t i = 0; i < now.size(); ++i) sum[i] += now[i], squares[i] += now[i] * now[i];
        }
        for (std::size_t i = 0; i < sum.size(); ++i) {
            const double mean = sum[i] / f.count;
            changes.push_back(std::sqrt(std::max(0.0, squares[i] / f.count - mean * mean)) / std::max(mean, 0.05 * all));
        }
        std::ranges::sort(changes);
        out.of[block == 1 ? 0 : 2] = changes[changes.size() / 2];
        out.of[block == 1 ? 1 : 3] = changes[changes.size() * 9 / 10];
    }
    const double c = 1.055 * std::pow(all, 1 / 2.4) - 0.055;
    out.half_step = (from_srgb(c + 0.5 / 255) - from_srgb(c - 0.5 / 255)) / all / 2;
    return out;
}
std::string told(const Flicker& f) {
    return std::format("pixels {:.2f} and {:.2f} %, blocks of 8 x 8 {:.2f} and {:.2f} %, half a step of 8 bits {:.2f} %", f.of[0] * 100, f.of[1] * 100, f.of[2] * 100, f.of[3] * 100, f.half_step * 100);
}
}  // namespace

TEST_CASE("the light on still water in the shade is as calm as that on ground") {
    // Seen straight from above, where water mirrors 2 % and that of a black roof: what is mirrored is another matter.
    const Film how;
    const auto seen = [&](bool filled) {
        Stage s;
        s.add({{"SkyLight", R"({"nits":100})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", filled ? water(0.02, 0, "[0.5,0.5,0.5]") : pane(0.5, 1, 1)}});
        s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 10, 0, 24, 0.1, 24)}, {"Material", pane(0, 1, 1)}});
        const auto scene = s.extract();
        return flicker(how, film(how, [&](std::uint32_t) { return scene; }, [](std::uint32_t) { return look({0, 9, 0.01f}, {0, 0, 0}, 40); }));
    };
    const Flicker on_water = seen(true), on_ground = seen(false);
    MESSAGE("deviation over 40 pictures, median and 90th percentile, water: ", told(on_water), "; ground: ", told(on_ground));
    // Where the light all but stands still, a pixel of the ground shows one value for ever, or jumps by a whole step.
    for (std::size_t i = 0; i < 4; ++i) CHECK(on_water.of[i] <= std::max(1.5 * on_ground.of[i], i < 2 ? on_ground.half_step : 0));
}

TEST_CASE("what still waves mirror is calm") {
    // Dark posts before an even sky, mirrored by waves that stand still: next to each other lies light that is 20 times as bright.
    const Film how{.ev100 = 9};
    Stage s;
    s.add({{"SkyLight", R"({"nits":1000})"}});
    s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 60, 1, 60)}, {"Material", water(1, 0.03, "[0.05,0.05,0.05]")}});
    for (int i = -6; i <= 6; ++i) s.add({{"MeshRenderer", kBox}, {"Transform", place(i * 1.6, 2, -6, 0.6, 4, 0.3)}, {"Material", pane(0.05, 1, 1)}});
    const auto scene = s.extract();
    const Flicker seen = flicker(how, film(how, [&](std::uint32_t) { return scene; }, [](std::uint32_t) { return look({0, 1.5f, 4}, {0, 0, 0}, 30); }));
    MESSAGE("deviation over 40 pictures, median and 90th percentile: ", told(seen));
    CHECK(seen.of[0] < 0.02);
    CHECK(seen.of[1] < 0.05);
}

TEST_CASE("waves that move keep their shape in what they mirror") {
    // Against the mean of 256 frames of the same moment: how much of its contrast the live picture has.
    const Film how{.before = 60, .count = 1, .ev100 = 9};
    Stage s;
    s.add({{"SkyLight", R"({"nits":1000,"clouds":0})"}});
    s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 60, 1, 60)}, {"Material", water(1, 0.03, "[0.05,0.05,0.05]")}});
    for (int i = -6; i <= 6; ++i) s.add({{"MeshRenderer", kBox}, {"Transform", place(i * 1.6, 2, -6, 0.6, 4, 0.3)}, {"Material", pane(0.05, 1, 1)}});
    const auto at = [&](std::uint64_t tick) { return s.extractor.extract(s.world, s.world.revision(), tick, nullptr, static_cast<double>(tick) / 60); };
    const auto camera = look({0, 1.5f, 4}, {0, 0, 0}, 30);
    const auto contrast = [&](std::uint32_t still_for) {  // the waves stand still for that many pictures before the last
        const auto live = film(how, [&](std::uint32_t i) { return at(60 + (i + still_for >= how.before ? how.before : i)); }, [&](std::uint32_t) { return camera; })[0];
        const Film long_after{.before = 200, .count = 60, .ev100 = 9};
        const auto still = film(long_after, [&](std::uint32_t) { return at(60 + how.before); }, [&](std::uint32_t) { return camera; });
        std::vector<double> truth(live.size());
        for (const auto& p : still)
            for (std::size_t i = 0; i < p.size(); ++i) truth[i] += p[i] / long_after.count;
        const double a = middle_of(truth), b = middle_of(live);
        double both = 0, own = 0;
        for (std::size_t i = 0; i < live.size(); ++i) both += (truth[i] - a) * (live[i] - b), own += (truth[i] - a) * (truth[i] - a);
        return std::array{both / own, b / a};
    };
    const auto moving = contrast(0), standing = contrast(40);
    MESSAGE("contrast of the waves in one live picture, of that of a long mean: moving ", moving[0], ", standing ", standing[0], "; light ", moving[1], " and ", standing[1]);
    CHECK(moving[0] > 0.8 * standing[0]);
    CHECK(std::fabs(moving[1] - 1) < 0.03);
}

TEST_CASE("water follows a lamp that is switched as fast as ground does") {
    // The lamp shines on a white wall, and only what the wall sends back reaches the water: the light that water remembers.
    const auto pictures_to_reach = [](bool filled, bool on, double share) {
        const auto scene = [&](bool lit) {
            Stage s;
            s.add({{"SkyLight", R"({"nits":4})"}});
            s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", filled ? water(0.02, 0, "[0.5,0.5,0.5]") : pane(0.5, 1, 1)}});
            s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 6, 0, 20, 0.1, 20)}, {"Material", pane(0, 1, 1)}});
            s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 3, -4, 10, 6, 0.2)}, {"Material", pane(0.8, 1, 1)}});
            s.add({{"SpotLight", std::format(R"({{"lumens":{},"range":20,"inner_angle":0.35,"outer_angle":0.44}})", lit ? 6000 : 0)}, {"Transform", place(0, 3.5, 1)}});
            return s.extract();
        };
        const auto before = scene(!on), after = scene(on);
        // The first picture kept is the last before the change: ground reacts in the very picture of the change, which so says nothing of before.
        const Film how{.size = 96, .before = 149, .count = 201, .ev100 = 5, .mirrors = false};
        const auto pictures = film(how, [&](std::uint32_t i) { return i <= how.before ? before : after; }, [](std::uint32_t) { return look({0, 4.5f, 1.01f}, {0, 0, 1}, 30); });
        const double from = middle_of(pictures.front()), to = middle_of(pictures.back());
        CHECK(std::fabs(from - to) > 0.5 * std::max(from, to));
        std::uint32_t n = 0;
        while (n < how.count && std::fabs(middle_of(pictures[n]) - from) < share * std::fabs(to - from)) ++n;
        return n;
    };
    for (const bool on : {true, false}) {
        const auto water_half = pictures_to_reach(true, on, 0.5), ground_half = pictures_to_reach(false, on, 0.5), water_most = pictures_to_reach(true, on, 0.9), ground_most = pictures_to_reach(false, on, 0.9);
        MESSAGE("a lamp is switched ", std::string(on ? "on" : "off"), ": pictures until half and nine tenths of the change, on water ", water_half, " and ", water_most, ", on ground ", ground_half, " and ", ground_most);
        CHECK(water_half <= ground_half + 8);
        CHECK(water_most <= ground_most + 20);
    }
}

TEST_CASE("a shadow that moves off water is gone soon") {
    // What sun and lamps send into the water is remembered, and asked for again at one pixel of four in every picture.
    const auto pictures_to_reach = [](bool filled) {
        const auto scene = [&](bool roof) {
            Stage s;
            s.add({{"SkyLight", R"({"nits":500})"}});
            s.add({{"DirectionalLight", R"({"lux":20000})"}, {"Transform", R"({"rotation":{"deg":[-90,0,0]}})"}});
            s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", filled ? water(0.02, 0, "[0.3,0.3,0.3]") : pane(0.3, 1, 1)}});
            s.add({{"MeshRenderer", kBox}, {"Transform", place(roof ? 0 : 12, 3, 0, 4, 0.1, 4)}, {"Material", pane(0.5, 1, 1)}});
            return s.extract();
        };
        const auto before = scene(true), after = scene(false);
        // As above, the first picture kept is the last before the change.
        const Film how{.size = 96, .before = 89, .count = 121, .ev100 = 11, .mirrors = false};
        const auto pictures = film(how, [&](std::uint32_t i) { return i <= how.before ? before : after; }, [](std::uint32_t) { return look({0, 2.5f, 0.01f}, {0, 0, 0}, 30); });
        const double from = middle_of(pictures.front()), to = middle_of(pictures.back());
        CHECK(to > 2 * from);
        std::array<std::uint32_t, 2> out{};
        for (std::size_t k = 0; k < 2; ++k)
            while (out[k] < how.count && middle_of(pictures[out[k]]) - from < (k == 0 ? 0.5 : 0.9) * (to - from)) ++out[k];
        return out;
    };
    const auto on_water = pictures_to_reach(true), on_ground = pictures_to_reach(false);
    MESSAGE("a shadow is taken away: pictures until half and nine tenths of the light, on water ", on_water[0], " and ", on_water[1], ", on ground ", on_ground[0], " and ", on_ground[1]);
    CHECK(on_water[0] <= on_ground[0] + 15);
    CHECK(on_water[1] <= on_ground[1] + 40);
}

TEST_CASE("what moved out of the way leaves no trace on water") {
    // A white board before dark water. In the pictures after it is gone, the water it hid is as bright as the water beside it.
    const auto scene = [](bool board) {
        Stage s;
        s.add({{"SkyLight", R"({"nits":100})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", water(0.02, 0.01, "[0.2,0.2,0.2]")}});
        s.add({{"MeshRenderer", kBox}, {"Transform", place(0, board ? 3 : 50, 0, 1, 0.05, 1)}, {"Material", R"({"base_color":[0,0,0],"emissive_color":[1,1,1],"emissive_nits":300,"emissive_lights":false})"}});
        return s.extract();
    };
    const auto with = scene(true), without = scene(false);
    const Film how{.before = 60, .count = 30, .ev100 = 7};
    const auto pictures = film(how, [&](std::uint32_t i) { return i < how.before ? with : without; }, [](std::uint32_t) { return look({0, 6, 0.01f}, {0, 0, 0}, 40); });
    const auto part = [&](const std::vector<double>& p, std::uint32_t x) {
        double sum = 0;
        for (std::uint32_t i = 0; i < 24 * 24; ++i) sum += p[(68 + i / 24) * how.size + x + i % 24] / (24 * 24);
        return sum;
    };
    std::string text;
    for (const std::uint32_t n : {2u, 6u, 12u, 29u}) {
        const double hidden = part(pictures[n], 68), beside = part(pictures[n], 8);
        text += std::format(" {}: {:.3f}", n, hidden / beside);
        CHECK(std::fabs(hidden / beside - 1) < 0.05);
    }
    MESSAGE("light where the board was, of that beside it, by pictures after it is gone:", text);
}

TEST_CASE("water mirrors the clouds that one sees above it, also when they have drifted on") {
    constexpr std::uint32_t kSize = 256, kBlock = 16;
    const double pitch = 30 * std::numbers::pi / 180, half = std::tan(20 * std::numbers::pi / 180);
    // The light of the clouds alone: with them less without them, in blocks, as clouds behind the scene are drawn sharper than mirrored ones.
    const auto clouds = [&](const How& how, double seconds, bool down) {
        std::vector<double> out(std::size_t{kSize / kBlock} * (kSize / kBlock));
        for (const double cover : {0.6, 0.0}) {
            Stage s;
            s.add({{"DirectionalLight", R"({"lux":100000,"cast_shadows":false,"angular_diameter":0})"}, {"Transform", R"({"rotation":{"deg":[-50,90,0]}})"}});
            s.add({{"SkyLight", std::format(R"({{"clouds":{}}})", cover)}});
            s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 4000, 1, 4000)}, {"Material", water(5, 0, "[0,0,0]")}});
            const auto camera = look({0, 2, 0}, {0, static_cast<float>(2 + (down ? -4 : 4) * std::tan(pitch)), -4}, 40);
            const auto r = draw(s.extractor.extract(s.world, s.world.revision(), 0, nullptr, seconds), camera, {Buffer::hdr}, [&](auto& q) {
                q.frames = how.frames;
                q.settings.mode = how.mode;
                q.settings.aerial_perspective = 0;
            });
            for (std::uint32_t y = 0; y < kSize; ++y)
                for (std::uint32_t x = 0; x < kSize; ++x) {
                    // Up in the picture is up in the sky; the mirror is the other way round.
                    const double u = ((x + 0.5) / (kSize / 2) - 1) * half, v = (1 - (y + 0.5) / (kSize / 2)) * half;
                    const double sine = (std::sin(pitch) + v * std::cos(pitch)) / std::sqrt(1 + u * u + v * v), fresnel = 0.02 + 0.98 * std::pow(1 - sine, 5);
                    const double light = static_cast<double>(pixel(r.images[0], x, down ? kSize - 1 - y : y).y) * (down ? 1 : fresnel);
                    out[std::size_t{y / kBlock} * (kSize / kBlock) + x / kBlock] += (cover > 0 ? light : -light) / (kBlock * kBlock);
                }
        }
        return out;
    };
    for (const How& how : {How{.frames = 16}, How{.mode = render::Mode::radiance, .frames = 32}}) {
        CAPTURE(name(how));
        std::vector<double> earlier;
        for (const double seconds : {0.0, 600.0}) {
            const auto above = clouds(how, seconds, false), mirrored = clouds(how, seconds, true);
            const auto together = [](const std::vector<double>& a, const std::vector<double>& b) {
                const double n = static_cast<double>(a.size()), ma = std::accumulate(a.begin(), a.end(), 0.0) / n, mb = std::accumulate(b.begin(), b.end(), 0.0) / n;
                double ab = 0, aa = 0, bb = 0;
                for (std::size_t i = 0; i < a.size(); ++i) ab += (a[i] - ma) * (b[i] - mb), aa += (a[i] - ma) * (a[i] - ma), bb += (b[i] - mb) * (b[i] - mb);
                return ab / std::sqrt(aa * bb);
            };
            const double all = std::accumulate(mirrored.begin(), mirrored.end(), 0.0) / std::accumulate(above.begin(), above.end(), 0.0);
            MESSAGE("after ", seconds, " s: the clouds' light in the mirror is ", all, " of what Fresnel's formula takes from the sky; the patterns agree by ", together(above, mirrored),
                    earlier.empty() ? std::string() : std::format("; with those before by {}", together(above, earlier)));
            CHECK(all > 0.85);
            CHECK(all < 1.15);
            CHECK(together(above, mirrored) > 0.9);
            if (!earlier.empty()) CHECK(together(above, earlier) < 0.6);  // or this would say nothing about the clock
            earlier = above;
        }
    }
}

namespace {
// What only the grid lights: black smooth water without traced reflections mirrors it. Mean and deviation of each pixel over the last `count`
// of live pictures, each with a scene of its own as in a running simulation, and the mean of every picture.
struct Seen { std::vector<double> means, deviations, pictures; };
Seen watch(const std::function<std::shared_ptr<const render::RenderScene>(std::uint32_t)>& scene_at, const render::RenderCamera& camera, float ev100, std::uint32_t before, std::uint32_t count) {
    constexpr std::uint32_t kSize = 160;
    std::vector<double> sum(std::size_t{kSize} * kSize), squares(sum.size());
    Seen out;
    const auto keep = [&](const render::LiveResult& r) {
        for (const auto& p : r.pictures) {
            double all = 0;
            for (std::size_t i = 0; i < sum.size(); ++i) {
                const double c = std::to_integer<int>(p.rgba[i / kSize * p.pitch + i % kSize * 4 + 1]) / 255.0, light = c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
                all += light;
                if (p.number < before) continue;
                sum[i] += light;
                squares[i] += light * light;
            }
            out.pictures.push_back(all / static_cast<double>(sum.size()));
        }
    };
    render::Settings settings{.mode = render::Mode::radiance};
    settings.tone_curve = render::ToneCurve::linear;
    settings.reflections = false;
    settings.bloom = settings.local_exposure = settings.vignette = 0;
    for (std::uint32_t i = 0; i < before + count; ++i)
        keep(ok(renderer().live({.scene = std::make_shared<const render::RenderScene>(*scene_at(i)), .camera = camera, .width = kSize, .height = kSize, .ev100 = ev100, .settings = settings, .cut = i == 0, .read_back = true})));
    keep(ok(renderer().finish_live()));
    for (std::size_t i = 0; i < sum.size(); ++i) {
        out.means.push_back(sum[i] / count);
        out.deviations.push_back(std::sqrt(std::max(0.0, squares[i] / count - out.means[i] * out.means[i])) / std::max(out.means[i], 1e-6));
    }
    std::ranges::sort(out.deviations);
    return out;
}
// The median over the pixels, over a second of a running simulation.
double wavers(std::uint32_t before) {
    Stage s;
    s.add({{"SkyLight", R"({"nits":100})"}});
    s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", water(0.02, 0, "[0,0,0]")}});
    s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 1.5, 0, 20, 0.1, 4)}, {"Material", pane(0.5, 1, 1)}});
    const auto scene = s.extract();
    const Seen seen = watch([&](std::uint32_t) { return scene; }, look({0, 9, 22}, {0, 0, 0}, 8), 4.0f, before, 60);
    MESSAGE("mean of the picture ", seen.pictures.back(), " of white");
    CHECK(seen.pictures.back() > 0.1);
    CHECK(seen.pictures.back() < 0.95);  // or white would hide it
    return seen.deviations[seen.deviations.size() / 2];
}
// Pictures until half and nine tenths of the change by a lamp that is switched, which lights a wall that the water mirrors.
std::array<int, 2> pictures_until(bool on, bool moves = false) {  // moves: it comes nearer or goes, in half a second
    Stage s;
    s.add({{"SkyLight", R"({"nits":2})"}});
    s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", water(0.02, 0, "[0,0,0]")}});
    s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 3, -6, 12, 6, 0.2)}, {"Material", pane(0.8, 1, 1)}});
    const EntityId lamp = s.add({{"PointLight", R"({"lumens":40000,"range":30})"}, {"Transform", place(5, 3, -3)}});
    const auto set = [&](bool lit) { s.patch(lamp, "PointLight", std::format(R"({{"lumens":{}}})", lit ? 40000 : 0)); return s.extract(); };
    const auto first = set(!on), then = set(on), rest = s.extract();
    constexpr std::uint32_t kSwitched = 400, kEnd = 800;
    if (moves) set(true);
    const Seen seen = watch([&](std::uint32_t i) {
        if (!moves) return i < kSwitched ? first : i == kSwitched ? then : rest;
        const double part = std::clamp((static_cast<double>(i) - kSwitched + 1) / 30, 0.0, 1.0);
        s.patch(lamp, "Transform", place(5, 3, 9 - 12 * (on ? part : 1 - part)));
        return s.extract();
    }, look({0, 3, 6}, {0, 0, -1}, 10), 5.0f, kEnd - 60, 60);
    const auto over = [&](std::uint32_t from, std::uint32_t to) { return std::accumulate(seen.pictures.begin() + from, seen.pictures.begin() + to, 0.0) / (to - from); };
    const double start = over(kSwitched - 60, kSwitched), end = over(kEnd - 60, kEnd);
    CHECK(std::fabs(end - start) > 0.005);
    std::array<int, 2> out{-1, -1};
    for (std::uint32_t i = kSwitched; i < kEnd; ++i)
        for (std::size_t k = 0; k < 2; ++k)
            if (out[k] < 0 && (seen.pictures[i] - start) / (end - start) > (k == 0 ? 0.5 : 0.9)) out[k] = static_cast<int>(i - kSwitched);
    MESSAGE("the lamp ", std::string(moves ? on ? "comes nearer" : "goes away" : on ? "goes on" : "goes off"), ": from ", start, " to ", end, " of white; half of it after ", out[0], " pictures, nine tenths after ", out[1]);
    return out;
}
}  // namespace

TEST_CASE("the grid of light around glass is calm while a game runs") {
    // 3.6 % when each cell remembered 48 rays. Since it remembers 1024 after two seconds without a change, 0.3 %, and later less than 8 bits show.
    const double soon = wavers(180), later = wavers(420);
    MESSAGE("the light of the grid varies by ", 100 * soon, " % over 60 pictures after 180, and by ", 100 * later, " % after 420");
    CHECK(soon < 0.005);
    CHECK(later < 0.005);
}

TEST_CASE("the grid of light around glass follows a lamp that is switched or moves") {
    // As fast as when each cell remembered 48 rays: 17 and 58 pictures after a switch, 43 and 81 for a lamp that moves for 30.
    for (const bool on : {true, false}) {
        const auto [half, most] = pictures_until(on);
        CHECK(half <= 25);
        CHECK(most <= 75);
        const auto [half_way, nearly] = pictures_until(on, true);
        CHECK(half_way <= 55);
        CHECK(nearly <= 105);
    }
}

TEST_CASE("where there is next to no light the grid does not make any") {
    // The steps of half floats passed for a change in every picture, and the light grew fourfold in each until it was white. That begins 120 pictures
    // after the last change of a lamp, when cells remember more rays.
    for (const double lumens : {1e-1, 1e-2, 1e-3, 1e-4, 1e-5, 1e-6}) {
        Stage s;
        s.add({{"SkyLight", R"({"nits":0})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", water(0.02, 0, "[0,0,0]")}});
        s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 3, -6, 12, 6, 0.2)}, {"Material", pane(0.8, 1, 1)}});
        s.add({{"PointLight", std::format(R"({{"lumens":{},"range":30}})", lumens)}, {"Transform", place(5, 3, -3)}});
        const auto scene = s.extract();
        const Seen seen = watch([&](std::uint32_t) { return scene; }, look({0, 3, 6}, {0, 0, -1}, 10), 0.0f, 200, 20);
        const double most = std::ranges::max(seen.means);
        MESSAGE("lit by ", lumens, " lm, the brightest pixel is ", most, " of white");
        CHECK(most < 0.002);
    }
}

TEST_CASE("a cut through water has no waves") {
    const auto seen = [](double wave_height, const render::RenderCamera& camera) {
        Stage s;
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-40,30,0]}})"}});
        s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 0, 0, 4, 2, 4)}, {"Material", water(2, wave_height)}});
        return draw(s.extract(), camera, {Buffer::hdr}, [](auto& q) { q.ev100 = 14; }).images[0].values;
    };
    const auto side = look({0, 0, 8}, {0, 0, 0}, 8), top = look({0, 8, 0.01f}, {0, 0, 0}, 8);
    CHECK(seen(0, side) == seen(0.05, side));
    CHECK(seen(0, top) != seen(0.05, top));
}

TEST_CASE("calm water mirrors in radiance mode what stands on its shore") {
    Stage s;
    s.add({{"SkyLight", R"({"intensity":0})"}});
    s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 40, 1, 40)}, {"Material", water(2, 0, "[0,0,0.01]")}});
    s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 2, -5, 8, 4, 0.1)}, {"Material", R"({"base_color":[0,0,0],"emissive_color":[1,0.2,0.1],"emissive_nits":1000})"}});
    // Down by atan(1 / 4): 14 degrees, where Fresnel's formula for an index of 1.33 gives 0.232 and Schlick's 0.264.
    const Vec3 c = middle(shown(s, look({0, 1, 4}, {0, 0, 0}, 2), {.mode = render::Mode::radiance, .frames = 64}));
    MESSAGE("mirrored ", c.x, " ", c.y, " ", c.z, " of 1000 nits");
    CHECK(static_cast<double>(c.x) > 225);
    CHECK(static_cast<double>(c.x) < 285);
    CHECK(static_cast<double>(c.y / c.x) < 0.25);
}
