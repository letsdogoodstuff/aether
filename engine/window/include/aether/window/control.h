#pragma once

// What commands can ask of the window that shows the engine's scene. Thread-safe.

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "aether/render/renderer.h"
#include "aether/window/pace.h"
#include "aether/window/window.h"

namespace aether::window {

struct Status {
    Size pixels{};      // of the window, and of the pictures: the renderer draws at full size
    Display display{};
    bool visible = false, focused = false, fullscreen = false;
    bool idle = false;  // nothing changes, so nothing is drawn
    bool flying = false;  // the camera was flown away from the scene's
    render::RenderCamera camera{};
    render::Settings settings{};
    std::uint64_t pictures = 0;  // drawn since the start
    std::uint64_t not_shown = 0;  // of those, dropped by the system
    std::optional<double> first_picture;  // seconds after start_time
    Pace pace{};        // of the last second in which it drew
    bool display_times = false;  // `pace` is from when the display showed pictures, else from when they were begun
    double gpu_ms = 0;  // median of the same second
    std::optional<double> input_ms;  // median from an input event to the display showing its effect
    std::optional<double> edit_ms;   // the same from a change of the scene
    std::string problem;  // why nothing is drawn, if it should be
};

struct Change {
    std::optional<Size> pixels{};
    std::optional<bool> fullscreen{};
    std::optional<std::uint32_t> display{};
    std::optional<render::RenderCamera> camera{};  // fly there
    bool scene_camera = false;  // back to the scene's own
};

struct RecordDesc {
    std::filesystem::path path{};  // .mp4; empty: only measure, which costs the renderer nothing
    double seconds = 5;
    double fps = 60;  // expected, for the bit rate
    // The view at a time since the start; empty: whatever the window shows.
    std::function<render::RenderCamera(double, const render::RenderScene&)> camera{};
    std::shared_ptr<const std::atomic<bool>> cancelled{};
};
struct Recording {
    std::uint64_t pictures = 0;      // in the file, or measured if there is none
    std::uint64_t not_shown = 0;     // drawn, but dropped by the system; not in the file
    std::uint64_t not_encoded = 0;   // shown, but the encoder was behind
    Pace pace{};
    bool display_times = false;      // see Status
    std::vector<double> frame_ms{}, gpu_ms{}, encode_ms{}, input_ms{};  // frame_ms: the intervals, in order
    Size pixels{};
    Display display{};
    bool fullscreen = false;
    std::string gpu;
    render::Settings settings{};
    render::Shadows shadows{};
    float first_ev100 = 0, last_ev100 = 0;
    std::uint64_t first_revision = 0, last_revision = 0;
};

class Control {
public:
    virtual ~Control() = default;
    virtual Status status() const = 0;
    // `done` is called once, on the window's thread, or on the caller's if the window is gone.
    virtual void change(Change change, std::function<void(Result<Status>)> done) = 0;
    virtual void record(RecordDesc desc, std::function<void(Result<Recording>)> done) = 0;
};

}  // namespace aether::window
