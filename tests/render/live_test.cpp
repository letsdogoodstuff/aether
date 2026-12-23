// Pictures as a window or a video shows them: one frame each, with what earlier ones gathered.
#include <array>
#include <chrono>
#include <cmath>
#include <format>

#include "gpu.h"

using namespace test;

namespace {
struct Film {
    std::vector<std::vector<std::uint8_t>> pictures;
    render::LiveResult last;
    std::vector<float> ev100;

    void take(render::LiveResult r) {
        for (const auto& p : r.pictures) {
            CHECK(p.number == pictures.size());
            std::vector<std::uint8_t> tight(std::size_t{p.width} * p.height * 4);
            for (std::size_t y = 0; y < p.height; ++y) std::memcpy(&tight[y * p.width * 4], p.rgba.data() + y * p.pitch, std::size_t{p.width} * 4);
            pictures.push_back(std::move(tight));
        }
        last = std::move(r);
    }
};
constexpr std::uint32_t kWidth = 480, kHeight = 270;
// `at` changes the request for each picture.
Film film(int count, const std::function<void(int, render::LiveRequest&)>& at) {
    Film out;
    for (int i = 0; i < count; ++i) {
        render::LiveRequest q{.scene = {}, .camera = {}, .width = kWidth, .height = kHeight, .ev100 = 14.0f, .cut = i == 0, .read_back = true};
        at(i, q);
        out.take(ok(renderer().live(q)));
        out.ev100.push_back(out.last.ev100);
    }
    const auto settled = out.last;
    out.take(ok(renderer().finish_live()));
    CHECK(out.pictures.size() == static_cast<std::size_t>(count));
    out.last = settled;
    return out;
}
std::vector<std::uint8_t> converged(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, std::uint32_t frames = 256) {
    return draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = kWidth; q.height = kHeight; q.frames = frames; q.ev100 = 14.0f; }).images[0].bytes;
}
// Mean difference per channel, of 255.
double difference(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    double sum = 0;
    for (std::size_t i = 0; i < a.size(); ++i) sum += std::abs(int{a[i]} - int{b[i]});
    return sum / static_cast<double>(a.size()) * 4 / 3;
}
render::Pixels pixels(const std::vector<std::uint8_t>& p) { return {kWidth, kHeight, p}; }
void keep(const std::vector<std::uint8_t>& p, const std::string& name) {
    const auto x = pixels(p);
    save(render::Image{.buffer = Buffer::final, .width = x.width, .height = x.height, .channels = 4, .bytes = x.rgba}, name);
}
}  // namespace

TEST_CASE("a still view converges to the averaged picture, and says when it has") {
    Stage s;
    benchmark_outdoors(s);
    const auto scene = s.extract();
    const auto camera = look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45);
    const Film f = film(140, [&](int, auto& q) { q.scene = scene; q.camera = camera; });
    const auto expected = converged(scene, camera);
    MESSAGE("difference after 1, 16 and 140 pictures: ", difference(f.pictures[0], expected), " ", difference(f.pictures[15], expected), " ", difference(f.pictures[139], expected));
    CHECK(difference(f.pictures[139], expected) < 0.03);
    CHECK(f.last.settled);
    CHECK_FALSE(film(20, [&](int, auto& q) { q.scene = scene; q.camera = camera; }).last.settled);
}

TEST_CASE("a picture in which nothing is lit comes to rest too, without a fixed exposure") {
    Stage s;
    const EntityId box = s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}});
    for (const bool visible : {true, false}) {
        s.patch(box, "MeshRenderer", visible ? R"({"visible":true})" : R"({"visible":false})");
        const auto scene = s.extract();
        const Film f = film(140, [&](int, auto& q) { q.scene = scene; q.camera = look({0, 1, 5}, {0, 0, 0}); q.ev100 = {}; });
        CAPTURE(visible);
        CHECK(f.last.settled);
        CHECK(f.ev100.front() == f.ev100.back());
    }
}

