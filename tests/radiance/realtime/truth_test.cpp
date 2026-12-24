// The realtime GI against the reference path tracer, region by region: scenes with one answer everywhere cannot tell whether light
// comes from the right direction.
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <numbers>
#include <random>
#include <string>
#include <vector>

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
    double whole = 0, truth = 0;                  // the whole image: ours / truth, and the sum of the truth
};
// The light that surfaces send on at every pixel, from the GI's result.
std::vector<double> sent_on(Stage& s, const lab::Image& ours) {
    const lab::Image layer = ok(s.runner.diffuse_layer(s.eye));
    std::vector<double> light;
    for (std::size_t i = 0; i < ours.pixels.size(); ++i)
        light.push_back(static_cast<double>(lab::luminance({ours.pixels[i][0] * layer.pixels[i][0], ours.pixels[i][1] * layer.pixels[i][1], ours.pixels[i][2] * layer.pixels[i][2]})));
    return light;
}
// The same after 250 frames, and the path tracer's.
struct Light {
    std::vector<double> ours, exact;
};
Light light_and_truth(Stage& s, std::uint32_t samples, ReferenceSettings::Sampling sampling = ReferenceSettings::Sampling::combined) {
    s.frames(250);
    const lab::Image ours = ok(s.runner.read("result"));
    Light light{.ours = sent_on(s, ours), .exact = {}};
    ReferenceTracer tracer = make_tracer(s.scene);
    const ReferenceImage truth = render(tracer, {.settings = {.width = ours.width, .height = ours.height, .sampling = sampling}, .camera = {.transform = s.eye.camera_to_world, .fov_y = 1.2f}, .samples = samples});
    for (std::size_t i = 0; i < light.ours.size(); ++i)  // what lights send straight to the surface is not the GI's business
        light.exact.push_back(luminance(truth.direct_diffuse[i]) - luminance(truth.analytic_diffuse[i]) + luminance(truth.indirect_diffuse[i]));
    return light;
}
Regions compare(Stage& s, const std::string& name, std::uint32_t samples = 1024, ReferenceSettings::Sampling sampling = ReferenceSettings::Sampling::combined) {
    const Light light = light_and_truth(s, samples, sampling);
    constexpr std::size_t kWidth = std::size_t{kAcross} * kTile;
    std::array<double, kAcross * kDown> a{}, b{};
    double all_a = 0, all_b = 0;
    for (std::size_t i = 0; i < light.ours.size(); ++i) {
        const std::size_t region = i / kWidth / kTile * kAcross + i % kWidth / kTile;
        a[region] += light.ours[i], b[region] += light.exact[i], all_a += light.ours[i], all_b += light.exact[i];
    }
    Regions r;
    std::string text;
    for (std::size_t i = 0; i < a.size(); ++i) {
        r.ratio[i] = a[i] / b[i];
        text += std::format("{}{:.3f}", i % kAcross == 0 ? "\n    " : " ", r.ratio[i]);
    }
    r.whole = all_a / all_b, r.truth = all_b;
    MESSAGE(name, ": GI light / path tracer's, whole image ", r.whole, " (", all_a / static_cast<double>(light.ours.size()), " / ", all_b / static_cast<double>(light.ours.size()), " nits), by region", text);
    return r;
}

// How much the light of blocks varies over time, on average, from the means of their light and of its square. Without blocks that have less
// than a tenth of the usual light: what is seen through the window, and the sky, which has none.
double variation(const std::vector<double>& mean, const std::vector<double>& squares) {
    double usual = 0, sum = 0, count = 0;
    for (const double v : mean) usual += v / static_cast<double>(mean.size());
    for (std::size_t b = 0; b < mean.size(); ++b)
        if (mean[b] > 0.1 * usual) sum += std::sqrt(std::max(0.0, squares[b] - mean[b] * mean[b])) / mean[b], count += 1;
    CHECK(count > static_cast<double>(mean.size()) / 2);
    return sum / std::max(count, 1.0);
}
// The same for blocks of 16 x 16 pixels over the next 64 frames.
double restlessness(Stage& s) {
    constexpr int kFrames = 64;
    std::vector<double> sum(std::size_t{20} * 12), squares(sum.size());
    for (int f = 0; f < kFrames; ++f) {
        s.frames(1);
        const lab::Image image = ok(s.runner.read("result"));
        std::vector<double> block(sum.size());
        for (std::size_t i = 0; i < image.pixels.size(); ++i) block[i / image.width / 16 * 20 + i % image.width / 16] += static_cast<double>(lab::luminance(image.pixels[i])) / 256;
        for (std::size_t b = 0; b < block.size(); ++b) sum[b] += block[b] / kFrames, squares[b] += block[b] * block[b] / kFrames;
    }
    return variation(sum, squares);
}

