#pragma once

#include <array>
#include <set>

#include "aether/core/math.h"
#include "aether/window/window.h"

namespace aether::window {

// A viewpoint flown by hand. W A S D along and across the view, E and Q up and down, Shift faster; the mouse turns it while
// the right button is held, and the wheel then sets the speed. On a gamepad the left stick moves, the right one turns and
// the triggers go down and up. Roll is kept as it was.
class FlyCamera {
public:
    // Starts at a rigid camera-to-world transform: right, up, back, position.
    void place(const Mat4& transform);
    // True if the event was meant for the camera.
    bool handle(const Event& event);
    // True if the camera is in another place than before the last call.
    bool move(float seconds);
    // Whether the next move() will change something.
    bool moving() const;
    // Lets go of everything, as when the window loses the keyboard.
    void release();

    Mat4 transform() const;
    bool turning() const { return turning_; }  // the right button is held: capture the mouse
    float speed() const { return speed_; }  // metres per second

private:
    Vec3 push() const;  // where keys and sticks push: right, up, back
    bool held(Key k) const { return keys_.contains(k); }

    Vec3 position_{};
    float yaw_ = 0, pitch_ = 0, roll_ = 0, speed_ = 4;
    std::set<Key> keys_;
    bool turning_ = false, turned_ = false;
    std::array<float, 6> axes_{};
};

}  // namespace aether::window
