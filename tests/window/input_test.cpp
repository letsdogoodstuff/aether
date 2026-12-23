// What needs no window: the flown camera and the measure of pace.
#include <cmath>
#include <functional>
#include <map>
#include <numbers>
#include <random>

#include "aether/window/fly_camera.h"
#include "aether/window/pace.h"
#include "support.h"
#include "window/pace_recorded.h"

using namespace aether;
using namespace aether::window;

namespace {
Event press(Key k, bool down = true) { return {.type = Event::Type::key, .key = k, .down = down}; }
Event right_button(bool down) { return {.type = Event::Type::mouse_button, .button = MouseButton::right, .down = down}; }
Event moved(float dx, float dy) { return {.type = Event::Type::mouse_move, .dx = dx, .dy = dy}; }
Vec3 position(const Mat4& m) { return {m.m[12], m.m[13], m.m[14]}; }
Vec3 forward(const Mat4& m) { return {-m.m[8], -m.m[9], -m.m[10]}; }
double distance(Vec3 a, Vec3 b) { return std::sqrt(std::pow(a.x - b.x, 2) + std::pow(a.y - b.y, 2) + std::pow(a.z - b.z, 2)); }

// Yaw, then pitch, then roll, as elementary rotations: another way to the same matrix than the camera's.
Mat4 posed(float yaw, float pitch, float roll, Vec3 at) {
    const auto c = [](float a) { return std::cos(a); };
    const auto s = [](float a) { return std::sin(a); };
    const float y[3][3]{{c(yaw), 0, s(yaw)}, {0, 1, 0}, {-s(yaw), 0, c(yaw)}};
    const float x[3][3]{{1, 0, 0}, {0, c(pitch), -s(pitch)}, {0, s(pitch), c(pitch)}};
    const float z[3][3]{{c(roll), -s(roll), 0}, {s(roll), c(roll), 0}, {0, 0, 1}};
    float yx[3][3]{}, all[3][3]{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k) yx[i][j] += y[i][k] * x[k][j];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k) all[i][j] += yx[i][k] * z[k][j];
    Mat4 m;
    m.m = {all[0][0], all[1][0], all[2][0], 0, all[0][1], all[1][1], all[2][1], 0, all[0][2], all[1][2], all[2][2], 0, at.x, at.y, at.z, 1};
    return m;
}
}  // namespace

TEST_CASE("a camera is taken over exactly as it stands") {
    for (const float yaw : {0.0f, 0.7f, -2.9f, 3.1f})
        for (const float pitch : {0.0f, 0.6f, -1.3f})
            for (const float roll : {0.0f, 0.4f, -2.0f}) {
                const Mat4 from = posed(yaw, pitch, roll, {1, 2, 3});
                FlyCamera fly;
                fly.place(from);
                const Mat4 to = fly.transform();
                for (std::size_t i = 0; i < 16; ++i) CHECK(std::fabs(from.m[i] - to.m[i]) < 1e-5f);
                CHECK_FALSE(fly.moving());
                CHECK_FALSE(fly.move(1));
            }
}

TEST_CASE("keys move along the view at the set speed, whatever the frame rate") {
    const Mat4 start = posed(0.5f, -0.3f, 0, {0, 1, 0});
    for (const int frames : {1, 100}) {
        FlyCamera fly;
        fly.place(start);
        CHECK(fly.handle(press(Key::w)));
        CHECK(fly.moving());
        for (int i = 0; i < frames; ++i) CHECK(fly.move(1.0f / static_cast<float>(frames)));
        const Vec3 f = forward(start);
        CHECK(distance(position(fly.transform()), {f.x * 4, 1 + f.y * 4, f.z * 4}) < 1e-3);
        fly.handle(press(Key::w, false));
        CHECK_FALSE(fly.move(1));
    }
    FlyCamera fly;
    fly.place(start);
    fly.handle(press(Key::w));
    fly.handle(press(Key::d));  // diagonally, but not faster
    fly.move(1);
    CHECK(distance(position(fly.transform()), {0, 1, 0}) == doctest::Approx(4).epsilon(1e-3));
    fly.handle(press(Key::left_shift));
    const Vec3 here = position(fly.transform());
    fly.move(1);
    CHECK(distance(position(fly.transform()), here) == doctest::Approx(16).epsilon(1e-3));
    fly.handle({.type = Event::Type::unfocused});
    CHECK_FALSE(fly.moving());
    CHECK_FALSE(fly.handle(press(Key::k)));
}