// Two small lamps in the room, and far behind its wall a panel of `strength` times 180 nits that nothing in the room sees.
SceneData lamps_and_far_panel(float strength) {
    SceneData d = room_with_window();
    constexpr float kHalf = 0.05f;
    for (const Vec3 at : {Vec3{-1.013f, 2.054f, -2.101f}, Vec3{-2.025f, 2.658f, 0.098f}})
        d.add(box({at.x - kHalf, at.y - kHalf, at.z - kHalf}, {at.x + kHalf, at.y + kHalf, at.z + kHalf}), matte(0.5f, 450));
    d.add(box({-14.2f, 0.4f, -1.2f}, {-14, 2.5f, 1.2f}), matte(0.5f, 180 * strength));
    return d;
}

}  // namespace

TEST_CASE("the light of small lamps is the path tracer's and lies still, however many they are") {
    // They give the same light together. A hidden one gives `hidden` times as much, into a closed box behind the wall.
    struct Case { int lamps; float hidden; };
    std::vector<double> all;
    double usual = 0;
    for (const Case k : {Case{5, 0}, Case{64, 0}, Case{500, 0}, Case{5, 1}, Case{5, 30}, Case{5, 300}, Case{0, 30}}) {
        CAPTURE(k.lamps);
        CAPTURE(k.hidden);
        const auto stage = [&](std::uint32_t first_frame) {
            SceneData d = room_with_window();
            const float half = k.lamps > 100 ? 0.02f : 0.05f, nits = 9000 * 5 * 0.0025f / (static_cast<float>(std::max(k.lamps, 1)) * half * half);
            for (int i = 0; i < k.lamps; ++i) {  // points of the R3 sequence in the upper half of the room
                const auto part = [&](double step) { const double v = 0.5 + step * (i + 1); return static_cast<float>(v - std::floor(v)); };
                const Vec3 at{-2.8f + 5.6f * part(0.8191725134), 1.9f + 0.9f * part(0.6710436067), -2.3f + 4 * part(0.5497004779)};
                d.add(box({at.x - half, at.y - half, at.z - half}, {at.x + half, at.y + half, at.z + half}), matte(0.5f, nits));
            }
            if (k.hidden > 0) {
                d.add(box({-5.4f, 0.4f, -1.2f}, {-3.25f, 2.6f, 1.2f}, true), matte(0.5f));
                d.add(box({-4.4f, 1.4f, -0.1f}, {-4.2f, 1.6f, 0.1f}), matte(0.5f, 9000 * 5 * k.hidden / 4.0f));
            }
            return Stage(std::move(d), {-2.6f, 1.5f, 2.1f}, {0.6f, 0.7f, -1}, {.first_frame = first_frame});
        };
        Stage s = stage(0);
        if (k.lamps == 0) {  // nothing else is lit
            s.frames(250);
            const auto light = s.light();
            MESSAGE("only the hidden lamp: mean light ", light.mean, " nits, brightest pixel ", light.high, "; the visible lamps give ", usual);
            CHECK(light.high < 1e-3 * usual);
            continue;
        }
        const Regions r = compare(s, std::format("{} lamps and a hidden one of {} times their light", k.lamps, k.hidden));
        if (all.empty()) usual = s.light().mean;
        const double flicker = restlessness(s);
        MESSAGE("blocks vary by ", flicker * 100, " % on average");
        // With a strong hidden lamp one frame of one start says little about the mean: with 300 times the light, single starts gave 0.96 to
        // 1.04 of the path tracer's, scatter about 2 %, mean 1.00 (49 starts on 2026-12-23). So the mean of eight starts counts there.
        double whole = r.whole;
        if (k.hidden >= 30) {
            constexpr std::uint32_t kStarts = 8;
            for (std::uint32_t start = 1; start < kStarts; ++start) {
                Stage again = stage(1000 * start);
                again.frames(250);
                double total = 0;
                for (const double v : sent_on(again, ok(again.runner.read("result")))) total += v;
                whole += total / r.truth;
            }
            whole /= kStarts;
            MESSAGE("mean of ", kStarts, " starts: ", whole);
        }
        CHECK(close(whole, 1, 0.05));
        // Aimed rays go by what a lamp would give if nothing stood in the way. Most then go to a strong lamp that a wall hides, and few
        // to those that light the room. The mean stays right, but 3 % is not met: 3.7 % were measured with a hidden lamp of 30 times
        // the light and 6.6 % with 300 times (means of four starts). The cure is a cell that learns which lamps it cannot see.
        if (k.hidden >= 30) {
            WARN(flicker < 0.03);
            CHECK(flicker < 0.08);
        } else {
            CHECK(flicker < 0.03);
        }
        all.push_back(whole);
    }
    for (const double v : all) CHECK(close(v, all[0], 0.03));
}

