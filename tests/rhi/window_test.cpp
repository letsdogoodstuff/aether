// The swapchain: on a layer without a window, and in windows on every display that is attached.
#include <thread>

#include "display.h"
#include "gpu.h"
#include "layer.h"

using namespace test;
using aether::ErrorCode;
using Clock = std::chrono::steady_clock;
namespace {

using Swapchain = rhi::Owned<rhi::SwapchainHandle>;
double seconds_since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

// Clears the image, checking that it has the size given.
void draw(rhi::CommandList& c, rhi::TextureHandle image, std::uint32_t width, std::uint32_t height, float shade) {
    c.barrier(image, Use::none, Use::color_target);
    c.begin_rendering({.colors = {{.texture = image, .clear = {shade, 0.2f, 0.4f, 1}}}});
    c.set_scissor({0, 0, width, height});
    CHECK(c.errors().empty());
    c.set_scissor({0, 0, width + 1, height});
    CHECK(c.errors().size() == 1);
    c.end_rendering();
    c.barrier(image, Use::color_target, Use::present);
}

struct Shown {
    Window& window;
    rhi::SwapchainDesc desc;
    Swapchain swapchain;
    std::vector<rhi::Submission> running;
    int frames = 0;

    Shown(Window& w, rhi::SwapchainDesc d) : window(w), desc(fill(d)), swapchain(ok(device().create_swapchain(desc))) {}
    rhi::SwapchainDesc fill(rhi::SwapchainDesc d) const {
        d.native_layer = window.layer();
        d.width = window.width();
        d.height = window.height();
        return d;
    }
    void configure(rhi::SwapchainDesc d) {
        desc = fill(d);
        ok(device().configure_swapchain(swapchain, desc));
    }
    // One turn of a main loop with two frames in flight. False if there was no image.
    bool frame() {
        window.events();
        if (running.size() > 1) {
            ok(device().wait(running.front()));
            running.erase(running.begin());
        }
        const auto image = device().acquire(swapchain);
        if (!image) {
            REQUIRE(image.error().front().code == ErrorCode::timeout);
            REQUIRE(image.error().front().retryable);
            return false;
        }
        running.push_back(submit([&](rhi::CommandList& c) {
            c.barrier(*image, Use::none, Use::color_target);
            c.begin_rendering({.colors = {{.texture = *image, .clear = {static_cast<float>(frames % 60) / 60, 0.2f, 0.4f, 1}}}});
            c.set_scissor({0, 0, desc.width, desc.height});  // an error if the image is smaller
            c.end_rendering();
            c.barrier(*image, Use::color_target, Use::present);
        }));
        CHECK(ok(device().present(swapchain)) == static_cast<std::uint64_t>(++frames));
        return true;
    }
    // Frames per second over a time.
    double rate(double seconds) {
        const auto start = Clock::now();
        int n = 0;
        while (seconds_since(start) < seconds) n += frame();
        return n / seconds_since(start);
    }
    // Whether images come again, after the window server had time to react.
    bool resumes() {
        for (const auto start = Clock::now(); seconds_since(start) < 3;)
            if (frame()) return true;
        return false;
    }
};

// Null if nothing can be seen, as when the display sleeps or the screen is locked.
std::unique_ptr<Window> visible_window(std::size_t screen) {
    auto window = std::make_unique<Window>(screen);
    for (const auto start = Clock::now(); seconds_since(start) < 2; std::this_thread::sleep_for(std::chrono::milliseconds(10))) {
        window->events();
        if (window->visible() && window->screen() == screen) return window;
    }
    MESSAGE("SKIPPED: a window on screen ", screen, " cannot be seen");
    return nullptr;
}

}  // namespace

