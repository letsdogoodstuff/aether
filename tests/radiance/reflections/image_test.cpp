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


// A dim room whose only light, a panel beside a doorway, does not shine into the room behind it. A mirror opposite shows both.
SceneData doorway() {
    SceneData d;
    const RtMaterial dim = matte(0.05f), white = matte(0.8f);
    d.add(box({-2, 0, 0}, {-1.9f, 2.6f, 3.1f}), dim);
    d.add(box({1.9f, 0, 0}, {2, 2.6f, 3.1f}), dim);
    d.add(box({-2, 0, 3}, {2, 2.6f, 3.1f}), dim);
    d.add(box({-2, -0.1f, 0}, {2, 0, 3.1f}), dim);
    d.add(box({-2, 2.6f, 0}, {2, 2.7f, 3.1f}), dim);
    d.add(box({-2, 0, -0.1f}, {0.3f, 2.6f, 0}), dim);  // the wall with the doorway, 0.9 m wide
    d.add(box({1.2f, 0, -0.1f}, {2, 2.6f, 0}), dim);
    d.add(box({0.3f, 2, -0.1f}, {1.2f, 2.6f, 0}), dim);
    d.add(quad({-0.8f, 1.3f, 0.02f}, {0.7f, 0, 0}, {0, 0.7f, 0}), matte(0, 400));
    d.add(box({-2.1f, 0, -4}, {-2, 2.6f, -0.1f}), white);
    d.add(box({2, 0, -4}, {2.1f, 2.6f, -0.1f}), white);
    d.add(box({-2, 0, -4.1f}, {2, 2.6f, -4}), white);
    d.add(box({-2, -0.1f, -4}, {2, 0, -0.1f}), white);
    d.add(box({-2, 2.6f, -4}, {2, 2.7f, -0.1f}), white);
    d.add(quad({0, 1.2f, 2.98f}, {-1.7f, 0, 0}, {0, 1.1f, 0}), metal(0));
    return d;
}

// Whether a pixel of the mirror shows what is behind the doorway, a little away from its edges.
bool through_the_door(const Stage& s, std::size_t i) {
    const GiView& v = s.eye.view;
    const float x = (static_cast<float>(i % s.width) + 0.5f) / static_cast<float>(s.width) * 2 - 1, y = 1 - (static_cast<float>(i / s.width) + 0.5f) / static_cast<float>(s.height) * 2;
    const Vec3 way{v.forward.x + v.right.x * x + v.up.x * y, v.forward.y + v.right.y * x + v.up.y * y, v.forward.z + v.right.z * x + v.up.z * y};
    if (way.z <= 0) return false;
    const float length = (2 * 2.98f - v.eye.z) / way.z;  // to the mirror at z = 2.98 and back to the wall at z = 0
    const float across = v.eye.x + way.x * length, high = v.eye.y + way.y * length;
    return across > 0.38f && across < 1.12f && high > 0.08f && high < 1.92f;
}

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

TEST_CASE("polished ground shares isolated reflection samples and a mirror stays sharp") {
    // A narrow luminous strip seen at an angle. At this distance the image
    // on the polished plate is wider than a pixel even below kSharp.
    for (float roughness : {0.0f, 0.092f}) {
        struct Reading {
            double light = 0, residual = 0, peak = 0;
        };
        std::array<Reading, 2> readings{};
        for (bool filter : {false, true}) {
            SceneData d;
            d.add(quad({0, 0, 0}, {30, 0, 0}, {0, 0, -30}), metal(roughness));
            d.add(quad({0, 2.6f, -2.5f}, {0.75f, 0, 0}, {0, 0, 0.19f}), matte(0, 100));
            Stage s(std::move(d), {0, 1.4f, 1.3f}, {0, 0, 0}, {.filter = filter}, 480, 288);
            s.frames(24);
            Reading& r = readings[filter];
            const std::size_t w = s.width;
            for (int frame = 0; frame < 6; ++frame) {
                s.frames(1);
                const auto image = s.result();
                const auto value = [&](std::size_t i) { return static_cast<double>(image[i][0]); };
                for (std::size_t y = 1; y + 1 < s.height; ++y) {
                    for (std::size_t x = 1; x + 1 < s.width; ++x) {
                        const std::size_t i = y * w + x;
                        const double sample = value(i);
                        const double high = sample - 0.25 * (value(i - 1) + value(i + 1) + value(i - w) + value(i + w));
                        r.residual += high * high;
                        r.light += sample;
                        r.peak = std::max(r.peak, sample);
                    }
                }
            }
        }
        const auto& [raw, filtered] = readings;
        REQUIRE(raw.light > 0);
        REQUIRE(raw.residual > 0);
        MESSAGE("roughness ", roughness, ", filtered / raw: total ", filtered.light / raw.light, ", residual power ", filtered.residual / raw.residual);
        CHECK(filtered.peak > 0.95 * raw.peak);
        CHECK(close(filtered.light / raw.light, 1, 0.04));
        if (roughness == 0) {
            CHECK(close(filtered.residual / raw.residual, 1, 0.01));
        } else {
            CHECK(filtered.residual < 0.6 * raw.residual);
        }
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

// Where no light is known, a mirror takes the light around it for a while. It must not go on with that where there is none.
// Only too much light is a fault here. Too little is another matter, and one of the GI: it takes the mirror for a matte surface, so the mirror's
// beam through the doorway is missing. The room has 29 % of its true light today (radiance.md, known limits), with or without that stand-in.
TEST_CASE("a mirror shows a dark room behind a doorway no brighter than it is, whatever shines next to the mirror") {
    Stage s(doorway(), {-0.2f, 1.5f, 0.4f}, {0.1f, 1.2f, 3});
    s.frames(1);
    std::string course;
    const Truth t = truth(s, 1024);
    double usual = 0, all = 0, there = 0, dark = 0;
    for (std::size_t i = 0; i < t.light.size(); ++i)
        if (t.valid[i]) usual += t.light[i], all += 1;
    usual /= all;
    std::vector<bool> behind(t.light.size());
    for (std::size_t i = 0; i < t.light.size(); ++i)
        if (t.valid[i] && through_the_door(s, i)) behind[i] = true, there += t.light[i], dark += 1;
    REQUIRE(dark > 800);
    there /= dark;
    double shown = 0;
    int after = 0;
    for (const int frames : {1, 5, 15, 30, 60}) {
        if (frames > 1) s.frames(frames - after);
        after = frames;
        const std::vector<double> now = reflected(s);
        shown = 0;
        for (std::size_t i = 0; i < now.size(); ++i)
            if (behind[i]) shown += now[i] / dark;
        course += " " + std::to_string(shown / usual);
    }
    MESSAGE("the dark room in the mirror, over the mean of the whole mirror: ", there / usual, " by the path tracer; after 1, 5, 15, 30 and 60 frames:", course);
    CHECK(shown - there < 0.01 * usual);
    CHECK(shown > 0);
}
