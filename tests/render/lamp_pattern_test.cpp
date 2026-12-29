// Lamps that throw a picture (PointLight.pattern, SpotLight.pattern): the light on surfaces, what it sends on and what
// hangs in mist follow it, and a lamp without one is drawn as before.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <vector>

#include "../assets/gltf_builder.h"
#include "aether/assets/database.h"
#include "aether/radiance/reference.h"
#include "aether/render/asset_source.h"
#include "aether/shader/package.h"
#include "gpu.h"

using namespace test;

namespace {
constexpr std::uint32_t kWidth = 256, kHeight = 192;

struct Project {
    TempDir dir;
    Logger logger;
    JobSystem jobs{2};
    std::unique_ptr<assets::AssetDatabase> db;
    render::AssetSource source{[this] { return db.get(); }};
    Stage s;
    Project() : db(ok(assets::AssetDatabase::open({.root = dir.path, .cache_dir = {}, .settings = {.compression = assets::TextureCompression::none}}, jobs, &logger))) {
        s.extractor = render::Extractor(&source);
        // Black where `dark` says so, white elsewhere.
        const auto picture = [&](const std::string& name, auto dark) {
            constexpr int kSide = 64;
            std::vector<std::uint8_t> rgba(std::size_t{kSide} * kSide * 4, 255);
            for (int y = 0; y < kSide; ++y)
                for (int x = 0; x < kSide; ++x)
                    if (dark(x, y)) std::fill_n(&rgba[static_cast<std::size_t>(y * kSide + x) * 4], 3, std::uint8_t{0});
            dir.write(name, png(kSide, kSide, rgba));
            ok(db->import_now(name));
        };
        picture("left.png", [](int x, int) { return x < 32; });
        picture("top.png", [](int, int y) { return y < 32; });
        s.add({{"SkyLight", R"({"intensity":0})"}});
    }
    void box(std::string_view position, std::string_view scale, std::string_view color = "[0.5,0.5,0.5]") {
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":{},"scale":{}}})", position, scale)},
               {"Material", std::format(R"({{"base_color":{},"roughness":1}})", color)}});
    }
};

render::Image shot(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, Buffer buffer, render::Mode mode, std::uint32_t frames = 4) {
    return draw(scene, camera, {buffer}, [&](auto& q) { q.settings.mode = mode; q.width = kWidth; q.height = kHeight; q.frames = frames; q.ev100 = 6.0f; }).images[0];
}
double light(const render::Image& image, std::uint32_t x, std::uint32_t y) {
    const Vec3 c = pixel(image, x, y);
    return static_cast<double>(c.x + c.y + c.z) / 3;
}
double sum(const render::Image& image, std::uint32_t x0, std::uint32_t x1, std::uint32_t y0, std::uint32_t y1) {
    double out = 0;
    for (std::uint32_t y = y0; y < y1; ++y)
        for (std::uint32_t x = x0; x < x1; ++x) out += light(image, x, y);
    return out;
}

const auto kAbove = look({0, 4, 3}, {0, 0, 0}, 55);
}  // namespace

TEST_CASE("a spot lamp throws its picture onto the floor, turned as the lamp is") {
    Project p;
    p.box("[0,-0.5,0]", "[20,1,20]");
    const EntityId lamp = p.s.add({{"SpotLight", R"({"lumens":2000,"outer_angle":0.6,"inner_angle":0.4})"}, {"Transform", R"({"position":[0,3,0],"rotation":{"deg":[-90,0,0]}})"}});
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        const auto plain = shot(p.s.extract(), kAbove, Buffer::direct, mode);
        p.s.patch(lamp, "SpotLight", R"({"pattern":"left.png"})");
        const auto scene = p.s.extract();
        CHECK(scene->issues.empty());
        const auto thrown = shot(scene, kAbove, Buffer::direct, mode);
        double dark = 0, apart = 0, lit = 0;
        for (std::uint32_t y = 0; y < kHeight; ++y)
            for (std::uint32_t x = 0; x < kWidth; ++x) {
                if (x < kWidth / 2 - 6) dark = std::max(dark, light(thrown, x, y));
                if (x > kWidth / 2 + 6) apart = std::max(apart, std::fabs(light(thrown, x, y) - light(plain, x, y))), lit += light(plain, x, y);
            }
        CHECK(lit > 100);
        CHECK(dark == 0);
        CHECK(apart == 0);
        // Half a turn about where it looks: the other half is dark.
        p.s.patch(lamp, "Transform", R"({"rotation":{"deg":[-90,180,0]}})");
        const auto turned = shot(p.s.extract(), kAbove, Buffer::direct, mode);
        CHECK(sum(turned, kWidth / 2 + 6, kWidth, 0, kHeight) == 0);
        CHECK(sum(turned, 0, kWidth / 2 - 6, 0, kHeight) > 100);
        p.s.patch(lamp, "Transform", R"({"rotation":{"deg":[-90,0,0]}})");
        p.s.patch(lamp, "SpotLight", R"({"pattern":""})");
    }
}