TEST_CASE("a swapchain on a layer acquires, renders and presents") {
    const auto layer = make_layer();
    const rhi::SwapchainDesc desc{.native_layer = layer.get(), .width = 128, .height = 64, .vsync = false};
    const auto swapchain = ok(device().create_swapchain(desc));
    CHECK(errors(device().present(swapchain)).front().code == ErrorCode::conflict);
    for (std::uint64_t frame = 1; frame <= 4; ++frame) {
        const rhi::TextureHandle image = ok(device().acquire(swapchain));
        CHECK(errors(device().present(swapchain)).front().message.contains("not present"));
        CHECK(!rejected([&](rhi::CommandList& c) { draw(c, image, 128, 64, 1); }).empty());
        CHECK(ok(device().acquire(swapchain)) == image);  // the frame failed, so the image is still good
        run([&](rhi::CommandList& c) {
            c.barrier(image, Use::none, Use::color_target);
            c.begin_rendering({.colors = {{.texture = image, .clear = {1, 0, 0, 1}}}});
            c.end_rendering();
            c.barrier(image, Use::color_target, Use::present);
        });
        CHECK(errors(device().acquire(swapchain)).front().code == ErrorCode::conflict);
        CHECK(errors(device().configure_swapchain(swapchain, desc)).front().code == ErrorCode::conflict);
        CHECK(ok(device().present(swapchain)) == frame);
        CHECK(errors(device().texture_descriptor(image)).front().code == ErrorCode::not_found);  // gone after present
    }
    // An unused image does not stand in the way of a new size.
    for (std::uint32_t width = 100; width < 105; ++width) {
        ok(device().acquire(swapchain));
        rhi::SwapchainDesc other = desc;
        other.width = width;
        ok(device().configure_swapchain(swapchain, other));
        const rhi::TextureHandle image = ok(device().acquire(swapchain));
        CHECK(rejected([&](rhi::CommandList& c) { draw(c, image, width, 64, 1); }).size() == 1);
        run([&](rhi::CommandList& c) { c.barrier(image, Use::none, Use::present); });
        ok(device().present(swapchain));
    }
}

TEST_CASE("a layer has one swapchain at a time, and the next one works like the first") {
    const auto layer = make_layer();
    const rhi::SwapchainDesc desc{.native_layer = layer.get(), .width = 128, .height = 64, .vsync = false};
    for (int i = 0; i < 2; ++i) {
        const auto swapchain = ok(device().create_swapchain(desc));
        CHECK(errors(device().create_swapchain(desc)).front().code == ErrorCode::conflict);
        for (int frame = 0; frame < 6; ++frame) {
            const rhi::TextureHandle image = ok(device().acquire(swapchain));
            run([&](rhi::CommandList& c) {
                c.barrier(image, Use::none, Use::color_target);
                c.begin_rendering({.colors = {{.texture = image, .clear = {1, 0, 0, 1}}}});
                c.end_rendering();
                c.barrier(image, Use::color_target, Use::present);
            });
            ok(device().present(swapchain));
        }
    }
}

TEST_CASE("swapchains reject what they cannot show") {
    const auto layer = make_layer(), other = make_layer();
    const rhi::SwapchainDesc good{.native_layer = layer.get(), .width = 8, .height = 8, .vsync = false};
    const auto path = [&](auto change) {
        rhi::SwapchainDesc d = good;
        change(d);
        return errors(device().create_swapchain(d)).front().path;
    };
    CHECK(path([](auto& d) { d.native_layer = nullptr; }) == "native_layer");
    CHECK(path([](auto& d) { d.height = 0; }) == "width");
    CHECK(path([](auto& d) { d.format = rhi::Format::rgba8_unorm; }) == "format");
    CHECK(path([](auto& d) { d.hdr = true; }) == "format");
    CHECK(path([](auto& d) { d.frame_latency = 0; }) == "frame_latency");
    CHECK(path([](auto& d) { d.frame_latency = 3; }) == "frame_latency");
    const auto swapchain = ok(device().create_swapchain(good));
    rhi::SwapchainDesc moved = good;
    moved.native_layer = other.get();
    CHECK(errors(device().configure_swapchain(swapchain, moved)).front().path == "native_layer");
}

