// Surroundings that send the same light from everywhere: every reflection shows exactly that, whatever its roughness.
#include "truth.h"

using namespace test;
namespace {

constexpr double kSky = 1000, kWalls = 100;
constexpr float kRoughness[]{0.0f, 0.08f, 0.15f, 0.3f, 0.42f, 0.55f, 0.8f, 1.0f};  // mirrors, rays, both, probes

Stage plate_under_sky(float roughness) {
    SceneData d;
    d.add(quad({0, 0, 0}, {50, 0, 0}, {0, 0, -50}), metal(roughness));
    d.uniform_sky(static_cast<float>(kSky));
    return Stage(std::move(d), {0, 2, 0}, {0, 0, -3});
}

}  // namespace

TEST_CASE("mirrors and rough metals under a uniform sky reflect the sky's radiance") {
    for (const float roughness : kRoughness) {
        Stage s = plate_under_sky(roughness);
        s.frames(40);
        const auto r = s.light();
        MESSAGE("roughness ", roughness, ": mean ", r.mean, ", from ", r.low, " to ", r.high);
        CHECK(close(r.mean, kSky, 0.01));
        CHECK(r.low > kSky * 0.95);
        CHECK(r.high < kSky * 1.05);
    }
}

TEST_CASE("walls that glow evenly are reflected with their radiance, although rays are aimed at them") {
    // The light of emissive triangles is found by rays of the lobe and by aimed ones. Counting it twice or losing it shows here.
    for (const float roughness : kRoughness) {
        SceneData d;
        d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(0, static_cast<float>(kWalls)));
        d.add(quad({0, 0.3f, 0}, {1.2f, 0, 0}, {0, 0, -1.2f}), metal(roughness));
        Stage s(std::move(d), {0, 1.8f, 1.9f}, {0, 0.3f, 0});
        s.frames(60);
        const auto r = s.light();
        MESSAGE("roughness ", roughness, ": mean ", r.mean, ", from ", r.low, " to ", r.high);
        CHECK(close(r.mean, kWalls, 0.02));
        CHECK(r.low > kWalls * 0.85);
        CHECK(r.high < kWalls * 1.15);
    }
}

TEST_CASE("a small lamp is reflected with all its light, and only once") {
    // Even surroundings cannot tell a wrong share of aimed rays or a wrong lobe. Here nearly all light comes from a few rays.
    const auto check = [](float roughness, bool probes, double limit) {
        SceneData d;
        d.add(box({-1.6f, 0, -1.6f}, {1.6f, 2.6f, 2}, true), matte(0));
        d.add(quad({0, 0.02f, 0}, {1.5f, 0, 0}, {0, 0, -1.5f}), metal(roughness));
        d.add(quad({0.1f, 1.1f, -1.58f}, {0.06f, 0, 0}, {0, 0.06f, 0}), matte(0, 5000));
        Stage s(std::move(d), {0, 1.5f, 1.8f}, {0, 0.1f, -0.2f}, {.probes = probes});
        s.frames(80);
        const Truth t = truth(s, 1024);
        double r = 0;
        for (int i = 0; i < 16; ++i) s.frames(4), r += ratio(reflected(s), t) / 16;
        MESSAGE("roughness ", roughness, ", ", std::string(probes ? "as usual" : "only rays"), ": ours / reference ", r);
        CHECK(close(r, 1, limit));
    };
    for (const float roughness : {0.0f, 0.15f, 0.3f}) check(roughness, true, 0.05);
    for (const float roughness : {0.42f, 0.7f}) check(roughness, false, 0.05);
    check(0.7f, true, 0.2);  // the probes know light from 64 directions, which carries some of it past the plate's edges
}

TEST_CASE("surfaces that are no metals reflect what the path tracer says") {
    for (const float roughness : {0.05f, 0.3f, 0.7f}) {
        const RtMaterial plastic{.base_color = {0.2f, 0.2f, 0.2f}, .roughness = roughness, .specular = 1};
        SceneData d;
        d.add(quad({0, 0, 0}, {1.5f, 0, 0}, {0, 0, -1.5f}), plastic);
        SceneData bare = d;
        d.add(quad({0, 1, -1.6f}, {1.4f, 0, 0}, {0, 0.9f, 0}), matte(0, 500));
        bare.uniform_sky(1);
        const Vec3 from{0, 1.5f, 1.8f}, to{0, 0.1f, -0.2f};
        Stage s(std::move(d), from, to), white(std::move(bare), from, to);
        s.frames(80), white.frames(1);
        // Under an even light of 1 the reference shows the reflectance itself.
        const ReferenceImage image = reference(s, 512), share = reference(white, 512);
        const Stage::Pixels ours = s.result(false);
        double sum = 0, exact = 0;
        for (std::size_t i = 0; i < ours.size(); ++i)
            if (image.depth[i] < 100) sum += luminance(ours[i]) * specular_light(share, i), exact += specular_light(image, i);
        MESSAGE("roughness ", roughness, ": ours / reference ", sum / exact);
        CHECK(close(sum / exact, 1, 0.08));
    }
}

// A rough plate crosses tile and screen edges. At reduced detail it fits
// in quads. At full detail the same finish needs rays and per-pixel history.
// The uniform sky makes any stale entry visible, whichever path ran last.
TEST_CASE("a rough plate keeps the sky when reflection detail changes at odd sizes") {
    SceneData d;
    d.add(quad({0, 0, -3}, {5, 0, 1}, {0.9f, 0, -4.5f}), {.base_color = {0.2f, 0.2f, 0.2f}, .roughness = 0.40f});
    d.uniform_sky(static_cast<float>(kSky));
    Stage s(std::move(d), {0, 2, 0}, {0, 0, -3}, {.detail = 0.46f}, 127, 73);
    s.frames(32);
    for (const float detail : {0.46f, 1.0f, 0.46f, 1.0f}) {
        s.settings().detail = detail;
        for (const float frames : {32.0f, 0.0f, 1.0f}) {
            s.settings().max_history = frames;
            s.frames(1);
            const auto image = s.result(false);
            bool finite = true;
            double peak = 0, low = kSky;
            for (std::size_t i = 0; i < image.size(); ++i) {
                const double value = luminance(image[i]);
                finite &= std::isfinite(value);
                peak = std::max(peak, value);
                // Centre and near edge of the plate are known to be visible.
                if (i % s.width >= 32 && i % s.width < 96 && i / s.width >= 36)
                    low = std::min(low, value);
            }
            MESSAGE("detail ", detail, ", history ", frames, ", rays ", s.rays(), ", least on plate ", low, ", peak ", peak);
            CHECK((s.rays() > 0) == (detail == 1));
            CHECK(finite);
            CHECK(low > kSky * 0.95);
            CHECK(peak < kSky * 1.05);
        }
    }
}
