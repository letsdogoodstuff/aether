// The whole realtime GI in scenes whose light is known exactly.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "stage.h"

using namespace test;
// Pixels outside 97 to 102 % of `exact` over 32 pictures. Noise puts them anywhere; a fault puts them at an edge, in a corner or on the
// same spots again.
void strays(Stage& s, double exact) {
    constexpr int kPictures = 32, kNear = 8;
    constexpr std::size_t kBlock = 16;
    const lab::Image normal = ok(s.runner.read("normal")), depth = ok(s.runner.read("depth"));
    const std::size_t width = normal.width, height = normal.height, across = width / kBlock;
    const auto seen = [&](std::size_t i) { return depth.pixels[i][0] > 0; };
    std::vector<char> edge(normal.pixels.size());
    for (std::size_t y = 0; y < height; ++y)
        for (std::size_t x = 0; x < width; ++x)
            for (const auto& [dx, dy] : {std::array{-kNear, 0}, {kNear, 0}, {0, -kNear}, {0, kNear}}) {
                const auto px = std::clamp(static_cast<std::ptrdiff_t>(x) + dx, std::ptrdiff_t{0}, static_cast<std::ptrdiff_t>(width) - 1), py = std::clamp(static_cast<std::ptrdiff_t>(y) + dy, std::ptrdiff_t{0}, static_cast<std::ptrdiff_t>(height) - 1);
                if (std::memcmp(normal.pixels[y * width + x].data(), normal.pixels[static_cast<std::size_t>(py) * width + static_cast<std::size_t>(px)].data(), sizeof(std::uint32_t)) != 0) edge[y * width + x] = 1;
            }
    std::array<std::vector<double>, 2> out{std::vector<double>(edge.size()), std::vector<double>(edge.size())};
    std::vector<double> block(across * (height / kBlock)), pixels(block.size());
    for (int f = 0; f < kPictures; ++f) {
        s.frames(8);
        const lab::Image image = ok(s.runner.read("result"));
        for (std::size_t i = 0; i < image.pixels.size(); ++i) {
            if (!seen(i)) continue;
            const double v = static_cast<double>(lab::luminance(image.pixels[i])) / exact;
            out[static_cast<std::size_t>(f / (kPictures / 2))][i] += v < 0.97 || v > 1.02;
            if (const std::size_t b = i / width / kBlock * across + i % width / kBlock; i / width / kBlock < height / kBlock && i % width / kBlock < across) block[b] += v, pixels[b] += 1;
        }
    }
    double count = 0, all = 0, near = 0, near_count = 0, early = 0, late = 0, both = 0, most = 0;
    for (std::size_t i = 0; i < edge.size(); ++i) {
        if (!seen(i)) continue;
        const double a = out[0][i], b = out[1][i];
        count += 1, all += a + b, early += a, late += b, both += a * b, most = std::max(most, a + b);
        if (edge[i]) near += a + b, near_count += 1;
    }
    double low = 1, high = 1;
    for (std::size_t b = 0; b < block.size(); ++b)
        if (pixels[b] > 0) low = std::min(low, block[b] / pixels[b]), high = std::max(high, block[b] / pixels[b]);
    MESSAGE("STRAY outside 97 to 102 %: ", 100 * all / count / kPictures, " % of pixels; within ", kNear, " pixels of an edge ", 100 * near / std::max(near_count, 1.0) / kPictures, " %, elsewhere ",
            100 * (all - near) / std::max(count - near_count, 1.0) / kPictures, " %; on the same pixel in both halves of the time, by chance = 1: ", early * late > 0 ? both * count / (early * late) : 0, "; the worst pixel in ", most, " of ",
            kPictures, " pictures; blocks of 16 x 16 on average over time ", 100 * low, " to ", 100 * high, " %");
    CHECK(low > 0.99);
    CHECK(high < 1.01);
}

TEST_CASE("light in a closed furnace settles at emission / (1 - albedo) and never above") {
    for (const float albedo : {0.0f, 0.5f, 0.9f}) {
        SceneData d;
        d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(albedo, 100));
        Stage s(std::move(d), {-1.5f, 1.6f, 1.5f}, {1, 0.8f, -1});
        const double exact = 100 / (1 - static_cast<double>(albedo));
        double highest = 0;
        for (int i = 0; i < 10; ++i) {
            s.frames(30);
            highest = std::max(highest, s.light().high);
        }
        const auto r = s.light();
        MESSAGE("albedo ", albedo, ": exact ", exact, ", mean ", r.mean, ", lowest ", r.low, " at ", r.low_x, " ", r.low_y, ", highest ever ", highest);
        CHECK(r.mean == doctest::Approx(exact).epsilon(0.01));
        CHECK(r.low > exact * 0.97);
        CHECK(highest < exact * 1.02);
        strays(s, exact);
    }
}

