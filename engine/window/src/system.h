#pragma once

#include <cstdint>

struct SDL_Window;

// What SDL leaves to the system: cocoa.mm and win32.cpp.
namespace aether::window {

// Turns the process, which has no bundle, into a program with a Dock icon and a menu bar, or one without. Nothing on Windows.
void set_up_application(bool foreground);
// In front of all windows, with or without the keyboard.
void bring_to_front(SDL_Window* window, bool focus);

// The part of a window that is drawn to. The window has to be made with kSurfaceFlag, and to outlive it.
extern const std::uint64_t kSurfaceFlag;
void* make_surface(SDL_Window* window);  // null if it has none
void drop_surface(void* surface);
void* layer_of(void* surface);  // as rhi::SwapchainDesc::native_layer wants it

}  // namespace aether::window
