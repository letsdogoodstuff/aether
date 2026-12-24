// Reflections while things change, judged by single frames.
#include "stage.h"

#include <algorithm>

using namespace test;
namespace {

// A glowing room with a black block above a metal floor. The block sends no light, so that the light in the world, which the GI
// updates in its own time, hardly depends on it.
SceneData room(float roughness) {
    SceneData d;
    d.add(box({-2, 0, -2}, {2, 2.6f, 2}, true), matte(0.1f, 100));
    d.add(quad({0, 0.02f, 0}, {1.9f, 0, 0}, {0, 0, -1.9f}), metal(roughness));
    d.add(box({-0.3f, 0.5f, -1.2f}, {0.3f, 1.1f, -0.6f}), matte(0));
    return d;
}
constexpr Vec3 kFrom{0, 1.5f, 1.9f}, kTo{0, 0.2f, -0.6f};

double difference(const Stage::Pixels& a, const Stage::Pixels& b) {  // summed, over that of the brighter image
    double sum = 0, all = 0;
    for (std::size_t i = 0; i < a.size(); ++i) sum += std::fabs(luminance(a[i]) - luminance(b[i])), all += luminance(b[i]);
    return sum / all;
}

}  // namespace

TEST_CASE("the reflection of something that went away goes away") {
    for (const float roughness : {0.0f, 0.2f, 0.4f, 0.7f}) {
        Stage s(room(roughness), kFrom, kTo);
        s.frames(100);
        const Stage::Pixels with = s.result();
        s.data.objects.pop_back();
        Stage empty(s.data, kFrom, kTo);
        empty.frames(100);
        const Stage::Pixels without = empty.result();
        // Where the block is seen, and with signs, so that noise averages out.
        std::vector<std::size_t> seen;
        for (std::size_t i = 0; i < with.size(); ++i)
            if (luminance(without[i]) - luminance(with[i]) > 0.25 * luminance(without[i])) seen.push_back(i);
        REQUIRE(seen.size() > 200);
        const auto missing = [&](const Stage::Pixels& now) {
            double sum = 0, all = 0;
            for (const std::size_t i : seen) sum += luminance(without[i]) - luminance(now[i]), all += luminance(without[i]) - luminance(with[i]);
            return sum / all;
        };
        int half = 0, tenth = 0;
        for (int frame = 1; frame <= 90 && tenth == 0; ++frame) {
            s.frames(1);
            const double left = missing(s.result());
            if (half == 0 && left < 0.5) half = frame;
            if (left < 0.1) tenth = frame;
        }
        MESSAGE("roughness ", roughness, ": seen by ", seen.size(), " pixels; half gone after ", half, " frames, 90% after ", tenth);
        CHECK(tenth > 0);
        CHECK(tenth <= (roughness == 0 ? 10 : 40));
    }
}

// Rough surfaces that are no metals have a pass of their own, which averages over more frames and must notice that the light changed.
TEST_CASE("a rough floor that is no metal follows a lamp at once") {
    const auto lamp_over = [](float roughness, float candela) {
        SceneData d;
        d.add(box({-2, 0, -2}, {2, 2.6f, 2}, true), matte(0.5f));
        d.add(quad({0, 0.05f, -0.2f}, {1.5f, 0, 0}, {0, 0, -0.9f}), {.base_color = {0.3f, 0.3f, 0.3f}, .roughness = roughness, .specular = 1});
        d.light({.type = RtLightType::point, .position = {0.6f, 1.9f, -0.5f}, .intensity = candela, .radius = 0.05f});
        return d;
    };
    const auto middle = [](const Stage& s) {  // what arrives at the middle of the floor
        const Stage::Pixels image = s.result(false);
        double sum = 0, count = 0;
        for (std::uint32_t y = s.height * 45 / 100; y < s.height * 3 / 4; ++y)
            for (std::uint32_t x = s.width * 35 / 100; x < s.width * 65 / 100; ++x) sum += luminance(image[std::size_t{y} * s.width + x]), count += 1;
        return sum / count;
    };
    constexpr float kLamp = 500;
    for (const float roughness : {0.5f, 1.0f}) {
        Stage s(lamp_over(roughness, kLamp), {0, 1.5f, 1.8f}, {0, 0.3f, -0.5f});
        s.frames(100);
        const double lit = middle(s);
        REQUIRE(lit > 0);
        const auto frames_to = [&](float candela) {  // until a tenth of the change is left
            s.data.lights[0].intensity = candela;
            for (int frame = 1; frame <= 60; ++frame) {
                s.frames(1);
                if (std::fabs(middle(s) - (candela > 0 ? lit : 0)) < 0.1 * lit) return frame;
            }
            return 61;
        };
        const int off = frames_to(0);
        s.frames(14 - std::min(off, 14));
        const int again = frames_to(kLamp);  // while the averages are still short
        s.data.lights[0].intensity = 0;
        s.frames(100);
        const int on = frames_to(kLamp);
        MESSAGE("roughness ", roughness, ": 90% after ", off, " frames when it goes off, ", again, " when it comes back 14 frames later, ", on, " after a long time in the dark");
        CHECK(off <= 8);
        CHECK(again <= 8);
        CHECK(on <= 8);
    }
}

TEST_CASE("a mirror follows something that moves, without a trail") {
    Stage s(room(0), kFrom, kTo);
    s.frames(60);
    const auto place = [](int frame) { return move({0.02f * static_cast<float>(frame), 0, 0}); };  // 1.2 m/s at 60 frames per second
    for (int i = 1; i <= 30; ++i) s.data.objects.back().transform = place(i), s.frames(1);
    const Stage::Pixels moving = s.result();
    Stage still(s.data, kFrom, kTo);
    still.frames(100);
    const Stage::Pixels settled = still.result();
    Stage before(room(0), kFrom, kTo);
    before.frames(100);
    const double lag = difference(moving, settled), whole = difference(before.result(), settled);
    MESSAGE("a frame in motion differs from the settled one by ", lag, "; the image 30 frames before by ", whole);
    CHECK(lag < 0.25 * whole);
}
