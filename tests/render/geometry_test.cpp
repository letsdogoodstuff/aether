// Depth, motion, faces and transparency.
#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

#include "gpu.h"

using namespace test;

namespace {
std::string at(double x, double y, double z, double sx = 1, double sy = 1, double sz = 1, double turn = 0) {
    return std::format(R"({{"position":[{},{},{}],"scale":[{},{},{}],"rotation":{{"deg":[{},0,0]}}}})", x, y, z, sx, sy, sz, turn);
}
constexpr std::string_view kBox = R"({"mesh":"asset:box"})", kPlane = R"({"mesh":"asset:plane"})";
}  // namespace

TEST_CASE("depth is the distance along the view, near and far, and the nearer surface wins") {
    for (const double distance : {0.11, 1.0, 100.0, 5000.0}) {
        CAPTURE(distance);
        const double gap = distance * 1e-4;  // between the two boxes' faces
        for (const bool red_first : {true, false}) {
            Stage s;
            const auto box = [&](bool red) {
                const double front = red ? distance : distance + gap;
                s.add({{"MeshRenderer", kBox}, {"Transform", at(0, 0, -front - distance / 2, distance * 4, distance * 4, distance)}, {"Material", red ? R"({"base_color":[1,0,0]})" : R"({"base_color":[0,1,0]})"}});
            };
            box(red_first);
            box(!red_first);
            auto camera = look({0, 0, 0}, {0, 0, -1}, 90);
            camera.far_plane = 10000;
            const auto r = draw(s.extract(), camera, {Buffer::depth, Buffer::albedo});
            for (const std::uint32_t x : {10u, 128u, 240u}) {
                CHECK(relative(static_cast<double>(pixel(r.images[0], x, 60).x), distance) < 1e-5);
                CHECK(pixel(r.images[1], x, 60).x == 1);
                CHECK(pixel(r.images[1], x, 60).y == 0);
            }
        }
    }
    Stage s;
    s.add({{"MeshRenderer", kBox}, {"Transform", at(0, 0, -20)}});
    auto camera = look({0, 0, 0}, {0, 0, -1});
    camera.orthographic = true;
    camera.ortho_height = 2;
    const auto r = draw(s.extract(), camera, {Buffer::depth});
    CHECK(relative(static_cast<double>(pixel(r.images[0], 128, 128).x), 19.5) < 1e-4);
    CHECK(pixel(r.images[0], 10, 128).x == 0);  // nothing there
}

TEST_CASE("motion leads back to where the surface was, for moving objects and a moving camera") {
    Stage s;
    const EntityId box = s.add({{"MeshRenderer", kBox}, {"Transform", at(0, 0, -10.5)}});
    s.extract(1);
    s.patch(box, "Transform", R"({"position":[0.5,0.25,-10.5]})");
    const auto scene = s.extract(2);
    const auto camera = look({0, 0, 0}, {0, 0, -1}, 40);
    const double pixels = 128 / std::tan(20 * 0.017453292519943295) / 10;  // per metre at the box's face
    auto r = draw(scene, camera, {Buffer::motion}, [](auto& q) { q.frames = 5; });
    Vec3 m = pixel(r.images[0], 135, 125);
    CHECK(std::fabs(static_cast<double>(m.x) + 0.5 * pixels) < 0.02);
    CHECK(std::fabs(static_cast<double>(m.y) - 0.25 * pixels) < 0.02);  // y down
    CHECK(std::fabs(pixel(r.images[0], 20, 20).x) < 1e-3f);

    // The same world again: nothing moves any more.
    r = draw(s.extract(3), camera, {Buffer::motion});
    CHECK(std::fabs(pixel(r.images[0], 135, 125).x) < 1e-3f);

    auto moved = camera;
    moved.previous_transform = look({-0.5f, 0, 0}, {-0.5f, 0, -1}, 40).transform;
    r = draw(s.extract(4), moved, {Buffer::motion});
    m = pixel(r.images[0], 135, 125);
    CHECK(std::fabs(static_cast<double>(m.x) - 0.5 * pixels) < 0.02);
    CHECK(std::fabs(m.y) < 0.02f);
}