TEST_CASE("the mouse turns only while its right button is held, and never over the top") {
    FlyCamera fly;
    fly.place(posed(0, 0, 0, {}));
    CHECK_FALSE(fly.handle(moved(100, 0)));
    fly.handle(right_button(true));
    CHECK(fly.turning());
    CHECK_FALSE(fly.moving());
    CHECK(fly.handle(moved(100, 0)));
    CHECK(fly.moving());
    CHECK(fly.move(0));
    CHECK_FALSE(fly.moving());
    CHECK(forward(fly.transform()).x > 0.2f);  // to the right
    fly.handle(moved(0, -5000));
    fly.move(0);
    CHECK(forward(fly.transform()).y > 0.99f);
    CHECK(fly.transform().m[5] > 0);  // up is still up
    const float before = fly.speed();
    fly.handle({.type = Event::Type::wheel, .dy = 2});
    CHECK(fly.speed() > before);
    fly.handle(right_button(false));
    CHECK_FALSE(fly.handle({.type = Event::Type::wheel, .dy = 2}));
}

TEST_CASE("a gamepad moves and turns, and a stick at rest does nothing") {
    FlyCamera fly;
    fly.place(posed(0, 0, 0, {}));
    const auto stick = [&](PadAxis a, float x) { fly.handle({.type = Event::Type::pad_axis, .pad_axis = a, .x = x}); };
    stick(PadAxis::left_y, 0.1f);  // worn sticks rest here
    CHECK_FALSE(fly.moving());
    stick(PadAxis::left_y, -1);
    fly.move(1);
    CHECK(distance(position(fly.transform()), {0, 0, -4}) < 1e-3);
    stick(PadAxis::left_y, 0);
    stick(PadAxis::right_x, 1);
    fly.move(0.1f);
    CHECK(forward(fly.transform()).x > 0.2f);
    fly.handle({.type = Event::Type::pad_removed});
    CHECK_FALSE(fly.moving());
}

TEST_CASE("pace counts intervals, and the slowest hundredth separately") {
    std::vector<double> times{0};
    for (int i = 1; i <= 200; ++i) times.push_back(times.back() + (i == 50 || i == 120 ? 0.05 : 0.01));
    const Pace p = pace_of(times);
    CHECK(p.intervals == 200);
    CHECK(p.seconds == doctest::Approx(2.08));
    CHECK(p.fps == doctest::Approx(200 / 2.08));
    CHECK(p.low_1_fps == doctest::Approx(20));
    CHECK(p.median_ms == doctest::Approx(10));
    CHECK(p.max_ms == doctest::Approx(50));
    CHECK(pace_of({}).fps == 0);
    CHECK(pace_of(std::vector{1.0}).fps == 0);
    CHECK(percentile({3, 1, 2}, 0.5) == 2);
    CHECK(percentile({}, 0.5) == 0);
}

namespace {
// A display that offers an image every so many refreshes, and a GPU that works on one picture while the next is begun. As
// measured at 100 Hz, a picture is shown three refreshes after it was begun, or in the second one after it was finished if
// that is later.
struct Simulated {
    double refresh_ms = 10;
    bool even = true;
    double held_back = 1;  // how much longer a picture takes while the GPU waits between them

    struct Result {
        std::vector<double> shown;                              // seconds
        std::vector<std::pair<double, std::uint32_t>> changes;  // of the pace