TEST_CASE("windows run at the rate of their display, and survive resizing, hiding, moving and HDR") {
    const auto all = screens();
    if (all.empty()) MESSAGE("SKIPPED: no display");
    std::vector<double> rates;
    for (const Screen& s : all) rates.push_back(s.hz);
    const auto usable = displays_for_windows(rates);
    for (std::size_t k = 0; k < usable.size(); ++k) {
        const std::size_t i = usable[k];
        CAPTURE(all[i].name);
        const double hz = all[i].hz;
        const auto window = visible_window(i);
        if (!window) continue;
        const rhi::SwapchainDesc sdr{.format = rhi::Format::bgra8_unorm};
        Shown shown(*window, sdr);
        if (!kD3D12) CHECK(window->layer_colors() == "kCGColorSpaceSRGB");
        REQUIRE(shown.resumes());
        const double rate = shown.rate(0.7);
        CHECK(rate < hz * 1.1);
        CHECK(rate > hz * 0.5);  // other programs may keep the GPU busy

        // Resizing on every frame, as when an edge is dragged.
        int images = 0;
        for (int step = 0; step < 20; ++step) {
            window->resize(300 + step * 11, 200 + step * 7);
            window->events();
            shown.configure(sdr);
            images += shown.frame();
        }
        CHECK(images > 10);

        window->minimise();
        const auto start = Clock::now();
        while (shown.frame() && seconds_since(start) < 3) {}
        CHECK(seconds_since(start) < 3);
        const auto wait = Clock::now();
        CHECK(!shown.frame());
        CHECK(seconds_since(wait) < 0.3);  // not a second, as a layer would
        CHECK(shown.rate(0.3) == 0);
        window->restore();
        CHECK(shown.resumes());
        window->hide();
        window->show();
        CHECK(shown.resumes());

        double half = 0, free_running = 0;
        rhi::SwapchainDesc d = sdr;
        d.max_fps = static_cast<std::uint32_t>(hz / 2 + 0.5);
        shown.configure(d);
        if (shown.resumes()) half = shown.rate(0.7);
        CHECK(half < hz * 0.6);
        CHECK(half > hz * 0.25);
        d = sdr;
        d.vsync = false;
        shown.configure(d);
        if (shown.resumes()) free_running = shown.rate(0.5);
        MESSAGE(all[i].name, " at ", hz, " Hz: ", rate, " fps, limited to half: ", half, ", without vsync: ", free_running, ", headroom ", all[i].headroom);

        const std::pair<rhi::SwapchainDesc, std::string> looks[]{
            {{.format = rhi::Format::rgba16_float, .hdr = true}, "kCGColorSpaceExtendedLinearSRGB EDR"},
            {{.format = rhi::Format::rgb10a2_unorm, .hdr = true}, "kCGColorSpaceITUR_2100_PQ EDR"},
            {{.format = rhi::Format::rgba16_float}, "kCGColorSpaceExtendedLinearSRGB"},
            {{.format = rhi::Format::bgra8_srgb}, "kCGColorSpaceSRGB"}};
        for (const auto& [look, colors] : looks) {
            if (kD3D12 && look.hdr) {
                CHECK(errors(device().configure_swapchain(shown.swapchain, shown.fill(look))).front().code == ErrorCode::capability_missing);
                continue;
            }
            shown.configure(look);
            if (!kD3D12) CHECK(window->layer_colors() == colors);
            CHECK(shown.resumes());
            for (int n = 0; n < 5; ++n) shown.frame();
        }

        if (usable.size() < 2) MESSAGE("SKIPPED: moving to another display. Tests stay off the main one, unless AETHER_TEST_MAIN_DISPLAY=1");
        else {
            const std::size_t next = usable[(k + 1) % usable.size()];
            window->move_to(next);
            for (int n = 0; n < 20; ++n) shown.frame();
            shown.configure(sdr);  // the scale may differ
            CHECK(window->screen() == next);
            CHECK(shown.resumes());
            const double there = shown.rate(0.7);
            CHECK(there < all[next].hz * 1.1);
            CHECK(there > all[next].hz * 0.5);
            MESSAGE("moved to ", all[next].name, " at ", all[next].hz, " Hz: ", there, " fps");
        }

        std::uint64_t last = 0;
        int seen = 0;
        for (const rhi::PresentTiming& t : ok(device().present_timings(shown.swapchain))) {
            CHECK(t.frame > last);
            last = t.frame;
            seen += t.shown.has_value();
            CHECK(t.shown.value_or(t.acquired + 1) > t.acquired);
        }
        CHECK(last > 0);
        MESSAGE("presents reported as shown: ", seen);
    }
}
