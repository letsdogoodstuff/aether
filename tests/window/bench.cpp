// Measurements of a scene, run by hand in a release build:
//   window_bench free  <project> <scene> [width height seconds radiance]  how fast it is drawn when no display paces it
//   window_bench input <project> <scene> [width height seconds radiance]  from a key event to the display, in a window
//   window_bench each  <project> <scene> [width height seconds radiance max_fps even]  the times of each picture, as CSV
// The window's even pace is off unless asked for, since it holds back what is measured here.
#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <thread>

#include "aether/core/json.h"
#include "aether/nexus/engine.h"
#include "aether/render/live_scene.h"
#include "aether/window/viewer.h"

using namespace aether;

namespace {

int free_running(const render::LiveScene::View& view, std::uint32_t width, std::uint32_t height, double seconds) {
    const render::RenderCamera* const camera = view.scene->default_camera();
    auto device = rhi::Device::create();
    if (!device) return 1;
    auto renderer = render::Renderer::create(*device, {.shaders = AETHER_SHADER_DIR});
    if (!renderer) return std::fprintf(stderr, "%s\n", renderer.error().front().message.c_str()), 1;
    render::LiveRequest request{.scene = view.scene, .camera = *camera, .width = width, .height = height, .ev100 = 14.0f, .settings = view.settings};
    std::vector<double> times, gpu;
    const auto x = camera->transform.m[12];
    for (const double start = window::Window::now(); times.empty() || times.back() < seconds + 1;) {
        const double now = window::Window::now() - start;
        request.camera.transform.m[12] = x + static_cast<float>(now) * 0.2f;  // so that nothing can be reused
        auto r = (*renderer)->live(request);
        if (!r) return std::fprintf(stderr, "%s\n", r.error().front().message.c_str()), 1;
        times.push_back(window::Window::now() - start);
        if (now > 1) gpu.insert(gpu.end(), r->gpu_ms.begin(), r->gpu_ms.end());
    }
    std::erase_if(times, [](double t) { return t < 1; });  // pipelines and buffers are made in the first second
    const window::Pace p = window::pace_of(times);
    std::printf("%s, %ux%u drawn, %s mode, no display: %.1f pictures/s (%zu in %.1f s), GPU median %.2f ms\n", device->name().c_str(), width, height,
                std::string(render::to_string(request.settings.mode)).c_str(), p.fps, p.intervals, p.seconds, window::percentile(gpu, 0.5));
    return 0;
}

// Key events are made here and carry the time at which they were put into SDL's queue. What a keyboard, its driver and
// the system add before that is not in the numbers, nor is the time the display takes to change its pixels.
int from_key_to_display(const std::shared_ptr<render::LiveScene>& live, Logger& log, std::uint32_t width, std::uint32_t height, double seconds) {
    const char* const display = std::getenv("AETHER_TEST_DISPLAY");
    auto viewer = window::Viewer::create({.window = {.pixels = {width, height}, .display = display ? std::optional(static_cast<std::uint32_t>(std::atoi(display))) : std::nullopt, .focus = false},
                                          .even_pace = false, .shaders = AETHER_SHADER_DIR}, live, log);
    if (!viewer) return std::fprintf(stderr, "%s\n", viewer.error().front().message.c_str()), 1;
    std::promise<Result<window::Recording>> promise;
    std::atomic<bool> done = false;
    std::thread hand([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        (*viewer)->record({.seconds = seconds}, [&](Result<window::Recording> r) {
            promise.set_value(std::move(r));
            done = true;
        });
        // Forwards and back, at times that have nothing to do with those of the display.
        for (int i = 0; !done; ++i) {
            SDL_Event e{};
            e.type = i % 2 == 0 ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            e.key.timestamp = SDL_GetTicksNS();
            e.key.scancode = i % 4 < 2 ? SDL_SCANCODE_W : SDL_SCANCODE_S;
            e.key.down = i % 2 == 0;
            SDL_PushEvent(&e);
            std::this_thread::sleep_for(std::chrono::microseconds(61'300 + i * 7919 % 23'000));
        }
        (*viewer)->stop();
    });
    const auto ran = (*viewer)->run();
    hand.join();
    const auto r = promise.get_future().get();
    if (!ran || !r) return std::fprintf(stderr, "%s\n", r ? "the window failed" : r.error().front().message.c_str()), 1;
    std::printf("%s, %ux%u drawn and shown, %s mode, even pace off, %s at %.0f Hz: %zu key events, to the display median %.1f ms, p95 %.1f, max %.1f; %.1f fps, 1%% low %.1f, %s\n", r->gpu.c_str(), r->pixels.width,
                r->pixels.height, std::string(render::to_string(r->settings.mode)).c_str(), r->display.name.c_str(), r->display.hz, r->input_ms.size(), window::percentile(r->input_ms, 0.5),
                window::percentile(r->input_ms, 0.95), window::percentile(r->input_ms, 1), r->pace.fps, r->pace.low_1_fps, r->display_times ? "display times" : "NO display times");
    return 0;
}

// Prints each picture of a flight around the scene: when it was begun, how long it waited for the display, what the CPU and
// the GPU took, and when it was shown.
int each_picture(const std::shared_ptr<render::LiveScene>& live, Logger& log, std::uint32_t width, std::uint32_t height, double seconds, std::uint32_t max_fps, bool even) {
    const char* const display = std::getenv("AETHER_TEST_DISPLAY");
    auto viewer = window::Viewer::create({.window = {.pixels = {width, height}, .display = display ? std::optional(static_cast<std::uint32_t>(std::atoi(display))) : std::nullopt, .focus = false},
                                          .max_fps = max_fps, .even_pace = even, .shaders = AETHER_SHADER_DIR}, live, log);
    if (!viewer) return std::fprintf(stderr, "%s\n", viewer.error().front().message.c_str()), 1;
    std::promise<Result<window::Recording>> promise;
    std::thread hand([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));
        const auto turn = [seconds](double t, const render::RenderScene& scene) {
            render::RenderCamera c = *scene.default_camera();
            const auto a = static_cast<float>(t / seconds * 1.0);
            const Mat4 m = c.transform;
            // About the vertical axis through the middle of the scene.
            for (const std::size_t i : {0u, 4u, 8u, 12u}) {
                c.transform.m[i] = m.m[i] * std::cos(a) + m.m[i + 2] * std::sin(a);
                c.transform.m[i + 2] = m.m[i + 2] * std::cos(a) - m.m[i] * std::sin(a);
            }
            return c;
        };
        (*viewer)->record({.seconds = seconds, .camera = turn}, [&](Result<window::Recording> r) { promise.set_value(std::move(r)); (*viewer)->stop(); });
    });
    const auto ran = (*viewer)->run();
    hand.join();
    const auto r = promise.get_future().get();
    if (!ran || !r) return std::fprintf(stderr, "%s\n", r ? "the window failed" : r.error().front().message.c_str()), 1;
    std::printf("# %s, %ux%u drawn and shown, %s mode, %s at %.0f Hz, max_fps %u, even pace %s, %.1f fps, 1%% low %.1f, %llu not shown, %s\nbegun,waited_ms,cpu_ms,gpu_ms,refreshes,shown\n", r->gpu.c_str(), r->pixels.width, r->pixels.height,
                std::string(render::to_string(r->settings.mode)).c_str(), r->display.name.c_str(), r->display.hz, r->max_fps, r->even_pace ? "on" : "off", r->pace.fps, r->pace.low_1_fps, static_cast<unsigned long long>(r->not_shown),
                r->display_times ? "display times" : "NO display times");
    for (const auto& p : r->all) std::printf("%.6f,%.3f,%.3f,%.3f,%u,%.6f\n", p.begun, p.waited_ms, p.cpu_ms, p.gpu_ms, p.refreshes, p.shown.value_or(-1));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return std::fprintf(stderr, "window_bench free|input|each <project> <scene> [width height seconds radiance max_fps even]\n"), 2;
    const auto arg = [&](int i, double otherwise) { return argc > i ? std::atof(argv[i]) : otherwise; };
    const auto width = static_cast<std::uint32_t>(arg(4, 1920)), height = static_cast<std::uint32_t>(arg(5, 1080));
    // It may hold the lock for heavy work, so it must end even if the display asks for nothing.
    std::thread([limit = arg(6, 10) + 60] {
        std::this_thread::sleep_for(std::chrono::duration<double>(limit));
        std::fprintf(stderr, "window_bench: not done after %.0f s, giving up\n", limit);
        std::_Exit(3);
    }).detach();
    nexus::Engine engine({.project = argv[2]});
    const auto live = engine.live_scene();
    const auto watching = render::LiveScene::watch(live);
    const Json loaded = engine.handle(0, Json(Json::Object{{"id", 0}, {"cmd", "scene.load"}, {"args", Json(Json::Object{{"path", argv[3]}})}}));
    engine.advance(std::chrono::steady_clock::now());
    auto view = live->get();
    if (!view.scene || !view.scene->default_camera()) return std::fprintf(stderr, "no scene with a camera: %s\n", write_json(loaded).c_str()), 1;
    if (arg(7, 0) != 0) view.settings.mode = render::Mode::radiance;
    if (std::string_view(argv[1]) == "free") return free_running(view, width, height, arg(6, 5));
    live->set(view);
    if (std::string_view(argv[1]) == "each") return each_picture(live, engine.log(), width, height, arg(6, 10), static_cast<std::uint32_t>(arg(8, 0)), arg(9, 0) != 0);
    return from_key_to_display(live, engine.log(), width, height, arg(6, 10));
}