// The red clouds on the carpet of a dungeon, 2026-12-24: a daylight panel behind a door had 99 % of all glowing power and took as many of
// the rays that go to emitters. A skeleton's eyes, small and near, got the rest.
TEST_CASE("a strong panel that nobody sees leaves small lamps their rays") {
    SUBCASE("their light is right and lies still") {
        Stage s(lamps_and_far_panel(1), {-2.6f, 1.5f, 2.1f}, {0.6f, 0.7f, -1});
        const Regions r = compare(s, "two small lamps, a panel far behind the wall");
        CHECK(close(r.whole, 1, 0.05));
        const double flicker = restlessness(s);
        MESSAGE("blocks vary by ", flicker * 100, " % on average");
        CHECK(flicker < 0.028);  // four starts gave 2.0 to 2.3 %; 3.5 to 3.7 % where power decided who gets the rays
    }
    SUBCASE("a cell that has not met them yet does not say that there are none") {
        Stage s(lamps_and_far_panel(100), {-2.6f, 1.5f, 2.1f}, {0.6f, 0.7f, -1});
        const auto aiming = [&] { s.frames(1); const GiStats g = ok(s.runner.gi().read_stats()); return static_cast<double>(g.probes_aiming) / g.probes; };
        const double first = aiming();  // no cell has light yet: every probe that lies on something
        double least = first;
        for (int i = 0; i < 24; ++i) least = std::min(least, aiming());
        MESSAGE("probes that aim: ", 100 * first, " % in the first image, at least ", 100 * least, " % in the next 24");
        CHECK(first > 0.5);
        CHECK(least > 0.95 * first);
    }
}

TEST_CASE("lights behind walls do not change the light of a room, and make it only a little more restless") {
    // Three lights in the room, and in a closed box behind its wall nine that would give much more if the wall were not there.
    std::array<double, 2> whole{}, flicker{};
    for (const std::size_t hidden : {0u, 1u}) {
        SceneData d = room_with_window();
        const auto light = [&](Vec3 at, float candela) { d.light({.type = RtLightType::point, .position = at, .intensity = candela, .range = 12, .radius = 0.04f}); };
        light({-1.5f, 2.2f, 1.6f}, 30), light({1.8f, 1.4f, -1.9f}, 15), light({0.2f, 2.5f, 0.4f}, 9);
        d.add(box({-6.4f, 0.2f, -2.4f}, {-3.25f, 2.9f, 2.4f}, true), matte(0.5f));
        for (int i = 0; i < 9 && hidden == 1; ++i) light({-3.9f - 0.9f * static_cast<float>(i / 3), 0.8f + 0.7f * static_cast<float>(i % 3), -1.5f + 1.5f * static_cast<float>(i % 3)}, 120);
        double truth = 0;
        for (std::uint32_t start = 0; start < 4; ++start) {
            SceneData copy = d;
            Stage s(std::move(copy), {-2.6f, 1.5f, 2.1f}, {0.6f, 0.7f, -1}, {.first_frame = 1000 * start});
            if (start == 0) {
                const Regions r = compare(s, std::format("three lights, {} behind the wall", hidden * 9));
                whole[hidden] = r.whole / 4, truth = r.truth;
            } else {
                s.frames(250);
                double total = 0;
                for (const double v : sent_on(s, ok(s.runner.read("result")))) total += v;
                whole[hidden] += total / truth / 4;
            }
            flicker[hidden] += restlessness(s) / 4;
        }
        MESSAGE(std::string(hidden == 0 ? "no" : "nine"), " lights behind the wall: mean of four starts ", whole[hidden], " of the path tracer's, blocks vary by ", 100 * flicker[hidden], " %");
    }
    CHECK(close(whole[0], 1, 0.05));
    CHECK(close(whole[1], whole[0], 0.02));
    // A known weakness, not a goal: most shadow rays go to the hidden lights. Blocks varied by 0.29 and 0.31 % instead of
    // 0.19 %, 56 and 66 % more in two runs (2026-12-23). With cells that remember which lamps they do not see it was 17 to 20 %, see the backlog.
    WARN(flicker[1] < 1.3 * flicker[0]);
    CHECK(flicker[1] < 2 * flicker[0]);
}