TEST_CASE("a point lamp whose picture is black above leaves the ceiling dark") {
    Project p;
    p.box("[0,-0.5,0]", "[20,1,20]");
    p.box("[0,3.5,0]", "[20,1,20]");
    const EntityId lamp = p.s.add({{"PointLight", R"({"lumens":2000})"}, {"Transform", R"({"position":[0,1.5,0]})"}});
    const auto camera = look({0, 1.5f, 5}, {0, 1.5f, 0}, 75);
    const auto plain = shot(p.s.extract(), camera, Buffer::direct, render::Mode::fast);
    p.s.patch(lamp, "PointLight", R"({"pattern":"top.png"})");
    const auto thrown = shot(p.s.extract(), camera, Buffer::direct, render::Mode::fast);
    CHECK(sum(plain, 0, kWidth, 0, kHeight / 4) > 100);
    CHECK(sum(thrown, 0, kWidth, 0, kHeight / 2 - 8) == 0);
    for (std::uint32_t y = kHeight * 3 / 4; y < kHeight; ++y)
        for (std::uint32_t x = 0; x < kWidth; x += 7) CHECK(light(thrown, x, y) == light(plain, x, y));
}

TEST_CASE("a late panel or projector selects full direct light after many plain sources") {
    Project p;
    p.box("[0,-0.5,0]", "[20,1,20]");
    p.s.add({{"SpotLight", R"({"lumens":2000,"outer_angle":0.6,"inner_angle":0.4,"pattern":"left.png","cast_shadows":false})"},
             {"Transform", R"({"position":[0,3,0],"rotation":{"deg":[-90,0,0]}})"}});
    const auto scene = p.s.extract();
    REQUIRE(scene->lights.size() == 1);
    const auto projector = scene->lights.front();
    REQUIRE(static_cast<bool>(projector.pattern));
    auto ordinary = projector;
    ordinary.pattern = {};
    for (const auto shadows : {render::Shadows::maps, render::Shadows::rays}) {
        if (shadows == render::Shadows::rays && !device().has(rhi::Capability::ray_query)) continue;
        for (const bool memory : {false, true}) {
            if (memory && shadows != render::Shadows::rays) continue;
            CAPTURE(render::to_string(shadows));
            CAPTURE(memory);
            const auto direct = [&](const render::RenderLight& last) {
                auto copy = std::make_shared<render::RenderScene>(*scene);
                copy->lights.clear();
                // A painted source first also exercises the direct ray tile masks.
                for (std::uint32_t i = 0; i < 65; ++i)
                    copy->lights.push_back({.entity = {100 + i}, .type = render::LightType::point, .cast_shadows = memory && i < 12,
                                            .position = {0, 60, 0}, .right = {-2, 2, 1}, .intensity = 100, .range = 1, .half_width = 1});
                copy->lights.push_back(last);
                return draw(copy, kAbove, {Buffer::direct}, [&](auto& q) {
                    q.settings.shadows = shadows;
                    q.width = kWidth;
                    q.height = kHeight;
                    q.frames = 2;
                    q.ev100 = 6;
                }).images[0];
            };
            const auto plain = direct(ordinary);
            CHECK(sum(plain, 0, kWidth / 2 - 6, 0, kHeight) > 100);
            const auto projected = direct(projector);
            CHECK(sum(projected, 0, kWidth / 2 - 6, 0, kHeight) == 0);
            CHECK(sum(projected, kWidth / 2 + 6, kWidth, 0, kHeight) > 100);
            render::RenderLight panel{.entity = {500}, .type = render::LightType::rect, .cast_shadows = false, .position = {0, 3, 0},
                                      .direction = {0, 1, 0}, .right = {1, 0, 0}, .up = {0, 0, 1}, .intensity = 1000, .range = 20,
                                      .half_width = 0.5f, .half_height = 0.25f};
            CHECK(sum(direct(panel), 0, kWidth, 0, kHeight) == 0);  // a plain bulb would light the floor from either side
            panel.direction.y = -1;
            CHECK(sum(direct(panel), 0, kWidth, 0, kHeight) > 100);
            CHECK(direct(ordinary).values == plain.values);
        }
    }
}

TEST_CASE("a picture that is not there leaves the lamp as it is, and the scene says so") {
    Project p;
    p.box("[0,-0.5,0]", "[20,1,20]");
    const EntityId lamp = p.s.add({{"SpotLight", R"({"lumens":2000})"}, {"Transform", R"({"position":[0,3,0],"rotation":{"deg":[-90,0,0]}})"}});
    const auto plain = shot(p.s.extract(), kAbove, Buffer::direct, render::Mode::fast);
    p.s.patch(lamp, "SpotLight", R"({"pattern":"none.png"})");
    const auto scene = p.s.extract();
    REQUIRE(scene->issues.size() == 1);
    CHECK(scene->issues[0].message.find("shines without its pattern") != std::string::npos);
    CHECK(shot(scene, kAbove, Buffer::direct, render::Mode::fast).bytes == plain.bytes);
    // And a picture is there again after the renderer gave its textures up.
    p.s.patch(lamp, "SpotLight", R"({"pattern":"left.png"})");
    const auto with = p.s.extract();
    const auto before = shot(with, kAbove, Buffer::direct, render::Mode::fast);
    renderer().trim();
    CHECK(shot(with, kAbove, Buffer::direct, render::Mode::fast).values == before.values);
}

