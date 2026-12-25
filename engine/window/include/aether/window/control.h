#pragma once

// What commands can ask of the window that shows the engine's scene. Thread-safe.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "aether/render/renderer.h"
#include "aether/window/pace.h"
#include "aether/window/window.h"

namespace aether::window {

// What sets the rate.
enum class Limit { none, max_fps, even_pace };  // none: the display, or how long the pictures take
constexpr std::string_view to_string(Limit l) { return l == Limit::none ? "none" : l == Limit::max_fps ? "max_fps" : "even_pace"; }

// Of a recording that was asked for. Its file is set up and finished beside the pictures, which go on meanwhile.
enum class RecordingState { none, starting, recording, finishing };  // starting: until its first picture was shown
constexpr std::string_view to_string(RecordingState s) {
    return s == RecordingState::none ? "none" : s == RecordingState::starting ? "starting" : s == RecordingState::recording ? "recording" : "finishing";
}

struct Status {
    Size pixels{};      // of the window, and of the pictures shown; render::drawn_size says how many are drawn
    Display display{};
    bool visible = false, focused = false, fullscreen = false;
    std::pair<int, int> position{};  // of the window: Window::position
    bool idle = false;  // nothing changes, so nothing is drawn
    bool flying = false;  // the camera was flown away from the scene's
    render::RenderCamera camera{};
    render::Settings settings{};
    render::Upscaler upscaler{};  // of the last picture
    std::string upscaler_problem;  // why our own upscaler stands in for MetalFX; empty if nothing is wrong
    // The world's picture is on the screen, with all in it that the world named when it was new. False while a loading
    // picture is shown or a new world is awaited.
    bool ready = false;
    std::uint64_t pictures = 0;  // drawn since the start
    std::uint64_t not_shown = 0;  // of those, dropped by the system
    std::optional<double> first_picture;  // seconds after start_time
    std::uint32_t max_fps = 0;  // asked for; 0: as fast as the display
    bool even_pace = true;      // asked for: see ViewerDesc
    std::uint32_t refreshes = 1;  // of the display that each picture is to stay for, because of even_pace
    std::uint32_t latency = 1;    // 2: pictures are begun a frame earlier, because of even_pace (see EvenPace)
    double to_done_ms = 0;        // from the start of a picture until the GPU was done, 95th percentile; 0: not known
    Limit limit = Limit::none;
    double needed_ms = 0;       // for a picture on the CPU or the GPU, whichever took longer: median of the last second
    Pace pace{};        // of the last second in which it drew
    bool display_times = false;  // `pace` is from when the display showed pictures, else from when they were begun
    double gpu_ms = 0;  // median of the same second
    std::optional<double> input_ms;  // median from an input event to the display showing its effect
    std::optional<double> edit_ms;   // the same from a change of the scene
    std::string problem;  // why nothing is drawn, if it should be
    render::DeviceLosses losses{};
    RecordingState recording = RecordingState::none;
    std::optional<std::chrono::system_clock::time_point> recording_began{};  // see Recording::began
};

struct Change {
    std::optional<Size> pixels{};
    std::optional<bool> fullscreen{};
    std::optional<std::uint32_t> display{};
    std::optional<std::uint32_t> max_fps{};  // 0: as fast as the display
    std::optional<bool> even_pace{};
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
    // What the file is to sound like: appends to `stereo` (48 kHz, left and right in turn) what comes next of the sound
    // that began at `origin`, up to about `until` seconds after it; with `last`, all of it up to exactly there. Called on
    // the window's thread. Empty: a file without sound.
    std::function<void(std::chrono::steady_clock::time_point origin, double until, bool last, std::vector<std::int16_t>& stereo)> sound{};
};
struct Recording {
    struct Picture {  // times in seconds from the start of the recording
        double begun = 0;                 // when the system had an image for it
        std::optional<double> shown{};    // empty: the system did not show it, or does not say
        double waited_ms = 0, cpu_ms = 0, gpu_ms = 0;  // for the image; from then until all was submitted; on the GPU
        std::uint32_t refreshes = 1;      // as in Status, when it was begun
        std::uint32_t latency = 1;        // as in Status, when it was begun
        double to_done_ms = 0;            // from then until the GPU was done; 0: not known
    };
    struct Switch {
        double time = 0;
        render::Settings settings{};
        render::Shadows shadows{};
    };
    std::chrono::system_clock::time_point began{};  // when its first picture was shown, or begun if the display does not say
    double waited = 0;               // seconds from the call until then
    std::uint64_t pictures = 0;      // in the file, or measured if there is none
    bool sound = false;              // the file has a sound track
    std::uint64_t not_shown = 0;     // drawn, but dropped by the system; not in the file
    std::uint64_t not_encoded = 0;   // shown, but the encoder was behind
    Pace pace{};
    bool display_times = false;      // see Status
    std::vector<double> frame_ms{}, gpu_ms{}, encode_ms{}, input_ms{};  // frame_ms: the intervals, in order
    Size pixels{};
    Display display{};
    bool fullscreen = false;
    std::uint32_t max_fps = 0;
    bool even_pace = true;
    std::string gpu;
    render::Settings settings{};  // at the start
    render::Upscaler upscaler{};
    std::string upscaler_problem{};  // as in Status, the last one meanwhile
    render::Shadows shadows{};
    std::vector<Switch> switches{};  // of the settings, meanwhile
    std::vector<Picture> all{};      // drawn, in order
    float first_ev100 = 0, last_ev100 = 0;
    std::uint64_t first_revision = 0, last_revision = 0;
};

// What the GPU did for some pictures, each as the window showed it.
struct PassTimes {
    std::vector<double> gpu_ms{};            // of each picture, until its last pass ended
    std::vector<render::PassTime> passes{};  // in the order they ran; a picture without the pass counts as 0 ms
};

class Control {
public:
    virtual ~Control() = default;
    virtual Status status() const = 0;
    // `done` is called once, on the window's thread, or on the caller's if the window is gone.
    virtual void change(Change change, std::function<void(Result<Status>)> done) = 0;
    virtual void record(RecordDesc desc, std::function<void(Result<Recording>)> done) = 0;
    // The time of every pass over the next `pictures`. The window draws until it has them, also if nothing changes. Costs nothing
    // while nobody asks.
    virtual void measure(std::uint32_t pictures, std::shared_ptr<const std::atomic<bool>> cancelled, std::function<void(Result<PassTimes>)> done) = 0;
};

}  // namespace aether::window
