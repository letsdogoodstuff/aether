#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <SDL3/SDL.h>

#include "system.h"

namespace aether::window {
namespace {
void* handle_of(SDL_Window* window) { return SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr); }
}  // namespace

void set_up_application(bool) {}

void bring_to_front(SDL_Window* sdl, bool focus) {
    const auto window = static_cast<HWND>(handle_of(sdl));
    SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (focus) SetForegroundWindow(window);
}

const std::uint64_t kSurfaceFlag = 0;
void* make_surface(SDL_Window* window) { return handle_of(window); }
void drop_surface(void*) {}
void* layer_of(void* surface) { return surface; }

}  // namespace aether::window
