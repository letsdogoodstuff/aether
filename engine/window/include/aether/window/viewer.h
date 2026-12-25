#pragma once

#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>

#include "aether/core/log.h"
#include "aether/render/live_scene.h"
#include "aether/rhi/device.h"
#include "aether/ui/overlay.h"
#include "aether/window/control.h"

namespace aether::input { class Devices; }
namespace aether::ui { struct Node; }

namespace aether::window {

// What a game shows while the renderer has nothing to show yet: a screen of its own, or else its picture, or else its
// name; and a sign that moves.
struct Loading {
    std::string name;
    std::shared_ptr<const ui::Pixels> image{};  // fitted into the window
    // A tree as a script's ui() makes it, with the pictures that it shows by their `src`. Nothing in it can be pressed.
    std::shared_ptr<const ui::Node> screen{};
    std::map<std::string, std::shared_ptr<const ui::Pixels>, std::less<>> screen_images{};
    std::array<float, 3> ground{0.07f, 0.075f, 0.09f};  // as the display shows it
};

struct ViewerDesc {
    WindowDesc window{};
    bool fullscreen = false;
    bool vsync = true;
    std::uint32_t max_fps = 0;  // with vsync; 0: as fast as the display. It rounds this to a rate it can keep evenly
    // When pictures steadily need longer than one refresh of the display, show each for two (or three, ...), which looks
    // better than one and two in turn, but is a lower rate. Not for measuring how fast the engine is. Needs vsync.
    bool even_pace = true;
    std::filesystem::path shaders;  // directory with the compiled packages
    rhi::ReadyPipelines ready{};    // compiled when the game was exported
    std::string title = "Aether";   // measurements are added to it
    bool measurements = true;       // false: the title stays as it is, as in a game
    // Asked for with M or the upper button of a gamepad. Runs on the window's thread and must not wait. Whoever owns the
    // scene's settings is to change them, so that everybody sees the same; empty: neither does anything.
    std::function<void(render::Mode)> choose_mode{};
    // Where the game's input goes while it is played (input->active()): keys and gamepads do; a click in the window
    // captures the mouse, which then turns, and Escape frees it. Meanwhile there is no flying. Empty: never.
    std::shared_ptr<input::Devices> input{};
    // With it the window shows at once and stays responsive: the renderer is made and draws unseen on another thread
    // until everything of the world is in its picture, and again for a new world that takes over half a second. A change
    // to radiance mode goes on in the old mode until the new one is ready.
    std::optional<Loading> loading{};
    std::chrono::system_clock::time_point start_time = std::chrono::system_clock::now();  // for Status::first_picture
};

// Shows a LiveScene in a window until it is closed. Draws only while something changes, or the picture still improves.
// The scene's camera is followed until the user takes over (see FlyCamera; Home goes back to it, F switches full
// screen, M the render mode). Flying does not change the scene.
class Viewer final : public Control {
public:
    // On the main thread, as run() and the destructor. The scene must not change any more when that runs.
    static Result<std::unique_ptr<Viewer>> create(const ViewerDesc& desc, std::shared_ptr<render::LiveScene> scene, Logger& log);
    ~Viewer() override;

    // Until the window is closed or stop() is called. If the GPU fails, the window goes on with a new device, once: this fails
    // if that one does not last ten seconds, or if there is none.
    Result<void> run();
    void stop();         // from any thread

    Status status() const override;
    void change(Change change, std::function<void(Result<Status>)> done) override;
    void record(RecordDesc desc, std::function<void(Result<Recording>)> done) override;
    void measure(std::uint32_t pictures, std::shared_ptr<const std::atomic<bool>> cancelled, std::function<void(Result<PassTimes>)> done) override;

    // Window::choose_file from any thread. One dialog at a time; the mouse is let go first.
    void choose_file(std::string kind, std::string endings, std::function<void(Result<std::optional<std::filesystem::path>>)> done);

    Window& window();  // for tests

    struct Impl;

private:
    explicit Viewer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::window