TEST_CASE("a moving view is closer to the averaged picture than single frames are, and flickers less") {
    Stage s;
    benchmark_outdoors(s);
    const auto scene = s.extract();
    // A flickering picture is wrong in another way each time; a blurred one is always wrong in the same way.
    struct Errors { double rms = 0, flicker = 0; };
    const auto errors = [](const std::array<std::vector<std::uint8_t>, 2>& p, const std::array<std::vector<std::uint8_t>, 2>& right) {
        double square = 0, change = 0;
        for (std::size_t i = 0; i < p[0].size(); ++i) {
            const int e0 = int{p[0][i]} - int{right[0][i]}, e1 = int{p[1][i]} - int{right[1][i]};
            square += e1 * e1;
            change += (e1 - e0) * (e1 - e0);
        }
        const double n = static_cast<double>(p[0].size()) * 3 / 4;
        return Errors{std::sqrt(square / n), std::sqrt(change / n)};
    };
    for (const float speed : {0.002f, 0.012f}) {  // 7 and 41 degrees per second at 60 pictures per second
        const auto camera = [&](int i) {
            const float a = 0.6f + static_cast<float>(i - 40) * speed;
            return look({7.2f * std::sin(a), 1.7f, 7.2f * std::cos(a)}, {0, 0.9f, 0}, 45);
        };
        const std::array right{converged(scene, camera(39)), converged(scene, camera(40))};
        const Errors single = errors({converged(scene, camera(39), 1), converged(scene, camera(40), 1)}, right);
        const Film f = film(41, [&](int i, auto& q) { q.scene = scene; q.camera = camera(i); });
        const Errors moving = errors({f.pictures[39], f.pictures[40]}, right);
        MESSAGE(speed, " per picture, of 255: rms ", moving.rms, " (single frames ", single.rms, "), flicker ", moving.flicker, " (", single.flicker, ")");
        CHECK(moving.rms < 0.75 * single.rms);
        CHECK(moving.flicker < 0.65 * single.flicker);
        keep(f.pictures[40], std::format("live_moving_{}", static_cast<int>(speed * 1000)));
        keep(right[1], std::format("live_expected_{}", static_cast<int>(speed * 1000)));
    }
}

TEST_CASE("a moving object leaves nothing behind") {
    Stage s;
    s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-60,20,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}, {"Material", R"({"base_color":[0.3,0.3,0.3]})"}});
    const EntityId ball = s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[-3,1,0],"scale":[1.5,1.5,1.5]})"}, {"Material", R"({"base_color":[0.9,0.1,0.05]})"}});
    std::shared_ptr<const render::RenderScene> scene;
    const auto camera = look({0, 4, 9}, {0, 0.5f, 0}, 45);
    const Film f = film(30, [&](int i, auto& q) {
        s.patch(ball, "Transform", std::format(R"({{"position":[{},1,0]}})", -3 + i * 0.2));
        scene = s.extract(static_cast<std::uint64_t>(i));
        q.scene = scene;
        q.camera = camera;
    });
    const auto expected = converged(scene, camera);
    keep(f.pictures.back(), "live_object");
    std::size_t ghosts = 0;
    for (std::size_t y = 0; y < kHeight; ++y)
        for (std::size_t x = 0; x < kWidth / 2; ++x)  // the ball is on the right by now
            ghosts += std::abs(int{f.pictures.back()[(y * kWidth + x) * 4]} - int{expected[(y * kWidth + x) * 4]}) > 12;
    MESSAGE("pixels off where it was: ", ghosts, "; mean difference ", difference(f.pictures.back(), expected));
    CHECK(ghosts < 20);
    CHECK(difference(f.pictures.back(), expected) < 1.5);
}

