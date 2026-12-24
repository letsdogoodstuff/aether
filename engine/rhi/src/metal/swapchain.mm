#import <QuartzCore/CAMetalDisplayLink.h>
#import <QuartzCore/CATransaction.h>

#include <format>
#include <future>
#include <thread>

#include "internal.h"

// Receives the images a display link offers.
@interface AetherDisplayLinkTarget : NSObject <CAMetalDisplayLinkDelegate> {
@public
    std::mutex mutex;
    std::condition_variable changed;
    id<CAMetalDrawable> drawable;
    double deadline;  // for starting the frame, on the clock of CACurrentMediaTime
    int ignored;      // offers in a row that nobody took
    bool paused;
}
@end
@implementation AetherDisplayLinkTarget
- (void)metalDisplayLink:(CAMetalDisplayLink*)link needsUpdate:(CAMetalDisplayLinkUpdate*)update {
    const std::lock_guard lock(mutex);
    if (drawable != nil && ++ignored > 8) {  // the program has nothing to draw: stop waking up for every refresh
        drawable = nil;
        link.paused = paused = true;
        return;
    }
    drawable = update.drawable;  // an older one that nobody took goes back to the layer
    deadline = update.targetTimestamp;
    changed.notify_all();
}
@end

namespace aether::rhi::detail {

// Offers a back buffer once per refresh of whichever display the window is on, and none while it is hidden. The display
// link needs a run loop, which gets a thread of its own because the caller's thread waits for the images.
class Pacer {
public:
    Pacer(CAMetalLayer* layer, std::uint32_t max_fps, std::uint32_t latency) : link_([[CAMetalDisplayLink alloc] initWithMetalLayer:layer]) {
        CAMetalDisplayLink* const link = link_;
        link.delegate = target_;
        link.preferredFrameLatency = static_cast<float>(latency);
        if (max_fps > 0) link.preferredFrameRateRange = range(max_fps);
        timeout_ = timeout(max_fps);
        std::promise<CFRunLoopRef> started;
        thread_ = std::thread([link, &started] {
            @autoreleasepool {
                pthread_setname_np("aether display link");
                [link addToRunLoop:NSRunLoop.currentRunLoop forMode:NSDefaultRunLoopMode];
                started.set_value(CFRunLoopGetCurrent());
                CFRunLoopRun();
                [link invalidate];
            }
        });
        loop_ = started.get_future().get();
    }
    Pacer(const Pacer&) = delete;
    Pacer& operator=(const Pacer&) = delete;
    ~Pacer() {
        // As a block, so that it also works if the loop is not running yet.
        CFRunLoopPerformBlock(loop_, kCFRunLoopDefaultMode, ^{ CFRunLoopStop(CFRunLoopGetCurrent()); });
        CFRunLoopWakeUp(loop_);
        thread_.join();
    }

    void limit(std::uint32_t max_fps, std::uint32_t latency) {
        timeout_ = timeout(max_fps);
        CFRunLoopPerformBlock(loop_, kCFRunLoopDefaultMode, ^{
            link_.preferredFrameRateRange = range(max_fps);
            link_.preferredFrameLatency = static_cast<float>(latency);
        });
        CFRunLoopWakeUp(loop_);
    }

    // Null if the display wants nothing. An image that waited past its deadline is not taken: the frame would only be late
    // by a refresh, while waiting for the next one keeps the latency down.
    id<CAMetalDrawable> next(std::uint32_t width, std::uint32_t height) {
        std::unique_lock lock(target_->mutex);
        target_->ignored = 0;
        if (std::exchange(target_->paused, false)) {
            CFRunLoopPerformBlock(loop_, kCFRunLoopDefaultMode, ^{ link_.paused = NO; });
            CFRunLoopWakeUp(loop_);
        }
        const auto fits = [&] {
            const id<CAMetalDrawable> d = target_->drawable;
            return d != nil && target_->deadline > CACurrentMediaTime() && d.texture.width == width && d.texture.height == height;
        };
        if (!target_->changed.wait_for(lock, timeout_, fits)) return nil;
        return std::exchange(target_->drawable, nil);
    }

private:
    static CAFrameRateRange range(std::uint32_t max_fps) {
        const auto rate = static_cast<float>(max_fps);
        return max_fps > 0 ? CAFrameRateRangeMake(1, rate, rate) : CAFrameRateRangeDefault;
    }
    static std::chrono::milliseconds timeout(std::uint32_t max_fps) { return std::chrono::milliseconds(std::max(100u, max_fps > 0 ? 2000 / max_fps : 0)); }

