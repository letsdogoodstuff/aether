// Surfaces that let light through: what they add, what they hide, and in which order.
#include <algorithm>
#include <format>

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
    // calculation that leaves 0.93 and 0.89 of it; measured 0.88 and 0.79. From other sides it can be more wrong, see overview.md.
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
        return static_cast<double>(middle(shown(s, look({0, 4, 3}, {0, 0, 0}, 10), {.mode = render::Mode::radiance, .frames = 64})).y);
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
            CHECK(count == (!glass ? 0 : how.mode == render::Mode::radiance ? 3 : r.sky_visibility ? 2 : 1));
        }
    }
}
