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

Swapchain::~Swapchain() = default;

void destroy(DeviceState& d, SwapchainHandle h) {
    if (auto swapchain = d.swapchains.remove(h)) {
        swapchain->pacer.reset();  // now, since the layer may get another swapchain
        if (swapchain->image) destroy(d, swapchain->image);
        {
            const std::lock_guard lock(d.submit_mutex);
            [d.queues[0].metal removeResidencySet:swapchain->layer.residencySet];
            d.layers.erase((__bridge const void*)swapchain->layer);
        }
        d.retire(std::move(swapchain));
    }
    d.collect();
}

namespace {

// Whether a submitted list has used the image that is waiting for present.
bool used(DeviceState& d, const Swapchain& s) {
    const auto texture = d.textures.get(s.image);
    const std::lock_guard lock(d.submit_mutex);
    return texture && texture->uses[0] != Use::none;
}

Result<void> check(const SwapchainDesc& d) {
    const auto bad = [](std::string_view path, std::string message) {
        return fail(Error{.code = ErrorCode::invalid_value, .message = std::move(message), .path = std::string(path)});
    };
    if (d.native_layer == nullptr || ![(__bridge id)d.native_layer isKindOfClass:[CAMetalLayer class]]) return bad("native_layer", "native_layer is not a CAMetalLayer");
    if (d.frame_latency != 1 && d.frame_latency != 2) return bad("frame_latency", std::format("an image is offered 1 or 2 frames ahead, not {}", d.frame_latency));
    if (d.width == 0 || d.height == 0) return bad("width", std::format("a swapchain cannot be {}x{}", d.width, d.height));
    const bool wide = d.format == Format::rgba16_float || d.format == Format::rgb10a2_unorm;
    if (!wide && d.format != Format::bgra8_srgb && d.format != Format::bgra8_unorm) return bad("format", std::format("a layer cannot show {}", to_string(d.format)));
    if (d.hdr && !wide) return bad("format", std::format("HDR needs rgba16_float or rgb10a2_unorm, not {}", to_string(d.format)));
    return {};
}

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
    s.desc = d;
    if (d.vsync) s.pacer = std::make_unique<Pacer>(layer, d.max_fps, d.frame_latency);
}

}  // namespace
}  // namespace aether::rhi::detail

