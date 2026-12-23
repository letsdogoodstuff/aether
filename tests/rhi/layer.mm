#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>

#include "layer.h"

namespace test {

std::shared_ptr<void> make_layer() {
    return {const_cast<void*>(CFBridgingRetain([CAMetalLayer layer])), [](void* p) { CFRelease(p); }};
}

std::vector<Screen> screens() {
    std::vector<Screen> out;
    for (NSScreen* s in NSScreen.screens)
        out.push_back({s.localizedName.UTF8String, 1 / s.minimumRefreshInterval, s.backingScaleFactor, s.maximumPotentialExtendedDynamicRangeColorComponentValue});
    return out;
}

struct Window::Native {
    NSWindow* window;
    CAMetalLayer* layer = [CAMetalLayer layer];
};

namespace {
NSRect centered(std::size_t screen, double width, double height) {
    const NSRect f = NSScreen.screens[screen].visibleFrame;
    return NSMakeRect(NSMidX(f) - width / 2, NSMidY(f) - height / 2, width, height);
}
}  // namespace

Window::Window(std::size_t screen, int width, int height) : native_(std::make_unique<Native>()) {
    [NSApplication sharedApplication];
    NSApp.activationPolicy = NSApplicationActivationPolicyAccessory;
    [NSApp finishLaunching];
    const NSRect frame = centered(screen, width, height);
    const NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable;
    native_->window = [[NSWindow alloc] initWithContentRect:frame styleMask:style backing:NSBackingStoreBuffered defer:NO];
    native_->window.releasedWhenClosed = NO;
    native_->window.title = @"Aether RHI test";
    native_->window.animationBehavior = NSWindowAnimationBehaviorNone;
    native_->window.contentView.layer = native_->layer;
    native_->window.contentView.wantsLayer = YES;
    [native_->window setFrame:[native_->window frameRectForContentRect:frame] display:YES];
    show();
}
Window::~Window() { [native_->window close]; }

void* Window::layer() const { return (__bridge void*)native_->layer; }
std::uint32_t Window::width() const { return static_cast<std::uint32_t>([native_->window.contentView convertSizeToBacking:native_->window.contentView.bounds.size].width); }
std::uint32_t Window::height() const { return static_cast<std::uint32_t>([native_->window.contentView convertSizeToBacking:native_->window.contentView.bounds.size].height); }
void Window::events() {
    @autoreleasepool {
        while (NSEvent* e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES]) [NSApp sendEvent:e];
    }
}
std::string Window::layer_colors() const {
    CFStringRef name = CGColorSpaceGetName(native_->layer.colorspace);
    return std::string(name == nullptr ? "none" : ((__bridge NSString*)name).UTF8String) + (native_->layer.wantsExtendedDynamicRangeContent ? " EDR" : "");
}
bool Window::visible() const { return (native_->window.occlusionState & NSWindowOcclusionStateVisible) != 0; }
std::size_t Window::screen() const { return [NSScreen.screens indexOfObject:native_->window.screen]; }

void Window::move_to(std::size_t screen) {
    const NSSize size = native_->window.contentView.bounds.size;
    [native_->window setFrame:[native_->window frameRectForContentRect:centered(screen, size.width, size.height)] display:YES];
}
void Window::resize(int width, int height) { [native_->window setContentSize:NSMakeSize(width, height)]; }
void Window::minimise() { [native_->window miniaturize:nil]; }
void Window::restore() {
    [native_->window deminiaturize:nil];
    show();
}
void Window::hide() { [native_->window orderOut:nil]; }
void Window::show() { [native_->window orderFrontRegardless]; }

}  // namespace test
