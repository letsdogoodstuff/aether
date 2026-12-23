// Radiance mode: that rays and the picture mean the same scene, and that the light found agrees with known answers.
#include <algorithm>
#include <cmath>
#include <format>

#include "gpu.h"

using namespace test;

namespace {
struct Pair { render::RenderResult fast, radiance; };
Pair both(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, std::vector<Buffer> buffers, const std::function<void(render::RenderRequest&)>& change = {}) {
    Pair out;
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        auto& r = mode == render::Mode::fast ? out.fast : out.radiance;
        r = draw(scene, camera, buffers, [&](render::RenderRequest& q) {
            if (change) change(q);
            q.settings.mode = mode;
        });
    }
    return out;
}
// Mean of a square around the middle, as luminance.
double middle(const render::Image& i, std::uint32_t half = 12) {
    double sum = 0;
    for (std::uint32_t y = i.height / 2 - half; y < i.height / 2 + half; ++y)
        for (std::uint32_t x = i.width / 2 - half; x < i.width / 2 + half; ++x) {
            const float* v = &i.values[(std::size_t{y} * i.width + x) * i.channels];
            sum += 0.2126 * static_cast<double>(v[0]) + 0.7152 * static_cast<double>(v[1]) + 0.0722 * static_cast<double>(v[2]);
        }
    return sum / (4.0 * half * half);
}
}  // namespace

TEST_CASE("direct light is the same in both modes") {
    Stage s;
    benchmark_outdoors(s);
    const Pair p = both(s.extract(), look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), {Buffer::direct});
    CHECK(p.fast.images[0].values == p.radiance.images[0].values);
}

