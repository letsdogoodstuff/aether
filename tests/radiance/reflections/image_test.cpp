// What reflections show, against the reference path tracer.
#include "truth.h"

using namespace test;
namespace {

// A room with a lamp panel, a colored block and a strip of metal that gets rougher from left to right.
SceneData room(std::span<const float> roughness) {
    SceneData d;
    d.add(box({-2, 0, -2}, {2, 2.6f, 2}, true), matte(0.6f));
    d.add(quad({0, 2.58f, -0.6f}, {0.5f, 0, 0}, {0, 0, 0.4f}), matte(0, 400));
    d.add(box({-1.3f, 0, -1.7f}, {-0.8f, 1.4f, -1.3f}), {.base_color = {0.7f, 0.05f, 0.05f}, .roughness = 1, .specular = 0});
    const float step = 3.0f / static_cast<float>(roughness.size());
    for (std::size_t i = 0; i < roughness.size(); ++i)
        d.add(quad({-1.5f + (static_cast<float>(i) + 0.5f) * step, 0.05f, -0.2f}, {step / 2, 0, 0}, {0, 0, -0.9f}), metal(roughness[i]));
    return d;
}
constexpr Vec3 kFrom{0, 1.5f, 1.8f}, kTo{0, 0.3f, -0.5f};

}  // namespace

TEST_CASE("mirrors and glossy metals show the room as the path tracer does") {
    for (const float roughness : {0.0f, 0.2f, 0.4f, 0.7f}) {
        const float one[]{roughness};
        Stage s(room(one), kFrom, kTo);
        s.frames(120);
        const Truth t = truth(s, 512);
        const double error = block_error(reflected(s), t, s.width, s.height);
        const double black = block_error(std::vector<double>(t.light.size()), t, s.width, s.height);
        MESSAGE("roughness ", roughness, ": mean block error ", error);
        CHECK(error < 0.12);
        CHECK(black > 0.99);  // what the check says of no reflections at all
    }
}

TEST_CASE("the cheaper setting saves rays and still shows the room") {
    // 0.15: one pixel in 4 traces instead of one in 2. 0.4: as many rays, but fewer neighbours to share them with.
    for (const auto& [roughness, share] : {std::pair{0.15f, 0.5}, {0.4f, 1.0}}) {
        const float one[]{roughness};
        std::array<double, 2> error{}, rays{};
        for (const bool fewer : {false, true}) {
            Stage s(room(one), kFrom, kTo, {.fewer_rays = fewer});
            s.frames(120);
            error[fewer] = block_error(reflected(s), truth(s, 512), s.width, s.height), rays[fewer] = s.rays();
        }
        MESSAGE("roughness ", roughness, ": block error ", error[0], " and with fewer rays ", error[1], "; rays ", rays[0], " and ", rays[1]);
        REQUIRE(rays[0] > 1000);
        CHECK(close(rays[1] / rays[0], share, 0.05));
        CHECK(error[1] < 0.12);
    }
}

TEST_CASE("no seam where rays hand over to probes") {
    // The same plate a little less and a little rougher, on both sides of each threshold. The reference hardly changes in between.
    // Averages that follow each other are alike, and single ones off by up to 1%, so this takes many frames.
    const auto brightness = [](float roughness) {
        const float one[]{roughness};
        Stage s(room(one), kFrom, kTo);
        s.frames(120);
        const Truth t = truth(s, 512);
        constexpr int kTimes = 20;
        double sum = 0;
        for (int i = 0; i < kTimes; ++i) s.frames(12), sum += ratio(reflected(s), t) / kTimes;
        return sum;
    };
    // To see that this catches a seam: AETHER_TEST_SEAM=1.03 scales one side.
    const char* scale = std::getenv("AETHER_TEST_SEAM");
    for (const float threshold : {0.1f, 0.2f, 0.35f, 0.5f}) {
        const double a = brightness(threshold - 0.01f) * (scale != nullptr ? std::atof(scale) : 1), b = brightness(threshold + 0.01f);
        MESSAGE("just below and above roughness ", threshold, ": ours / reference ", a, " and ", b, ", a step of ", (a / b - 1) * 100, "%");
        CHECK(std::fabs(a / b - 1) < 0.02);
    }
}