    AetherDisplayLinkTarget* target_ = [AetherDisplayLinkTarget new];
    CAMetalDisplayLink* link_;
    std::chrono::milliseconds timeout_{100};
    std::thread thread_;
    CFRunLoopRef loop_ = nullptr;
};

Swapchain::Swapchain() = default;
Swapchain::~Swapchain() = default;

bool is_layer(void* native) { return native != nullptr && [(__bridge id)native isKindOfClass:[CAMetalLayer class]]; }

namespace {
void apply(Swapchain& s, const SwapchainDesc& d) {
    s.pacer.reset();
    CAMetalLayer* const layer = s.layer;
    CFStringRef name = kCGColorSpaceSRGB;
    if (d.format == Format::rgba16_float) name = kCGColorSpaceExtendedLinearSRGB;
    else if (d.hdr) name = kCGColorSpaceITUR_2100_PQ;
    CGColorSpaceRef space = CGColorSpaceCreateWithName(name);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    layer.pixelFormat = to_metal(d.format);
    layer.drawableSize = CGSizeMake(d.width, d.height);
    layer.colorspace = space;
    layer.wantsExtendedDynamicRangeContent = d.hdr;
    layer.displaySyncEnabled = d.vsync;
    [CATransaction commit];
    CGColorSpaceRelease(space);
    if (d.vsync) s.pacer = std::make_unique<Pacer>(layer, d.max_fps, d.frame_latency);
}
}  // namespace

Result<void> DeviceState::open(Swapchain& s) {
    @autoreleasepool {
        s.layer = (__bridge CAMetalLayer*)s.desc.native_layer;
        s.layer.device = metal;
        apply(s, s.desc);
        const std::lock_guard lock(submit_mutex);
        [queues[0].metal addResidencySet:s.layer.residencySet];
        return {};
    }
}

Result<void> DeviceState::configure(Swapchain& s, const SwapchainDesc& d, bool only_pace) {
    @autoreleasepool {
        if (only_pace) {
            if (d.max_fps != s.desc.max_fps || d.frame_latency != s.desc.frame_latency) s.pacer->limit(d.max_fps, d.frame_latency);
            return {};
        }
        s.drawable = nil;
        apply(s, d);
        return {};
    }
}

Result<std::shared_ptr<Texture>> DeviceState::next_image(Swapchain& s) {
    @autoreleasepool {
        s.drawable = s.pacer ? s.pacer->next(s.desc.width, s.desc.height) : [s.layer nextDrawable];
        if (s.drawable == nil) return nullptr;
        {
            const std::lock_guard lock(submit_mutex);
            [queues[0].metal waitForDrawable:s.drawable];
        }
        const id<MTLTexture> texture = s.drawable.texture;
        return wrap(texture, {.format = s.desc.format, .width = static_cast<std::uint32_t>(texture.width), .height = static_cast<std::uint32_t>(texture.height),
                              .usage = TextureUsage::attachment, .label = "back buffer"});
    }
}

Result<void> DeviceState::show(Swapchain& s) {
    @autoreleasepool {
        std::uint64_t last = 0;  // the submission that the picture waits for, or a later one
        {
            const std::lock_guard lock(submit_mutex);
            [queues[0].metal signalDrawable:s.drawable];
            last = queues[0].submitted;
        }
        [s.drawable addPresentedHandler:[log = s.log, frame = s.frames, created = s.created, acquired = s.acquired, heard = feedback, last](id<MTLDrawable> d) {
            PresentTiming timing{.frame = frame, .acquired = acquired - created};
            if (d.presentedTime > 0) timing.shown = d.presentedTime - created;
            {
                const std::lock_guard guard(heard->mutex);
                if (const auto it = heard->ends[0].find(last); it != heard->ends[0].end()) timing.finished = it->second - created;
            }
            const std::lock_guard lock(log->mutex);
            log->done.emplace(frame, timing);
            if (log->done.size() > 256) log->done.erase(log->done.begin());
        }];
        [s.drawable present];
        s.drawable = nil;
        return {};
    }
}

std::vector<PresentTiming> DeviceState::take_timings(Swapchain& s) {
    std::vector<PresentTiming> out;
    const std::lock_guard lock(s.log->mutex);
    for (const auto& [frame, timing] : std::exchange(s.log->done, {})) out.push_back(timing);
    return out;
}

void DeviceState::close(Swapchain& s) {
    s.pacer.reset();
    const std::lock_guard lock(submit_mutex);
    [queues[0].metal removeResidencySet:s.layer.residencySet];
}

}  // namespace aether::rhi::detail
