// What needs no window: the flown camera and the measure of pace.
#include <cmath>
#include <numbers>

#include "aether/window/fly_camera.h"
#include "aether/window/pace.h"
#include "support.h"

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
