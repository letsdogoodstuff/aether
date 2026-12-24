#pragma once

// Actions and the devices behind them. What plays a game sees actions ("move", "jump"), never keys: the window layer
// reports the devices here, and the simulation takes one Frame of actions from them for each tick.

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/json_value.h"

namespace aether::input {

enum class Kind : std::uint8_t {
    button,     // held or not
    direction,  // x right, y forward; no longer than 1
    turn,       // degrees in this tick: x to the right, y up
};

struct Action {
    Kind kind = Kind::button;
    std::vector<std::string> keys{}, mouse{}, pad{};  // of a button
    std::vector<std::string> up{}, down{}, left{}, right{};  // keys of a direction
    std::string stick{};     // "left" or "right"
    float mouse_scale = 0;   // turn: degrees per point of mouse travel
    float stick_rate = 0;    // turn: degrees per second with the stick pushed all the way
};

// The actions of the first player. Keys are named by their place on the keyboard (SDL scancode names: "W" is the key that
// is W on a US keyboard, Z on a French one), mouse buttons "left", "right", "middle", "back", "forward", pad buttons by
// place too: "a" is the lower one of the four, "b" right, "x" left, "y" upper.
struct Map {
    float dead_zone = 0.15f;
    std::map<std::string, Action, std::less<>> actions;

    static Map defaults();  // move, look, jump, attack, interact, run
    // <project>/input.json: what it names replaces that action or adds one.
    Result<void> merge(const Json& file);
};

struct Value {
    float x = 0, y = 0;  // direction and turn
    bool held = false;   // button; for the others, not zero
    friend bool operator==(const Value&, const Value&) = default;
};
using Frame = std::map<std::string, Value, std::less<>>;  // only what is not at rest

// {"move":[0,1],"jump":true} and back.
Result<Frame> frame_from_json(const Map& map, const Json& actions);
Json to_json(const Map& map, const Frame& frame);

// The name of a key by its number in the USB HID usage tables, page 7, which SDL's scancodes are; empty if it has none.
std::string_view key_name(std::uint16_t usage);

// The state of keyboard, mouse and gamepads as last reported. Thread-safe.
class Devices {
public:
    void key(std::string_view name, bool down) { press("key:", name, down); }
    void mouse_button(std::string_view name, bool down) { press("mouse:", name, down); }
    void pad_button(std::string_view name, bool down) { press("pad:", name, down); }
    void mouse_move(float dx, float dy);                 // points; right and down
    void stick(bool right, float x, float y);            // -1 to 1; y down
    void release_all();                                  // focus lost, or nobody is playing
    void set_active(bool playing) { const std::lock_guard l(mutex_); active_ = playing; }
    bool active() const { const std::lock_guard l(mutex_); return active_; }

    // The actions for one tick of `dt` seconds. A key pressed and let go since the last call counts as held for this one.
    Frame sample(const Map& map, float dt);

private:
    void press(std::string_view device, std::string_view name, bool down);

    mutable std::mutex mutex_;
    std::set<std::string, std::less<>> down_, tapped_;
    float mouse_x_ = 0, mouse_y_ = 0;
    float stick_[2][2]{};
    bool active_ = false;
};

}  // namespace aether::input