TEST_CASE("back faces are drawn only for double-sided materials, also when mirrored") {
    const auto seen = [](const std::string& transform, bool both, float height) {
        Stage s;
        s.add({{"MeshRenderer", kPlane}, {"Transform", transform}, {"Material", both ? R"({"double_sided":true})" : "{}"}});
        return pixel(draw(s.extract(), look({0, height, 0.5f}, {0, 0, 0}), {Buffer::depth}).images[0], 128, 128).x > 0;
    };
    for (const double x : {1.0, -1.0}) {
        CAPTURE(x);
        CHECK(seen(at(0, 0, 0, x), false, 3));
        CHECK_FALSE(seen(at(0, 0, 0, x), false, -3));
        CHECK(seen(at(0, 0, 0, x), true, 3));
        CHECK(seen(at(0, 0, 0, x), true, -3));
    }
    // Every built-in shape is closed and faces outwards: its nearest side is what a ray from outside meets first.
    for (const char* mesh : {"box", "sphere", "cylinder", "cone", "capsule"}) {
        CAPTURE(mesh);
        for (const Vec3 from : {Vec3{4, 0.3f, 0}, Vec3{0.2f, 4, 0.1f}, Vec3{0.2f, -4, 0.1f}, Vec3{0, 0.2f, 4}}) {
            float depth[2];
            for (const bool both : {false, true}) {
                Stage s;
                s.add({{"MeshRenderer", std::format(R"({{"mesh":"asset:{}"}})", mesh)}, {"Material", both ? R"({"double_sided":true})" : "{}"}});
                depth[both] = pixel(draw(s.extract(), look(from, {0, 0, 0}, 20), {Buffer::depth}).images[0], 128, 128).x;
            }
            CHECK(depth[0] > 0);
            CHECK(depth[0] == depth[1]);
        }
    }
}