TEST_CASE("an open plain under a uniform sky gets all of its light") {
    Stage s;
    s.add({{"SkyLight", R"({"nits":1000})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[60,1,60]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    const Pair p = both(s.extract(), look({0, 3, 4}, {0, 0, 0}, 45), {Buffer::indirect}, [](auto& q) { q.frames = 32; });
    const double fast = middle(p.fast.images[0]), radiance = middle(p.radiance.images[0]);
    MESSAGE("nits: fast ", fast, ", radiance ", radiance);
    CHECK(std::fabs(radiance / fast - 1) < 0.03);
}

TEST_CASE("inside a white room, bounces add up as in an integrating sphere") {
    // A closed box of albedo a, lit by a lamp at its middle: all light together is close to direct / (1 - a) on average.
    Stage s;
    const auto wall = [&](const std::string& transform) {
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", transform}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    };
    for (const char* t : {R"({"position":[0,-2.1,0],"scale":[4.4,0.2,4.4]})", R"({"position":[0,2.1,0],"scale":[4.4,0.2,4.4]})", R"({"position":[-2.1,0,0],"scale":[0.2,4.4,4.4]})",
                          R"({"position":[2.1,0,0],"scale":[0.2,4.4,4.4]})", R"({"position":[0,0,-2.1],"scale":[4.4,4.4,0.2]})", R"({"position":[0,0,2.1],"scale":[4.4,4.4,0.2]})"})
        wall(t);
    s.add({{"PointLight", R"({"lumens":10000,"range":50})"}});
    // Wide enough to see one whole wall and parts of four others.
    const Pair p = both(s.extract(), look({0, 0, 1.95f}, {0, 0, 0}, 95), {Buffer::direct, Buffer::indirect}, [](auto& q) { q.frames = 32; });
    const auto mean = [](const render::Image& i) { return render::statistics(i).channels[1].mean; };
    const double direct = mean(p.radiance.images[0]), bounced = mean(p.radiance.images[1]);
    MESSAGE("direct ", direct, " nits, bounced ", bounced, ", ratio ", bounced / direct, " (a / (1 - a) = 1)");
    CHECK(bounced / direct > 0.85);
    CHECK(bounced / direct < 1.25);
    CHECK(render::statistics(p.fast.images[1]).channels[1].max == 0);  // fast mode has nothing to show there
}

TEST_CASE("a wall that the camera looks through still keeps light out and in") {
    // A closed room with a lamp, and the sun on the outside of its front wall. Seen from outside through that wall, the back wall
    // must look as it does from inside the closed room.
    Stage s;
    const auto wall = [&](const std::string& transform) {
        return s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", transform}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    };
    for (const char* t : {R"({"position":[0,-2.1,0],"scale":[4.4,0.2,4.4]})", R"({"position":[0,2.1,0],"scale":[4.4,0.2,4.4]})", R"({"position":[-2.1,0,0],"scale":[0.2,4.4,4.4]})",
                          R"({"position":[2.1,0,0],"scale":[0.2,4.4,4.4]})", R"({"position":[0,0,-2.1],"scale":[4.4,4.4,0.2]})"})
        wall(t);
    const EntityId front = wall(R"({"position":[0,0,2.1],"scale":[4.4,4.4,0.2]})");
    s.add({{"PointLight", R"({"lumens":10000,"range":50})"}});
    s.add({{"DirectionalLight", R"({"lux":20000})"}, {"Transform", R"({"rotation":{"deg":[-20,0,0]}})"}});  // along -z and down, onto the back wall if the front is open
    // The same part of the back wall, at z = -2, from two distances.
    const auto inside = look({0, 0, 1.9f}, {0, 0, -2}, 39.8f), outside = look({0, 0, 6}, {0, 0, -2}, 20);
    const auto seen = [&](const render::RenderCamera& from) { return both(s.extract(), from, {Buffer::direct, Buffer::indirect}, [](auto& q) { q.frames = 64; }); };
    const Pair closed = seen(inside);
    const auto lit = s.extract(1);
    s.patch(front, "MeshRenderer", R"({"camera_visible":false})");
    CHECK(s.extract(2)->changes.empty());  // nothing for the light to learn
    const Pair through = seen(outside);
    s.patch(front, "MeshRenderer", R"({"visible":false})");
    const Pair open = seen(outside);
    const double direct = middle(closed.radiance.images[0]), bounced = middle(closed.radiance.images[1]);
    MESSAGE("nits, closed / looked through / open: direct ", direct, " / ", middle(through.radiance.images[0]), " / ", middle(open.radiance.images[0]), ", bounced ", bounced, " / ",
            middle(through.radiance.images[1]), " / ", middle(open.radiance.images[1]));
    CHECK(relative(middle(through.radiance.images[0]), direct) < 0.01);
    CHECK(relative(middle(through.fast.images[0]), middle(closed.fast.images[0])) < 0.01);
    CHECK(relative(middle(through.radiance.images[1]), bounced) < 0.05);
    CHECK(middle(open.radiance.images[0]) > 2 * direct);  // the sun comes in
}

TEST_CASE("an emissive panel lights a dark room, in its own colour") {
    Stage s;
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[20,1,20]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    // 1 m x 1 m, 2 m above the floor: straight below it E = pi L sin^2-like form factor, integrated numerically.
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,2.005,0],"scale":[1,0.01,1]})"}, {"Material", R"({"base_color":[0,0,0],"emissive_color":[1,0.5,0.25],"emissive_nits":1000})"}});
    const Pair p = both(s.extract(), look({0, 1, 1.5f}, {0, 0, 0}, 30), {Buffer::indirect}, [](auto& q) { q.frames = 64; });
    double form = 0;
    constexpr int n = 200;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) {
            const double x = (i + 0.5) / n - 0.5, z = (j + 0.5) / n - 0.5, d2 = x * x + z * z + 4;
            form += 4 / (d2 * d2) / (n * n);  // cos cos / d^2
        }
    const auto& v = p.radiance.images[0];
    const std::size_t at = (std::size_t{v.height / 2} * v.width + v.width / 2) * v.channels;
    std::array<double, 3> got{};
    for (int y = -6; y <= 6; ++y)
        for (int x = -6; x <= 6; ++x)
            for (std::size_t c = 0; c < 3; ++c)
                got[c] += static_cast<double>(v.values[at + static_cast<std::size_t>((y * static_cast<int>(v.width) + x) * 3) + c]) / 169;
    const double expected = 1000 * form / 3.14159265 * 0.5;  // nits off the floor, with its reflection's share of the energy
    MESSAGE("nits ", got[0], " ", got[1], " ", got[2], ", expected about ", expected, " times 1, 0.5, 0.25");
    CHECK(relative(got[0], expected) < 0.1);
    CHECK(std::fabs(got[1] / got[0] - 0.5) < 0.02);
    CHECK(std::fabs(got[2] / got[0] - 0.25) < 0.02);
}

TEST_CASE("a surface that only looks bright lights nothing, and that can be changed at any time") {
    Stage s;
    for (const char* t : {R"({"position":[0,-2.1,0],"scale":[4.4,0.2,4.4]})", R"({"position":[0,2.1,0],"scale":[4.4,0.2,4.4]})", R"({"position":[-2.1,0,0],"scale":[0.2,4.4,4.4]})",
                          R"({"position":[2.1,0,0],"scale":[0.2,4.4,4.4]})", R"({"position":[0,0,-2.1],"scale":[4.4,4.4,0.2]})", R"({"position":[0,0,2.1],"scale":[4.4,4.4,0.2]})"})
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", t}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    const EntityId glass = s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"scale":[0.6,0.6,0.6]})"}, {"Material", R"({"base_color":[0,0,0],"emissive_nits":1000,"emissive_lights":false})"}});
    const auto camera = look({0, 0, 1.95f}, {0, 0, 0}, 95);
    const auto picture = [&] {
        return draw(s.extract(), camera, {Buffer::indirect, Buffer::emissive}, [](auto& q) { q.settings.mode = render::Mode::radiance; q.frames = 16; });
    };
    const auto dark = picture();
    CHECK(render::statistics(dark.images[0]).channels[1].max == 0);
    CHECK(render::statistics(dark.images[1]).channels[1].max == doctest::Approx(1000).epsilon(0.01));
    s.patch(glass, "Material", R"({"emissive_lights":true})");
    const auto lit = picture();
    CHECK(render::statistics(lit.images[0]).channels[1].mean > 5);
    CHECK(render::statistics(lit.images[1]).channels[1].max == doctest::Approx(1000).epsilon(0.01));

    // The same in a live view: the light comes and goes with the field.
    std::vector<double> means;
    const auto live = [&](int count, bool first) {
        const auto scene = s.extract();
        const auto take = [&](const render::LiveResult& r) {
            for (const auto& p : r.pictures) {
                double sum = 0;
                for (std::size_t x = 0; x < p.width; ++x) sum += static_cast<double>(std::to_integer<int>(p.rgba[8 * p.pitch + x * 4 + 1]));  // near the upper edge: wall
                means.push_back(sum / p.width);
            }
        };
        for (int i = 0; i < count; ++i)
            take(ok(renderer().live({.scene = scene, .camera = camera, .width = 128, .height = 128, .ev100 = 5.0f, .settings = {.mode = render::Mode::radiance, .bloom = 0, .local_exposure = 0}, .cut = first && i == 0, .read_back = true})));
    };
    live(60, true);
    const std::size_t on = means.size();
    s.patch(glass, "Material", R"({"emissive_lights":false})");
    live(400, false);
    ok(renderer().finish_live());
    REQUIRE(means.size() > on);
    MESSAGE("a wall in a live view, of 255: ", means[on - 1], " with the light, ", means.back(), " after it was taken away");
    CHECK(means[on - 1] > 20);
    CHECK(means.back() < 1);
}

