#pragma once

// A window with a native layer to draw on, and the input that arrives in it.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "aether/core/error.h"

namespace aether::window {

// Positions on a US keyboard, whatever is printed on the key: the numbers of the USB HID usage tables, page 7.
enum class Key : std::uint16_t {
    unknown = 0,
    a = 4, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p, q, r, s, t, u, v, w, x, y, z,
    digit_1, digit_2, digit_3, digit_4, digit_5, digit_6, digit_7, digit_8, digit_9, digit_0,
    enter, escape, backspace, tab, space,
    f1 = 58, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12,
    home = 74, page_up, delete_forward, end, page_down, right, left, down, up,
    left_control = 224, left_shift, left_alt, left_command, right_control, right_shift, right_alt, right_command,
    count = 512,
};
enum class MouseButton : std::uint8_t { left = 1, middle, right, back, forward };
enum class PadButton : std::uint8_t {  // by position: south is A on an Xbox pad and the cross on a PlayStation one
    south, east, west, north, back, guide, start, left_stick, right_stick, left_shoulder, right_shoulder, up, down, left, right,
};
enum class PadAxis : std::uint8_t { left_x, left_y, right_x, right_y, left_trigger, right_trigger };

struct Event {
    enum class Type : std::uint8_t {
        close,            // asked for by the user or the system; the window stays until it is destroyed
        resized,          // pixels() changed
        shown, hidden,    // visible() changed: also when minimised or covered
        focused, unfocused,
        display_changed,  // display() changed: moved to another, or that one was reconfigured
        fullscreen_changed,
        key,              // key, down, repeat
        mouse_move,       // x, y in points from the top left; dx, dy, which go on while the mouse is captured
        mouse_button,     // button, down, x, y
        wheel,            // dx, dy: positive is right and away from the user
        pad_added, pad_removed,
        pad_button,       // pad, pad_button, down
        pad_axis,         // pad, pad_axis, x from -1 to 1 (triggers from 0); y is down
        woken,            // by wake()
        text,             // text: typed, while text_input() is on
        composing,        // text: what an input method has not committed yet
    };
    Type type{};
    double time = 0;  // when it happened, on the clock of Window::now()
    Key key{};
    MouseButton button{};
    PadButton pad_button{};
    PadAxis pad_axis{};
    std::uint32_t pad = 0;
    bool down = false, repeat = false;
    float x = 0, y = 0, dx = 0, dy = 0;
    std::string text{};  // UTF-8
};

struct Size {
    std::uint32_t width = 0, height = 0;
    friend bool operator==(const Size&, const Size&) = default;
};
struct Display {
    std::string name;
    double hz = 0;
    float scale = 1;         // pixels per point
    float hdr_headroom = 1;  // how much brighter than SDR white it can be now; 1 without HDR
};
struct WindowDesc {
    std::string title = "Aether";
    Size pixels{1280, 720};              // the system may give less on a small display
    std::optional<std::uint32_t> display{};  // 0 is the main one; empty: the system's choice
    std::optional<std::pair<int, int>> position{};  // of its top left, as position() gave it; goes before `display`
    bool focus = true;                   // false: in front, but other programs keep the keyboard
};

// Everything but wake() and now() is for the program's main thread, as macOS wants it.
class Window {
public:
    static Result<std::unique_ptr<Window>> create(const WindowDesc& desc);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    void* native_layer() const;  // a CAMetalLayer*, or an HWND on Windows, as rhi::SwapchainDesc wants it; its owner sets everything on it
    Size pixels() const;
    Display display() const;
    bool visible() const;
    bool fullscreen() const;
    bool focused() const;
    std::pair<int, int> position() const;  // of the top left, in the desktop's points

    void set_title(const std::string& title);
    Result<void> resize(Size pixels);  // leaves full screen
    Result<void> set_fullscreen(bool on);
    Result<void> move_to_display(std::uint32_t display);
    void hide();  // no longer on the screen, for a program that still has something to finish
    void minimise();
    void restore();
    void capture_mouse(bool on);  // hides it and keeps it here; only its movement is reported
    void text_input(bool on);     // text and composing events, and the system's input methods
    // The system's clipboard, as text.
    std::string clipboard() const;
    void set_clipboard(const std::string& text);

    // The system's dialog for opening one file, over this window. `endings` are what it offers, as "png;jpg", under
    // `kind`. Returns at once; `done` is called once, on any thread, also after the window is gone: the file, or none if
    // the dialog was cancelled. A failure says why there is no dialog. On the main thread, while events are being polled.
    void choose_file(const std::string& kind, const std::string& endings, std::function<void(Result<std::optional<std::filesystem::path>>)> done);

    // What has happened, oldest first.
    std::vector<Event> poll();
    // The same, after sleeping until there is something. Costs nothing meanwhile.
    std::vector<Event> wait(std::optional<double> seconds = {});
    void wake();  // ends a wait(); from any thread
    static double now();

    // While the user drags an edge, poll() does not return. This is called instead, some 60 times a second.
    void on_live_resize(std::function<void()> draw);

    struct Impl;

private:
    explicit Window(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// A box with a button, for a program whose user has no terminal to read. Returns when it is closed.
void show_error(const std::string& title, const std::string& message);
// A question with two answers; true for `yes`. Return and Escape give `no`, and so does a system that cannot ask.
bool confirm(const std::string& title, const std::string& message, const std::string& yes, const std::string& no);

}  // namespace aether::window