TEST_CASE("a white floor under a uniform sky sends out the sky's radiance") {
    SceneData d;
    d.add(quad({0, 0, 0}, {50, 0, 0}, {0, 0, -50}), matte(0.8f));
    d.uniform_sky(1000);
    Stage s(std::move(d), {0, 2, 0}, {0, 0, -3});
    s.frames(40);
    const auto r = s.light();
    MESSAGE("mean ", r.mean, ", from ", r.low, " at ", r.low_x, " ", r.low_y, " to ", r.high);
    CHECK(r.mean == doctest::Approx(1000).epsilon(0.01));
    CHECK(r.low > 950);
    CHECK(r.high < 1050);
}

TEST_CASE("light dies out after every source is switched off") {
    SceneData d;
    d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(0.8f, 100));
    Stage s(std::move(d), {-1.5f, 1.6f, 1.5f}, {1, 0.8f, -1});
    s.frames(200);
    const double lit = s.light().mean;
    s.data.materials[0].emissive = {};
    int half = 0, tenth = 0, frame = 0;
    while (frame < 200 && tenth == 0) {
        s.frames(1);
        ++frame;
        const double now = s.light().mean;
        if (half == 0 && now < lit * 0.5) half = frame;
        if (now < lit * 0.1) tenth = frame;
    }
    MESSAGE("half gone after ", half, " frames, 90% after ", tenth);
    CHECK(tenth > 0);
    CHECK(tenth < 60);  // not the goal, which is 15 frames and judged in real scenes: gi_lab --react
    s.frames(100);
    CHECK(s.light().high < lit * 0.01);
}

TEST_CASE("changes that went by without a record are noticed") {
    std::array<double, 2> left{};
    for (const bool missed : {false, true}) {
        SceneData d;
        d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(0.5f));
        d.light({.type = RtLightType::point, .position = {0, 2.5f, 0}, .intensity = 1000});
        Stage s(std::move(d), {-1.5f, 1.6f, 1.5f}, {1, 0.8f, -1});
        s.frames(100);
        const double lit = s.light().mean;
        s.data.lights[0].intensity = 0;
        for (int i = 0; missed && i < 2; ++i) {  // the switch happens in the first of these; nothing changes in the second
            auto c = ok(device().begin_commands());
            ok(s.scene.update(c, s.data.input()));
            ok(device().wait(ok(device().submit(std::move(c)))));
        }
        s.frames(10);
        left[missed ? 1 : 0] = s.light().mean / lit;
    }
    MESSAGE("light left 10 frames after a switch that was seen: ", left[0], ", that was missed: ", left[1]);
    CHECK(left[1] < left[0] * 1.1);
}

TEST_CASE("no light gets through thin walls, although cells of both sides are in use") {
    // One slab is the floor on both sides, so inside and outside differ neither in height, normal nor mesh.
    for (const float wall : {0.3f, 0.1f, 0.04f}) {
        SceneData d;
        const RtMaterial white = matte(0.8f);
        d.add(box({-20, -0.2f, -20}, {20, 0, 20}), white);
        const float in = 1.93f, out = in + wall, top = 2.5f;  // the cells there reach from 1.875 to 2 m
        d.add(box({-out, 0, -out}, {-in, top, out}), white);
        d.add(box({in, 0, -out}, {out, top, out}), white);
        d.add(box({-in, 0, -out}, {in, top, -in}), white);
        d.add(box({-in, 0, in}, {in, top, out}), white);
        d.add(box({-out, top, -out}, {out, top + wall, out}), white);
        d.light({.type = RtLightType::directional, .direction = {0.4f, -0.8f, -0.45f}, .intensity = 100000, .radius = 0.0047f});
        d.uniform_sky(5000);
        Stage s(std::move(d), {-1.5f, 1.6f, 1.5f}, {1, 0.2f, -1});
        const lab::Eye inside = s.eye, outside = lab::look({4, 1.5f, 3.5f}, {2, 0, 0}, 1.2f, 320.0f / 192);
        // The view alternates between the two sides, so that rays keep touching the floor cells under the walls from both.
        double bright = 0, worst = 0, mean = 0;
        for (int i = 0; i < 40; ++i) {
            s.eye = outside;
            s.frames(3, true);
            bright = s.light().mean + 100000 * 0.8 / 3.14159;  // sky and bounces, and the sun itself
            s.eye = inside;
            s.frames(3, true);
            if (i < 20) continue;
            mean += s.light().mean / 20;
            worst = std::max(worst, s.light().high);
        }
        const auto stats = ok(s.runner.gi().read_stats());
        MESSAGE("walls of ", wall, " m: mean inside / outside ", mean / bright, ", brightest pixel ever ", worst / bright, "; split cells ", stats.cells_split);
        CHECK(mean / bright < 1e-3);
        CHECK(worst / bright < 1e-2);
    }
}