        // For how many refreshes the pictures stayed that were shown from one time to another.
        std::map<long, int> stayed(double from, double to, double refresh) const {
            std::map<long, int> out;
            for (std::size_t i = 1; i < shown.size(); ++i)
                if (shown[i - 1] >= from && shown[i] <= to) ++out[std::lround((shown[i] - shown[i - 1]) * 1000 / refresh)];
            return out;
        }
    };
    Result run(double seconds, const std::function<double(double)>& needed_ms) const {
        Result out;
        EvenPace pace;
        const double refresh = refresh_ms / 1000;
        long tick = 0;                          // at which the next picture is begun
        double finished = 0, before = 0;        // the last picture and the one before it
        long last_shown = -1;
        while (static_cast<double>(tick) * refresh < seconds) {
            const double begun = static_cast<double>(tick) * refresh;
            const std::uint32_t stay = even ? pace.refreshes() : 1;
            const double needed = needed_ms(begun) * (stay > 1 ? held_back : 1);
            before = std::exchange(finished, std::max(begun, finished) + needed / 1000);
            last_shown = std::max({last_shown + 1, tick + 3, static_cast<long>(std::ceil(finished / refresh - 1e-6)) + 1});
            out.shown.push_back(static_cast<double>(last_shown) * refresh);
            if (pace.add(finished, needed, refresh_ms) != stay && even) out.changes.emplace_back(begun, pace.refreshes());
            // Not before the one before this is finished: two are under way at most.
            tick = std::max(tick + static_cast<long>(even ? pace.refreshes() : 1), static_cast<long>(std::ceil(std::max(before, finished - refresh) / refresh - 1e-6)));
        }
        return out;
    }
};
int total(const std::map<long, int>& stayed) {
    int n = 0;
    for (const auto& [refreshes, count] : stayed) n += count;
    return n;
}
}  // namespace

TEST_CASE("pictures that fit are never held back") {
    for (const double ms : {3.0, 9.3, 9.9}) {
        const auto r = Simulated{}.run(30, [&](double) { return ms; });
        CHECK(r.changes.empty());
        CHECK(r.stayed(1, 30, 10) == std::map<long, int>{{1, total(r.stayed(1, 30, 10))}});
    }
}

TEST_CASE("pictures that do not fit all stay equally long") {
    // As the window did: 13 ms at 100 Hz gave one refresh and two in turn.
    const auto uneven = Simulated{.even = false}.run(10, [](double) { return 13.0; }).stayed(2, 10, 10);
    REQUIRE(uneven.size() == 2);
    CHECK(uneven.at(1) > uneven.at(2));
    struct Case { double ms; long refreshes; };
    for (const Case c : {Case{13, 2}, {17, 2}, {26, 3}, {36, 4}}) {
        // Held back, the GPU takes 11% longer, as it was measured at 13 ms.
        const auto r = Simulated{.held_back = 1.11}.run(60, [&](double) { return c.ms; });
        INFO(c.ms, " ms");
        CHECK(r.changes.size() == 1);
        CHECK(r.changes[0].first < 1.5);
        const auto stayed = r.stayed(3, 60, 10);
        // One may stay shorter, when those that had queued up before it slowed down are through.
        CHECK(stayed.at(c.refreshes) >= total(stayed) - 1);
    }
    // The same frame fits another display.
    CHECK(Simulated{.refresh_ms = 1000.0 / 60}.run(10, [](double) { return 13.0; }).changes.empty());
    EvenPace unknown;
    for (int i = 0; i < 500; ++i) CHECK(unknown.add(i * 0.02, 50, 0) == 1);
}

TEST_CASE("around one refresh the pace does not flip back and forth") {
    std::mt19937 random(7);
    std::normal_distribution<double> noise(0, 0.4);
    for (const double ms : {9.8, 10.0, 10.3, 10.6, 11.0, 12.0}) {
        const auto r = Simulated{}.run(300, [&](double) { return ms + noise(random); });
        int slower = 0;
        for (const auto& [when, refreshes] : r.changes) slower += refreshes > 1;
        MESSAGE(ms, " ms at 10 ms per refresh, 300 s: slowed down ", slower, " times");
        CHECK(slower <= 5);
        if (ms <= 10.0) CHECK(slower == 0);
        const auto stayed = r.stayed(2, 300, 10);
        // Even but for the tries, a second each, and up to one picture in twenty before it slows down at all.
        const int most = std::ranges::max_element(stayed, {}, &std::pair<const long, int>::second)->second;
        CHECK(most > 0.94 * total(stayed));
    }
}

