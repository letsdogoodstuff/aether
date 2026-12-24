#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace test {

// What SwapchainDesc::native_layer wants, on no screen: a CAMetalLayer, or on Windows a window that is not shown. Hidden here because of
// Objective-C and windows.h.
std::shared_ptr<void> make_layer();

struct Screen {
    std::string name;
    double hz = 0, scale = 1;
    double headroom = 1;  // how much brighter than SDR white it can get
};
std::vector<Screen> screens();  // the main one first

// A window with a CAMetalLayer or of Windows, for the thread that runs main(). It does not take the focus.
class Window {
public:
    explicit Window(std::size_t screen, int width = 480, int height = 270);  // in points
    ~Window();
    void* layer() const;
    std::uint32_t width() const;  // in pixels
    std::uint32_t height() const;
    void events();  // handles what is waiting
    std::string layer_colors() const;  // its colour space, and "EDR" if it may exceed SDR white; empty on Windows
    bool visible() const;
    std::size_t screen() const;

    void move_to(std::size_t screen);
    void resize(int width, int height);  // in points
    void minimise();
    void restore();
    void hide();
    void show();

private:
    struct Native;
    std::unique_ptr<Native> native_;
};

}  // namespace test