TEST_CASE("how fast light is followed and how much it varies do not depend on its brightness") {
    std::array<int, 2> frames{};
    std::array<double, 2> noise{};
    for (const std::size_t bright : {0u, 1u}) {
        const float nits = bright == 1 ? 10'000 : 10;
        SceneData d;  // a room open to the sky on one side
        d.add(box({-8, -0.5f, -8}, {8, 0, 8}), matte(0.5f));
        d.add(box({-2, 2, -2}, {2, 2.2f, 2}), matte(0.5f));
        d.add(box({-2.2f, -0.1f, -2}, {-2, 2.2f, 2}), matte(0.5f));
        d.add(box({2, -0.1f, -2}, {2.2f, 2.2f, 2}), matte(0.5f));
        d.add(box({-2.2f, -0.1f, -2.2f}, {2.2f, 2.2f, -2}), matte(0.5f));
        d.uniform_sky(nits);
        Stage s(std::move(d), {0, 1.2f, 4}, {0, 0.8f, -2});
        s.frames(100);
        constexpr int kFrames = 32;
        std::vector<double> sum(std::size_t{320} * 192), squares(sum.size());
        for (int f = 0; f < kFrames; ++f) {
            s.frames(1);
            const lab::Image now = ok(s.runner.read("result"));
            for (std::size_t i = 0; i < sum.size(); ++i) {
                const double v = static_cast<double>(lab::luminance(now.pixels[i]));
                sum[i] += v / kFrames, squares[i] += v * v / kFrames;
            }
        }
        double count = 0;
        for (std::size_t i = 0; i < sum.size(); ++i)
            if (sum[i] > 0) noise[bright] += std::sqrt(std::max(0.0, squares[i] - sum[i] * sum[i])) / sum[i], count += 1;
        noise[bright] /= count;
        const double before = s.light().mean;
        s.data.uniform_sky(nits * 0.02f);
        while (frames[bright] < 100 && s.light().mean > before * (0.02 + 0.1 * 0.98)) s.frames(1), ++frames[bright];
        MESSAGE("sky of ", nits, " nits, mean light ", before, ": varies by ", noise[bright] * 100, "% over time; falls to 2% within a tenth of the way after ", frames[bright], " frames");
    }
    CHECK(std::abs(frames[0] - frames[1]) <= 1);
    CHECK(close(noise[1], noise[0], 0.05));
}

TEST_CASE("a glowing surface gives its light however many materials there are") {  // links to such surfaces do not follow, so light spreads only with new rays
    SceneData d;
    for (int i = 0; i < 0x10000; ++i) d.material(matte(0.5f));  // links have 16 bits for the index
    d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(0.5f, 100));
    Stage s(std::move(d), {-1.5f, 1.6f, 1.5f}, {1, 0.8f, -1});
    s.frames(400);
    MESSAGE("mean ", s.light().mean, " of 200");
    CHECK(close(s.light().mean, 200, 0.01));
}

TEST_CASE("where one lamp of two is switched, the light follows within 15 frames") {
    // The view is of what the lamps do not reach. Only a part of the light there changes, which noise statistics notice late. Panels that
    // glow are lamps without a light: only their material tells. One that turns clear goes out as well, and
    // so does one that is taken away.
    // One start alone gets a panel there in 10 to 16 frames, by its random numbers. So those that come or turn clear are judged by the mean of three.
    enum class Kind { light, glow, clear, comes };
    for (const auto& [kind, off] : {std::pair{Kind::light, true}, {Kind::light, false}, {Kind::glow, true}, {Kind::glow, false}, {Kind::clear, true}, {Kind::clear, false}, {Kind::comes, true}, {Kind::comes, false}}) {
        const bool glows = kind != Kind::light;
        SceneData d;
        d.add(box({-3, 0, -2.5f}, {3, 3, 2.5f}, true), matte(0.6f));
        for (const float x : {-1.6f, 1.6f}) {
            if (glows) d.add(box({x - 0.3f, 2.9f, -0.3f}, {x + 0.3f, 2.95f, 0.3f}), matte(0, 2000));
            else d.light({.type = RtLightType::spot, .position = {x, 2.8f, 0}, .direction = {0, -1, 0}, .intensity = 4000, .range = 10, .cos_inner = std::cos(0.35f), .cos_outer = std::cos(0.52f)});
        }
        const SceneData::Object panel = d.objects.back();
        const auto turn = [kind, panel](SceneData& scene, bool on) {
            if (kind == Kind::comes) {
                std::erase_if(scene.objects, [&](const SceneData::Object& o) { return o.id == panel.id; });
                if (on) scene.objects.push_back(panel);
            } else if (kind == Kind::clear) scene.materials[2].opacity = on ? 0.9f : 0.0f;
            else if (kind == Kind::glow) scene.materials[2] = {.id = scene.materials[2].id, .base_color = {}, .emissive = on ? Vec3{2000, 2000, 2000} : Vec3{}, .roughness = 1, .specular = 0};
            else scene.lights[1].intensity = on ? 4000 : 0;
        };
        turn(d, off);
        const std::uint32_t starts = kind == Kind::clear || kind == Kind::comes ? 3 : 1;
        double before = 0, after = 0;
        std::vector<double> light(120);
        for (std::uint32_t start = 0; start < starts; ++start) {
            Stage s(SceneData(d), {0, 1.6f, 2.2f}, {0.6f, 2.1f, -2.5f}, {.first_frame = 1000 * start});
            s.frames(150);
            const auto average = [&](int frames) {
                double sum = 0;
                for (int i = 0; i < frames; ++i) s.frames(1), sum += s.light().mean / frames / starts;
                return sum;
            };
            before += average(10);
            turn(s.data, !off);
            for (double& l : light) s.frames(1), l += s.light().mean / starts;
            after += average(20);
        }
        const auto until = [&](double part) {
            for (std::size_t i = 0; i < light.size(); ++i)
                if (std::abs(light[i] - before) >= part * std::abs(after - before)) return static_cast<int>(i) + 1;
            return 1000;
        };
        MESSAGE(std::string(kind == Kind::comes ? "a panel that comes and goes is " : kind == Kind::clear ? "a panel that turns clear goes " : glows ? "a panel goes " : "a lamp goes "), std::string(off ? "off" : "on"), ": light from ", before, " to ", after, " nits; 90% after ", until(0.9), " frames, 98% after ", until(0.98));
        CHECK(std::abs(before / after - 1) > 0.25);
        CHECK(until(0.9) <= 15);
    }
}

