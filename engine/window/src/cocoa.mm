#include "cocoa.h"

#import <AppKit/AppKit.h>

namespace aether::window {

void set_up_application(bool foreground) {
    @autoreleasepool {
        [NSApplication sharedApplication].activationPolicy = foreground ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory;
    }
}

void bring_to_front(void* ns_window, bool focus) {
    @autoreleasepool {
        NSWindow* window = (__bridge NSWindow*)ns_window;
        [window orderFrontRegardless];
        if (!focus) return;
        [NSApp activateIgnoringOtherApps:YES];
        [window makeKeyWindow];
    }
}

}  // namespace aether::window
