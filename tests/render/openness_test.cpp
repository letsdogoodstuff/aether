// The sky ambient of fast mode where walls hide the sky: near enough to radiance mode indoors, unchanged in the open.
#include <algorithm>
#include <cmath>
#include <format>

#include "gpu.h"

using namespace test;

namespace {

constexpr const char* kGrey = R"({"base_color":[0.6,0.6,0.6],"roughness":1})";

// 6 m x 3 m x 5 m inside, walls 0.2 m thick, on a wide floor under a uniform sky of 1000 nits. The window is in the wall at -x.
void room(Stage& s, float window_width, float window_height) {
    s.add({{"SkyLight", R"({"nits":1000})"}});
    const auto box = [&](Vec3 low, Vec3 high) {
        if (high.x - low.x < 1e-3f || high.y - low.y < 1e-3f || high.z - low.z < 1e-3f) return;
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Material", kGrey},
               {"Transform", std::format(R"({{"position":[{},{},{}],"scale":[{},{},{}]}})", (low.x + high.x) / 2, (low.y + high.y) / 2, (low.z + high.z) / 2,
                                         high.x - low.x, high.y - low.y, high.z - low.z)}});
    };
    box({-30, -0.2f, -30}, {30, 0, 30});
    box({-3.2f, 3, -2.7f}, {3.2f, 3.2f, 2.7f});
    box({3, 0, -2.7f}, {3.2f, 3, 2.7f});
    box({-3, 0, -2.7f}, {3, 3, -2.5f});
    box({-3, 0, 2.5f}, {3, 3, 2.7f});
    const float w = window_width / 2, low = 1.6f - window_height / 2, high = 1.6f + window_height / 2;
    box({-3.2f, 0, -2.7f}, {-3, low, 2.7f});
    box({-3.2f, high, -2.7f}, {-3, 3, 2.7f});
    box({-3.2f, low, -2.7f}, {-3, high, -w});
    box({-3.2f, low, w}, {-3, high, 2.7f});
}
const render::RenderCamera kInside = look({2.6f, 1.6f, 1.8f}, {-1, 1.2f, -1}, 70);

double indirect(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, const std::function<void(render::RenderRequest&)>& change = {}) {
    const auto r = draw(scene, camera, {Buffer::indirect}, [&](render::RenderRequest& q) {
        q.frames = 16;
        if (change) change(q);
    });
    const auto n = render::statistics(r.images[0]);
    CHECK(n.nan_count == 0);
    return 0.2126 * n.channels[0].mean + 0.7152 * n.channels[1].mean + 0.0722 * n.channels[2].mean;
}

}  // namespace

TEST_CASE("sky light in a room is within a factor of 1.5 of radiance mode, and a closed room is dark") {
    for (const auto& [width, height] : {std::pair{1.5f, 1.2f}, {4.0f, 2.0f}}) {
        Stage s;
        room(s, width, height);
        const auto scene = s.extract();
        const double fast = indirect(scene, kInside), blind = indirect(scene, kInside, [](auto& q) { q.settings.sky_visibility = false; }),
                     radiance = indirect(scene, kInside, [](auto& q) { q.settings.mode = render::Mode::radiance; });
        MESSAGE("window ", width, " m x ", height, " m, nits: fast ", fast, ", without the estimate ", blind, ", radiance ", radiance);
        CHECK(fast / radiance < 1.5);
        CHECK(fast / radiance > 1 / 1.5);
    }
    Stage s;
    room(s, 0, 0);
    const double closed = indirect(s.extract(), kInside);
    MESSAGE("closed room: ", closed, " nits");
    CHECK(closed < 1);
}

TEST_CASE("in the open the estimate changes nothing") {
    for (const bool shapes : {true, false}) {
        Stage s;
        if (shapes) shapes_outdoors(s);
        else benchmark_outdoors(s);
        const auto scene = s.extract();
        const auto camera = shapes ? look({5, 3.2f, 9}, {0, 0.9f, 0}, 38) : look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45);
        const double with = indirect(scene, camera), without = indirect(scene, camera, [](auto& q) { q.settings.sky_visibility = false; });
        MESSAGE("nits: ", with, ", without the estimate ", without);
        CHECK(relative(with, without) < 0.01);
    }
}

TEST_CASE("the result says whether the estimate was made") {
    Stage s;
    shapes_outdoors(s);
    const auto camera = look({5, 3.2f, 9}, {0, 0.9f, 0}, 38);
    const auto uses = [&](const std::function<void(render::RenderRequest&)>& change) {
        const auto r = draw(s.extract(), camera, {Buffer::final}, change);
        const bool timed = std::ranges::any_of(r.passes, [](const auto& p) { return p.name == "sky visibility"; });
        CHECK(timed == r.sky_visibility);
        return r.sky_visibility;
    };
    CHECK(uses([](auto&) {}));
    CHECK(uses([](auto& q) { q.settings.shadows = render::Shadows::maps; }));
    CHECK_FALSE(uses([](auto& q) { q.settings.sky_visibility = false; }));
    CHECK_FALSE(uses([](auto& q) { q.settings.mode = render::Mode::radiance; }));
    Stage dark;
    room_at_night(dark);
    const auto r = draw(dark.extract(), look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48), {Buffer::final}, [](auto&) {});
    MESSAGE("room at night: ", r.sky_visibility);
}
