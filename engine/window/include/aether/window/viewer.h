#pragma once

#include <chrono>
#include <memory>

#include "aether/core/log.h"
#include "aether/render/live_scene.h"
#include "aether/window/control.h"

namespace aether::window {

struct ViewerDesc {
    WindowDesc window{};
    bool fullscreen = false;
    bool vsync = true;
    std::filesystem::path shaders;  // directory with the compiled packages
    std::string title = "Aether";   // measurements are added to it
    std::chrono::system_clock::time_point start_time = std::chrono::system_clock::now();  // for Status::first_picture
};

// Shows a LiveScene in a window until it is closed. Draws only while something changes, or the picture still improves.
// The scene's camera is followed until the user takes over (see FlyCamera; Home goes back to it, F switches full
// screen). Flying does not change the scene.
class Viewer final : public Control {
public:
    // On the main thread, as run() and the destructor. The scene must not change any more when that runs.
    static Result<std::unique_ptr<Viewer>> create(const ViewerDesc& desc, std::shared_ptr<render::LiveScene> scene, Logger& log);
    ~Viewer() override;

    Result<void> run();  // until the window is closed or stop() is called
    void stop();         // from any thread

    Status status() const override;
    void change(Change change, std::function<void(Result<Status>)> done) override;
    void record(RecordDesc desc, std::function<void(Result<Recording>)> done) override;

    Window& window();  // for tests

    struct Impl;

private:
    explicit Viewer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::window
