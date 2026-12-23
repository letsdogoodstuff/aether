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

namespace {
// A closed room of 6 x 3 x 5 m with a lamp in each half, both of which shine at the floor. The view is of what they do not reach.
std::array<EntityId, 2> room_with_two_lamps(Stage& s) {
    for (const char* t : {R"({"position":[0,-0.1,0],"scale":[6.4,0.2,5.4]})", R"({"position":[0,3.1,0],"scale":[6.4,0.2,5.4]})", R"({"position":[-3.1,1.5,0],"scale":[0.2,3.4,5.4]})",
                          R"({"position":[3.1,1.5,0],"scale":[0.2,3.4,5.4]})", R"({"position":[0,1.5,-2.6],"scale":[6.4,3.4,0.2]})", R"({"position":[0,1.5,2.6],"scale":[6.4,3.4,0.2]})"})
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", t}, {"Material", R"({"base_color":[0.6,0.6,0.6],"roughness":1})"}});
    std::array<EntityId, 2> lamps{};
    for (int i = 0; i < 2; ++i)
        lamps[static_cast<std::size_t>(i)] = s.add({{"SpotLight", R"({"lumens":4000,"range":10,"inner_angle":{"deg":20},"outer_angle":{"deg":30},"source_radius":0.05})"},
                                                    {"Transform", std::format(R"({{"position":[{},2.8,0],"rotation":{{"deg":[-90,0,0]}}}})", i == 0 ? -1.6 : 1.6)}});
    return lamps;
}
const render::RenderCamera kUpperWall = look({0, 1.6f, 2.2f}, {0.6f, 2.1f, -2.5f}, 40);
constexpr float kRoomEv = 5;
void as_measured(render::LiveRequest& q) {
    q.ev100 = kRoomEv;
    q.settings = {.mode = render::Mode::radiance, .tone_curve = render::ToneCurve::linear, .bloom = 0, .local_exposure = 0};
}
std::vector<std::uint8_t> fresh(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, std::uint32_t frames) {
    render::LiveRequest like;
    as_measured(like);
    return draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = kWidth; q.height = kHeight; q.frames_before = 256; q.frames = frames; q.ev100 = like.ev100; q.settings = like.settings; }).images[0].bytes;
}
double light_in(const std::vector<std::uint8_t>& p) {
    double sum = 0;
    for (std::size_t i = 1; i < p.size(); i += 4) {
        const double v = p[i] / 255.0;
        sum += v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    }
    return sum / static_cast<double>(p.size() / 4);
}
}  // namespace

