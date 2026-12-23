// Pictures and timings to look at, without checks. Run by hand: render_tests --no-skip --source-file="*look_test.cpp"
#include <chrono>

#include "gpu.h"

using namespace test;

TEST_CASE("first light" * doctest::skip()) {
    Stage s;
    shapes_outdoors(s);
    const auto result = draw(s.extract(), look({5, 3.2f, 9}, {0, 0.9f, 0}, 38), {Buffer::final, Buffer::hdr, Buffer::normal, Buffer::depth, Buffer::direct, Buffer::indirect, Buffer::occlusion, Buffer::shadow},
                             [](render::RenderRequest& r) { r.width = 1280; r.height = 720; r.frames = 32; r.settings.shadows = render::Shadows::maps; });
    const auto traced = draw(s.extract(), look({5, 3.2f, 9}, {0, 0.9f, 0}, 38), {Buffer::final, Buffer::shadow}, [](render::RenderRequest& r) {
        r.width = 1280; r.height = 720; r.frames = 32; r.settings.shadows = render::Shadows::rays; r.ev100 = {}; });
    save(traced.images[0], "look_rays");
    save(traced.images[1], "look_rays_shadow");
    for (const auto& image : result.images) save(image, "look_" + std::string(render::to_string(image.buffer)));
    for (const auto& p : result.passes) MESSAGE(p.name, " ", p.ms, " ms");
    MESSAGE("gpu ", result.gpu_ms, " ms, measured EV ", result.measured_ev100.value_or(-99), ", nan ", render::statistics(result.images[1]).nan_count);
}

TEST_CASE("room at night" * doctest::skip()) {
    Stage s;
    room_at_night(s);
    const auto scene = s.extract();
    for (const auto& i : scene->issues) MESSAGE(i.message);
    const auto camera = look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48);
    render::RenderResult results[2];
    for (const auto shadows : {render::Shadows::maps, render::Shadows::rays}) {
        auto& r = results[shadows == render::Shadows::rays];
        r = draw(scene, camera, {Buffer::final, Buffer::hdr}, [&](auto& q) { q.width = 960; q.height = 540; q.frames = 64; q.ev100 = {}; q.settings.shadows = shadows; });
        save(r.images[0], "room_" + std::string(render::to_string(shadows)));
        for (const auto& p : r.passes) MESSAGE(p.name, " ", p.ms, " ms");
        MESSAGE("ev ", r.ev100, " measured ", r.measured_ev100.value_or(-99), " nan ", render::statistics(r.images[1]).nan_count, " gpu ", r.gpu_ms);
    }
    const auto one = draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = 960; q.height = 540; q.ev100 = results[0].ev100; });
    save(one.images[0], "room_one_frame");
    // Difference in brightness, times 4.
    render::Image difference = results[0].images[0];
    std::size_t over = 0;
    for (std::size_t i = 0; i < difference.bytes.size(); ++i) {
        const int d = std::abs(int{results[0].images[0].bytes[i]} - int{results[1].images[0].bytes[i]});
        over += d > 10;
        difference.bytes[i] = i % 4 == 3 ? 255 : static_cast<std::uint8_t>(std::min(255, d * 4));
    }
    save(difference, "room_difference");
    MESSAGE("channels off by more than 10 of 255: ", static_cast<double>(over) / static_cast<double>(difference.bytes.size()));
}

TEST_CASE("cost" * doctest::skip()) {
    Stage s;
    s.add({{"DirectionalLight", "{}"}, {"Transform", R"({"rotation":{"deg":[-40,35,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}});
    for (int i = 0; i < 20; ++i) s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[)" + std::to_string(i % 5) + ",1," + std::to_string(i / 5) + R"(],"scale":[0.8,0.8,0.8]})"}});
    for (int run = 0; run < 2; ++run) {
        const auto begin = std::chrono::steady_clock::now();
        const auto r = draw(s.extract(), look({5, 3.2f, 9}, {0, 0.9f, 0}, 38), {Buffer::final}, [run](auto& q) { q.width = 1920; q.height = 1080; q.frames = 100; q.settings.shadows = run == 0 ? render::Shadows::maps : render::Shadows::rays; });
        std::string text;
        for (const auto& p : r.passes) text += p.name + " " + std::to_string(p.ms) + ", ";
        MESSAGE(text, "gpu ", r.gpu_ms, " wall per frame ", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / 100);
    }
}

TEST_CASE("outdoor" * doctest::skip()) {
    Stage s;
    benchmark_outdoors(s);
    const auto scene = s.extract();
    const auto fixed = draw(scene, look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), {Buffer::final}, [](auto& q) { q.width = 1280; q.height = 720; q.frames = 32; q.ev100 = 14.0f; });
    save(fixed.images[0], "outdoor_ev14");
    const auto metered = draw(scene, look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), {Buffer::final}, [](auto& q) { q.width = 1280; q.height = 720; q.frames = 32; q.ev100 = {}; });
    save(metered.images[0], "outdoor_metered");
    const auto shown = [&](const char* name, std::uint32_t x, std::uint32_t y) {
        const auto& b = fixed.images[0].bytes;
        const std::size_t i = (std::size_t{y} * 1280 + x) * 4;
        MESSAGE(name, " ", b[i] / 255.0, " ", b[i + 1] / 255.0, " ", b[i + 2] / 255.0);
    };
    MESSAGE("metered ", metered.ev100);
    shown("sky top", 200, 40), shown("sky low", 120, 256), shown("grass lit", 120, 600), shown("slab lit", 120, 530), shown("gold top", 690, 430), shown("gold low", 700, 500), shown("white lit", 360, 390), shown("chrome top", 510, 390);
}
