// The settings of benchmarks/unreal/reference_view: its two pictures can be compared, and have the light of the game.
#include <algorithm>
#include <array>
#include <filesystem>
#include <format>

#include "aether/radiance/reference.h"
#include "aether/shader/package.h"
#include "gpu.h"
#include "reference_request.h"

using namespace test;

namespace {
constexpr std::uint32_t kSide = 128;
double luminance(Vec3 c) { return static_cast<double>(0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z); }

// What the path tracer finds in the renderer's last picture.
render::Image traced(const render::RenderCamera& camera, std::uint32_t samples) {
    const radiance::RtScene* rays = ok(renderer().ray_scene_for_reference());
    REQUIRE(rays != nullptr);
    const auto trace = ok(shader::load_package(std::filesystem::path(AETHER_TEST_SHADER_DIR) / "path_trace.shader")), table = ok(shader::load_package(std::filesystem::path(AETHER_SHADER_DIR) / "brdf_table.shader"));
    auto tracer = ok(radiance::ReferenceTracer::create(device(), *rays, {.path_trace = trace, .brdf_table = table}));
    ok(tracer.start({.width = kSide, .height = kSide}, {.transform = camera.transform, .fov_y = camera.fov_y}));
    ok(tracer.advance(samples));
    const auto exact = ok(tracer.image());
    render::Image out{.buffer = Buffer::hdr, .width = kSide, .height = kSide, .channels = 3};
    for (std::size_t i = 0; i < std::size_t{kSide} * kSide; ++i)
        for (const float c : exact.total(i)) out.values.push_back(c);
    return out;
}
// The mean of a row at the left edge, where there is only sky.
double row(const render::Image& image, std::uint32_t y) {
    double sum = 0;
    for (std::uint32_t x = 0; x < 16; ++x) sum += luminance(pixel(image, x, y)) / 16;
    return sum;
}
}  // namespace

TEST_CASE("the reference of a view has the sky of the game below the horizon, and no air in front of surfaces") {
    // From a small island in the sky one sees far down past its edge. A black board stands 3 km away, where the air is bright.
    for (const char* sky : {R"({"cloud_cover":0})", R"({"cloud_cover":0.32})"}) {
        Stage s;
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-40,30,0]}})"}});
        s.add({{"SkyLight", sky}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.1,0],"scale":[2,0.2,2]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[900,0,-3000],"scale":[1200,1200,1]})"}, {"Material", R"({"base_color":[0,0,0],"roughness":1})"}});
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        auto camera = look({0, 1.7f, 0}, {0, 1.7f, -1}, 90);
        camera.far_plane = 10000;

        render::RenderRequest request{.scene = scene, .camera = camera, .width = kSide, .height = kSide, .frames = 16, .frames_before = 16, .ev100 = 13.0f, .buffers = {Buffer::hdr}};
        request.settings.mode = render::Mode::radiance;
        request.settings.bloom = request.settings.vignette = request.settings.local_exposure = 0;  // of the game's settings only the lens is left out
        const auto game = ok(renderer().render(request)).images[0];
        const auto ours = ok(renderer().render(benchmarks::as_the_path_tracer(request))).images[0], exact = traced(camera, 64);

        // 3, 8, 17, 24 and 33 degrees below the horizon at the left edge. Rays see the sky in steps of 1.4 degrees.
        for (const std::uint32_t y : {68u, 76u, 90u, 102u, 118u}) {
            const double seen = row(game, y), reference = row(exact, y);
            MESSAGE(sky, ", row ", y, ": game ", seen, ", ours beside the reference ", row(ours, y), ", path tracer ", reference, " nits");
            CHECK(seen > 100);
            CHECK(relative(row(ours, y), seen) < 0.01);
            CHECK(relative(reference, seen) < 0.05);
        }
        const auto board = [](const render::Image& image) { return luminance(mean(image, 84, 60, 3)); };
        MESSAGE(sky, ", board 3 km away: game ", board(game), ", ours beside the reference ", board(ours), ", path tracer ", board(exact), " nits");
        CHECK(board(game) > 1.5 * board(exact));
        CHECK(relative(board(ours), board(exact)) < 0.1);
    }
}