TEST_CASE("a frame of latency is added where pictures are done about when they are to be shown, and given back") {
    // 100 pictures a second at 10 ms per refresh: 20 ms to be done in. Returns when the latency changed, and to what.
    const auto run = [](const std::function<double(double, int)>& to_done, std::uint32_t stay = 2) {
        EvenPace pace;
        std::vector<std::pair<double, std::uint32_t>> changes;
        std::uint32_t last = 1;
        for (int i = 0; i < 2000; ++i) {
            const double now = i * 0.01;
            if (const std::uint32_t latency = pace.took(now, to_done(now, i), 10, stay); latency != last) changes.emplace_back(now, last = latency);
        }
        return changes;
    };
    CHECK(run([](double, int) { return 17.0; }).empty());
    CHECK(run([](double, int) { return 25.0; }).empty());  // all a refresh late, and so evenly
    CHECK(run([](double, int i) { return i % 10 == 0 ? 33.0 : 25.0; }).size() == 1);  // on both sides of the refresh after
    CHECK(run([](double, int i) { return i % 10 == 0 ? 33.0 : 25.0; }, 1).empty());   // which a frame of one refresh cannot help
    // Four refreshes a picture: all have four to be done in.
    CHECK(run([](double, int i) { return i % 10 == 0 ? 33.0 : 18.0; }, 4).empty());
    CHECK(run([](double, int i) { return i % 10 == 0 ? 43.0 : 35.0; }, 4).size() == 1);
    CHECK(run([](double, int i) { return i % 50 == 0 ? 35.0 : 12.0; }).empty());  // a long one now and then
    // One in ten on the far side, while the load lasts.
    const auto changes = run([](double t, int i) { return t > 5 && t < 10 ? (i % 10 == 0 ? 21.0 : 18.5) : 14.0; });
    REQUIRE(changes.size() == 2);
    CHECK(changes[0].second == 2);
    CHECK(changes[0].first < 6.5);
    CHECK(changes[1].second == 1);
    CHECK(changes[1].first > 10);
    CHECK(changes[1].first < 12);
    // Between the two limits nothing goes back and forth.
    std::mt19937 random(7);
    std::uniform_real_distribution<double> noise(17.5, 19.5);
    CHECK(run([&](double, int) { return noise(random); }).size() == 1);
    // Never more than one change a second.
    const auto swinging = run([](double t, int) { return std::fmod(t, 2.0) < 1 ? 25.0 : 5.0; });
    for (std::size_t i = 1; i < swinging.size(); ++i) CHECK(swinging[i].first - swinging[i - 1].first >= 0.99);
}

namespace {
// Every picture's time to be done, told to a new EvenPace at two refreshes of 10 ms a picture. The changes: when, and to what.
struct Change {
    std::size_t picture;
    double at;
    std::uint32_t latency;
};
std::vector<Change> changes_over(const std::vector<double>& to_done, double step) {
    EvenPace pace;
    std::vector<Change> out;
    std::uint32_t last = 1;
    for (std::size_t i = 0; i < to_done.size(); ++i)
        if (const std::uint32_t latency = pace.took(static_cast<double>(i) * step, to_done[i], 10, 2); latency != last) out.push_back({i, static_cast<double>(i) * step, last = latency});
    return out;
}
// The share of the second up to a picture in which pictures were done after `ms`.
double later_than(const std::vector<double>& to_done, double step, std::size_t picture, double ms) {
    int all = 0, later = 0;
    for (std::size_t i = picture + 1; i-- > 0 && static_cast<double>(picture - i) * step <= 1;) ++all, later += to_done[i] > ms;
    return static_cast<double>(later) / all;
}
std::vector<double> milliseconds(const std::vector<int>& tenths) {
    std::vector<double> out;
    for (const int v : tenths) out.push_back(v / 10.0);
    return out;
}
}  // namespace