TEST_CASE("fast mode is the same before and after radiance mode, and keeps none of its memory") {
    Stage s;
    benchmark_outdoors(s);
    const auto scene = s.extract();
    const auto camera = look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45);
    const auto fast = [&] { return draw(scene, camera, {Buffer::final}, [](auto&) {}); };
    const auto before = fast();
    const auto used = [] { return device().memory()[rhi::MemoryCategory::radiance].bytes; };
    const auto at_first = used();
    draw(scene, camera, {Buffer::final}, [](auto& q) { q.settings.mode = render::Mode::radiance; });
    const auto in_radiance = used();
    const auto after = fast();
    ok(device().wait_idle());
    MESSAGE("bytes of radiance memory: ", at_first, ", then ", in_radiance, ", then ", used());
    CHECK(before.images[0].bytes == after.images[0].bytes);
    // What stays belongs to the rays' scene, which fast mode uses for shadows.
    CHECK(in_radiance > 10 * at_first);
    CHECK(used() == at_first);
    for (const auto& pass : after.passes) CHECK_FALSE(pass.name.starts_with("gi."));
}

TEST_CASE("measure: frames until light has spread" * doctest::skip()) {
    for (const double albedo : {0.5, 0.8}) {
        Stage s;
        for (const char* t : {R"({"position":[0,-2.1,0],"scale":[4.4,0.2,4.4]})", R"({"position":[0,2.1,0],"scale":[4.4,0.2,4.4]})", R"({"position":[-2.1,0,0],"scale":[0.2,4.4,4.4]})",
                              R"({"position":[2.1,0,0],"scale":[0.2,4.4,4.4]})", R"({"position":[0,0,-2.1],"scale":[4.4,4.4,0.2]})", R"({"position":[0,0,2.1],"scale":[4.4,4.4,0.2]})"})
            s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", t}, {"Material", std::format(R"({{"base_color":[{0},{0},{0}],"roughness":1}})", albedo)}});
        s.add({{"PointLight", R"({"lumens":10000,"range":50})"}});
        const auto scene = s.extract();
        const auto camera = look({0, 0, 1.95f}, {0, 0, 0}, 95);
        const auto bounced = [&](std::uint32_t before, std::uint32_t frames) {
            return render::statistics(draw(scene, camera, {Buffer::indirect}, [&](render::RenderRequest& q) {
                q.settings.mode = render::Mode::radiance;
                q.frames_before = before;
                q.frames = frames;
            }).images[0]).channels[1].mean;
        };
        const double all = bounced(1024, 64);
        for (const std::uint32_t before : {0u, 4u, 8u, 16u, 32u, 64u, 128u, 256u, 512u})
            MESSAGE("albedo ", albedo, ", ", before, " frames before, 1 counted: ", bounced(before, 1) / all, "; 16 counted: ", bounced(before, 16) / all);
    }
}
