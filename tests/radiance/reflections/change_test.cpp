// Reflections while things change, judged by single frames.
#include "truth.h"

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

TEST_CASE("a narrow ceiling strip stays steady while walking along polished slats") {
    // The eye travels parallel to both the slats and the lamp. Well away from the ends the reflection should stay at
    // the same screen coordinates, although the surface moves by more than a pixel a frame. The gaps leave some
    // pixels with very few suitable rays. The mirror direction at the centre of the image meets the middle of the strip.
    SceneData d;
    d.uniform_sky(0.5f);
    d.add(quad({0, -0.02f, 0}, {4, 0, 0}, {0, 0, -2}), matte(0));
    for (int i = -16; i <= 16; ++i)
        d.add(quad({0, 0, 0.1f * static_cast<float>(i)}, {4, 0, 0}, {0, 0, -0.039f}), metal(0.3f));
    d.add(quad({0, 2, -3.6f}, {5.5f, 0, 0}, {0, 0, 0.035f}), matte(0, 1200));
    constexpr std::uint32_t w = 256, h = 160;
    Stage s(std::move(d), {0, 1, 1.8f}, {0, 0, 0}, {}, w, h);
    s.frames(48);
    const Truth exact = truth(s, 256);
    const auto band = [](std::uint32_t y) { return y >= h / 2 - 8 && y < h / 2 + 8 ? 0u : 1u; };
    std::array<double, 2> reference{}, measured{};
    std::vector<double> peaks, before, middle;
    constexpr int frames = 32;
    for (int f = 0; f < frames; ++f) {
        const float x = 0.018f * static_cast<float>(f + 1);
        s.eye = lab::look({x, 1, 1.8f}, {x, 0, 0}, Stage::kFovY, static_cast<float>(w) / h);
        s.frames(1);
        auto now = reflected(s);
        for (std::uint32_t y = h / 2 - 24; y < h / 2 + 24; ++y)
            for (std::uint32_t col = w / 4; col < 3 * w / 4; ++col) {
                const std::size_t i = std::size_t{y} * w + col;
                if (f == 0) reference[band(y)] += exact.light[i];
                measured[band(y)] += now[i] / frames;
                // A flash rises above BOTH adjacent frames. Ignore transitions into a gap as the sample jitters.
                // The energy checks still count every pixel, including black ones and the light beside the core.
                if (f >= 2 && before[i] > 0 && middle[i] > 0 && now[i] > 0)
                    peaks.push_back(std::max(0.0, middle[i] - std::max(before[i], now[i])));
            }
        before = std::move(middle);
        middle = std::move(now);
    }
    REQUIRE(peaks.size() > 50000);
    REQUIRE(reference[0] > 0);
    REQUIRE(reference[1] > 0);
    std::sort(peaks.begin(), peaks.end());
    const double core = reference[0] / (16 * w / 2);
    const double tail = peaks[peaks.size() * 999 / 1000] / core;
    MESSAGE("one-frame flashes / reference core: p99.9 ", tail, ", worst ", peaks.back() / core,
            ", samples ", peaks.size(), "; moving / reference light: core ", measured[0] / reference[0], ", sides ", measured[1] / reference[1]);
    CHECK(tail < 0.8);
    CHECK(peaks.back() / core < 4);
    CHECK(close(measured[0] / reference[0], 1, 0.12));
    CHECK(close(measured[1] / reference[1], 1, 0.12));
}

TEST_CASE("a glossy reflection of a small lamp keeps its light as the viewer walks") {
    // Move sideways by 2 cm per frame. Even with the correct energy at rest, clipping the
    // reprojected image of the lamp to the rays of a single frame can cost a fifth of its light.
    constexpr std::uint32_t w = 192, h = 112;
    SceneData d;
    d.add(box({-1.6f, 0, -1.6f}, {1.6f, 2.6f, 2}, true), matte(0));
    d.add(quad({0, 0.02f, 0}, {1.5f, 0, 0}, {0, 0, -1.5f}), metal(0.15f));
    d.add(quad({0.1f, 1.1f, -1.58f}, {0.06f, 0, 0}, {0, 0.06f, 0}), matte(0, 5000));
    Stage s(std::move(d), {-0.42f, 1.5f, 1.8f}, {-0.42f, 0.1f, -0.2f}, {.probes = false}, w, h);
    s.frames(64);
    double mean = 0, before = 0, change = 0, position_error = 0, peak_error = 0;
    for (int i = 1; i <= 42; ++i) {
        const float x = -0.42f + 0.02f * static_cast<float>(i);
        s.eye = lab::look({x, 1.5f, 1.8f}, {x, 0.1f, -0.2f}, Stage::kFovY, static_cast<float>(w) / h);
        s.frames(1);
        const auto pixels = reflected(s);
        double total = 0;
        for (const double v : pixels) total += v;
        if (i > 6) {
            REQUIRE(before > 0);
            change += std::abs(total / before - 1) / 36;
        }
        before = total;
        if (i < 12 || i % 6 != 0) continue;
        const Truth ref = truth(s, 512);
        mean += ratio(pixels, ref) / 6;
        const auto centre = [&](const std::vector<double>& image) {
            double light = 0, moment = 0;
            for (std::size_t j = 0; j < image.size(); ++j) {
                if (!ref.valid[j]) continue;
                light += image[j];
                moment += static_cast<double>(j % w) * image[j];
            }
            REQUIRE(light > 0);
            return moment / light;
        };
        const double error = std::abs(centre(pixels) - centre(ref.light));
        position_error += error / 6;
        peak_error = std::max(peak_error, error);
    }
    MESSAGE("moving lamp / reference ", mean, ", mean fractional change ", change, ", centre error in pixels ", position_error, ", worst ", peak_error);
    CHECK(close(mean, 1, 0.12));
    CHECK(change < 0.022);
    CHECK(position_error < 0.16);
    CHECK(peak_error < 0.5);
}