TEST_CASE("alpha modes") {
    const auto brightness = [](const char* material) {
        Stage s;
        s.add({{"MeshRenderer", kPlane}, {"Transform", at(0, 0, 0, 4, 1, 4)}, {"Material", material}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", at(0, -1, 0, 9, 1, 9)}, {"Material", R"({"base_color":[0,0,0],"emissive_nits":100})"}});
        const auto scene = s.extract();
        const auto r = draw(scene, look({0, 5, 0.01f}, {0, 0, 0}, 10), {Buffer::hdr}, [](auto& q) { q.frames = 64; });
        return std::pair(static_cast<double>(mean(r.images[0], 128, 128, 20).y), scene->issue_count);
    };
    CHECK(brightness(R"({"opacity":0.25})") == std::pair(0.0, std::uint64_t{1}));  // opaque: it has no effect, and says so
    // Seen head-on, a smooth surface of refractive index 1.5 reflects ((1.5 - 1) / (1.5 + 1))^2 = 4 % (Fresnel). That share does not
    // come through, and of the rest a quarter is hidden by the surface's own black.
    const double reflected = std::pow((1.5 - 1) / (1.5 + 1), 2), passes = (1 - 0.25) * (1 - reflected);
    CHECK(relative(brightness(R"({"base_color":[0,0,0],"roughness":0,"opacity":0.25,"alpha_mode":"blend"})").first, 100 * passes) < 0.002);
    CHECK(brightness(R"({"opacity":0.6,"alpha_mode":"mask"})").first == 0);
    CHECK(relative(brightness(R"({"opacity":0.4,"alpha_mode":"mask"})").first, 100) < 0.001);
    CHECK(relative(brightness(R"({"opacity":0,"alpha_mode":"blend"})").first, 100) < 0.001);
}

TEST_CASE("asset:tiles lies in metres of the world and keeps the mean of the base colour") {
    const auto albedo = [](double size, const char* texture, const render::RenderCamera& camera) {
        Stage s;
        s.add({{"MeshRenderer", kPlane}, {"Transform", at(0, 0, 0, size, 1, size)},
               {"Material", std::format(R"({{"base_color":[0.18,0.18,0.18],"base_color_texture":"{}"}})", texture)}});
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        return draw(scene, camera, {Buffer::albedo}, [](auto& q) { q.frames = 32; }).images[0];
    };
    // From above, 5 m in 256 pixels, the middle of a tile in the middle of the picture. A joint is 25.6 pixels from there.
    const auto above = look({0.5f, 20, 0.501f}, {0.5f, 0, 0.5f}, 14.25f);
    const render::Image small = albedo(12, "asset:tiles", above), large = albedo(1000, "asset:tiles", above);
    double apart = 0, least = 1, most = 0;
    for (std::uint32_t x = 8; x < 248; ++x) {
        const double a = static_cast<double>(pixel(small, x, 128).x), b = static_cast<double>(pixel(large, x, 128).x);
        apart = std::max(apart, std::fabs(a - b)), least = std::min(least, a), most = std::max(most, a);
    }
    MESSAGE("albedo across the tiles from ", least, " to ", most, "; ground of 12 m and of 1000 m differ by ", apart);
    CHECK(apart < 0.004);
    CHECK(least < 0.165);  // a joint
    CHECK(most > 0.18);
    CHECK(relative(static_cast<double>(mean(large, 128, 128, 120).x), 0.18) < 0.03);  // few tiles, each with a tone of its own
    // Over hundreds of tiles, and at a flat angle.
    CHECK(relative(static_cast<double>(mean(albedo(1000, "asset:tiles", look({0.5f, 100, 0.501f}, {0.5f, 0, 0.5f}, 40)), 128, 128, 120).x), 0.18) < 0.01);
    CHECK(relative(static_cast<double>(mean(albedo(1000, "asset:tiles", look({0.3f, 1.7f, 0}, {40, 0, -90}, 5)), 128, 160, 30).x), 0.18) < 0.02);
}

TEST_CASE("nothing produces values that are not finite") {
    Stage s;
    s.add({{"DirectionalLight", R"({"lux":150000,"angular_diameter":0})"}, {"Transform", at(0, 0, 0, 1, 1, 1, 0)}});  // on the horizon
    s.add({{"MeshRenderer", kPlane}, {"Transform", at(0, 0, 0, 1000, 1, 1000)}, {"Material", R"({"roughness":0,"metallic":1,"base_color":[1,1,1]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", at(0, 0, 0, 1, 0, 1)}});                          // flat
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", at(1, 0.5, 0)}, {"Material", R"({"roughness":0,"base_color":[0,0,0],"emissive_nits":1e9})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", at(0, 1, 3, 2, 2, 2)}, {"Material", R"({"double_sided":true})"}});  // around the eye
    s.add({{"PointLight", R"({"lumens":1e7,"source_radius":0})"}, {"Transform", at(0, 0, 0)}});                              // on a surface
    s.add({{"SpotLight", R"({"lumens":1e7,"inner_angle":0.5,"outer_angle":0.5})"}, {"Transform", at(1, 0.5, 0)}});           // inside a ball
    s.add({{"RectLight", R"({"nits":1e6,"width":0.001,"height":10})"}, {"Transform", at(0, 0, 1)}});
    const auto scene = s.extract();
    std::vector<Buffer> all;
    for (std::size_t i = 1; i < static_cast<std::size_t>(Buffer::count); ++i) all.push_back(static_cast<Buffer>(i));
    for (const auto how : {render::Shadows::off, render::Shadows::maps, render::Shadows::rays}) {
        if (how == render::Shadows::rays && !device().has(rhi::Capability::ray_query)) continue;
        for (const Vec3 from : {Vec3{0, 1, 3}, Vec3{0, 0.001f, 6}, Vec3{0, 3000, 0.1f}}) {
            const auto r = draw(scene, look(from, {0, 0, 0}), all, [&](auto& q) { q.frames = 4; q.settings.shadows = how; });
            for (const auto& image : r.images) {
                CAPTURE(render::to_string(image.buffer));
                CAPTURE(render::to_string(how));
                const auto n = render::statistics(image);
                CHECK(n.nan_count == 0);
                CHECK(n.infinite_count == 0);
            }
        }
    }
}
