// The realtime GI against the reference path tracer, region by region: scenes with one answer everywhere cannot tell whether light
// comes from the right direction.
#include <array>
#include <cmath>
#include <format>
#include <string>

#include "stage.h"

using namespace test;
namespace {

Vec3 unit(Vec3 v) {
    const float length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return {v.x / length, v.y / length, v.z / length};
}
// A room of 6 x 5 m and 3 m high with one window, on a floor that goes on outside.
SceneData room_with_window() {
    SceneData d;
    const RtMaterial white = matte(0.6f), red{.base_color = {0.6f, 0.15f, 0.1f}, .roughness = 1, .specular = 0};
    d.add(box({-20, -0.2f, -20}, {20, 0, 20}), matte(0.4f));
    d.add(box({-3.2f, 3, -2.7f}, {3.2f, 3.2f, 2.7f}), white);
    d.add(box({-3.2f, -0.1f, -2.7f}, {-3, 3.1f, 2.7f}), red);
    d.add(box({-3.2f, -0.1f, -2.7f}, {3.2f, 3.1f, -2.5f}), white);
    d.add(box({-3.2f, -0.1f, 2.5f}, {3.2f, 3.1f, 2.7f}), white);
    d.add(box({3, -0.1f, -2.7f}, {3.2f, 1, 2.7f}), white);  // around the window, 1.6 x 1.2 m
    d.add(box({3, 2.2f, -2.7f}, {3.2f, 3.1f, 2.7f}), white);
    d.add(box({3, 0.9f, -2.7f}, {3.2f, 2.3f, -0.8f}), white);
    d.add(box({3, 0.9f, 0.8f}, {3.2f, 2.3f, 2.7f}), white);
    d.add(box({-0.4f, 0, -1.6f}, {0.4f, 0.8f, -0.8f}), white);  // something to cast shadows
    return d;
}
constexpr std::uint32_t kAcross = 5, kDown = 3, kTile = 64;
struct Regions {
    std::array<double, kAcross * kDown> ratio{};  // ours / truth
    double whole = 0;
};
Regions compare(Stage& s, const std::string& name, std::uint32_t samples = 1024) {
    s.frames(250);
    lab::Image ours = ok(s.runner.read("result"));
    const lab::Image layer = ok(s.runner.diffuse_layer(s.eye));
    ReferenceTracer tracer = make_tracer(s.scene);
    const ReferenceImage truth = render(tracer, {.settings = {.width = ours.width, .height = ours.height}, .camera = {.transform = s.eye.camera_to_world, .fov_y = 1.2f}, .samples = samples});
    std::array<double, kAcross * kDown> a{}, b{};
    double all_a = 0, all_b = 0;
    for (std::size_t y = 0; y < ours.height; ++y)
        for (std::size_t x = 0; x < ours.width; ++x) {
            const std::size_t i = y * ours.width + x, region = y / kTile * kAcross + x / kTile;
            // What lights send straight to the surface is not the GI's business.
            const double exact = luminance(truth.direct_diffuse[i]) - luminance(truth.analytic_diffuse[i]) + luminance(truth.indirect_diffuse[i]);
            const double light = static_cast<double>(lab::luminance({ours.pixels[i][0] * layer.pixels[i][0], ours.pixels[i][1] * layer.pixels[i][1], ours.pixels[i][2] * layer.pixels[i][2]}));
            a[region] += light, b[region] += exact, all_a += light, all_b += exact;
        }
    Regions r;
    std::string text;
    for (std::size_t i = 0; i < a.size(); ++i) {
        r.ratio[i] = a[i] / b[i];
        text += std::format("{}{:.3f}", i % kAcross == 0 ? "\n    " : " ", r.ratio[i]);
    }
    r.whole = all_a / all_b;
    MESSAGE(name, ": GI light / path tracer's, whole image ", r.whole, ", by region", text);
    return r;
}

}  // namespace

TEST_CASE("the bounce light of a spot light that ends, and of sun and sky through a window, is the path tracer's everywhere") {
    const auto spot = [](SceneData& d) {
        d.light({.type = RtLightType::spot, .position = {-1.6f, 2.8f, -0.9f}, .direction = unit({0.1f, -1, 0.15f}), .intensity = 20000, .range = 4,
                 .cos_inner = std::cos(0.35f), .cos_outer = std::cos(0.7f)});
    };
    const auto day = [](SceneData& d) {
        d.light({.type = RtLightType::directional, .direction = unit({-0.75f, -0.6f, 0.15f}), .intensity = 50000, .radius = 0.0047f});
        d.uniform_sky(3000);
    };
    for (const int which : {0, 1, 2}) {
        SceneData d = room_with_window();
        if (which != 1) spot(d);
        if (which != 0) day(d);
        Stage s(std::move(d), {-2.6f, 1.7f, 2.1f}, {0.6f, 0.9f, -1});
        const Regions r = compare(s, which == 0 ? "spot light" : which == 1 ? "sun and sky" : "both");
        CHECK(close(r.whole, 1, 0.05));
        for (const double v : r.ratio) CHECK(close(v, 1, 0.1));
    }
}