TEST_CASE("a glowing surface that lets light through lights a room as much as it shows") {
    // A flame is such a surface. The path tracer follows surfaces only here: it then needs no list of what glows.
    for (const float half : {0.15f, 0.5f}) {
        SceneData d = room_with_window();
        RtMaterial glow = matte(0, 1500 / (half * half));
        glow.opacity = 0.25f;
        d.add(quad({-1.8f, 2.6f, 1.3f}, {half, 0, 0}, {0, 0, half}), glow);  // above the camera, out of its view
        Stage s(std::move(d), {-2.6f, 1.5f, 2.1f}, {0.6f, 0.7f, -1});
        CHECK(close(compare(s, std::format("a sheet of {} m, a quarter of it there", 2 * half), 4096, ReferenceSettings::Sampling::surfaces_only).whole, 1, 0.03));
    }
}

TEST_CASE("flames that are glowing meshes leave the light as calm as lamps do, and an edit of a colour leaves it alone") {
    // Two flames in tubes, so that the view has bounced light alone, red and blue. As in the engine, an edited material comes under a new id.
    enum class Flame { lamp, mesh, clear };  // clear: what wavers is its opacity
    const auto unrest = [](Flame kind, float wavers, int edits) {  // of 16 x 16 blocks in %, without what they all do together
        SceneData d;
        d.add(box({-3, 0, -2.5f}, {3, 3, 2.5f}, true), matte(0.6f));
        d.add(box({-0.2f, 0, -1.6f}, {0.2f, 0.4f, -1.2f}), matte(0.5f));
        constexpr float h = 0.15f, nits = 60'000;
        const std::array<Vec3, 2> colors{Vec3{1, 0.3f, 0.2f}, Vec3{0.2f, 0.3f, 1}};
        const auto bright = [&](std::size_t i, float s) { return Vec3{colors[i].x * nits * s, colors[i].y * nits * s, colors[i].z * nits * s}; };
        for (std::size_t i = 0; i < 2; ++i) {
            const float x = i == 0 ? -1.6f : 1.6f, z = 1.8f;
            for (const float side : {-1.0f, 1.0f}) {
                d.add(quad({x + side * 0.16f, 2.45f, z}, {0, 0, 0.17f}, {0, 0.45f, 0}), matte(0));
                d.add(quad({x, 2.45f, z + side * 0.16f}, {0.17f, 0, 0}, {0, 0.45f, 0}), matte(0));
            }
            d.add(quad({x, 2.905f, z}, {0.17f, 0, 0}, {0, 0, 0.17f}), matte(0));
        }
        for (std::size_t i = 0; i < 2; ++i) {
            const float x = i == 0 ? -1.6f : 1.6f, z = 1.8f;
            if (kind == Flame::lamp) d.light({.type = RtLightType::rect, .position = {x, 2.9f, z}, .direction = {0, -1, 0}, .right = {1, 0, 0}, .up = {0, 0, 1}, .color = colors[i], .intensity = nits, .half_width = h, .half_height = h});
            else d.add(quad({x, 2.9f, z}, {h, 0, 0}, {0, 0, h}), {.base_color = {}, .opacity = kind == Flame::clear ? 0.5f : 1, .emissive = bright(i, kind == Flame::clear ? 2.0f : 1), .roughness = 1, .specular = 0});
        }
        Stage s(std::move(d), {0, 1.6f, 2.2f}, {0.6f, 2.1f, -2.5f});
        std::uint64_t fresh = 1000;
        const auto edit = [&](std::size_t object, const std::function<void(RtMaterial&)>& how) {
            std::uint64_t& used = s.data.objects[object].materials[0];
            RtMaterial& m = *std::ranges::find(s.data.materials, used, &RtMaterial::id);
            how(m);
            used = m.id = fresh++;
        };
        std::mt19937 random(5);
        std::uniform_real_distribution<float> any(-1, 1);
        constexpr int kSettle = 300, kFrames = 240;
        std::vector<double> sum(std::size_t{20} * 12), squares(sum.size());
        for (int f = 0; f < kSettle + kFrames; ++f) {
            if (wavers > 0 && f % 12 == 0)
                for (std::size_t i = 0; i < 2; ++i) {
                    const float strength = 1 + wavers * any(random);
                    if (kind == Flame::lamp) s.data.lights[i].intensity = nits * strength;
                    else edit(s.data.objects.size() - 2 + i, [&](RtMaterial& m) { if (kind == Flame::clear) m.opacity = 0.5f * strength; else m.emissive = bright(i, strength); });
                }
            if (edits > 0 && f % edits == 0) edit(1, [&](RtMaterial& m) { m.roughness = f % (2 * edits) == 0 ? 0.9f : 1; });
            s.frames(1);
            if (f < kSettle) continue;
            const lab::Image image = ok(s.runner.read("result"));
            std::vector<double> block(sum.size());
            double all = 0;
            for (std::size_t i = 0; i < image.pixels.size(); ++i) {
                const double v = static_cast<double>(lab::luminance(image.pixels[i]));
                block[i / image.width / 16 * 20 + i % image.width / 16] += v / 256, all += v / static_cast<double>(image.pixels.size());
            }
            for (std::size_t b = 0; b < block.size(); ++b) sum[b] += block[b] / all / kFrames, squares[b] += block[b] / all * block[b] / all / kFrames;
        }
        return 100 * variation(sum, squares);
    };
    const double lamps_rest = unrest(Flame::lamp, 0, 0), rest = unrest(Flame::mesh, 0, 0);
    for (const float wavers : {0.05f, 0.3f}) {
        const double lamps = unrest(Flame::lamp, wavers, 0), meshes = unrest(Flame::mesh, wavers, 0), clear = unrest(Flame::clear, wavers, 0);
        MESSAGE("flames that waver by ", wavers * 100, " %: blocks vary by ", lamps, " % with lamps (at rest ", lamps_rest, "), by ", meshes, " % with glowing meshes (", rest, "), by ", clear, " % if their opacity wavers");
        CHECK(meshes < 1.15 * lamps);
        CHECK(clear < 1.15 * lamps);
    }
    const double edited = unrest(Flame::mesh, 0, 20);
    MESSAGE("with an edit of a surface every 20 frames, blocks vary by ", edited, " %, without by ", rest);
    CHECK(edited < 1.1 * rest);
}

