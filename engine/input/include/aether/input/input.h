#pragma once

// Actions and the devices behind them. What plays a game sees actions ("move", "jump"), never keys: the window layer
// reports the devices here, and the simulation takes one Frame of actions from them for each tick.

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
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

    static Map defaults();  // move, look, jump, attack, interact, run, menu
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

// What menus are moved with, since it was last asked for.
// What was typed for a field of a screen: text, or a key by the name ui::Edit has for it.
struct Typed {
    bool text = false;
    std::string what;
};

struct Menu {
    int x = 0, y = 0;  // one step of the arrows, the pad's cross or the left stick: right and down
    bool accept = false, back = false;                                       // Return or the pad's a; Escape or b
    int tab = 0;                                                             // Tab: 1, with Shift -1
    bool pointer = false, moved = false, pressed = false, released = false;  // of the mouse while it is free
    float px = 0, py = 0, width = 1920;  // in units of 1/1080 of the picture's height
    std::vector<Typed> typed{};          // in the order of typing
    std::string composing{};             // what an input method has not committed
    float wheel = 0;                     // notches since the last step; positive away from the user
    bool lost = false;                   // the input was taken away since the last step
};

// The pointer as a game sees it, in one tick: only while the cursor is free.
struct Pointer {
    static constexpr std::uint8_t kLeft = 1, kRight = 2, kMiddle = 4;
    float x = 0.5f, y = 0.5f;    // in the picture: 0,0 its top left corner, 1,1 its bottom right one
    float aspect = 16.0f / 9;    // of the picture, width over height
    float wheel = 0;             // notches in this tick; positive away from the user
    std::uint8_t buttons = 0;    // those that are down: kLeft, kRight, kMiddle
    float height = 1080;         // of the picture, in pixels of the display
    friend bool operator==(const Pointer&, const Pointer&) = default;
};

// The state of keyboard, mouse and gamepads as last reported. Thread-safe.
class Devices {
public:
    void key(std::string_view name, bool down) { press("key:", name, down); }
    void mouse_button(std::string_view name, bool down) { press("mouse:", name, down); }
    void pad_button(std::string_view name, bool down) { press("pad:", name, down); }
    void mouse_move(float dx, float dy);                 // points; right and down
    void stick(bool right, float x, float y);            // -1 to 1; y down
    // The mouse over the picture while it is not captured, in units of 1/1080 of the picture's height: for menus only.
    void pointer(float x, float y, float width);
    void picture_height(float pixels);  // of the display's: what a game measures a drag in
    void pointer_button(bool down);
    Menu menu();  // and forgets what it has told
    void type(Typed typed) { const std::lock_guard l(mutex_); if (pointing_.typed.size() < 4096) pointing_.typed.push_back(std::move(typed)); }
    void compose(std::string text) { const std::lock_guard l(mutex_); pointing_.composing = std::move(text); }
    void wheel(float notches);                           // positive away from the user
    // Whether the game wants a free cursor: the window then does not capture the mouse, and reports pointer() and buttons.
    void set_cursor_free(bool free) { const std::lock_guard l(mutex_); cursor_free_ = free; }
    bool cursor_free() const { const std::lock_guard l(mutex_); return cursor_free_; }
    // The pointer for one tick; nullopt unless the cursor is free and there is one. A button pressed and let go since the
    // last call counts as down for this one, so sample() is called after this.
    std::optional<Pointer> pointing();
    void release_all();                                  // focus lost, or nobody is playing
    // While something of a screen is dragged, the game sees the pointer even where it has not freed the cursor.
    void set_dragging(bool on) { const std::lock_guard l(mutex_); dragging_ = on; }
    void set_active(bool playing) { const std::lock_guard l(mutex_); active_ = playing; }
    bool active() const { const std::lock_guard l(mutex_); return active_; }

    // The actions for one tick of `dt` seconds. A key pressed and let go since the last call counts as held for this one.
    Frame sample(const Map& map, float dt);

private:
    void press(std::string_view device, std::string_view name, bool down);

    mutable std::mutex mutex_;
    std::set<std::string, std::less<>> down_, tapped_, struck_;  // struck_: went down, for menu()
    float picture_height_ = 1080;
    Menu pointing_;
    int leaning_x_ = 0, leaning_y_ = 0;  // where the left stick was, for one step each time it goes over
    float mouse_x_ = 0, mouse_y_ = 0;
    float stick_[2][2]{};
    float wheel_ = 0;
    bool active_ = false, cursor_free_ = false, dragging_ = false;
};

}  // namespace aether::input