TEST_CASE("automatic exposure follows the light with a delay and without overshoot") {
    Stage s;
    const EntityId sun = s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-60,20,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}});
    auto scene = s.extract();
    const Film f = film(480, [&](int i, auto& q) {
        if (i == 20 || i == 300) {
            s.patch(sun, "DirectionalLight", i == 20 ? R"({"lux":6250})" : R"({"lux":100000})");  // four stops
            scene = s.extract();
        }
        q.scene = scene;
        q.camera = look({0, 4, 9}, {0, 0.5f, 0}, 45);
        q.ev100 = {};
    });
    MESSAGE("EV100 before ", f.ev100[19], ", 0.5, 1, 2 and 4 seconds after the light fell ", f.ev100[50], " ", f.ev100[80], " ", f.ev100[140], " ", f.ev100[260], ", and after it rose ",
            f.ev100[330], " ", f.ev100[360], " ", f.ev100[420]);
    CHECK(std::fabs(f.ev100[19] - f.ev100[0]) < 0.05f);
    for (std::size_t i = 24; i < 300; ++i) CHECK(f.ev100[i] <= f.ev100[i - 1] + 0.003f);
    for (std::size_t i = 304; i < f.ev100.size(); ++i) CHECK(f.ev100[i] >= f.ev100[i - 1] - 0.003f);
    CHECK(std::fabs(f.ev100[260] - (f.ev100[19] - 4)) < 0.1f);
    CHECK(std::fabs(f.ev100[420] - f.ev100[19]) < 0.1f);  // in half the time
}

TEST_CASE("exposure adapts alike at any frame rate, and to more light sooner than to less") {
    const auto after = [](float from, float to, float seconds, int steps) {
        for (int i = 0; i < steps; ++i) from = render::adapted_ev100(from, to, seconds / static_cast<float>(steps));
        return from;
    };
    for (const auto& [from, to] : {std::pair(5.0f, 14.0f), std::pair(14.0f, 5.0f), std::pair(8.0f, 9.0f), std::pair(3.0f, 3.0f)})
        for (const float seconds : {0.1f, 1.0f, 3.0f}) {
            CAPTURE(to);
            const float once = after(from, to, seconds, 1), often = after(from, to, seconds, 200);
            CHECK(std::fabs(once - often) < 0.01f);
            CHECK((once - from) * (to - from) >= 0);
            CHECK((to - once) * (to - from) >= 0);  // never past it
        }
    CHECK(after(5, 9, 1, 1) > 8);
    CHECK(after(9, 5, 1, 1) > 6.5f);
    CHECK(render::adapted_ev100(5, 9, 0) == 5);
    CHECK(render::adapted_ev100(5, 9, 1e6f) == 9);
}

TEST_CASE("a live view switches between the modes without a cut") {
    Stage s;
    room_at_night(s);
    const auto scene = s.extract();
    const auto camera = look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48);
    double slowest = 0;
    auto before = std::chrono::steady_clock::now();
    const Film f = film(360, [&](int i, auto& q) {
        const auto now = std::chrono::steady_clock::now();
        if (i == 61) slowest = std::chrono::duration<double, std::milli>(now - before).count();  // the call that switched
        before = now;
        q.scene = scene;
        q.camera = camera;
        q.ev100 = 5.0f;
        q.settings.mode = i >= 60 && i < 260 ? render::Mode::radiance : render::Mode::fast;
    });
    const auto still = [&](render::Mode mode) {
        return draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = kWidth; q.height = kHeight; q.frames = 128; q.ev100 = 5.0f; q.settings.mode = mode; }).images[0].bytes;
    };
    const auto fast = still(render::Mode::fast), radiance = still(render::Mode::radiance);
    MESSAGE("of 255: the modes differ by ", difference(fast, radiance), "; live from the averaged picture of its mode: fast ", difference(f.pictures[59], fast), ", radiance after 1, 10, 30 and 200 pictures ",
            difference(f.pictures[60], radiance), " ", difference(f.pictures[69], radiance), " ", difference(f.pictures[89], radiance), " ", difference(f.pictures[259], radiance), ", fast again after 1 and 100 ",
            difference(f.pictures[260], fast), " ", difference(f.pictures[359], fast), "; the switch took ", slowest, " ms");
    keep(f.pictures[59], "live_mode_fast");
    keep(f.pictures[259], "live_mode_radiance");
    CHECK(difference(fast, radiance) > 1);
    CHECK(difference(f.pictures[59], fast) < 0.3);
    CHECK(difference(f.pictures[259], radiance) < 0.3);
    CHECK(difference(f.pictures[359], fast) < 0.3);
}