namespace aether::rhi {

using namespace detail;

Result<Owned<SwapchainHandle>> Device::create_swapchain(const SwapchainDesc& desc) {
    @autoreleasepool {
        if (auto ok = check(desc); !ok) return state_->failure("create swapchain", std::move(ok.error()));
        {
            // The two would share the layer's images and residency set. DXGI allows no second one either.
            const std::lock_guard lock(state_->submit_mutex);
            if (!state_->layers.insert(desc.native_layer).second)
                return state_->failure("create swapchain", Error{.code = ErrorCode::conflict, .message = "the layer has a swapchain already", .path = "native_layer",
                                                                 .hint = "use configure_swapchain, or destroy the old one first"});
        }
        auto swapchain = std::make_shared<Swapchain>();
        swapchain->created = CACurrentMediaTime();
        swapchain->layer = (__bridge CAMetalLayer*)desc.native_layer;
        swapchain->layer.device = state_->metal;
        apply(*swapchain, desc);
        const std::lock_guard lock(state_->submit_mutex);
        [state_->queues[0].metal addResidencySet:swapchain->layer.residencySet];
        return Owned<SwapchainHandle>(state_, state_->swapchains.insert(std::move(swapchain)));
    }
}

Result<void> Device::configure_swapchain(SwapchainHandle handle, const SwapchainDesc& desc) {
    @autoreleasepool {
        const auto swapchain = state_->swapchains.get(handle);
        if (!swapchain) return state_->failure("configure swapchain", stale(handle, "swapchain"));
        if (auto ok = check(desc); !ok) return state_->failure("configure swapchain", std::move(ok.error()));
        if (desc.native_layer != swapchain->desc.native_layer)
            return state_->failure("configure swapchain", Error{.code = ErrorCode::invalid_value, .message = "another layer needs another swapchain", .path = "native_layer"});
        if (swapchain->pacer) {
            const SwapchainDesc& now = swapchain->desc;
            if (desc.vsync && desc.format == now.format && desc.width == now.width && desc.height == now.height && desc.hdr == now.hdr) {
                if (desc.max_fps != now.max_fps || desc.frame_latency != now.frame_latency) swapchain->pacer->limit(desc.max_fps, desc.frame_latency);
                swapchain->desc = desc;
                return {};
            }
        }
        if (swapchain->image) {
            if (used(*state_, *swapchain)) return state_->failure("configure swapchain", Error{.code = ErrorCode::conflict, .message = "the last image was not presented"});
            destroy(*state_, std::exchange(swapchain->image, {}));
            swapchain->drawable = nil;
        }
        apply(*swapchain, desc);
        return {};
    }
}

Result<TextureHandle> Device::acquire(SwapchainHandle handle) {
    @autoreleasepool {
        const auto swapchain = state_->swapchains.get(handle);
        if (!swapchain) return state_->failure("acquire", stale(handle, "swapchain"));
        if (auto ok = state_->alive("acquire"); !ok) return std::unexpected(std::move(ok.error()));
        if (swapchain->image) {
            if (used(*state_, *swapchain)) return state_->failure("acquire", Error{.code = ErrorCode::conflict, .message = "the last image was not presented"});
            return swapchain->image;
        }
        const SwapchainDesc& desc = swapchain->desc;
        swapchain->drawable = swapchain->pacer ? swapchain->pacer->next(desc.width, desc.height) : [swapchain->layer nextDrawable];
        if (swapchain->drawable == nil)  // not logged: a hidden window would fill the log
            return fail(Error{.code = ErrorCode::timeout, .message = "no back buffer: the window is hidden or the GPU is behind", .retryable = true});
        swapchain->acquired = CACurrentMediaTime();
        {
            const std::lock_guard lock(state_->submit_mutex);
            [state_->queues[0].metal waitForDrawable:swapchain->drawable];
        }
        const id<MTLTexture> metal = swapchain->drawable.texture;
        swapchain->image = state_->textures.insert(wrap(metal, {.format = desc.format, .width = static_cast<std::uint32_t>(metal.width),
            .height = static_cast<std::uint32_t>(metal.height), .usage = TextureUsage::attachment, .label = "back buffer"}));
        return swapchain->image;
    }
}

Result<std::uint64_t> Device::present(SwapchainHandle handle) {
    @autoreleasepool {
        const auto swapchain = state_->swapchains.get(handle);
        if (!swapchain) return state_->failure("present", stale(handle, "swapchain"));
        if (auto ok = state_->alive("present"); !ok) return std::unexpected(std::move(ok.error()));
        const auto texture = state_->textures.get(swapchain->image);
        if (!texture) return state_->failure("present", Error{.code = ErrorCode::conflict, .message = "no image was acquired"});
        {
            const std::lock_guard lock(state_->submit_mutex);
            if (texture->uses[0] != Use::present)
                return state_->failure("present", Error{.code = ErrorCode::conflict,
                                                        .message = std::format("the back buffer is in use {}, not present", to_string(texture->uses[0]))});
            [state_->queues[0].metal signalDrawable:swapchain->drawable];
        }
        const std::uint64_t frame = ++swapchain->frames;
        std::uint64_t last = 0;  // the submission that the picture waits for, or a later one
        {
            const std::lock_guard lock(state_->submit_mutex);
            last = state_->queues[0].submitted;
        }
        [swapchain->drawable addPresentedHandler:[log = swapchain->log, frame, created = swapchain->created, acquired = swapchain->acquired, feedback = state_->feedback, last](id<MTLDrawable> d) {
            PresentTiming timing{.frame = frame, .acquired = acquired - created};
            if (d.presentedTime > 0) timing.shown = d.presentedTime - created;
            {
                const std::lock_guard guard(feedback->mutex);
                if (const auto it = feedback->ends[0].find(last); it != feedback->ends[0].end()) timing.finished = it->second - created;
            }
            const std::lock_guard lock(log->mutex);
            log->done.emplace(frame, timing);
            if (log->done.size() > 256) log->done.erase(log->done.begin());
        }];
        [swapchain->drawable present];
        destroy(*state_, std::exchange(swapchain->image, {}));
        swapchain->drawable = nil;
        return frame;
    }
}

Result<std::vector<PresentTiming>> Device::present_timings(SwapchainHandle handle) {
    const auto swapchain = state_->swapchains.get(handle);
    if (!swapchain) return state_->failure("present timings", stale(handle, "swapchain"));
    std::map<std::uint64_t, PresentTiming> done;
    {
        const std::lock_guard lock(swapchain->log->mutex);
        done.swap(swapchain->log->done);
    }
    std::vector<PresentTiming> out;
    for (const auto& [frame, timing] : done) out.push_back(timing);
    return out;
}

}  // namespace aether::rhi
