// Drifting cloud shadows of a sun (DirectionalLight.cloud_shadow_strength): the mean light of the ground follows from the
// strength and the clouds of the sky, the patches drift with time, and rays see the same as the direct light.
#include <cmath>
#include <cstdint>
#include <format>

#include "aether/radiance/reference.h"
#include "aether/shader/package.h"
#include "gpu.h"

using namespace test;

namespace {
constexpr std::uint32_t kSide = 240;  // 4 pixels per metre of the 60 m that the camera shows from above

struct Field {
    Stage s;
    EntityId sun, sky;
    Field() {
        sky = s.add({{"SkyLight", R"({"intensity":0,"cloud_cover":0.4})"}});
        sun = s.add({{"DirectionalLight", R"({"lux":10000,"cloud_shadow_size":6})"}, {"Transform", R"({"rotation":{"deg":[-55,30,0]}})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.5,0],"scale":[400,1,400]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    }
};

render::RenderCamera from_above() {
    // From so far that it is all but straight down everywhere (radiance mode needs a perspective). 60 m high: one repeat of the
    // map, every patch of it once.
    return look({0, 600, 0.1f}, {0, 0, 0}, static_cast<float>(2 * std::atan(30.0 / 600) * 180 / 3.14159265358979));
}
render::Image shot(const std::shared_ptr<const render::RenderScene>& scene, render::Mode mode) {
    return draw(scene, from_above(), {Buffer::direct}, [&](auto& q) { q.settings.mode = mode; q.width = q.height = kSide; q.frames = 4; q.ev100 = 12.0f; }).images[0];
}
double light(const render::Image& image, std::uint32_t x, std::uint32_t y) {
    const Vec3 c = pixel(image, x, y);
    return static_cast<double>(c.x + c.y + c.z) / 3;
}
double total(const render::Image& image) {
    double out = 0;
    for (std::uint32_t y = 0; y < kSide; ++y)
        for (std::uint32_t x = 0; x < kSide; ++x) out += light(image, x, y);
    return out;
}
}  // namespace

TEST_CASE("cloud shadows take from the ground what their strength and the sky's clouds say, in patches") {
    Field f;
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        f.s.patch(f.sun, "DirectionalLight", R"({"cloud_shadow_strength":0})");
        const auto plain = shot(f.s.extract(), mode);
        for (const float strength : {0.5f, 1.0f}) {
            for (const float clouds : {0.1f, 0.4f, 0.8f}) {
                f.s.patch(f.sky, "SkyLight", std::format(R"({{"cloud_cover":{}}})", clouds));
                f.s.patch(f.sun, "DirectionalLight", std::format(R"({{"cloud_shadow_strength":{}}})", strength));
                const auto shaded = shot(f.s.extract(), mode);
                const double share = total(shaded) / total(plain);
                MESSAGE(render::to_string(mode), ": strength ", strength, ", clouds ", clouds, ": ground gets ", share);
                CHECK(std::fabs(share - static_cast<double>(1 - strength * clouds)) < 0.012);
                // In patches, and soft at their edges: some ground has all of the light and some all of the shade.
                std::uint32_t lit = 0, dark = 0;
                for (std::uint32_t y = 0; y < kSide; ++y)
                    for (std::uint32_t x = 0; x < kSide; ++x) {
                        const double left = light(shaded, x, y) / light(plain, x, y);
                        lit += left > 0.999 ? 1 : 0;
                        dark += left < static_cast<double>(1 - strength) + 0.001 ? 1 : 0;
                    }
                CHECK(lit > kSide * kSide / 20);
                if (clouds > 0.2f) CHECK(dark > kSide * kSide / 50);  // under few clouds there is hardly more than their edges
            }
        }
        // None where there is no strength, or no cloud.
        f.s.patch(f.sun, "DirectionalLight", R"({"cloud_shadow_strength":0})");
        CHECK(shot(f.s.extract(), mode).values == plain.values);
        f.s.patch(f.sun, "DirectionalLight", R"({"cloud_shadow_strength":1})");
        f.s.patch(f.sky, "SkyLight", R"({"cloud_cover":0})");
        CHECK(shot(f.s.extract(), mode).values == plain.values);
        f.s.patch(f.sky, "SkyLight", R"({"cloud_cover":0.4})");
    }
}

TEST_CASE("cloud shadows drift with the wind, a patch width in 84 seconds, and are the same at the same time") {
    Field f;
    f.s.patch(f.sun, "DirectionalLight", R"({"cloud_shadow_strength":1})");
    const auto at = [&](std::uint64_t seconds) { return shot(f.s.running(seconds * 60), render::Mode::radiance); };
    const auto first = at(0), later = at(84), twice = at(84);
    CHECK(later.values == twice.values);
    double moved = 0, stayed = 0;
    std::uint32_t count = 0;
    for (std::uint32_t y = 30; y < kSide - 30; ++y)
        for (std::uint32_t x = 30; x < kSide - 30; ++x) {
            // Six metres east-south-east: 22.3 pixels to the right and 8.9 down.
            moved += std::fabs(light(later, x + 22, y + 9) - light(first, x, y));
            stayed += std::fabs(light(later, x, y) - light(first, x, y));
            ++count;
        }
    MESSAGE("mean difference: at the same place ", stayed / count, ", where the wind took it ", moved / count);
    CHECK(moved < stayed / 8);
}

TEST_CASE("the path tracer finds the same cloud shadows as the direct light") {
    Field f;
    const auto camera = look({0, 30, 30}, {0, 0, 0}, 55);
    const auto trace = ok(shader::load_package(std::filesystem::path(AETHER_TEST_SHADER_DIR) / "path_trace.shader")), table = ok(shader::load_package(std::filesystem::path(AETHER_SHADER_DIR) / "brdf_table.shader"));
    double game[2], exact[2];
    for (int k = 0; k < 2; ++k) {
        f.s.patch(f.sun, "DirectionalLight", k == 0 ? R"({"cloud_shadow_strength":0})" : R"({"cloud_shadow_strength":1})");
        const auto direct = draw(f.s.extract(), camera, {Buffer::direct}, [&](auto& q) { q.settings.mode = render::Mode::radiance; q.width = q.height = kSide; q.frames = 4; q.ev100 = 12.0f; }).images[0];
        game[k] = total(direct);
        const radiance::RtScene* rays = ok(renderer().ray_scene_for_reference());
        auto tracer = ok(radiance::ReferenceTracer::create(device(), *rays, {.path_trace = trace, .brdf_table = table}));
        ok(tracer.start({.width = kSide, .height = kSide}, {.transform = camera.transform, .fov_y = camera.fov_y}));
        ok(tracer.advance(256));
        const auto traced = ok(tracer.image());
        exact[k] = 0;
        for (std::size_t i = 0; i < std::size_t{kSide} * kSide; ++i)
            for (const float c : traced.total(i)) exact[k] += static_cast<double>(c);
    }
    MESSAGE("ground with cloud shadows, of that without: game ", game[1] / game[0], ", path tracer ", exact[1] / exact[0]);
    CHECK(relative(game[1] / game[0], exact[1] / exact[0]) < 0.02);
}