TEST_CASE("after a light was switched, a still view comes to rest without the light of before") {
    Stage s;
    const auto lamps = room_with_two_lamps(s);
    const auto both = s.extract();
    s.patch(lamps[1], "SpotLight", R"({"lumens":0})");
    const auto one = s.extract();
    constexpr int kBefore = 200, kAfter = 280;
    // `trembling`: the camera moves by a hundredth of a millimetre, so that no long average is made. This is how fast the light itself is.
    const auto switched = [&](const auto& from, const auto& to, bool trembling, int& rested) {
        Film out;
        for (int i = 0; i < kBefore + kAfter; ++i) {
            render::LiveRequest q{.scene = i < kBefore ? from : to, .camera = kUpperWall, .width = kWidth, .height = kHeight, .cut = i == 0, .read_back = true};
            as_measured(q);
            if (trembling && i >= kBefore) q.camera.transform.m[12] += i % 2 == 0 ? 1e-5f : 0.0f;
            out.take(ok(renderer().live(q)));
            if (rested == 0 && i > kBefore && out.last.settled) rested = i - kBefore + 1;
        }
        out.take(ok(renderer().finish_live()));
        return out;
    };
    for (const bool off : {true, false}) {
        CAPTURE(off);
        const auto &from = off ? both : one, &to = off ? one : both;
        const double old = light_in(fresh(from, kUpperWall, 64)), expected = light_in(fresh(to, kUpperWall, 512));
        int rested = 0, never = 0;
        const Film still = switched(from, to, false, rested), trembling = switched(from, to, true, never);
        REQUIRE(rested > 0);
        CHECK(never == 0);
        const auto at = [&](const Film& f, int picture) { return light_in(f.pictures[static_cast<std::size_t>(kBefore + picture - 1)]); };
        const auto reaches = [&](const Film& f) {
            for (int i = 1; i <= kAfter; ++i)
                if (std::fabs(at(f, i) - expected) < 0.1 * std::fabs(old - expected)) return i;
            return kAfter + 1;
        };
        const auto percent = [&](const Film& f, int picture) { return (at(f, picture) / expected - 1) * 100; };
        const int itself = reaches(trembling), picture = reaches(still);
        MESSAGE("a lamp goes ", std::string(off ? "off" : "on"), ": light ", old, " to ", expected, "; 90 % after ", itself, " frames, in a still picture ", picture, "; off by ", percent(still, 129), " % in picture 129 (the light itself ",
                percent(trembling, 129), " %) and by ", percent(still, rested), " % in picture ", rested, ", when it is at rest (", percent(trembling, rested), " %)");
        CHECK(std::fabs(old / expected - 1) > 0.3);
        CHECK(itself <= 15);
        CHECK(picture <= itself + 15);
        CHECK(std::fabs(percent(still, 129)) < 1);
        CHECK(std::fabs(percent(still, 129) - percent(trembling, 129)) < 2);
        CHECK(std::fabs(percent(still, rested)) < 1.5);
    }
}

TEST_CASE("another scene starts without the light of the one before") {
    // From a white court in the sun into a room with a weak lamp, at the same place in the world and without a cut.
    Stage court, room;
    court.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-60,20,0]}})"}});
    court.add({{"SkyLight", "{}"}});
    for (const char* t : {R"({"position":[0,-0.1,0],"scale":[6.4,0.2,5.4]})", R"({"position":[0,1.5,-2.6],"scale":[6.4,3.4,0.2]})"})
        court.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", t}, {"Material", R"({"base_color":[0.9,0.9,0.9],"roughness":1})"}});
    room_with_two_lamps(room);
    const auto sunny = court.extract(), dim = room.extract();
    CHECK(sunny->world != dim->world);
    for (const render::Mode mode : {render::Mode::radiance, render::Mode::fast}) {
        const auto shown = [&](int before) {
            Film out;
            for (int i = 0; i < before + 48; ++i) {
                render::LiveRequest q{.scene = i < before ? sunny : dim, .camera = kUpperWall, .width = kWidth, .height = kHeight, .cut = i == 0, .read_back = true};
                as_measured(q);
                q.settings.mode = mode;
                out.take(ok(renderer().live(q)));  // checks that the pictures are numbered on
            }
            out.take(ok(renderer().finish_live()));
            return light_in(out.pictures.back());
        };
        renderer().trim();
        const double alone = shown(0), after = shown(64);
        MESSAGE(std::string(render::to_string(mode)), ": ", after, " after the court, ", alone, " without it");
        CHECK(std::fabs(after - alone) < 0.02 * alone + 0.0005);
        if (mode == render::Mode::radiance) CHECK(alone > 0.01);
    }
}