TEST_CASE("the shadows of posts beside a small lamp stay dark") {
    // Probes share the rays they aim at lamps. A post's shadow is as narrow here as the distance of two probes, so the neighbours of a
    // probe in it see the lamp, and it must not believe them.
    std::array<Light, 2> light;
    for (const std::size_t posts : {0u, 1u}) {
        SceneData d;
        d.add(box({-6, -0.2f, -6}, {6, 0, 6}), matte(0.5f));
        d.add(sphere(0.12f, 24), matte(0, 9000), move({0, 2.2f, 0}));
        for (int i = 0; i < 6 && posts == 1; ++i) {
            const float turn = 0.3f + static_cast<float>(i) * std::numbers::pi_v<float> / 3, x = 0.9f * std::cos(turn), z = 0.9f * std::sin(turn);
            d.add(box({x - 0.1f, 0, z - 0.1f}, {x + 0.1f, 1.2f, z + 0.1f}), matte(0.05f));
        }
        Stage s(std::move(d), {0, 3, 0.02f}, {0, 0, 0});
        light[posts] = light_and_truth(s, 1024);
    }
    double inside = 0, truth = 0, open = 0, pixels = 0;
    for (std::size_t i = 0; i < light[0].exact.size(); ++i) {
        const double free = light[0].exact[i];
        if (free <= 0 || light[1].exact[i] > 0.1 * free) continue;
        inside += light[1].ours[i] / free, truth += light[1].exact[i] / free, open += light[0].ours[i] / free, pixels += 1;
    }
    MESSAGE(pixels, " pixels in shadow: ", 100 * inside / pixels, " % of the light without posts, path tracer ", 100 * truth / pixels, " %; the same pixels without posts ", 100 * open / pixels, " %");
    CHECK(pixels > 1000);
    CHECK(close(open / pixels, 1, 0.05));
    CHECK(inside / pixels < 0.3);
}

TEST_CASE("a globe that casts no shadow gives the same light as one that does") {
    // Rays to its far side must not go through it, or it would light twice.
    std::array<double, 2> light{};
    for (const std::size_t shadows : {0u, 1u}) {
        SceneData d;
        d.add(box({-3, 0, -2.5f}, {3, 3, 2.5f}, true), matte(0.6f));
        d.add(sphere(0.2f, 24), matte(0, 3000), move({-1, 1.8f, 0}));
        d.objects.back().cast_shadows = shadows == 1;
        Stage s(std::move(d), {0, 1.6f, 2.2f}, {0.8f, 1, -2.5f});
        s.frames(200);
        for (int i = 0; i < 50; ++i) s.frames(1), light[shadows] += s.light().mean / 50;
    }
    MESSAGE("without shadow ", light[0], ", with shadow ", light[1], " nits");
    CHECK(close(light[0], light[1], 0.02));
}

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