TEST_CASE("on recorded times the added frame returns only for a second in which pictures were late, and on a quiet machine not at all") {
    for (const std::vector<int>& recording : recorded::quiet) {
        const auto changes = changes_over(milliseconds(recording), 0.02);
        int returns = 0;
        for (std::size_t i = 1; i < changes.size(); ++i) returns += changes[i].latency == 2 && changes[i - 1].latency == 1;
        CHECK(returns == 0);
        REQUIRE(!changes.empty());
        CHECK(changes.back().latency == 1);
        CHECK(changes.back().at < 2 + 3);  // within three seconds of the load's end
    }
    int returns = 0;
    for (const std::vector<int>& recording : recorded::busy) {
        const std::vector<double> ms = milliseconds(recording);
        bool before = false;
        for (const Change& c : changes_over(ms, 0.02))
            if (c.latency == 2) {
                returns += std::exchange(before, true);
                CHECK(later_than(ms, 0.02, c.picture, 19) > 0.05);
            }
    }
    CHECK(returns > 0);  // there it does come back
}

TEST_CASE("the added frame has a limit on both sides, and is held longer each time it has to return") {
    const auto at = [](const std::function<double(double, int)>& to_done, double seconds) {
        std::vector<double> ms;
        for (int i = 0; i < static_cast<int>(seconds * 100); ++i) ms.push_back(to_done(i * 0.01, i));
        return changes_over(ms, 0.01);
    };
    // Due after 20 ms, and a tenth of a refresh before that counts.
    CHECK(at([](double, int) { return 18.9; }, 10).empty());
    CHECK(at([](double, int) { return 19.1; }, 10).size() == 1);
    CHECK(at([](double, int i) { return i == 500 ? 25.0 : 14.0; }, 10).empty());

    // A load that comes and goes for five minutes, then none for long, then once more.
    const auto changes = at([](double t, int i) { return (t < 300 ? std::fmod(t, 6.0) < 2 : t > 400 && t < 402) ? (i % 10 == 0 ? 21.0 : 18.5) : 14.0; }, 420);
    std::vector<double> held;
    int late = 0;
    for (std::size_t i = 1; i < changes.size(); ++i)
        if (changes[i].latency == 1) {
            if (changes[i].at < 300) held.push_back(changes[i].at - changes[i - 1].at);
            late += changes[i].at > 60 && changes[i].at < 300;
        }
    REQUIRE(held.size() >= 6);
    for (std::size_t i = 0; i < held.size(); ++i) CHECK(held[i] >= std::min(2.0 * std::pow(2.0, static_cast<double>(i)), 30.0) - 0.011);
    CHECK(late <= 8);  // at most once in half a minute, where the load comes ten times
    // After the long quiet stretch it is as quick as at first.
    CHECK(changes.back().latency == 1);
    CHECK(changes.back().at < 402 + 3);
}

TEST_CASE("one long picture does not change the pace") {
    for (const double spike : {30.0, 200.0, 2000.0}) {
        bool done = false;
        const auto r = Simulated{}.run(20, [&](double t) { return t > 5 && !std::exchange(done, true) ? spike : 8.0; });
        INFO(spike, " ms");
        CHECK(done);
        CHECK(r.changes.empty());
        CHECK(r.stayed(0, 20, 10).rbegin()->first > 1);  // and it can be seen
    }
    // Nor do several, if most are short.
    int i = 0;
    CHECK(Simulated{}.run(20, [&](double) { return ++i % 10 == 0 ? 25.0 : 8.0; }).changes.empty());
}

TEST_CASE("the pace recovers when pictures fit again") {
    for (const double held_back : {1.0, 1.25}) {
        const auto r = Simulated{.held_back = held_back}.run(40, [](double t) { return t > 5 && t < 15 ? 13.0 : 9.3; });
        INFO("held back pictures take ", held_back, " times as long");
        REQUIRE(r.changes.size() == 2);
        CHECK(r.changes[0].second == 2);
        CHECK(r.changes[0].first < 6.5);
        CHECK(r.changes[1].second == 1);
        CHECK(r.changes[1].first > 15);
        CHECK(r.changes[1].first < 18);
    }
    // Also after tries that failed and made it wait for long.
    const auto r = Simulated{}.run(200, [](double t) { return t < 150 ? 11.0 : 5.0; });
    CHECK(r.changes.back().second == 1);
    CHECK(r.changes.back().first < 153);
    EvenPace reset;
    for (int i = 0; i < 200; ++i) reset.add(i * 0.01, 13, 10);
    CHECK(reset.refreshes() == 2);
    reset.reset();
    CHECK(reset.refreshes() == 1);
}