TEST_CASE("a sun that moved leaves the light of a sun that never did") {
    // Every frame has another sky, which the rays read on the GPU, with two pictures under way.
    Stage s;
    s.add({{"SkyLight", "{}"}});
    const EntityId sun = s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", "{}"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.1,0],"scale":[30,0.2,30]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-1.4,1.5,-1],"scale":[1,3,4]})"}, {"Material", R"({"base_color":[0.8,0.3,0.2],"roughness":1})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[1,0.8,0],"scale":[1.6,1.6,1.6]})"}, {"Material", R"({"base_color":[0.9,0.9,0.9],"metallic":1,"roughness":0.1})"}});
    std::uint64_t tick = 0;
    const auto under = [&](double height) {
        s.patch(sun, "Transform", std::format(R"({{"rotation":{{"deg":[{},-52,0]}}}})", -height));
        return s.extract(++tick);
    };
    constexpr int kMoving = 240, kResting = 260;
    constexpr double kFrom = 10, kTo = 60;
    const auto last = under(kTo);
    const auto shown = [&](int moving) {
        return film(moving + kResting, [&](int i, auto& q) {
            q.scene = i < moving ? under(kFrom + (kTo - kFrom) * i / moving) : last;
            q.camera = look({0.5f, 1.7f, 6}, {0, 1, 0}, 50);
            q.settings.mode = render::Mode::radiance;
        });
    };
    const Film moved = shown(kMoving), still = shown(0), again = shown(0);
    const auto &a = moved.pictures.back(), &b = still.pictures.back(), &c = again.pictures.back();
    const double off = difference(a, b), noise = difference(b, c), whole = difference(moved.pictures[kMoving - 1], moved.pictures[0]);
    MESSAGE("of 255: ", off, " from a sun that stood there all the time, two runs of which differ by ", noise, "; the way of the sun changed the picture by ", whole);
    keep(moved.pictures[kMoving - 1], "live_sun_moving");
    keep(a, "live_sun_moved");
    CHECK(whole > 5);
    CHECK(off < noise + 0.15);
}

TEST_CASE("measure: noise of a still picture" * doctest::skip()) {
    Stage lamps, day;
    room_with_two_lamps(lamps);
    benchmark_outdoors(day);
    struct Case { const char* name; std::shared_ptr<const render::RenderScene> scene; render::RenderCamera camera; float ev100; render::Mode mode; };
    for (const Case& c : {Case{"lamps, radiance", lamps.extract(), kUpperWall, kRoomEv, render::Mode::radiance}, Case{"outdoors, radiance", day.extract(), look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), 14, render::Mode::radiance},
                          Case{"outdoors, fast", day.extract(), look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), 14, render::Mode::fast}}) {
        const auto set = [&](auto& q) { as_measured(q); q.ev100 = c.ev100; q.settings.mode = c.mode; };
        render::LiveRequest like;
        set(like);
        const auto right = draw(c.scene, c.camera, {Buffer::final}, [&](auto& q) { q.width = kWidth; q.height = kHeight; q.frames_before = 256; q.frames = 2048; q.ev100 = like.ev100; q.settings = like.settings; }).images[0].bytes;
        for (const bool cut : {false, true}) {  // or the camera, which had looked a little to the side, comes to rest
            const int before = cut ? 0 : 200;
            auto aside = c.camera;
            aside.transform.m[12] += 0.05f;
            const Film f = film(before + 257, [&](int i, auto& q) { set(q); q.scene = c.scene; q.camera = i < before ? aside : c.camera; });
            std::string text;
            for (const int n : {4, 16, 64, 128, 256}) {
                const auto& p = f.pictures[static_cast<std::size_t>(before + n)];
                double square = 0, fine = 0;
                std::vector<double> d(std::size_t{kWidth} * kHeight);
                for (std::size_t i = 0; i < d.size(); ++i) d[i] = int{p[i * 4 + 1]} - int{right[i * 4 + 1]}, square += d[i] * d[i];
                for (std::size_t i = 1; i < d.size(); ++i) fine += (d[i] - d[i - 1]) * (d[i] - d[i - 1]) / 2;
                text += std::format("  {}: {:.3f} / {:.3f}", n, std::sqrt(square / static_cast<double>(d.size())), std::sqrt(fine / static_cast<double>(d.size())));
            }
            MESSAGE(std::string(c.name), std::string(cut ? ", after a cut" : ", after a move"), ", rms of 255, all / from pixel to pixel, frame", text);
        }
    }
}
