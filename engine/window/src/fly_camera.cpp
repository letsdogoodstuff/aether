#include "aether/window/fly_camera.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace aether::window {
namespace {
constexpr float kRadiansPerPoint = 0.0025f;
constexpr float kPadRadiansPerSecond = 2.5f;
constexpr float kDeadZone = 0.15f;
constexpr std::array kKeys{Key::w, Key::a, Key::s, Key::d, Key::q, Key::e, Key::left_shift, Key::right_shift};

Vec3 rotate(const Mat4& m, Vec3 v) {
    return {m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z, m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z, m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z};
}
}  // namespace

void FlyCamera::place(const Mat4& t) {
    position_ = {t.m[12], t.m[13], t.m[14]};
    const Vec3 back{t.m[8], t.m[9], t.m[10]};
    pitch_ = -std::asin(std::clamp(back.y, -1.0f, 1.0f));
    // Looking straight up or down, `back` has no heading; `right` does.
    yaw_ = std::hypot(back.x, back.z) > 1e-4f ? std::atan2(back.x, back.z) : std::atan2(-t.m[2], t.m[0]);
    roll_ = 0;
    const Mat4 level = transform();  // without roll
    const Vec3 right{t.m[0], t.m[1], t.m[2]};
    roll_ = std::atan2(right.x * level.m[4] + right.y * level.m[5] + right.z * level.m[6], right.x * level.m[0] + right.y * level.m[1] + right.z * level.m[2]);
    turned_ = false;
}

Mat4 FlyCamera::transform() const {
    const float cy = std::cos(yaw_), sy = std::sin(yaw_), cp = std::cos(pitch_), sp = std::sin(pitch_), cr = std::cos(roll_), sr = std::sin(roll_);
    const Vec3 right{cy, 0, -sy}, up{sy * sp, cp, cy * sp};
    Mat4 out;
    out.m = {right.x * cr + up.x * sr, right.y * cr + up.y * sr, right.z * cr + up.z * sr, 0,
             up.x * cr - right.x * sr, up.y * cr - right.y * sr, up.z * cr - right.z * sr, 0,
             sy * cp, -sp, cy * cp, 0,
             position_.x, position_.y, position_.z, 1};
    return out;
}

bool FlyCamera::handle(const Event& e) {
    using enum Event::Type;
    switch (e.type) {
        case key:
            if (std::ranges::find(kKeys, e.key) == kKeys.end()) return false;
            if (e.down) keys_.insert(e.key);
            else keys_.erase(e.key);
            return true;
        case mouse_button:
            if (e.button != MouseButton::right) return false;
            turning_ = e.down;
            return true;
        case mouse_move: {
            if (!turning_ || (e.dx == 0 && e.dy == 0)) return false;
            yaw_ = std::remainder(yaw_ - e.dx * kRadiansPerPoint, 2 * std::numbers::pi_v<float>);
            pitch_ = std::clamp(pitch_ - e.dy * kRadiansPerPoint, -1.55f, 1.55f);
            turned_ = true;
            return true;
        }
        case wheel:
            if (!turning_) return false;
            speed_ = std::clamp(speed_ * std::pow(1.15f, e.dy), 0.05f, 500.0f);
            return true;
        case pad_axis: axes_[static_cast<std::size_t>(e.pad_axis)] = std::abs(e.x) < kDeadZone ? 0 : (std::abs(e.x) - kDeadZone) / (1 - kDeadZone) * (e.x < 0 ? -1.0f : 1.0f); return true;
        case pad_removed: axes_ = {}; return true;
        case unfocused: release(); return true;
        default: return false;
    }
}

Vec3 FlyCamera::push() const {
    const auto axis = [&](PadAxis a) { return axes_[static_cast<std::size_t>(a)]; };
    const auto keys = [&](Key plus, Key minus) { return (held(plus) ? 1.0f : 0.0f) - (held(minus) ? 1.0f : 0.0f); };
    Vec3 p{keys(Key::d, Key::a) + axis(PadAxis::left_x), keys(Key::e, Key::q) + axis(PadAxis::right_trigger) - axis(PadAxis::left_trigger), keys(Key::s, Key::w) + axis(PadAxis::left_y)};
    const float length = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
    if (length > 1) p = {p.x / length, p.y / length, p.z / length};
    return p;
}

bool FlyCamera::moving() const {
    const Vec3 p = push();
    return turned_ || p.x != 0 || p.y != 0 || p.z != 0 || axes_[static_cast<std::size_t>(PadAxis::right_x)] != 0 || axes_[static_cast<std::size_t>(PadAxis::right_y)] != 0;
}

bool FlyCamera::move(float seconds) {
    const bool changed = moving();
    turned_ = false;
    yaw_ -= axes_[static_cast<std::size_t>(PadAxis::right_x)] * kPadRadiansPerSecond * seconds;
    pitch_ = std::clamp(pitch_ - axes_[static_cast<std::size_t>(PadAxis::right_y)] * kPadRadiansPerSecond * seconds, -1.55f, 1.55f);
    const Vec3 p = push();
    const float distance = speed_ * (held(Key::left_shift) || held(Key::right_shift) ? 4.0f : 1.0f) * seconds;
    const Vec3 step = rotate(transform(), {p.x, 0, p.z});
    position_ = {position_.x + step.x * distance, position_.y + (step.y + p.y) * distance, position_.z + step.z * distance};
    return changed;
}

void FlyCamera::release() {
    keys_.clear();
    axes_ = {};
    turning_ = false;
}

}  // namespace aether::window
