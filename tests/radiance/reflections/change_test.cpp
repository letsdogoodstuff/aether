// Reflections while things change, judged by single frames.
#include "truth.h"

#include <algorithm>
#include <array>

using namespace test;
namespace {

// A glowing room with a black block above the floor. The block sends no light, so that the light in the world, which the GI
// updates in its own time, hardly depends on it.
SceneData room(float roughness, bool wood = false) {
    SceneData d;
    d.add(box({-2, 0, -2}, {2, 2.6f, 2}, true), matte(0.1f, 100));
    const RtMaterial floor = wood ? RtMaterial{.base_color = {0.2f, 0.2f, 0.2f}, .roughness = roughness} : metal(roughness);
    d.add(quad({0, 0.02f, 0}, {1.9f, 0, 0}, {0, 0, -1.9f}), floor);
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
    struct Finish { float roughness; bool wood = false; };
    for (const auto [roughness, wood] : {Finish{0}, Finish{0.2f}, Finish{0.4f}, Finish{0.7f}, Finish{0.54f, true}}) {
        Stage s(room(roughness, wood), kFrom, kTo);
        s.frames(100);
        const Stage::Pixels with = s.result(!wood);
        const auto block = s.data.objects.back();
        s.data.objects.pop_back();
        Stage empty(s.data, kFrom, kTo);
        empty.frames(100);
        const Stage::Pixels without = empty.result(!wood);
        // Where the block is seen, and with signs, so that noise averages out.
        std::vector<std::size_t> seen;
        // The lower half shows the floor, below the block itself. Include
        // non-metallic quads to check that a moving occluder clears too.
        for (std::size_t i = wood ? with.size() / 2 : 0; i < with.size(); ++i)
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
            const double left = missing(s.result(!wood));
            if (half == 0 && left < 0.5) half = frame;
            if (left < 0.1) tenth = frame;
        }
        MESSAGE("roughness ", roughness, " on wood ", wood, ": seen by ", seen.size(), " pixels; half gone after ", half, " frames, 90% after ", tenth);
        CHECK(tenth > 0);
        CHECK(tenth <= (roughness == 0 ? 10 : 40));
        if (wood) {
            // A long average alone hides the flashes but leaves the block in
            // view for 27 frames. Require the moving reflection to catch up.
            CHECK(tenth <= 20);
            // A dark reflection also has to reappear while the room stays lit.
            s.frames(100);
            s.data.objects.push_back(block);
            int back = 0;
            for (int frame = 1; frame <= 90 && back == 0; ++frame) {
                s.frames(1);
                if (missing(s.result(false)) > 0.9) back = frame;
            }
            MESSAGE("90% of the dark reflection back after ", back, " frames");
            CHECK(back > 0);
            CHECK(back <= 20);
        }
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

namespace {

// Several quads see the same probe. A ray which happens to hit the
// small panel should not be mistaken for a lamp switching on. The other
// light changes every frame, like traffic outside a shop. Its finite
// range cannot reach any part of the room.
void check_panel(RtMaterial finish, double max_jump = 0.08) {
    constexpr std::uint32_t w = 192, h = 112, side = 16;
    SceneData d;
    d.add(box({-2, 0, -2}, {2, 2.6f, 2}, true), matte(0.04f, 1));
    d.add(quad({0, 0.02f, 0}, {1.9f, 0, 0}, {0, 0, -1.9f}), finish);
    d.add(quad({0, 1.16f, -1.84f}, {0.12f, 0, 0}, {0, 0.2f, 0}), matte(0, 900));
    d.light({.type = RtLightType::point, .position = {12, 2, 0}, .intensity = 500, .range = 1});
    d.light({.type = RtLightType::point, .position = {0.6f, 1.9f, -0.5f}, .intensity = 0, .radius = 0.05f});
    Stage s(std::move(d), {0, 1.4f, 1.8f}, {0, 0.14f, -0.1f}, {.detail = 0.46f}, w, h);
    s.frames(64);

    // Track local changes as well as energy. Darkening the panel alone
    // must not pass the stability test.
    using Patches = std::array<double, 6 * 3>;
    const auto sample = [&] {
        const Stage::Pixels image = s.result(false);
        Patches out{};
        for (std::uint32_t y = 0; y < 3 * side; ++y)
            for (std::uint32_t x = 0; x < 6 * side; ++x)
                out[y / side * 6 + x / side] += luminance(image[(40 + y) * w + 48 + x]) / (side * side);
        return out;
    };
    Patches previous = sample();
    double settled = 0;
    for (const bool traffic : {false, true}) {
        constexpr int length = 96;
        double energy = 0, jump = 0, peak = 0;
        for (int i = 0; i < length; ++i) {
            if (traffic) s.data.lights[0].intensity = i % 2 ? 500.0f : 200.0f;
            s.frames(1);
            const Patches current = sample();
            for (std::size_t j = 0; j < current.size(); ++j) {
                const double change = std::abs(current[j] - previous[j]);
                energy += current[j];
                jump += change;
                peak = std::max(peak, change);
            }
            previous = current;
        }
        const double mean = energy / (length * previous.size());
        MESSAGE("traffic ", traffic, ", mean ", mean, " nits, mean relative change ", jump / energy, ", largest local jump ", peak);
        if (!traffic) settled = mean;
        REQUIRE(mean > 1);
        CHECK(close(mean / settled, 1, 0.07));
        CHECK(jump / energy < 0.008);
        CHECK(peak / mean < max_jump);
    }

    // Now a lamp in the room really does switch, with traffic still passing.
    // The panel stays on. Measure the added light against the settled change.
    const auto after = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            s.data.lights[0].intensity = i % 2 ? 500.0f : 200.0f;
            s.frames(1);
        }
        double sum = 0;
        for (double patch : sample()) sum += patch;
        return sum / previous.size();
    };
    s.data.lights[1].intensity = 2400;
    const double lit = after(8), change = after(64) - settled;
    s.data.lights[1].intensity = 0;
    const double dark = after(8);
    REQUIRE(change > 1);
    MESSAGE("lamp adds ", change, " nits, fraction after eight frames on ", (lit - settled) / change, ", off ", (dark - settled) / change);
    CHECK(close((lit - settled) / change, 1, 0.15));
    CHECK(std::abs(dark - settled) < 0.15 * change);

    // A sign switches its own emission without moving. Unlike the point
    // lamp its image can be a large part of the reflection, even where
    // the diffuse light changes very little. Test both directions against
    // the settled signal while the remote light is still changing.
    after(64);
    Vec3& panel = s.data.materials.back().emissive;
    const Vec3 on = panel;
    REQUIRE(on.x == 900);
    panel = {};
    const double out = after(40), floor = after(100);
    panel = on;
    const double back = after(40), amount = settled - floor;
    REQUIRE(amount > 1);
    MESSAGE("panel adds ", amount, " nits, fraction after 40 frames off ", (out - floor) / amount, ", on ", (back - floor) / amount);
    CHECK(std::abs(out - floor) < 0.1 * amount);
    CHECK(std::abs(back - settled) < 0.1 * amount);
}

}  // namespace

TEST_CASE("a small panel reflected in varnish stays steady while a distant light changes") {
    check_panel({.base_color = {0.2f, 0.2f, 0.2f}, .roughness = 0.38f});
}

TEST_CASE("a small panel reflected in brushed metal stays steady while a distant light changes") {
    check_panel({.base_color = {0.2f, 0.2f, 0.2f}, .roughness = 0.44f, .metallic = 0.68f});
}

TEST_CASE("a little traced light does not make a distant switch visible on metal") {
    // With detail 0.46 this finish mixes traced rays with screen probes.
    // The ray pass has more variation even with the distant light off.
    check_panel({.base_color = {0.2f, 0.2f, 0.2f}, .roughness = 0.32f, .metallic = 0.68f}, 0.12);
}
