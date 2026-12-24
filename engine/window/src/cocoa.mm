#include "system.h"

#import <AppKit/AppKit.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_metal.h>

namespace aether::window {

void set_up_application(bool foreground) {
    @autoreleasepool {
        [NSApplication sharedApplication].activationPolicy = foreground ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory;
    }
}

void bring_to_front(SDL_Window* sdl, bool focus) {
    @autoreleasepool {
        NSWindow* window = (__bridge NSWindow*)SDL_GetPointerProperty(SDL_GetWindowProperties(sdl), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
        [window orderFrontRegardless];
        if (!focus) return;
        [NSApp activateIgnoringOtherApps:YES];
        [window makeKeyWindow];
    }
}

const std::uint64_t kSurfaceFlag = SDL_WINDOW_METAL;
void* make_surface(SDL_Window* window) { return SDL_Metal_CreateView(window); }
void drop_surface(void* surface) { SDL_Metal_DestroyView(surface); }
void* layer_of(void* surface) { return SDL_Metal_GetLayer(surface); }

}  // namespace aether::window