// The lamp lights only the floor, so the wall has its light from there alone. In the plane x = 0, half of the floor that
// is lit lies on either side: with half the picture black the wall there gets half.
TEST_CASE("what a lamp's picture leaves dark sends no light on, in the game and in the path tracer") {
    Project p;
    p.box("[0,-0.5,0]", "[20,1,20]", "[0.7,0.7,0.7]");
    p.box("[0,2,-2.7]", "[12,4,1]", "[0.7,0.7,0.7]");
    const EntityId lamp = p.s.add({{"SpotLight", R"({"lumens":4000,"outer_angle":0.52,"inner_angle":0.4})"}, {"Transform", R"({"position":[0,3,0],"rotation":{"deg":[-90,0,0]}})"}});
    const auto camera = look({0, 2, 3.5f}, {0, 1, -2.2f}, 45);
    const auto column = [&](const render::Image& image) { return sum(image, kWidth / 2 - 6, kWidth / 2 + 6, kHeight / 4, kHeight / 2); };
    const auto trace = ok(shader::load_package(std::filesystem::path(AETHER_TEST_SHADER_DIR) / "path_trace.shader")), table = ok(shader::load_package(std::filesystem::path(AETHER_SHADER_DIR) / "brdf_table.shader"));
    double game[2], exact[2];
    for (int i = 0; i < 2; ++i) {
        if (i == 1) p.s.patch(lamp, "SpotLight", R"({"pattern":"left.png"})");
        game[i] = column(shot(p.s.extract(), camera, Buffer::hdr, render::Mode::radiance, 64));
        const radiance::RtScene* rays = ok(renderer().ray_scene_for_reference());
        REQUIRE(rays != nullptr);
        auto tracer = ok(radiance::ReferenceTracer::create(device(), *rays, {.path_trace = trace, .brdf_table = table}));
        ok(tracer.start({.width = kWidth, .height = kHeight}, {.transform = camera.transform, .fov_y = camera.fov_y}));
        ok(tracer.advance(512));
        const auto traced = ok(tracer.image());
        render::Image out{.buffer = Buffer::hdr, .width = kWidth, .height = kHeight, .channels = 3};
        for (std::size_t k = 0; k < std::size_t{kWidth} * kHeight; ++k)
            for (const float c : traced.total(k)) out.values.push_back(c);
        exact[i] = column(out);
    }
    MESSAGE("wall with half the picture black, of that with all of it: game ", game[1] / game[0], ", path tracer ", exact[1] / exact[0]);
    CHECK(game[0] > 0);
    CHECK(relative(exact[1] / exact[0], 0.5) < 0.05);
    CHECK(relative(game[1] / game[0], 0.5) < 0.1);
}

TEST_CASE("the beam of a lamp in mist has the shape of its picture") {
    Project p;
    p.box("[0,-0.5,0]", "[20,1,20]", "[0,0,0]");
    p.s.add({{"FogVolume", R"({"visual_range":15,"softness":0})"}, {"Transform", R"({"position":[0,2,0],"scale":[8,4,8]})"}});
    const EntityId lamp = p.s.add({{"SpotLight", R"({"lumens":4000,"outer_angle":0.52,"inner_angle":0.4})"}, {"Transform", R"({"position":[0,3,0],"rotation":{"deg":[-90,0,0]}})"}});
    const auto camera = look({0, 1.5f, 5}, {0, 1.5f, 0}, 55);
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        const auto plain = shot(p.s.extract(), camera, Buffer::hdr, mode, 32);
        p.s.patch(lamp, "SpotLight", R"({"pattern":"left.png"})");
        const auto thrown = shot(p.s.extract(), camera, Buffer::hdr, mode, 32);
        const double left = sum(thrown, 0, kWidth / 2 - 12, 0, kHeight * 2 / 3) / sum(plain, 0, kWidth / 2 - 12, 0, kHeight * 2 / 3);
        const double right = sum(thrown, kWidth / 2 + 12, kWidth, 0, kHeight * 2 / 3) / sum(plain, kWidth / 2 + 12, kWidth, 0, kHeight * 2 / 3);
        MESSAGE(render::to_string(mode), ": mist left of the lamp ", left, ", right of it ", right, " of that without a picture");
        CHECK(left < 0.03);
        CHECK(relative(right, 1) < 0.03);
        p.s.patch(lamp, "SpotLight", R"({"pattern":""})");
    }
}