TEST_CASE("a small glowing thing that is carried takes its light with it") {
    // 1.2 m a second at 60 pictures. Where the light is, is told by its centre in the image, and that by where it is when the thing
    // rests at one of two places.
    constexpr float kStep = 0.02f, kFrom = -1.5f, kNear = 0.5f, kTo = 1;
    const auto room = [](float x) {
        SceneData d;
        d.add(box({-3, 0, -2.5f}, {3, 3, 2.5f}, true), matte(0.5f));
        d.add(sphere(0.05f, 6), matte(0, 20'000), move({x, 1.2f, -0.5f}));
        return d;
    };
    struct Seen { double centre = 0, light = 0; };
    const auto look_at = [](Stage& s) {
        const lab::Image image = ok(s.runner.read("result"));
        Seen o;
        for (std::size_t i = 0; i < image.pixels.size(); ++i) {
            const double v = static_cast<double>(lab::luminance(image.pixels[i]));
            o.light += v, o.centre += v * static_cast<double>(i % image.width);
        }
        return o;
    };
    const auto mean_of = [](const std::vector<Seen>& all) {
        Seen o;
        for (const Seen& s : all) o.light += s.light / static_cast<double>(all.size()), o.centre += s.centre / static_cast<double>(all.size());
        return Seen{o.centre / o.light, o.light};
    };
    const Vec3 from{0, 1.6f, 2.2f}, to{0, 1.2f, -2.5f};
    std::array<Seen, 2> rests;
    for (std::size_t i = 0; i < 2; ++i) {
        Stage s(room(i == 0 ? kNear : kTo), from, to);
        s.frames(150);
        std::vector<Seen> all;
        for (int f = 0; f < 40; ++f) s.frames(1), all.push_back(look_at(s));
        rests[i] = mean_of(all);
    }
    std::vector<Seen> all;
    for (std::uint32_t start = 0; start < 5; ++start) {
        Stage s(room(kFrom), from, to, {.first_frame = 1000 * start});
        s.frames(100);
        for (int f = 1; f <= static_cast<int>((kTo - kFrom) / kStep + 0.5f); ++f) s.data.objects.back().transform = move({kFrom + kStep * static_cast<float>(f), 1.2f, -0.5f}), s.frames(1);
        all.push_back(look_at(s));
    }
    // Light that is behind shows as much as a thing that rests where the light is.
    const auto share = [&](const Seen& s) { return (rests[1].centre - s.centre) / (rests[1].centre - rests[0].centre); };
    const auto there = [&](const Seen& s) { return std::lerp(rests[1].light, rests[0].light, share(s)); };
    for (const Seen& sums : all) {
        const Seen s = mean_of({sums});
        MESSAGE("one start: ", 100 * share(s) * static_cast<double>(kTo - kNear), " cm behind, ", 100 * (s.light / there(s) - 1), " % brighter than at rest there");
    }
    const Seen carried = mean_of(all);
    const double behind = share(carried) * static_cast<double>(kTo - kNear);
    MESSAGE("the light is ", 100 * behind, " cm behind what carries it, ", behind / static_cast<double>(kStep), " frames, and ", 100 * (carried.light / there(carried) - 1), " % brighter than at rest there; at rest ", rests[0].light, " and ", rests[1].light);
    // Measured 2026-12-24 in two runs: 35 and 36 cm. Without RtChange::glow_moved it was 46 and 47 cm, which must fail here.
    CHECK(behind < 0.4);
    // A known fault, not a goal: light in motion is 8 % too bright, and was 9 %. This only keeps it from growing.
    CHECK(close(carried.light, there(carried), 0.1));
}

TEST_CASE("where nothing but the sky is seen, a change of it is followed within 15 frames") {
    for (const float after : {200.0f, 20'000.0f}) {
        SceneData d;
        d.add(box({-50, -1, -50}, {50, 0, 50}), matte(0.5f));
        d.uniform_sky(2000);
        Stage s(std::move(d), {0, 1.6f, 0}, {0, 0, -3});
        s.frames(100);
        const double before = s.light().mean;
        s.data.uniform_sky(after);
        int frames = 0;
        while (frames < 100 && std::abs(s.light().mean - before) < 0.9 * std::abs(static_cast<double>(after) - before)) s.frames(1), ++frames;
        MESSAGE("sky from 2000 to ", after, " nits: 90% after ", frames, " frames");
        CHECK(close(before, 2000, 0.02));
        CHECK(frames <= 15);
    }
}

TEST_CASE("when a board slides in front of a window or away, the light in the room follows, also beside something that never rests") {
    // Nobody tells the cells that the light changes. Remembered rays that went through the window must not keep the light in the room. If
    // cells did not start over after a movement near by, it would take 48 frames to close, and 52 to open with 4 % missing after 90.
    constexpr int kSlide = 30;
    const auto room = [](bool shut, bool restless) {
        SceneData d;
        const auto wall = [&](Vec3 low, Vec3 high) { d.add(box(low, high), matte(0.6f)); };
        wall({-3.2f, -0.2f, -2.7f}, {3.2f, 0, 2.7f}), wall({-3.2f, 3, -2.7f}, {3.2f, 3.2f, 2.7f});
        wall({-3.2f, 0, -2.7f}, {-3, 3, 2.7f}), wall({-3, 0, -2.7f}, {3, 3, -2.5f}), wall({-3, 0, 2.5f}, {3, 3, 2.7f});
        wall({3, 0, -2.7f}, {3.2f, 0.8f, 2.7f}), wall({3, 2.2f, -2.7f}, {3.2f, 3, 2.7f}), wall({3, 0.8f, -2.7f}, {3.2f, 2.2f, -0.8f}), wall({3, 0.8f, 0.8f}, {3.2f, 2.2f, 2.7f});
        d.uniform_sky(5000);
        d.add(box({3.21f, 0.6f, -1}, {3.26f, 2.4f, 1}), matte(0.6f), move({0, shut ? 0 : -3.0f, 0}));  // the board
        if (restless) d.add(box({-0.2f, 0.01f, -0.2f}, {0.2f, 0.41f, 0.2f}), matte(0.6f), move({-1, 0, 0}));
        return d;
    };
    for (const bool closes : {true, false})
        for (const bool restless : {false, true}) {
            int number = 0;
            const auto pass = [&](Stage& s, int frames) {
                double sum = 0;
                for (int i = 0; i < frames; ++i, ++number) {
                    if (restless) s.data.objects.back().transform = move({-1 + 0.3f * std::sin(static_cast<float>(number) * 0.05f), 0, 0});
                    s.frames(1);
                    sum += s.light().mean / frames;
                }
                return sum;
            };
            const Vec3 eye{2.4f, 1.6f, 2}, target{-3, 1.2f, -1.5f};
            Stage end(room(closes, restless), eye, target);
            pass(end, 300);
            const double after = pass(end, 40);
            Stage s(room(!closes, restless), eye, target);
            pass(s, 300);
            const double before = pass(s, 40);
            auto& board = s.data.objects[s.data.objects.size() - (restless ? 2 : 1)];
            for (int i = 1; i <= kSlide; ++i) {
                const float part = static_cast<float>(i) / kSlide;
                board.transform = move({0, -3 * (closes ? 1 - part : part), 0});
                pass(s, 1);
            }
            std::vector<double> left;  // in % of the change, by frames after the end of the slide
            for (int i = 0; i < 118; ++i) left.push_back(100 * (pass(s, 1) - after) / (before - after));
            int until = 1000;
            for (int i = 117; i >= 0 && std::abs(left[static_cast<std::size_t>(i)]) <= 10; --i) until = i + 1;
            double late = 0;
            for (int i = 85; i < 95; ++i) late += left[static_cast<std::size_t>(i)] / 10;
            MESSAGE("the board ", std::string(closes ? "closes" : "opens"), std::string(restless ? ", something never rests" : ""), ": light from ", before, " to ", after, " nits; 90 % after ", until, " frames, ", late, " % left after 90");
            CHECK(std::abs(before - after) > 0.8 * std::max(before, after));
            CHECK(until <= 40);
            CHECK(std::abs(late) < 2);
        }
}

TEST_CASE("a weak light behind a board is found when the board goes, although a strong one stays hidden") {
    const auto room = [](bool shut) {
        SceneData d;
        d.add(box({-3, 0, -2.5f}, {3, 3, 2.5f}, true), matte(0.6f));
        d.add(box({0.95f, 0, -2.5f}, {1.05f, 3, -0.6f}), matte(0.6f)), d.add(box({0.95f, 0, 0.6f}, {1.05f, 3, 2.5f}), matte(0.6f));  // a wall with a doorway
        d.add(box({3.1f, 0.5f, -1}, {5, 2.5f, 1}, true), matte(0.5f));                                                            // a closed box behind the room
        d.light({.type = RtLightType::point, .position = {-2, 2.4f, 1.5f}, .intensity = 4, .range = 12, .radius = 0.04f});
        d.light({.type = RtLightType::point, .position = {2.2f, 1.6f, 0}, .intensity = 40, .range = 12, .radius = 0.04f});   // behind the doorway
        d.light({.type = RtLightType::point, .position = {4, 1.5f, 0}, .intensity = 8000, .range = 12, .radius = 0.04f});    // in the box
        d.add(box({0.9f, 0.001f, -0.7f}, {0.94f, 2.999f, 0.7f}), matte(0.6f), move({0, shut ? 0 : -4.0f, 0}));                 // the board
        return d;
    };
    const Vec3 eye{-2.7f, 1.7f, -2.2f}, target{-1, 0.8f, 1.2f};
    const auto mean = [](Stage& s, int frames) {
        double sum = 0;
        for (int i = 0; i < frames; ++i) s.frames(1), sum += s.light().mean / frames;
        return sum;
    };
    Stage end(room(false), eye, target);
    end.frames(300);
    const double after = mean(end, 40);
    Stage s(room(true), eye, target);
    s.frames(300);
    const double before = mean(s, 40);
    s.data.objects.back().transform = move({0, -4, 0});
    int until = 0;
    std::vector<double> left;
    for (int i = 0; i < 160; ++i) left.push_back(100 * (mean(s, 1) - after) / (before - after));
    for (int i = 159; i >= 0 && std::abs(left[static_cast<std::size_t>(i)]) <= 10; --i) until = i;
    MESSAGE("light from ", before, " to ", after, " nits; 90 % after ", until + 1, " frames; left after 10, 20, 40, 80 frames: ", left[9], " ", left[19], " ", left[39], " ", left[79], " %");
    CHECK(after > 2 * before);
    CHECK(until < 60);
}

// How much blocks of 16 x 16 pixels vary over 64 frames, after 150 to settle, relative to their light. `before(frame)` changes the scene.
template <class F>
double restless(Stage& s, F before) {
    constexpr std::size_t kBlock = 16;
    constexpr int kFrames = 64;
    std::vector<double> sum, squares;
    for (int f = 0; f < 150 + kFrames; ++f) {
        before(f);
        s.frames(1);
        if (f < 150) continue;
        const lab::Image image = ok(s.runner.read("result"));
        const std::size_t across = image.width / kBlock;
        std::vector<double> block(across * (image.height / kBlock));
        for (std::size_t i = 0; i < image.pixels.size(); ++i) block[i / image.width / kBlock * across + i % image.width / kBlock] += static_cast<double>(lab::luminance(image.pixels[i])) / (kBlock * kBlock);
        sum.resize(block.size()), squares.resize(block.size());
        for (std::size_t b = 0; b < block.size(); ++b) sum[b] += block[b] / kFrames, squares[b] += block[b] * block[b] / kFrames;
    }
    double noise = 0;
    for (std::size_t b = 0; b < sum.size(); ++b) noise += std::sqrt(std::max(0.0, squares[b] - sum[b] * sum[b])) / sum[b] / static_cast<double>(sum.size());
    return noise;
}

// Two lamps light small patches, which the probes' rays find only now and then. In such noisy light, an image that never stops looking for a
// change keeps a short average, and varies three times as much.
SceneData patches() {
    SceneData d;
    d.add(box({-3, 0, -2.5f}, {3, 3, 2.5f}, true), matte(0.6f));
    for (const float x : {-1.6f, 1.6f})
        d.light({.type = RtLightType::spot, .position = {x, 2.8f, 0}, .direction = {0, -1, 0}, .intensity = 4000, .range = 10, .cos_inner = std::cos(0.14f), .cos_outer = std::cos(0.2f)});
    return d;
}

TEST_CASE("under a sun that turns the image lies as still as under one that rests") {
    // The sun gives no light here. All it does is change in every frame.
    std::array<double, 2> noise{};
    for (const bool turns : {false, true}) {
        SceneData d = patches();
        d.light({.type = RtLightType::directional, .direction = {0, -1, 0}, .intensity = 100000, .radius = 0.0047f});
        Stage s(std::move(d), {0, 1.6f, 2.2f}, {0.6f, 2.1f, -2.5f});
        noise[turns ? 1 : 0] = restless(s, [&](int f) {
            if (turns) s.data.lights[2].direction = {std::sin(static_cast<float>(f) * 0.001f), -std::cos(static_cast<float>(f) * 0.001f), 0};
        });
    }
    MESSAGE("blocks vary by ", 100 * noise[0], " % while the sun rests, by ", 100 * noise[1], " % while it turns");
    CHECK(noise[1] < 1.5 * noise[0]);
}

TEST_CASE("while a lamp far away is switched on and off, the light here stays as still") {
    // Every switch makes the image look for places where the light has changed. In light as noisy as this, it must not find any here.
    std::array<double, 2> noise{};
    for (const bool switches : {false, true}) {
        SceneData d = patches();
        d.light({.type = RtLightType::point, .position = {50, 50, 50}, .intensity = 100, .range = 1});
        Stage s(std::move(d), {0, 1.6f, 2.2f}, {0.6f, 2.1f, -2.5f});
        noise[switches ? 1 : 0] = restless(s, [&](int f) { if (switches) s.data.lights[2].intensity = f / 20 % 2 == 0 ? 100 : 0; });
    }
    MESSAGE("blocks vary by ", 100 * noise[0], " % while the lamp stays on, by ", 100 * noise[1], " % while it is switched");
    CHECK(noise[1] < 1.5 * noise[0]);
}

TEST_CASE("a figure that stands still leaves the light as still, also if its place is written anew in every frame") {
    // Animation and physics do that, and the last bit of the place changes now and then. The scene reports that as a movement. It comes
    // seldom enough here that it is a new movement each time, and never falls silent. That such a movement is not announced at all is held
    // by moves_test.cpp: the light here stays as still if it is.
    std::array<double, 2> noise{};
    for (const bool trembles : {false, true}) {
        SceneData d = patches();
        d.add(box({-0.25f, 0, -0.25f}, {0.25f, 1.8f, 0.25f}), matte(0.35f), move({0.7f, 0, -1}));
        Stage s(std::move(d), {0, 1.6f, 2.2f}, {0.6f, 2.1f, -2.5f});
        int moves = 0;
        noise[trembles ? 1 : 0] = restless(s, [&](int f) {
            const float x = trembles && f / 13 % 2 == 1 ? std::nextafter(0.7f, 1.0f) : 0.7f;
            moves += s.data.objects.back().transform == move({x, 0, -1}) ? 0 : 1;
            s.data.objects.back().transform = move({x, 0, -1});
        });
        CHECK((moves > 10) == trembles);
    }
    MESSAGE("blocks vary by ", 100 * noise[0], " % beside a figure at rest, by ", 100 * noise[1], " % if its place changes in the last bit");
    CHECK(noise[1] < 1.1 * noise[0]);
}

TEST_CASE("the last lamp still lights a room indirectly after a long list of distant lights arrives") {
    SceneData d;
    d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(0.62f));
    d.light({.type = RtLightType::point, .position = {0, 1.85f, 0}, .intensity = 400, .range = 5});
    Stage s(std::move(d), {0, 1.6f, 1.9f}, {0, 1.5f, -1}, {}, 192, 112);
    s.frames(100);
    const double alone = s.light().mean;
    REQUIRE(alone > 1);
    // The lamp that matters moves from the first to the last slot.
    // Neither its id nor anything that can light this room has changed.
    for (int i = 0; i < 96; ++i)
        s.data.light({.type = RtLightType::point, .position = {20 + static_cast<float>(i), 1, 0}, .intensity = 400, .range = 2});
    std::rotate(s.data.lights.begin(), s.data.lights.begin() + 1, s.data.lights.end());
    double worst = 0;
    for (int i = 0; i < 16; ++i) {
        s.frames(5);
        worst = std::max(worst, std::abs(s.light().mean / alone - 1));
    }
    MESSAGE("one lamp: ", alone, ", last of 97: ", s.light().mean, ", worst relative change ", worst);
    CHECK(worst < 0.05);
    // Its removal must also reach the cache.
    s.data.lights.pop_back();
    s.frames(64);
    CHECK(s.light().mean < 0.05 * alone);
}

TEST_CASE("a lamp that flickers and then goes out for good is followed as fast as one that was at rest, and so is a lamp while the sun turns") {
    // The view is of what the lamps do not reach. `sun`: the lamp is at rest until it goes out, but the sun outside, which gives no light here, never is.
    for (const bool sun : {false, true}) {
        SceneData d;
        d.add(box({-3, 0, -2.5f}, {3, 3, 2.5f}, true), matte(0.6f));
        for (const float x : {-1.6f, 1.6f})
            d.light({.type = RtLightType::spot, .position = {x, 2.8f, 0}, .direction = {0, -1, 0}, .intensity = 4000, .range = 10, .cos_inner = std::cos(0.35f), .cos_outer = std::cos(0.52f)});
        if (sun) d.light({.type = RtLightType::directional, .direction = {0, -1, 0}, .intensity = 100000, .radius = 0.0047f});
        Stage s(std::move(d), {0, 1.6f, 2.2f}, {0.6f, 2.1f, -2.5f});
        int number = 0;
        const auto pass = [&](int frames, bool burns) {
            double sum = 0;
            for (int i = 0; i < frames; ++i, ++number) {
                if (sun) s.data.lights[2].direction = {std::sin(static_cast<float>(number) * 0.001f), -std::cos(static_cast<float>(number) * 0.001f), 0};
                s.data.lights[1].intensity = !burns ? 0 : sun ? 4000 : 4000 * (1 + 0.3f * std::sin(static_cast<float>(number) * 1.9f));
                s.frames(1);
                sum += s.light().mean / frames;
            }
            return sum;
        };
        pass(150, true);
        const double before = pass(30, true);
        std::vector<double> light;
        for (int i = 0; i < 120; ++i) light.push_back(pass(1, false));
        const double after = pass(20, false);
        int until = 0;
        while (until < 120 && std::abs(light[static_cast<std::size_t>(until)] - before) < 0.9 * std::abs(after - before)) ++until;
        MESSAGE(std::string(sun ? "a lamp goes out while the sun turns" : "a lamp that flickered goes out"), ": light from ", before, " to ", after, " nits; 90% after ", until + 1, " frames");
        CHECK(std::abs(before / after - 1) > 0.25);
        CHECK(until + 1 <= 15);
    }
}

TEST_CASE("a dim picture on a large panel lights a room in its own colour") {
    // Links to a glowing surface keep only 5 or 6 bits of its picture. What is lost in one must be found in another.
    std::array<std::array<double, 3>, 2> light{};
    const std::vector<std::uint8_t> texel{3, 3, 3, 255};
    for (const std::size_t picture : {0u, 1u}) {
        SceneData d;
        d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(0.5f));
        RtMaterial panel = matte(0, picture == 1 ? 10000 : 10000 * 3 / 255.0f);
        if (picture == 1) {
            d.textures.push_back({.id = 900, .version = 1, .mips = {{1, 1, std::as_bytes(std::span(texel))}}});
            panel.emissive_texture = 900, panel.emissive_texture_mean = 3 / 255.0f;
        }
        d.add(quad({0, 1.5f, -1.95f}, {1, 0, 0}, {0, 0.6f, 0}), panel);
        Stage s(std::move(d), {0.5f, 1.6f, -1.5f}, {-0.5f, 1, 2});  // away from the panel
        s.frames(150);
        for (int i = 0; i < 50; ++i) {
            s.frames(1);
            const lab::Image image = ok(s.runner.read("result"));
            for (const auto& p : image.pixels)
                for (std::size_t k = 0; k < 3; ++k) light[picture][k] += static_cast<double>(p[k]) / 50 / static_cast<double>(image.pixels.size());
        }
    }
    MESSAGE("light of the picture / of an even panel: red ", light[1][0] / light[0][0], ", green ", light[1][1] / light[0][1], ", blue ", light[1][2] / light[0][2], " (", light[0][1], " nits)");
    for (std::size_t k = 0; k < 3; ++k) CHECK(close(light[1][k], light[0][k], 0.02));
}

TEST_CASE("cells of a room that nobody looks at any more are dropped") {
    // Its surfaces all see each other: if that kept them alive, they would stay for good.
    SceneData d;
    const RtMaterial glowing = matte(0.8f, 10);
    d.add(box({-3, 0, -2}, {3, 3, 2}, true), glowing);
    d.add(box({7, 0, -1}, {9, 2.5f, 1}, true), glowing);
    Stage s(std::move(d), {-2, 1.6f, 1}, {2, 1, -1}, {.keep_frames = 40});
    const lab::Eye large = s.eye, small = lab::look({7.5f, 1.6f, 0.5f}, {8.5f, 1, -0.8f}, 1.2f, 320.0f / 192);
    s.eye = small;
    s.frames(150);
    const std::uint32_t alone = ok(s.runner.gi().read_stats()).cells;
    s.eye = large;
    s.frames(60, true);
    const std::uint32_t before = ok(s.runner.gi().read_stats()).cells;
    s.eye = small;
    s.frames(60, true);
    const std::uint32_t after = ok(s.runner.gi().read_stats()).cells;
    MESSAGE("cells: ", alone, " for the small room, ", before, " while the large one is seen, ", after, " a second after it was left");
    CHECK(before > 2 * alone);
    CHECK(after < alone * 11 / 10);
}

TEST_CASE("after the light was forgotten, the same picture comes again") {
    // Which cell a ray finds first is up to the GPU's threads, so not to the last bit. But the random numbers must be the same.
    SceneData d;
    d.add(box({-3, 0, -2.5f}, {3, 3, 2.5f}, true), matte(0.6f));
    d.light({.type = RtLightType::spot, .position = {-1.6f, 2.8f, 0}, .direction = {0, -1, 0}, .intensity = 4000, .range = 10, .cos_inner = std::cos(0.35f), .cos_outer = std::cos(0.52f)});
    Stage s(std::move(d), {0, 1.6f, 2.2f}, {0.6f, 2.1f, -2.5f});
    const auto difference = [](const lab::Image& a, const lab::Image& b) {
        double sum = 0, all = 0;
        for (std::size_t i = 0; i < a.pixels.size(); ++i)
            sum += std::abs(static_cast<double>(lab::luminance(a.pixels[i])) - static_cast<double>(lab::luminance(b.pixels[i]))), all += static_cast<double>(lab::luminance(a.pixels[i]));
        return sum / all;
    };
    const auto anew = [&] {  // the lab's own sequence has 32 frames, so every run is a multiple of that
        auto in = s.data.input();
        in.reset_history = true;
        auto c = ok(device().begin_commands());
        const RtFrame changes = ok(s.scene.update(c, in));
        ok(s.runner.frame(c, s.eye, changes, true));
        ok(device().wait(ok(device().submit(std::move(c)))));
        s.frames(63);
        return ok(s.runner.read("result"));
    };
    const lab::Image first = anew();
    s.frames(32);
    const lab::Image later = ok(s.runner.read("result"));  // no frame of its average is in `first`
    const lab::Image again = anew();
    MESSAGE("the same frames again differ by ", 100 * difference(first, again), " %, other frames by ", 100 * difference(first, later), " %");
    CHECK(difference(first, again) < 0.5 * difference(first, later));
}
