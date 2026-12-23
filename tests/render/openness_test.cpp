// The sky ambient of fast mode where walls hide the sky: near enough to radiance mode indoors, unchanged in the open.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <numeric>

#include "aether/platform/files.h"
#include "aether/radiance/rt_scene.h"
#include "aether/scene/serialize.h"
#include "aether/shader/package.h"
#include "blocks.h"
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

TEST_CASE("samples never go to a cell without a key") {
    // They would stay there until another place gets the cell, which then starts with foreign light.
    constexpr std::uint32_t kCells = 32768, kWords = 5, kWanted = 64, kCalls = 50, kThreads = 1 << 16;  // as in openness.slang and openness_crowd.slang
    static const auto program = ok(shader::load_package(std::filesystem::path(AETHER_TEST_SHADER_DIR) / "openness_crowd.shader"));
    ok(render::blocks::check<render::blocks::Openness>(program));
    const auto pipeline = ok(device().create_compute_pipeline(program, {.entry = "crowd", .label = "crowd"}));
    for (const std::uint32_t together : {0u, 1u}) {
        constexpr std::uint64_t kSize = std::uint64_t{kCells} * kWords * 4;
        const auto cells = ok(device().create_buffer({.size = kSize, .label = "cells"}));
        const auto copy = ok(device().create_buffer({.size = kSize, .memory = rhi::MemoryType::readback, .label = "copy of cells"}));
        auto list = ok(device().begin_commands(rhi::QueueType::graphics, "crowd"));
        list.fill_buffer(cells, 0, kSize, 0);
        list.barrier(rhi::Use::copy_write, rhi::Use::compute_write);
        list.bind_pipeline(pipeline);
        for (std::uint32_t call = 0; call < kCalls; ++call) {
            list.bind_block(0, render::blocks::Openness{.cells = ok(device().buffer_descriptor(cells)), .turn = call, .limit = together});
            list.dispatch(kThreads / 64, 1);
            list.barrier(rhi::Use::compute_write, rhi::Use::compute_write);
        }
        list.barrier(rhi::Use::compute_write, rhi::Use::copy_read);
        list.copy_buffer(cells, 0, copy, 0, kSize);
        ok(device().wait(ok(device().submit(std::move(list)))));
        const auto bytes = ok(device().map(copy));
        std::vector<std::uint32_t> words(std::size_t{kCells} * kWords);
        std::memcpy(words.data(), bytes.data(), words.size() * 4);
        std::uint32_t used = 0, without_key = 0;
        std::uint64_t samples = 0;
        for (std::size_t at = 0; at < words.size(); at += kWords) {
            used += words[at] != 0;
            without_key += words[at] == 0 && (words[at + 1] != 0 || words[at + 2] != 0);
            samples += words[at + 1];
        }
        MESSAGE((together != 0 ? "threads of a group together: " : "threads of a group apart: "), used, " cells for ", kCalls * kWanted, " places, ", without_key, " with samples but no key, ", samples, " of ", kCalls * kThreads, " samples kept");
        CHECK(used == kCalls * kWanted);
        CHECK(without_key == 0);
        CHECK(samples == std::uint64_t{kCalls} * kThreads);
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

TEST_CASE("walls that have just come into view are as light as they will be, without blotches") {
    Stage s;
    room(s, 1.5f, 1.2f);
    const auto scene = s.extract();
    constexpr std::uint32_t kWidth = 1280, kHeight = 720;
    render::Settings settings{.tone_curve = render::ToneCurve::linear, .bloom = 0, .local_exposure = 0};
    constexpr float kEv = 6;
    // First the wall at +z for a second, then at once, without telling, the corner opposite. The window is in neither view.
    const auto before = look({-1, 1.6f, 0}, {0, 1.6f, 2.5f}, 45), after = look({-1, 1.6f, 1}, {3, 1.4f, -2.5f}, 45);
    const auto linear = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    const auto blocks = [&](const std::uint8_t* rgba, std::size_t pitch) {
        std::vector<double> out((kWidth / 8) * (kHeight / 8));
        for (std::size_t y = 0; y < kHeight; ++y)
            for (std::size_t x = 0; x < kWidth; ++x) out[y / 8 * (kWidth / 8) + x / 8] += linear(rgba[y * pitch + x * 4 + 1] / 255.0) / 64;
        return out;
    };
    std::vector<std::vector<double>> shown;
    std::vector<double> ms;
    const auto take = [&](const render::LiveResult& r) {
        ms.insert(ms.end(), r.gpu_ms.begin(), r.gpu_ms.end());
        for (const auto& q : r.pictures) {
            shown.push_back(blocks(reinterpret_cast<const std::uint8_t*>(q.rgba.data()), q.pitch));
            if (shown.size() != 1 && shown.size() != 4) continue;
            render::Image early{.buffer = Buffer::final, .width = kWidth, .height = kHeight, .channels = 4, .bytes = std::vector<std::uint8_t>(std::size_t{kWidth} * kHeight * 4)};
            for (std::size_t y = 0; y < kHeight; ++y) std::memcpy(&early.bytes[y * kWidth * 4], q.rgba.data() + y * q.pitch, std::size_t{kWidth} * 4);
            save(early, shown.size() == 1 ? "openness_after_1" : "openness_after_4");
        }
    };
    renderer().trim();
    for (int i = 0; i < 60 + 32; ++i)
        take(ok(renderer().live({.scene = scene, .camera = i < 60 ? before : after, .width = kWidth, .height = kHeight, .ev100 = kEv, .settings = settings, .cut = i == 0, .read_back = i >= 60})));
    take(ok(renderer().finish_live()));
    REQUIRE(shown.size() == 32);
    // Only now, because the estimate is kept in cells in the world.
    const auto converged = draw(scene, after, {Buffer::final}, [&](auto& q) { q.width = kWidth, q.height = kHeight, q.frames = 2048, q.ev100 = kEv, q.settings = settings; });
    save(converged.images[0], "openness_converged");
    const auto right = blocks(converged.images[0].bytes.data(), kWidth * 4);
    if (std::getenv("AETHER_LONG")) {  // how much of the error is noise in what it is compared with
        const auto longer = blocks(draw(scene, after, {Buffer::final}, [&](auto& q) { q.width = kWidth, q.height = kHeight, q.frames = 4096, q.ev100 = kEv, q.settings = settings; }).images[0].bytes.data(), kWidth * 4);
        double noise = 0, wrong = 0;
        for (std::size_t i = 0; i < longer.size(); ++i) noise += std::pow(right[i] / longer[i] - 1, 2), wrong += std::pow(shown[3][i] / longer[i] - 1, 2);
        MESSAGE("against 4096 frames: after 4 frames ", std::sqrt(wrong / static_cast<double>(longer.size())), ", 2048 frames ", std::sqrt(noise / static_cast<double>(longer.size())), " (about the noise of the 4096)");
    }
    MESSAGE("mean of the converged picture, 1 is white: ", std::accumulate(right.begin(), right.end(), 0.0) / static_cast<double>(right.size()), ", brightest block ", std::ranges::max(right));
    // Which blocks show a wall, and not the ceiling or the floor: the plane of the room that the ray through them meets first.
    const auto& camera = after.transform.m;  // right, up, back, position
    std::vector<bool> wall(right.size());
    for (std::size_t i = 0; i < wall.size(); ++i) {
        const float half = std::tan(after.fov_y / 2), y = (1 - (static_cast<float>(i / (kWidth / 8)) + 0.5f) / (kHeight / 8) * 2) * half;
        const float x = ((static_cast<float>(i % (kWidth / 8)) + 0.5f) / (kWidth / 8) * 2 - 1) * half * kWidth / kHeight;
        const auto meets = [&](std::size_t axis, float low, float high) {
            const float toward = camera[axis] * x + camera[4 + axis] * y - camera[8 + axis];
            return toward == 0 ? 1e9f : ((toward > 0 ? high : low) - camera[12 + axis]) / toward;
        };
        wall[i] = std::min(meets(0, -3, 3), meets(2, -2.5f, 2.5f)) < meets(1, 0, 3);
    }
    const auto error = [&](std::size_t picture, bool only_walls = false) {
        double sum = 0, count = 0;
        for (std::size_t i = 0; i < right.size(); ++i)
            if (!only_walls || wall[i]) sum += std::pow(shown[picture][i] / std::max(right[i], 1e-3) - 1, 2), ++count;
        return std::sqrt(sum / count);
    };
    MESSAGE("on the walls alone, after 1, 4 and 32 frames: ", error(0, true), " ", error(3, true), " ", error(31, true));
    MESSAGE("8 x 8 blocks, rms of the relative error, after 1, 2, 4, 8, 16 and 32 frames: ", error(0), " ", error(1), " ", error(3), " ", error(7), " ", error(15), " ", error(31));
    if (ms.size() == 92) MESSAGE("GPU ms per frame: before ", ms[50], ", the first four after ", ms[60], " ", ms[61], " ", ms[62], " ", ms[63], ", at last ", ms[91]);
    CHECK(error(3, true) < 0.055);  // the aim was 0.05
    CHECK(error(3) < 0.065);
}

// Pictures of a room that has just come into view: AETHER_SCENES=directory with window_room.scene.json, AETHER_TAG=name
TEST_CASE("measure: pictures of a room that comes into view" * doctest::skip()) {
    const char* folder = std::getenv("AETHER_SCENES");
    REQUIRE(folder != nullptr);
    const char* tag = std::getenv("AETHER_TAG");
    const scene::World world = ok(scene::load_scene(ok(platform::read_file(std::filesystem::path(folder) / "window_room.scene.json"))));
    render::Extractor extractor;
    const auto room = extractor.extract(world, 1, 0);
    constexpr std::uint32_t kWidth = 1920, kHeight = 1080;
    const Vec3 eye{4.7f, 1.65f, 3.8f};
    renderer().trim();
    int shown = 0;
    const auto take = [&](const render::LiveResult& r) {
        for (const auto& q : r.pictures) {
            if (++shown != 1 && shown != 4 && shown != 120) continue;
            render::Image image{.buffer = Buffer::final, .width = kWidth, .height = kHeight, .channels = 4, .bytes = std::vector<std::uint8_t>(std::size_t{kWidth} * kHeight * 4)};
            for (std::size_t y = 0; y < kHeight; ++y) std::memcpy(&image.bytes[y * kWidth * 4], q.rgba.data() + y * q.pitch, std::size_t{kWidth} * 4);
            save(image, std::format("uncovered_{}_{}", tag ? tag : "now", shown));
        }
    };
    for (int i = 0; i < 60 + 120; ++i)
        take(ok(renderer().live({.scene = room, .camera = i < 60 ? look(eye, {9, 1.4f, 7}, 66) : look(eye, {1.6f, 0.85f, 1.1f}, 66), .width = kWidth, .height = kHeight, .ev100 = 12.6f, .cut = i == 0, .read_back = i >= 60})));
    take(ok(renderer().finish_live()));
}

// While something moves, cells forget sooner. How much the light on the walls wavers then, and what it costs.
TEST_CASE("measure: sky visibility while something moves" * doctest::skip()) {
    Stage s;
    room(s, 1.5f, 1.2f);
    const EntityId box = s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Material", kGrey}, {"Transform", R"({"position":[1.5,0.2,-1.5],"scale":[0.3,0.3,0.3]})"}});
    constexpr std::uint32_t kWidth = 1920, kHeight = 1080, kColumns = kWidth / 40, kRows = kHeight / 40;
    std::vector<std::vector<double>> seen;
    std::vector<double> ms;
    const auto take = [&](const render::LiveResult& r) {
        ms.insert(ms.end(), r.gpu_ms.begin(), r.gpu_ms.end());
        for (const auto& q : r.pictures) {
            std::vector<double> b(std::size_t{kColumns} * kRows);
            for (std::uint32_t y = 0; y < kRows * 40; ++y)
                for (std::uint32_t x = 0; x < kColumns * 40; ++x) b[y / 40 * kColumns + x / 40] += static_cast<double>(std::to_integer<int>(q.rgba[y * q.pitch + x * 4 + 1])) / 1600;
            seen.push_back(std::move(b));
        }
    };
    for (int i = 0; i < 240; ++i) {
        s.patch(box, "Transform", std::format(R"({{"position":[{},0.2,-1.5]}})", 1.5 + 0.4 * std::sin(i * 0.1)));
        take(ok(renderer().live({.scene = s.extract(), .camera = look({-1, 1.6f, 1}, {3, 1.9f, -2.5f}, 45), .width = kWidth, .height = kHeight, .ev100 = 6.0f,
                                 .settings = {.tone_curve = render::ToneCurve::linear, .bloom = 0, .local_exposure = 0}, .cut = i == 0, .read_back = i >= 120})));
    }
    take(ok(renderer().finish_live()));
    double wavers = 0, count = 0;
    for (std::size_t b = 0; b < seen[0].size() / 2; ++b) {  // the upper half, where the box is not
        double sum = 0, square = 0;
        for (const auto& p : seen) sum += p[b], square += p[b] * p[b];
        const double n = static_cast<double>(seen.size());
        wavers += std::sqrt(std::max(square / n - sum / n * sum / n, 0.0)) / (sum / n), ++count;
    }
    std::ranges::sort(ms);
    MESSAGE("light on the walls wavers by ", wavers / count * 100, " % (1 sigma over 120 frames, 40 x 40 blocks); GPU ms per frame, median ", ms[ms.size() / 2]);
}

TEST_CASE("measure: sky visibility" * doctest::skip()) {
    Stage s;
    room(s, 1.5f, 1.2f);
    const auto r = draw(s.extract(), look({-1, 1.6f, 1}, {3, 1.4f, -2.5f}, 45), {Buffer::final}, [](auto& q) { q.width = 1920, q.height = 1080, q.frames = 512, q.ev100 = 6; });
    for (const auto& p : r.passes)
        if (p.name == "sky visibility" || p.name == "ambient occlusion") MESSAGE("1920 x 1080, GPU ms: ", p.name, " ", p.ms, ", frame ", r.gpu_ms);
}
