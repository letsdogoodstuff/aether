#include "aether/window/viewer.h"

#include "aether/core/json.h"
#include "aether/platform/process.h"
#include "aether/render/loading.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <format>
#include <ranges>
#include <thread>

#include "aether/input/input.h"
#include "aether/render/framing.h"
#include "aether/ui/ui.h"
#include "aether/video/video_writer.h"
#include "aether/window/fly_camera.h"

namespace aether::window {
namespace {

constexpr std::size_t kMaxQueued = 8;  // pictures waiting for the encoder: 64 MB at 1080p
constexpr int kWarmUp = 8;             // pictures drawn before a recording's clock starts

// Encodes on a thread of its own, which also sets the file up and finishes it: the system takes a quarter of a second for the
// first, and was seen to take more than one. The window's thread asks how far it is and never waits, but for the destructor.
class Encoder {
public:
    explicit Encoder(video::VideoWriter::Desc desc) : desc_(std::move(desc)), thread_([this] { run(); }) {}
    ~Encoder() {
        drop();
        thread_.join();
    }
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;

    bool ready() const { return ready_; }  // takes pictures
    bool over() const { return over_; }    // nothing more happens: the file is there, or it failed, or was dropped

    // False if it is too far behind. What it takes of `sound` it empties; the rest waits for the next picture.
    bool add(render::LivePicture picture, double seconds, std::vector<std::int16_t>& sound) {
        const std::lock_guard lock(mutex_);
        if (queue_.size() >= kMaxQueued) return false;
        queue_.push_back({std::move(picture), seconds, std::exchange(sound, {})});
        wake_.notify_one();
        return true;
    }
    // The last picture ends at `seconds`. The file is there when it is over.
    void finish(double seconds, std::vector<std::int16_t> sound) {
        const std::lock_guard lock(mutex_);
        end_ = End{seconds, std::move(sound)};
        wake_.notify_one();
    }
    // Leaves no file, unless it was over.
    void drop() {
        const std::lock_guard lock(mutex_);
        dropped_ = true;
        wake_.notify_one();
    }
    // When it is over.
    Result<void> result() { return std::move(result_); }
    std::vector<double> take_ms() { return std::move(ms_); }

private:
    void run() {
        result_ = write();
        over_ = true;
    }
    Result<void> write() {
        auto made = video::VideoWriter::create(desc_);
        if (!made) return fail(std::move(made.error()));
        const std::unique_ptr<video::VideoWriter> writer = std::move(*made);
        ready_ = true;
        Result<void> good;
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return dropped_ || end_ || !queue_.empty(); });
            if (dropped_) {
                queue_.clear();
                return {};
            }
            if (queue_.empty()) break;
            // Kept in the queue until it is written, so that the limit counts it.
            const auto& [picture, seconds, sound] = queue_.front();
            lock.unlock();
            const double begin = Window::now();
            if (good) good = writer->add(picture.rgba, picture.pitch, seconds);
            if (good && !sound.empty()) good = writer->add_sound(sound);
            ms_.push_back((Window::now() - begin) * 1000);
            lock.lock();
            queue_.pop_front();
        }
        const End end = std::move(*end_);
        lock.unlock();
        if (good && !end.sound.empty()) good = writer->add_sound(end.sound);
        if (!good) return good;
        return writer->finish(end.seconds);
    }

    const video::VideoWriter::Desc desc_;
    std::atomic<bool> ready_ = false, over_ = false;
    Result<void> result_;     // these two are the thread's until it is over
    std::vector<double> ms_;
    std::mutex mutex_;
    std::condition_variable wake_;
    struct Queued {
        render::LivePicture picture;
        double seconds = 0;
        std::vector<std::int16_t> sound;
    };
    std::deque<Queued> queue_;
    struct End {
        double seconds = 0;
        std::vector<std::int16_t> sound;
    };
    std::optional<End> end_;
    bool dropped_ = false;
    std::thread thread_;
};

struct Measuring {  // the passes of pictures
    std::uint32_t pictures = 0;  // still to be drawn
    std::uint32_t wanted = 0;    // in the answer
    std::uint32_t spare = 60;    // to be drawn at most instead of some that have no time
    std::shared_ptr<const std::atomic<bool>> cancelled;
    std::function<void(Result<PassTimes>)> done;
    std::deque<rhi::Submission> drawn{};  // not yet read
    std::vector<double> gpu_ms{};
    std::vector<std::pair<std::string, std::vector<double>>> passes{};
    double last = Window::now();  // when its last picture was drawn
};

struct FileWanted {
    std::string kind, endings;
    std::function<void(Result<std::optional<std::filesystem::path>>)> done;
};

struct Task {
    std::optional<Change> change;
    std::function<void(Result<Status>)> changed;
    std::optional<RecordDesc> record;
    std::function<void(Result<Recording>)> recorded;
    std::optional<Measuring> measure{};
    std::optional<FileWanted> file{};
    double asked = Window::now();
    void refuse(Error error) {
        if (changed) changed(fail(error));
        if (recorded) recorded(fail(error));
        if (measure) measure->done(fail(error));
        if (file) file->done(fail(error));
    }
};

// A picture that was drawn and presented, until its fate is known.
struct Drawn {
    std::uint64_t present = 0;
    rhi::Submission done{};
    double begun = 0;                 // Window::now() when its image was acquired
    double waited = 0, cpu = 0;       // seconds: for the image, and from then until it was submitted
    std::uint32_t refreshes = 1;      // that it is to stay
    std::uint32_t latency = 1;
    double to_done_ms = 0;
    std::optional<double> input, edit;  // the oldest event and the oldest edit of the scene that it is the first to show
    std::optional<double> shown;
    bool known = false;               // the display has reported, or never will
};

constexpr double kStalled = 5;  // seconds without a picture that end a recording
constexpr double kDeviceLasts = 10;  // seconds that a device has to last to be replaced when it is lost, if it replaced one itself

constexpr double kReports = 0.3;  // seconds after a recording's last picture that the display has to report on it

struct Running {  // a recording
    RecordDesc desc;
    std::function<void(Result<Recording>)> done;
    double asked = 0;
    // The window draws in all of them, its own view in all but `taking`.
    enum class Phase { starting, taking, reporting, writing } phase = Phase::starting;  // for the encoder; pictures; what became of the last ones; the file
    std::unique_ptr<Encoder> encoder;  // null: only measuring, or an earlier one is not over yet
    Recording result;
    int warm_up = kWarmUp;             // still to be drawn
    std::optional<double> start;       // of the first picture after warming up, when begun
    std::deque<Drawn> drawn;           // not yet encoded, in order
    std::deque<std::uint64_t> awaited;  // numbers of those that the renderer still has to give back
    std::deque<render::LivePicture> pictures;
    std::vector<double> times;         // of those in the file or left out by the encoder
    std::vector<std::int16_t> sound;   // taken for the file and not yet handed to the encoder
    std::chrono::steady_clock::time_point sound_origin{};
    double sound_lag = 0;              // a tick, if a simulation runs
    double last = 0;                   // when its last picture was drawn
};

constexpr double kBeforeCover = 0.5;   // a new world that is there sooner is waited for with the last picture left up
constexpr double kMostForLight = 1.5;  // seconds of the pictures below at most

// Pictures drawn unseen once all is there, while light spreads and exposure settles. In radiance mode single rays that meet something
// very bright leave places that are wrong: in the vault 5.0 % of the blocks of 8x8 are off by over 15 % at picture 8, 1.7 % at 16.
constexpr int for_light(render::Mode mode) { return mode == render::Mode::radiance ? 16 : 8; }

// A renderer being made ready, unseen, on a thread of its own: it draws into a texture until all of the world is in its
// picture. The thread has the renderer until `done`.
struct Preparing {
    std::unique_ptr<render::Renderer> renderer;
    rhi::Owned<rhi::TextureHandle> target;
    render::LiveRequest request;  // the camera and size; the scene is taken as it is at each picture
    Errors errors;
    std::string missing;  // LiveResult::missing of the first picture
    bool switching = false;  // the window goes on drawing with the renderer it has
    std::atomic<bool> done = false, cancel = false;
    std::optional<platform::DeepThread> thread;

    void run(rhi::Device& device, render::LiveScene& live, const std::filesystem::path& shaders) {
        const auto failed = [this](Errors why) { errors = std::move(why); };
        if (!renderer) {
            auto made = render::Renderer::create(device, {.shaders = shaders});
            if (!made) return failed(std::move(made.error()));
            renderer = std::move(*made);
        }
        std::optional<double> whole;
        int after = 0;
        double last = Window::now();
        request.cut = true;
        while (!cancel) {
            const render::LiveScene::View now = live.get();
            // Everything is then in the first picture, shadows included.
            if (!now.scene || now.waiting || now.scene->awaits) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            const double begun = Window::now();
            request.scene = now.scene;
            const render::Mode mode = request.settings.mode;
            request.settings = now.settings;
            request.settings.mode = mode;
            request.seconds = static_cast<float>(std::clamp(begun - last, 0.0, 0.1));
            last = begun;
            auto drawn = renderer->live(request);
            if (!drawn) return failed(std::move(drawn.error()));
            request.cut = false;
            if (!drawn->missing.empty()) missing = drawn->missing;
            if (auto ok = device.wait(drawn->done); !ok) return failed(std::move(ok.error()));
            if (!drawn->whole) continue;
            if (!whole) whole = Window::now();
            if (++after >= for_light(mode) || drawn->settled || Window::now() - *whole > kMostForLight) return;
        }
    }
};

}  // namespace

struct Viewer::Impl {
    ViewerDesc desc;
    std::shared_ptr<render::LiveScene> live;
    Logger& log;
    std::shared_ptr<void> watching;
    // The renderer and swapchain go before the device, and all of them before the window with its layer.
    std::unique_ptr<Window> window;
    std::optional<rhi::Device> device;
    rhi::Owned<rhi::SwapchainHandle> swapchain;
    std::unique_ptr<render::Renderer> renderer;
    // With desc.loading only.
    std::unique_ptr<render::LoadingScreen> splash;
    ui::Painter splash_painter{&log};
    std::shared_ptr<const ui::Picture> splash_picture;
    std::unique_ptr<Preparing> preparing;
    std::optional<double> awaited_since;  // the world has been a new one that is not all there
    bool radiance_made = false;           // the renderer has drawn in radiance mode
    bool radiance_failed = false;         // and it could not be made to: the old mode stays
    bool covered = false, told_covered = false;
    bool world_hidden = false;            // the loading picture is up for a world that is on its way
    rhi::SwapchainDesc chain;  // its max_fps is what comes of the two below
    std::uint32_t max_fps = 0;
    EvenPace even;
    double hz = 0;             // of the display

    std::atomic<bool> stopping = false;
    std::atomic<double> edited = 0;  // when the scene changed, if no picture has begun since
    FlyCamera fly;
    bool flying = false;
    bool playing = false;  // the keys go to the game
    bool holding = false;  // the mouse is captured for it
    bool in_menu = false;  // something on the screen can be pressed: the mouse is for that
    bool typing = false;   // a field of a screen has the keyboard
    std::uint64_t copies = 0;  // of what fields copied, as many as the system's clipboard has been given
    std::uint8_t held_modifiers = 0;  // a bit each: the scancodes from left control on
    bool held_before = false;  // it was captured when the menu came up, and is again when it goes
    // A file dialog is up; shared with its answer, which may come after the window.
    std::shared_ptr<std::atomic<bool>> choosing = std::make_shared<std::atomic<bool>>(false);
    std::array<float, 6> pad_axes{};
    render::RenderCamera camera;
    std::optional<float> ev100;
    EntityId followed{};
    bool cut = true;

    render::LiveScene::View shown;  // what the last picture was drawn from
    ui::Painter painter{&log};  // of what the scripts show over it
    bool blending = false;          // it showed things between two ticks
    render::Upscaler upscaler{};       // of the last picture
    std::string upscaler_problem;
    bool settled = false, stale = true;
    bool idle = false;
    std::string problem;
    double last_begun = 0, last_title = 0;
    std::optional<double> input;  // the oldest event since the last picture
    std::uint64_t presents = 0;
    std::uint64_t presents_before = 0;  // with devices that were lost; the swapchain counts its own
    render::DeviceLosses losses;
    double device_since = 0;
    std::deque<Drawn> recent;     // the last second of pictures
    std::deque<std::pair<double, double>> gpu, needed;  // when it was reported, milliseconds
    std::deque<double> latencies, edit_latencies;
    bool display_reports = false;
    std::unique_ptr<Running> recording;
    std::vector<Measuring> measuring;
    std::vector<std::unique_ptr<Encoder>> leaving;  // of recordings that ended early; they hold pictures of the device

    mutable std::mutex mutex;
    std::deque<Task> tasks;  // guarded by mutex, as `closed` and `public_status`
    bool closed = false;
    Status public_status;

    Impl(ViewerDesc d, std::shared_ptr<render::LiveScene> scene, Logger& logger) : desc(std::move(d)), live(std::move(scene)), log(logger), max_fps(desc.max_fps) {}
    ~Impl() {
        live->on_change({});
        close();
        leaving.clear();
        stop_preparing();
        renderer.reset();
        splash.reset();
        swapchain = {};
    }

    void say(LogLevel level, const std::string& text) { log.log(level, "window", text); }

    Result<void> open() {
        auto made = Window::create(desc.window);
        if (!made) return fail(std::move(made.error()));
        window = std::move(*made);
        if (desc.fullscreen)
            if (auto ok = window->set_fullscreen(true); !ok) return ok;
        if (auto ok = make_device(); !ok) return ok;
        const Size size = window->pixels();
        if (size != desc.window.pixels && !desc.fullscreen)
            say(LogLevel::warn, std::format("the display has room for {}x{} pixels, not the {}x{} asked for", size.width, size.height, desc.window.pixels.width, desc.window.pixels.height));
        window->on_live_resize([this] { resize(); draw(true); });
        live->on_change([this] {
            double none = 0;
            edited.compare_exchange_strong(none, Window::now());
            window->wake();
        });
        watching = render::LiveScene::watch(live);
        return {};
    }

    // And everything on it.
    Result<void> make_device() {
        leaving.clear();
        stop_preparing();
        renderer.reset();
        splash.reset();
        world_hidden = false;
        swapchain = {};
        device.reset();
        auto gpu_device = rhi::Device::create({.logger = &log, .label = "window", .ready = desc.ready});
        if (!gpu_device) return fail(std::move(gpu_device.error()));
        device.emplace(std::move(*gpu_device));
        const Size size = window->pixels();
        hz = window->display().hz;
        chain = {.native_layer = window->native_layer(), .format = rhi::Format::bgra8_unorm, .width = size.width, .height = size.height, .vsync = desc.vsync, .max_fps = rate(), .frame_latency = even.latency()};
        auto images = device->create_swapchain(chain);
        if (!images) return fail(std::move(images.error()));
        swapchain = std::move(*images);
        device_since = Window::now();
        if (desc.loading) {
            radiance_made = radiance_failed = false;
            splash = std::make_unique<render::LoadingScreen>(*device, desc.shaders);
            if (auto ok = show_loading(); !ok) return ok;
            return {};
        }
        auto drawing = render::Renderer::create(*device, {.shaders = desc.shaders});
        if (!drawing) return fail(std::move(drawing.error()));
        renderer = std::move(*drawing);
        return {};
    }

    // Nothing can be drawn with a lost device, but the scene and the simulation know nothing of it, so the window goes on with
    // a new one. Not again and again: then something is wrong that a new one does not help against.
    Result<void> replace_lost_device() {
        const auto why = device->lost();
        if (!why) return {};
        const bool again = losses.count > 0 && Window::now() - device_since < kDeviceLasts;
        losses = {.count = losses.count + 1, .last = *why, .replaced = false};
        if (recording) end_recording(fail(Error{.code = ErrorCode::device_lost, .message = "the GPU failed during the recording: " + *why, .hint = "Ask again: the window goes on with a new device", .retryable = true}));
        end_measuring({.code = ErrorCode::device_lost, .message = "the GPU failed while its passes were measured: " + *why, .hint = "Ask again: the window goes on with a new device", .retryable = true});
        if (again) return fail(ErrorCode::device_lost, std::format("the GPU failed again within {} seconds, so the window closes. The reason it gave: {}", kDeviceLasts, *why));
        say(LogLevel::error, "the GPU failed, so the window starts it anew. The scene is not affected. The reason it gave: " + *why);
        problem = "the GPU failed and is started anew";
        publish();
        take(window->poll());  // draws the title
        if (auto ok = make_device(); !ok) return ok;
        presents_before = presents;
        recent.clear();
        gpu.clear();
        needed.clear();
        even.reset();
        problem.clear();
        losses.replaced = cut = stale = true;
        last_title = 0;
        say(LogLevel::info, "the window draws again, with a new device");
        return {};
    }

    void tell_pipelines() {
        const rhi::PipelineReport made = device->pipelines();
        std::string which;
        for (const std::string& label : made.missing | std::views::take(5)) which += (which.empty() ? ": " : ", ") + label;
        if (made.missing.size() > 5) which += ", ...";
        say(LogLevel::info, std::format("{} pipelines were ready, {} were missing and had to be compiled{}", made.ready, made.compiled, which));
    }

    // ---- the loading picture

    // The game's picture or name, and three dots below of which one after another lights up.
    Result<void> show_loading() {
        const Loading& what = *desc.loading;
        if (!splash_picture && what.screen) {
            auto picture = std::make_shared<ui::Picture>();
            picture->screens.push_back(what.screen);
            picture->images = what.screen_images;
            splash_picture = std::move(picture);
        }
        if (!splash_picture) {
            Json child = what.image ? Json(Json::Object{{"kind", "image"}, {"src", "loading"}, {"fit", "contain"}, {"style", Json(Json::Object{{"width", "100%"}, {"height", "100%"}})}})
                                    : Json(Json::Object{{"kind", "text"}, {"text", what.name}, {"style", Json(Json::Object{{"fontSize", 64}, {"color", "#e8e8ea"}, {"textAlign", "center"}})}});
            auto root = ui::parse(Json(Json::Object{{"kind", "box"}, {"style", Json(Json::Object{{"width", "100%"}, {"height", "100%"}, {"flexDirection", "column"}, {"justifyContent", "center"}, {"alignItems", "center"}})},
                                                    {"children", Json(Json::Array{std::move(child)})}}));
            if (!root) return std::unexpected(root.error());
            auto picture = std::make_shared<ui::Picture>();
            picture->screens.push_back(std::make_shared<const ui::Node>(std::move(*root)));
            if (what.image) picture->images.emplace("loading", what.image);
            splash_picture = std::move(picture);
        }
        const auto painted = splash_painter.paint(splash_picture, chain.width, chain.height);
        auto overlay = painted ? std::make_shared<ui::Overlay>(*painted) : std::make_shared<ui::Overlay>();
        overlay->width = chain.width;
        overlay->height = chain.height;
        const float unit = static_cast<float>(chain.height) / 1080, size = 14 * unit, step = 34 * unit;
        const double turn = Window::now() * 2.5;
        for (int i = 0; i < 3; ++i) {
            const double lit = 0.5 + 0.5 * std::cos((turn - i * 0.33) * 2 * 3.14159265358979);
            const auto alpha = static_cast<std::uint32_t>(60 + 150 * lit * lit);
            overlay->quads.push_back({.x = static_cast<float>(chain.width) / 2 + static_cast<float>(i - 1) * step - size / 2,
                                      .y = static_cast<float>(chain.height) - 90 * unit, .width = size, .height = size,
                                      .clip_right = static_cast<float>(chain.width), .clip_bottom = static_cast<float>(chain.height),
                                      .color = (alpha << 24) | 0x00eae8e8u, .radius = size / 2});
        }
        const auto shown_now = splash->show(swapchain, what.ground, std::move(overlay));
        if (!shown_now) return std::unexpected(shown_now.error());
        if (*shown_now) {
            --presents_before;  // the swapchain counts these too: see Drawn::present
            if (!std::exchange(told_covered, true))
                say(LogLevel::info, std::format("loading picture {:.0f} ms after the start", std::chrono::duration<double>(std::chrono::system_clock::now() - desc.start_time).count() * 1000));
        }
        return {};
    }

    void stop_preparing() {
        if (!preparing) return;
        preparing->cancel = true;
        if (preparing->thread) preparing->thread->join();
        preparing.reset();
    }

    // Makes a renderer ready unseen: the one there is, or a new one.
    Result<void> prepare(std::unique_ptr<render::Renderer> with, render::Mode mode, bool switching) {
        const render::LiveScene::View now = live->get();
        auto next = std::make_unique<Preparing>();
        next->switching = switching;
        next->renderer = std::move(with);
        auto target = device->create_texture({.kind = rhi::TextureKind::d2, .format = rhi::Format::bgra8_unorm, .width = chain.width, .height = chain.height,
                                              .usage = rhi::TextureUsage::attachment | rhi::TextureUsage::sampled, .category = rhi::MemoryCategory::render_target, .label = "unseen"});
        if (!target) return std::unexpected(target.error());
        next->target = std::move(*target);
        if (now.scene && !flying) find_camera(*now.scene);
        next->request = {.camera = camera, .width = chain.width, .height = chain.height, .ev100 = ev100, .settings = now.settings, .target = next->target};
        next->request.settings.mode = mode;
        Preparing& work = *next;
        next->thread = platform::DeepThread::start(std::size_t{8} << 20, [this, &work] {
            work.run(*device, *live, desc.shaders);
            work.done = true;
            window->wake();
        });
        if (!next->thread) return fail(ErrorCode::internal, "there is no thread to load with");
        preparing = std::move(next);
        return {};
    }

    // Takes over what has been prepared.
    Result<void> adopt() {
        preparing->thread->join();
        std::unique_ptr<Preparing> ready = std::move(preparing);
        if (!ready->errors.empty()) {
            if (!ready->switching) return std::unexpected(std::move(ready->errors));
            radiance_failed = true;
            say(LogLevel::error, "cannot change to radiance mode: " + ready->errors.front().message);
            return {};
        }
        if (renderer)
            if (auto ok = finish_pictures(); !ok) return ok;
        renderer = std::move(ready->renderer);
        if (!ready->missing.empty()) say(LogLevel::warn, "the first picture is drawn without textures that are still being read after 5 seconds: " + ready->missing);
        radiance_made = radiance_made || ready->request.settings.mode == render::Mode::radiance;
        cut = false;  // it has drawn this view already
        stale = true;
        return {};
    }

    // While there is nothing of the world to show: the loading picture, or for a moment the last picture. False once the
    // world's picture can be drawn.
    Result<bool> cover() {
        if (preparing && preparing->done)
            if (auto ok = adopt(); !ok) return std::unexpected(ok.error());
        const render::LiveScene::View now = live->get();
        const bool new_world = renderer && now.scene && (now.waiting || now.scene->awaits);
        if (!new_world) awaited_since.reset();
        else if (!awaited_since) awaited_since = Window::now();
        const bool loading = preparing && !preparing->switching;
        if (renderer && !new_world && !loading && !world_hidden) return false;
        if (new_world && !world_hidden) {
            if (Window::now() - *awaited_since < kBeforeCover) {
                take(window->wait(0.01));
                return true;
            }
            world_hidden = true;
            say(LogLevel::info, "the loading picture is up again, until the next scene is there");
        }
        if (!preparing && now.scene && !now.waiting) {  // what is still on its way cannot be drawn ahead
            world_hidden = false;
            if (renderer)
                if (auto ok = finish_pictures(); !ok) return std::unexpected(ok.error());
            if (auto ok = prepare(std::move(renderer), now.settings.mode, false); !ok) return std::unexpected(ok.error());
        }
        if (window->visible()) {
            if (auto ok = show_loading(); !ok) return std::unexpected(ok.error());
            take(window->poll());
        } else {
            take(window->wait(0.05));
        }
        return true;
    }

    // ---- input and camera

    // Hands the game what is the game's while it is being played. True if the event was.
    bool play(const Event& e) {
        if (!playing) return false;
        input::Devices& d = *desc.input;
        using enum Event::Type;
        const auto side = [&](bool right) {
            const PadAxis x = right ? PadAxis::right_x : PadAxis::left_x;
            d.stick(right, pad_axes[static_cast<std::size_t>(x)], pad_axes[static_cast<std::size_t>(x) + 1]);
        };
        static constexpr const char* kPad[]{"a", "b", "x", "y", "back", nullptr, "start", "left_stick", "right_stick",
                                            "left_shoulder", "right_shoulder", "up", "down", "left", "right"};
        static constexpr const char* kMouse[]{nullptr, "left", "middle", "right", "back", "forward"};
        switch (e.type) {
            case key:
                if (e.key == Key::escape && e.down && !typing) hold_mouse(false), held_before = false;  // and the game hears of it
                if (typing && e.down) type(d, static_cast<std::uint16_t>(e.key));
                if (!e.repeat) d.key(input::key_name(static_cast<std::uint16_t>(e.key)), e.down);
                if (!input && !e.repeat) input = e.time;
                return true;
            case text:
                if (typing) d.type({.text = true, .what = e.text});
                return true;
            case composing:
                if (typing) d.compose(e.text);
                return true;
            case mouse_button: {
                const auto at = static_cast<std::size_t>(e.button);
                if (in_menu || (playing && d.cursor_free())) {
                    point(d, e.x, e.y);
                    if (e.button == MouseButton::left) d.pointer_button(e.down);
                    // With the cursor free by the game's wish the buttons are the game's too.
                    if (d.cursor_free() && at < std::size(kMouse) && kMouse[at]) d.mouse_button(kMouse[at], e.down);
                } else if (!holding) {  // the click that takes the mouse is not the game's
                    if (e.down) hold_mouse(true);
                } else if (at < std::size(kMouse) && kMouse[at]) {
                    d.mouse_button(kMouse[at], e.down);
                }
                return true;
            }
            case mouse_move:
                if (in_menu || (playing && d.cursor_free())) {
                    point(d, e.x, e.y);
                    if (!input) input = e.time;
                } else if (holding) {
                    d.mouse_move(e.dx, e.dy);
                    if (!input) input = e.time;
                }
                return true;
            case wheel:
                if (playing) d.wheel(e.dy);
                return true;
            case pad_button: {
                const auto at = static_cast<std::size_t>(e.pad_button);
                if (at < std::size(kPad) && kPad[at]) d.pad_button(kPad[at], e.down);
                return true;
            }
            case pad_axis:
                pad_axes[static_cast<std::size_t>(e.pad_axis)] = e.x;
                if (e.pad_axis == PadAxis::left_trigger) d.pad_button("left_trigger", e.x > 0.5f);
                else if (e.pad_axis == PadAxis::right_trigger) d.pad_button("right_trigger", e.x > 0.5f);
                else side(e.pad_axis == PadAxis::right_x || e.pad_axis == PadAxis::right_y);
                return true;
            case pad_removed:
            case unfocused:
                hold_mouse(false);
                held_modifiers = 0;
                d.release_all();
                pad_axes = {};
                return false;
            default: return false;
        }
    }
    // A key pressed or repeated while a field has the keyboard, by its scancode: what edits the text.
    void type(input::Devices& d, std::uint16_t code) {
        const bool shift = held_modifiers & 0x22, alt = held_modifiers & 0x44, command = held_modifiers & 0x88;
        // AltGr arrives as Control with Alt and types letters: Control with Alt is no command.
        const bool control = (held_modifiers & 0x11) && !alt;
        const bool far = command || control;
        if (far && code == 25) return d.type({.text = true, .what = window->clipboard()});  // V
        const char* name = nullptr;
        switch (code) {
            case 40: case 88: name = "enter"; break;
            case 41: name = "escape"; break;
            case 42: name = "backspace"; break;
            case 43: name = "tab"; break;
            case 74: name = "home"; break;
            case 76: name = "delete"; break;
            case 77: name = "end"; break;
            case 79: name = "right"; break;
            case 80: name = "left"; break;
            case 81: name = "down"; break;
            case 82: name = "up"; break;
            case 4: name = far ? "all" : nullptr; break;    // A
            case 6: name = far ? "copy" : nullptr; break;   // C
            case 27: name = far ? "cut" : nullptr; break;   // X
            default: break;
        }
        if (!name) return;
        std::string what = shift ? "shift+" : "";
#if defined(_WIN32)
        // There Control goes by words, and with Home and End to the ends of the text.
        if (alt || (control && code != 74 && code != 77 && code >= 40)) what += "alt+";
        if (control && (code == 74 || code == 77)) what += "cmd+";
#else
        if (alt) what += "alt+";
        if (far && code >= 40) what += "cmd+";
#endif
        d.type({.text = false, .what = what + name});
    }
    // Whether a field has the keyboard, and what one has copied.
    void look_for_typing() {
        const auto shown_now = live->get().ui;
        const bool now = playing && shown_now && shown_now->typing;
        if (now != typing) {
            typing = now;
            window->text_input(now);
            if (!now && desc.input) desc.input->compose({});
        }
        if (shown_now && shown_now->copies != copies) {
            if (playing && shown_now->copies > copies) window->set_clipboard(shown_now->copied);
            copies = shown_now->copies;
        }
    }
    // Where the pointer is, in the units that screens are laid out in: 1/1080 of the picture's height.
    void point(input::Devices& d, float x, float y) const {
        if (chain.height == 0) return;
        const float units = window->display().scale * 1080.0f / static_cast<float>(chain.height);
        d.picture_height(static_cast<float>(chain.height));
        d.pointer(x * units, y * units, static_cast<float>(chain.width) * 1080.0f / static_cast<float>(chain.height));
    }
    void look_for_menu() {
        const auto shown_now = live->get().ui;
        const bool now = playing && ((shown_now && shown_now->menu) || (desc.input && desc.input->cursor_free()));
        if (now == in_menu) return;
        in_menu = now;
        if (now) {
            held_before = holding;
            hold_mouse(false);
        } else if (held_before && window->focused()) {
            hold_mouse(true);
        }
    }
    void hold_mouse(bool on) {
        if (holding == on) return;
        holding = on;
        window->capture_mouse(on);
    }
    // Whether a game is being played here may have changed.
    void look_for_game() {
        const bool now = desc.input && desc.input->active();
        if (now == playing) return;
        playing = now;
        if (now) {
            follow_scene();
        } else {
            hold_mouse(false);
            desc.input->release_all();
            pad_axes = {};
        }
    }

    void take(const std::vector<Event>& events) {
        look_for_game();
        look_for_menu();
        look_for_typing();
        for (const Event& e : events) {
            using enum Event::Type;
            switch (e.type) {
                case close: stopping = true; break;
                case shown: case resized: case display_changed: case fullscreen_changed:
                    stale = true;
                    hz = window->display().hz;
                    set_rate();
                    break;
                case key:
                    if (const auto code = static_cast<std::uint16_t>(e.key); code >= 224 && code <= 231) {
                        const auto bit = static_cast<std::uint8_t>(1u << (code - 224));
                        held_modifiers = static_cast<std::uint8_t>(e.down ? held_modifiers | bit : held_modifiers & ~bit);
                    }
                    if (playing && typing) break;
                    if (playing && e.key != Key::home && e.key != Key::f && e.key != Key::m) break;
                    if (e.down && !e.repeat && e.key == Key::home) follow_scene();
                    if (e.down && !e.repeat && e.key == Key::f) (void)window->set_fullscreen(!window->fullscreen());
                    if (e.down && !e.repeat && e.key == Key::m) switch_mode();
                    break;
                case pad_button:
                    if (playing) break;  // the game's buttons
                    if (e.down && e.pad_button == PadButton::north) switch_mode();
                    break;
                default: break;
            }
            if (play(e)) continue;
            const bool was_turning = fly.turning();
            if (!fly.handle(e)) continue;
            if (fly.turning() != was_turning) window->capture_mouse(fly.turning());
            if (!input && (e.type == key || e.type == mouse_move || e.type == pad_axis) && !e.repeat) input = e.time;
        }
    }
    void switch_mode() {
        if (desc.choose_mode) desc.choose_mode(live->get().settings.mode == render::Mode::fast ? render::Mode::radiance : render::Mode::fast);
    }
    void follow_scene() {
        if (!flying) return;
        flying = false;
        cut = true;
        stale = true;
    }
    void fly_to(const render::RenderCamera& to) {
        camera = to;
        fly.place(to.transform);
        flying = true;
        cut = true;
        stale = true;
    }

    // The scene's camera as it is now, or one that shows everything.
    void find_camera(const render::RenderScene& scene) {
        if (const render::RenderCamera* c = scene.default_camera()) {
            if (c->entity != followed) cut = true;
            followed = c->entity;
            camera = *c;
            ev100 = c->ev100;
            return;
        }
        if (followed == EntityId{} && !cut) return;  // chosen before
        const render::Bounds all = render::subject(scene).value_or(render::Bounds{{-1, -1, -1}, {1, 1, 1}});
        camera = render::frame(all, {-0.4f, -0.35f, -0.85f}, 0.7f, static_cast<float>(chain.width) / static_cast<float>(chain.height));
        followed = {};
        ev100.reset();
        cut = true;
    }

    // ---- drawing

    void resize() {
        const Size size = window->pixels();
        if (size == Size{chain.width, chain.height}) return;
        if (recording && recording->phase <= Running::Phase::taking) end_recording(fail(ErrorCode::conflict, "the window changed its size while it was recorded"));
        rhi::SwapchainDesc next = chain;
        next.width = size.width;
        next.height = size.height;
        even.reset();
        next.max_fps = rate();
        next.frame_latency = even.latency();
        configure(next);
    }
    // A display keeps only whole fractions of its rate. It is asked for one, as not every display rounds others down: one of
    // 60 Hz showed 60 pictures when asked for 50 at most.
    std::uint32_t refreshes_for_max() const { return max_fps > 0 && hz > 0 ? static_cast<std::uint32_t>(std::max(1.0, std::ceil(hz / max_fps - 0.01))) : 1; }
    std::uint32_t rate() const {
        if (hz <= 0) return max_fps;
        const std::uint32_t stay = std::max(even.refreshes(), refreshes_for_max());
        return stay > 1 ? static_cast<std::uint32_t>(std::ceil(hz / stay - 0.01)) : 0;
    }
    Limit limit() const {
        if (even.refreshes() > refreshes_for_max()) return Limit::even_pace;
        return refreshes_for_max() > 1 ? Limit::max_fps : Limit::none;
    }
    void set_rate() {
        rhi::SwapchainDesc next = chain;
        next.max_fps = rate();
        next.frame_latency = even.latency();
        if (next.max_fps == chain.max_fps && next.frame_latency == chain.frame_latency) return;
        if (auto ok = device->configure_swapchain(swapchain, next); !ok) problem = ok.error().front().message;
        else chain = next;
    }
    void configure(const rhi::SwapchainDesc& next) {
        if (auto ok = finish_pictures(); !ok) problem = ok.error().front().message;
        if (auto ok = device->configure_swapchain(swapchain, next); !ok) problem = ok.error().front().message;
        else chain = next;
        stale = true;
    }
    Result<void> finish_pictures() {
        if (!renderer) return {};
        auto rest = renderer->finish_live();
        if (!rest) return fail(std::move(rest.error()));
        keep(std::move(rest->pictures));
        return {};
    }

    bool wanted() {
        const render::LiveScene::View now = live->get();
        if (!now.scene) return false;
        const bool changed = now.scene != shown.scene || now.ui != shown.ui || !(now.settings == shown.settings) || blending;
        if (!problem.empty()) return changed || stale;  // the same again would fail again
        return changed || stale || !settled || recording || !measuring.empty() || fly.moving();
    }

    // Draws and presents one picture. False if the system had no image for it.
    bool draw(bool in_resize = false) {
        if (desc.loading && (!renderer || world_hidden || (preparing && !preparing->switching))) {
            if (auto ok = show_loading(); !ok) problem = ok.error().front().message;
            return false;
        }
        // Waits for the display. Input is read after that, and is as fresh as can be.
        const double asked = Window::now();
        const auto image = device->acquire(swapchain);
        if (!image) {
            if (!image.error().front().retryable) give_up(image.error());
            return false;
        }
        const double begun = Window::now();
        if (!in_resize) take(window->poll());
        // In this order, so that the scene has what the time says.
        const double edit = edited.exchange(0);
        render::LiveScene::View now = live->get();
        // Between two ticks of a simulation, what moved is on its way.
        const std::shared_ptr<const render::RenderScene> latest = now.scene;
        const double passed = now.step > 0 ? std::chrono::duration<double>(std::chrono::steady_clock::now() - now.since).count() / now.step : 1;
        now.scene = render::between(latest, static_cast<float>(passed));
        blending = now.scene != latest;
        // The first change to radiance mode takes seconds: the game goes on in the old mode while it is made ready.
        if (desc.loading && !radiance_made && now.settings.mode == render::Mode::radiance) {
            if (!preparing && !radiance_failed)
                if (auto ok = prepare(nullptr, render::Mode::radiance, true); !ok) radiance_failed = true, say(LogLevel::error, ok.error().front().message);
            now.settings.mode = render::Mode::fast;
        }
        const auto step = static_cast<float>(std::clamp(begun - last_begun, 0.0, 0.1));
        if (!flying) {
            find_camera(*now.scene);
            if (cut) fly.place(camera.transform);  // before the first step, if a key is held already
        }
        if (fly.move(step)) flying = true;
        if (flying) camera.transform = fly.transform();
        else fly.place(camera.transform);  // where the user will take over

        Running* const r = recording && recording->phase == Running::Phase::taking ? recording.get() : nullptr;
        render::RenderCamera view = camera;
        if (r && r->desc.camera) view = r->desc.camera(r->start ? begun - *r->start : 0, *now.scene);
        auto drawn = renderer->live({.scene = now.scene, .camera = view, .width = chain.width, .height = chain.height, .ev100 = ev100, .seconds = step,
                                     .settings = now.settings, .cut = std::exchange(cut, false), .read_back = r != nullptr && r->encoder != nullptr,
                                     .overlay = painter.paint(now.ui, chain.width, chain.height)}, swapchain);
        last_begun = begun;
        if (now.settings.mode != shown.settings.mode || now.settings.resolution_scale != shown.settings.resolution_scale) last_title = 0;  // say so at once
        if (!(now.settings == shown.settings)) even.reset();
        shown = now;
        shown.scene = latest;
        stale = false;
        if (!drawn) {
            give_up(drawn.error());
            return true;
        }
        problem.clear();
        settled = drawn->settled;
        upscaler = drawn->upscaler;
        upscaler_problem = drawn->upscaler_problem;
        if (!drawn->missing.empty()) say(LogLevel::warn, "the first picture is drawn without textures that are still being read after 5 seconds: " + drawn->missing);
        // When it is drawn, and not when it is shown: a display may never say that, and what comes later is for something new.
        if (presents++ == 0 && !desc.ready.folder.empty()) tell_pipelines();
        keep(std::move(drawn->pictures));  // before this one is awaited: they are earlier ones
        Drawn mark{.present = presents - presents_before, .done = drawn->done, .begun = begun, .waited = begun - asked, .cpu = Window::now() - begun, .refreshes = even.refreshes(), .latency = chain.frame_latency, .input = std::exchange(input, std::nullopt)};
        if (edit > 0) mark.edit = edit;
        recent.push_back(mark);
        for (const double ms : drawn->gpu_ms) {
            gpu.emplace_back(begun, ms);
            needed.emplace_back(begun, std::max(ms, mark.cpu * 1000));
            if (desc.even_pace && desc.vsync) even.add(begun, needed.back().second, hz > 0 ? 1000 / hz : 0);
        }
        for (Measuring& m : measuring) {
            if (m.pictures == 0) continue;
            --m.pictures;
            m.last = Window::now();
            m.drawn.push_back(drawn->done);
        }
        set_rate();
        if (r) {
            r->last = Window::now();
            if (r->warm_up > 0) {
                --r->warm_up;
            } else {
                if (!r->start) {
                    r->start = begun;
                    r->sound_lag = now.step;
                    r->result.first_ev100 = drawn->ev100;
                    r->result.first_revision = now.scene->revision;
                    r->result.shadows = drawn->shadows;
                    r->result.settings = now.settings;
                    r->result.upscaler = drawn->upscaler;
                } else if (!(now.settings == (r->result.switches.empty() ? r->result.settings : r->result.switches.back().settings))) {
                    r->result.switches.push_back({begun - *r->start, now.settings, drawn->shadows});
                }
                r->drawn.push_back(mark);
                if (r->encoder) r->awaited.push_back(drawn->number);
                r->result.last_ev100 = drawn->ev100;
                r->result.last_revision = now.scene->revision;
                if (!drawn->upscaler_problem.empty()) r->result.upscaler_problem = drawn->upscaler_problem;
                if (begun - *r->start >= r->desc.seconds) stop_taking(*r);
            }
        }
        return true;
    }

    void give_up(const Errors& errors) {
        problem = errors.front().message;
        say(LogLevel::error, "cannot draw: " + problem);
        (void)finish_pictures();
        cut = true;
        if (recording && recording->phase <= Running::Phase::taking && !device->lost()) end_recording(fail(errors));  // else replace_lost_device does
    }

    // ---- what became of the pictures

    void read_timings() {
        const auto timings = device->present_timings(swapchain);
        if (!timings) return;
        for (const rhi::PresentTiming& t : *timings) {
            display_reports |= t.shown.has_value();
            const auto settle = [&](std::deque<Drawn>& list) -> const Drawn* {
                const auto it = std::ranges::find(list, t.frame, &Drawn::present);
                if (it == list.end()) return nullptr;
                it->known = true;
                if (t.shown) it->shown = it->begun + *t.shown - t.acquired;
                if (t.finished) it->to_done_ms = (*t.finished - t.acquired) * 1000;
                return &*it;
            };
            if (t.finished && desc.even_pace && desc.vsync) even.took(Window::now(), (*t.finished - t.acquired) * 1000, hz > 0 ? 1000 / hz : 0, std::max(even.refreshes(), refreshes_for_max()));
            if (recording) settle(recording->drawn);
            const Drawn* d = settle(recent);
            if (!d) continue;
            if (d->shown && first_picture_ == 0) {
                first_picture_ = std::chrono::duration<double>(std::chrono::system_clock::now() - desc.start_time).count() - (Window::now() - *d->shown);
                say(LogLevel::info, std::format("first picture {:.0f} ms after the start", first_picture_ * 1000));
            }
            if (!display_reports && first_picture_ == 0 && t.finished && window->visible()) {
                // A display made by a program, to stream it for example, never says when it showed a picture.
                if (untold_++ == 0) first_done_ = std::chrono::duration<double>(std::chrono::system_clock::now() - desc.start_time).count() - (Window::now() - (d->begun + *t.finished - t.acquired));
                if (untold_ == 30) say(LogLevel::info, std::format("first picture {:.0f} ms after the start, as the GPU had done it: the display does not say when it shows one", first_done_ * 1000));
            }
            if (!d->shown && display_reports) {
                ++not_shown_;
                // What it would have been the first to show is left to the next one.
                const auto next = std::ranges::find(recent, t.frame + 1, &Drawn::present);
                if (next != recent.end()) {
                    if (d->input) next->input = d->input;
                    if (d->edit) next->edit = d->edit;
                }
            }
            if (d->shown && d->edit) {
                edit_latencies.push_back((*d->shown - *d->edit) * 1000);
                if (edit_latencies.size() > 256) edit_latencies.pop_front();
            }
            if (d->shown && d->input) {
                latencies.push_back((*d->shown - *d->input) * 1000);
                if (latencies.size() > 256) latencies.pop_front();
                if (recording && recording->start && recording->phase <= Running::Phase::reporting) recording->result.input_ms.push_back(latencies.back());
            }
        }
        const double newest = recent.empty() ? 0 : recent.back().begun;
        while (!recent.empty() && recent.front().begun < newest - 1) recent.pop_front();
        for (auto* list : {&gpu, &needed})
            while (!list->empty() && list->front().first < newest - 1) list->pop_front();
    }
    double first_picture_ = 0;
    double first_done_ = 0;     // of a display that does not say when it shows a picture
    std::uint32_t untold_ = 0;  // so many pictures were done without a word of it
    std::uint64_t not_shown_ = 0;

    // ---- recording

    void begin_recording(Task task) {
        const auto refuse = [&](ErrorCode code, std::string text, std::string hint = {}) { task.refuse({.code = code, .message = std::move(text), .hint = std::move(hint)}); };
        if (recording) return refuse(ErrorCode::conflict, "the window is being recorded already");
        if (!live->get().scene) return refuse(ErrorCode::not_found, "there is no scene");
        if (!renderer) return refuse(ErrorCode::conflict, "the window is still loading");
        if (!window->visible()) return refuse(ErrorCode::conflict, "the window is hidden, minimised or covered, so the system shows none of its pictures", "Uncover it, or use capture.video");
        if (!task.record->path.empty() && (chain.width % 2 != 0 || chain.height % 2 != 0))
            return refuse(ErrorCode::invalid_value, std::format("a video's width and height must be even, and the window is {}x{}", chain.width, chain.height), "Use window.set");
        recording = std::make_unique<Running>();
        recording->desc = std::move(*task.record);
        recording->done = std::move(task.recorded);
        recording->asked = task.asked;
        if (recording->desc.path.empty()) start_taking(*recording);
    }
    // The window has drawn all the while, so nothing is waited for and only a camera of its own makes a cut.
    void start_taking(Running& r) {
        r.phase = Running::Phase::taking;
        r.last = Window::now();
        if (r.desc.camera) cut = true;
    }
    void stop_taking(Running& r) {
        r.phase = Running::Phase::reporting;
        if (r.desc.camera) cut = true;
        r.result.pixels = {chain.width, chain.height};
        r.result.display = window->display();
        r.result.fullscreen = window->fullscreen();
        r.result.max_fps = max_fps;
        r.result.even_pace = desc.even_pace;
        r.result.gpu = device->name();
    }
    // Pictures that come back. Those from warming up and of recordings that ended early are not awaited.
    void keep(std::vector<render::LivePicture> pictures) {
        for (render::LivePicture& p : pictures) {
            if (!recording || recording->awaited.empty() || recording->awaited.front() != p.number) continue;
            recording->awaited.pop_front();
            recording->pictures.push_back(std::move(p));
        }
    }
    // On the GPU, until its last pass ended; 0: not known.
    double gpu_ms_of(rhi::Submission done) {
        double end = 0;
        if (const auto timings = device->timings(done))
            for (const rhi::PassTiming& t : *timings)
                if (t.measured) end = std::max(end, t.start_ms + t.duration_ms);
        return end;
    }
    void advance_recording() {
        using Phase = Running::Phase;
        Running& r = *recording;
        if (r.desc.cancelled && r.desc.cancelled->load()) return end_recording(fail(ErrorCode::cancelled, "the recording was cancelled"));
        if (r.phase <= Phase::taking && !window->visible()) return end_recording(fail(ErrorCode::conflict, "the window was hidden or covered while it was recorded"));
        if (r.phase == Phase::starting) {
            // One that was given up may still have to remove a file of the same name.
            if (!r.encoder && leaving.empty())
                r.encoder = std::make_unique<Encoder>(video::VideoWriter::Desc{.path = r.desc.path, .width = chain.width, .height = chain.height, .fps = r.desc.fps, .realtime = true, .sound = static_cast<bool>(r.desc.sound)});
            if (r.encoder && r.encoder->over()) return end_recording(fail(std::move(r.encoder->result().error())));
            if (r.encoder && r.encoder->ready()) start_taking(r);
            return;
        }
        // A window can count as visible and still get no images to draw to.
        if (r.phase == Phase::taking && Window::now() - r.last > kStalled) return end_recording(fail(ErrorCode::timeout, std::format("the display asked for no picture for {} seconds", kStalled)));
        if (r.phase == Phase::writing) {
            if (!r.encoder->over()) return;
            if (auto ok = r.encoder->result(); !ok) return end_recording(fail(std::move(ok.error())));
            r.result.encode_ms = r.encoder->take_ms();
            return end_recording(std::move(r.result));
        }
        // The display reports the last ones some refreshes later, and the window draws on until then.
        if (r.phase == Phase::reporting && Window::now() - r.last > kReports) {
            if (!r.awaited.empty())
                if (auto ok = finish_pictures(); !ok) return end_recording(fail(std::move(ok.error())));
            if (!r.awaited.empty()) return end_recording(fail(ErrorCode::internal, "the renderer did not give back all pictures"));
            for (Drawn& d : r.drawn) d.known = true;
        }
        while (!r.drawn.empty() && r.drawn.front().known && (!r.encoder || !r.pictures.empty())) {
            const Drawn d = r.drawn.front();
            r.drawn.pop_front();
            const double gpu_ms = gpu_ms_of(d.done);
            if (gpu_ms > 0) r.result.gpu_ms.push_back(gpu_ms);
            r.result.all.push_back({.begun = d.begun - *r.start, .shown = d.shown, .waited_ms = d.waited * 1000, .cpu_ms = d.cpu * 1000, .gpu_ms = gpu_ms, .refreshes = d.refreshes, .latency = d.latency, .to_done_ms = d.to_done_ms});
            if (d.shown) *r.result.all.back().shown -= *r.start;
            render::LivePicture picture;
            if (r.encoder) {
                picture = std::move(r.pictures.front());
                r.pictures.pop_front();
            }
            if (display_reports && !d.shown) {
                ++r.result.not_shown;
                continue;
            }
            const double time = d.shown.value_or(d.begun);
            r.times.push_back(time);
            if (r.times.size() == 1) {
                r.result.began = std::chrono::system_clock::now() - std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(Window::now() - time));
                r.result.waited = time - r.asked;
            }
            const double since = time - r.times.front();
            if (r.encoder && r.desc.sound) {
                // A picture shows the simulation as it was published, one tick on its way behind (see between()), and is
                // shown a while after it was begun. So the video's first moment sounds like what was published one tick
                // before the first picture was begun, and not like what is published while that one appears.
                if (r.times.size() == 1)
                    r.sound_origin = std::chrono::steady_clock::now() - std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(Window::now() - d.begun + r.sound_lag));
                r.desc.sound(r.sound_origin, since, false, r.sound);
            }
            if (!r.encoder || r.encoder->add(std::move(picture), since, r.sound)) ++r.result.pictures;
            else ++r.result.not_encoded;
        }
        if (r.phase != Phase::reporting || !r.drawn.empty()) return;
        if (r.times.empty()) return end_recording(fail(ErrorCode::timeout, "the display showed no picture in this time"));
        r.result.pace = pace_of(r.times);
        for (std::size_t i = 1; i < r.times.size(); ++i) r.result.frame_ms.push_back((r.times[i] - r.times[i - 1]) * 1000);
        r.result.display_times = display_reports;
        if (!r.encoder) return end_recording(std::move(r.result));
        const double last = r.times.back() - r.times.front() + r.result.pace.median_ms / 1000;
        if (r.desc.sound) r.desc.sound(r.sound_origin, last, true, r.sound);
        r.result.sound = static_cast<bool>(r.desc.sound);
        r.encoder->finish(last, std::move(r.sound));
        r.phase = Phase::writing;
    }
    void end_recording(Result<Recording> result) {
        const auto ended = std::move(recording);
        tell_recording();
        // Without another change the picture would stay one from the recording's camera.
        stale = true;
        if (ended->desc.camera && ended->phase == Running::Phase::taking) cut = true;
        if (ended->encoder && !ended->encoder->over()) {
            ended->encoder->drop();
            leaving.push_back(std::move(ended->encoder));
        }
        ended->done(std::move(result));
    }
    RecordingState recording_state() const {
        if (!recording) return RecordingState::none;
        if (recording->phase >= Running::Phase::reporting) return RecordingState::finishing;
        return recording->times.empty() ? RecordingState::starting : RecordingState::recording;
    }
    // At once: a state can be shorter than the half second after which the rest of the status is told again.
    void tell_recording() {
        const RecordingState state = recording_state();
        const std::lock_guard lock(mutex);
        if (public_status.recording == state) return;
        public_status.recording = state;
        public_status.recording_began.reset();
        if (recording && !recording->times.empty()) public_status.recording_began = recording->result.began;
    }

    // ---- measuring the passes

    void begin_measuring(Measuring asked) {
        if (!live->get().scene) return asked.done(fail(ErrorCode::not_found, "there is no scene"));
        if (!window->visible()) return asked.done(fail({.code = ErrorCode::conflict, .message = "the window is hidden, minimised or covered, so nothing is drawn", .path = "passes", .hint = "Uncover it, or see gpu.passes_ms of `capture`"}));
        asked.wanted = asked.pictures;
        measuring.push_back(std::move(asked));
    }
    void end_measuring(const Error& why) {
        for (Measuring& m : std::exchange(measuring, {})) m.done(fail(why));
    }
    void advance_measuring() {
        std::vector<std::pair<Measuring, Result<PassTimes>>> over;
        std::erase_if(measuring, [&](Measuring& m) {
            const auto end = [&](Result<PassTimes> with) {
                over.emplace_back(std::move(m), std::move(with));
                return true;
            };
            if (m.cancelled && m.cancelled->load()) return end(fail(ErrorCode::cancelled, "the measurement was cancelled"));
            if (m.pictures > 0 && !window->visible()) return end(fail(ErrorCode::conflict, "the window was hidden or covered while its passes were measured"));
            if (m.pictures > 0 && !problem.empty()) return end(fail(ErrorCode::conflict, "the window cannot draw: " + problem));
            if (m.pictures > 0 && Window::now() - m.last > kStalled) return end(fail(ErrorCode::timeout, std::format("the display asked for no picture for {} seconds", kStalled)));
            for (; !m.drawn.empty() && device->finished(m.drawn.front()); m.drawn.pop_front()) read_passes(m, m.drawn.front());
            if (m.pictures > 0 || !m.drawn.empty()) return false;
            // Now and then the GPU gives no time for a picture that can be trusted. Another one is drawn for it.
            const auto known = static_cast<std::uint32_t>(m.gpu_ms.size());
            if (known < m.wanted && m.spare > 0) {
                m.pictures = std::min(m.wanted - known, m.spare);
                m.spare -= m.pictures;
                m.last = Window::now();
                return false;
            }
            if (m.gpu_ms.empty()) return end(fail(ErrorCode::capability_missing, "this GPU does not say how long its passes took"));
            PassTimes times{.gpu_ms = m.gpu_ms};
            for (auto& [name, ms] : m.passes) {
                ms.resize(m.gpu_ms.size());
                times.passes.push_back({.name = name, .ms = percentile(std::move(ms), 0.5)});
            }
            return end(std::move(times));
        });
        for (auto& [m, with] : over) m.done(std::move(with));
    }
    void read_passes(Measuring& m, rhi::Submission done) {
        const auto timings = device->timings(done);
        if (!timings) return;
        double end = 0;
        std::size_t after = 0;  // where a pass goes that earlier pictures did not have: behind the one before it
        for (const rhi::PassTiming& t : *timings) {
            if (!t.measured || t.depth != 0) continue;
            end = std::max(end, t.start_ms + t.duration_ms);
            auto it = std::ranges::find(m.passes, t.name, [](const auto& p) -> const std::string& { return p.first; });
            if (it == m.passes.end()) it = m.passes.insert(m.passes.begin() + static_cast<std::ptrdiff_t>(after), {t.name, {}});
            it->second.resize(m.gpu_ms.size() + 1);
            it->second.back() += t.duration_ms;  // some run more than once in a picture
            after = static_cast<std::size_t>(it - m.passes.begin()) + 1;
        }
        if (end > 0) m.gpu_ms.push_back(end);
    }

    // ---- tasks and status

    void work() {
        for (;;) {
            Task task;
            {
                const std::lock_guard lock(mutex);
                if (tasks.empty()) return;
                task = std::move(tasks.front());
                tasks.pop_front();
            }
            if (task.file) open_dialog(std::move(*task.file));
            else if (task.record) begin_recording(std::move(task));
            else if (task.measure) begin_measuring(std::move(*task.measure));
            else apply(std::move(task));
        }
    }
    void open_dialog(FileWanted wanted) {
        if (choosing->exchange(true)) return wanted.done(fail(ErrorCode::conflict, "a file dialog is open already"));
        hold_mouse(false);
        held_before = false;
        if (desc.input) desc.input->release_all();  // what is down now comes up in the dialog, not here
        window->choose_file(wanted.kind, wanted.endings, [open = choosing, done = std::move(wanted.done)](Result<std::optional<std::filesystem::path>> chosen) {
            open->store(false);
            done(std::move(chosen));
        });
    }
    void apply(Task task) {
        const Change& c = *task.change;
        const auto run = [&]() -> Result<void> {
            if (recording && (c.pixels || c.fullscreen || c.display || c.max_fps || c.even_pace)) return fail(ErrorCode::conflict, "the window is being recorded");
            if (c.display)
                if (auto ok = window->move_to_display(*c.display); !ok) return ok;
            if (c.pixels)
                if (auto ok = window->resize(*c.pixels); !ok) return ok;
            if (c.fullscreen)
                if (auto ok = window->set_fullscreen(*c.fullscreen); !ok) return ok;
            if (c.max_fps) max_fps = *c.max_fps;
            if (c.even_pace && *c.even_pace != desc.even_pace) {
                desc.even_pace = *c.even_pace;
                even.reset();
            }
            set_rate();
            if (c.camera) fly_to(*c.camera);
            if (c.scene_camera) follow_scene();
            take(window->poll());
            resize();
            return {};
        };
        auto ok = run();
        publish();
        if (!ok) return task.changed(fail(std::move(ok.error())));
        task.changed(status());
    }
    Status status() const {
        const std::lock_guard lock(mutex);
        return public_status;
    }
    void publish() {
        Status s{.pixels = {chain.width, chain.height}, .display = window->display(), .visible = window->visible(), .focused = window->focused(), .fullscreen = window->fullscreen(),
                 .idle = idle && !(window->visible() && wanted()), .flying = flying, .camera = camera, .settings = shown.settings, .upscaler = upscaler, .upscaler_problem = upscaler_problem, .pictures = presents, .not_shown = not_shown_, .max_fps = max_fps,
                 .even_pace = desc.even_pace, .refreshes = even.refreshes(), .latency = chain.frame_latency, .to_done_ms = even.took_ms(), .limit = limit()};
        if (first_picture_ > 0) s.first_picture = first_picture_;
        s.ready = renderer && presents > 0 && !(preparing && !preparing->switching) && !awaited_since && !world_hidden;
        std::vector<double> times, ms;
        for (const Drawn& d : recent)
            if (d.shown || !display_reports) times.push_back(d.shown.value_or(d.begun));
        s.pace = pace_of(times);
        s.display_times = display_reports;
        for (const auto& [when, value] : gpu) ms.push_back(value);
        s.gpu_ms = percentile(std::exchange(ms, {}), 0.5);
        for (const auto& [when, value] : needed) ms.push_back(value);
        s.needed_ms = percentile(std::move(ms), 0.5);
        if (!latencies.empty()) s.input_ms = percentile({latencies.begin(), latencies.end()}, 0.5);
        if (!edit_latencies.empty()) s.edit_ms = percentile({edit_latencies.begin(), edit_latencies.end()}, 0.5);
        s.problem = problem;
        s.losses = losses;
        s.recording = recording_state();
        if (recording && !recording->times.empty()) s.recording_began = recording->result.began;

        const render::Extent drawn = render::drawn_size(shown.settings, {chain.width, chain.height});
        const std::string sizes = std::format("{} mode, {}x{} drawn, {}x{} shown", render::to_string(shown.settings.mode), drawn.width, drawn.height, chain.width, chain.height);
        if (!desc.measurements) window->set_title(desc.title);
        else if (!problem.empty()) window->set_title(std::format("{} | cannot draw: {}", desc.title, problem));
        else if (idle) window->set_title(std::format("{} | idle | {}", desc.title, sizes));
        else {
            // The rate alone would pass for the engine's speed.
            const std::string held = s.limit == Limit::none || s.needed_ms <= 0 ? "" : std::format(" ({}, {:.0f} possible)", s.limit == Limit::even_pace ? "held back for an even pace" : "limited by max_fps", 1000 / s.needed_ms);
            window->set_title(std::format("{} | {:.0f} fps{}, {:.1f} ms, GPU {:.1f} ms | {}{}", desc.title, s.pace.fps, held, s.pace.median_ms, s.gpu_ms, sizes, recording ? " | recording" : ""));
        }
        const std::lock_guard lock(mutex);
        s.position = window->position();
        public_status = std::move(s);
    }

    void close() {
        std::deque<Task> left;
        {
            const std::lock_guard lock(mutex);
            closed = true;
            left.swap(tasks);
        }
        const Error gone{.code = ErrorCode::cancelled, .message = "the window was closed"};
        for (Task& t : left) t.refuse(gone);
        if (recording) end_recording(fail(gone));
        end_measuring(gone);
    }
    void post(Task task) {
        {
            const std::lock_guard lock(mutex);
            if (!closed) {
                tasks.push_back(std::move(task));
                window->wake();
                return;
            }
        }
        task.refuse({.code = ErrorCode::cancelled, .message = "the window was closed"});
    }

    Result<void> run() {
        while (!stopping) {
            if (auto ok = replace_lost_device(); !ok) {
                say(LogLevel::error, ok.error().front().message);
                close();
                return ok;
            }
            work();
            resize();
            std::erase_if(leaving, [](const auto& e) { return e->over(); });
            if (desc.loading) {
                const auto waits = cover();
                if (!waits) {
                    if (device->lost()) continue;  // a new device will help
                    say(LogLevel::error, waits.error().front().message);
                    close();
                    return std::unexpected(waits.error());
                }
                if (*waits) {
                    for (Measuring& m : measuring) m.last = Window::now();  // waiting for the world is not the display stalling
                    if (!std::exchange(covered, true)) publish();
                    continue;
                }
            }
            const bool draws = window->visible() && wanted();
            if (draws || recording || !measuring.empty()) {
                if (std::exchange(idle, false)) {  // the pause is not a slow picture
                    recent.clear();
                    gpu.clear();
                    needed.clear();
                }
                const std::uint64_t before = presents;
                if (draws) draw();
                else take(window->wait(0.01));  // the recording is told that nothing is drawn, or its file is still written
                if (presents > before && (covered || before == 0)) covered = false, publish();  // say at once that it is there
                read_timings();
                if (recording && !device->lost()) advance_recording();
                if (!measuring.empty() && !device->lost()) advance_measuring();
                tell_recording();
                if (const double now = Window::now(); now - last_title > 0.5) {
                    last_title = now;
                    publish();
                    take(window->poll());  // draws the title now, and not in the time of the next picture
                }
                continue;
            }
            if (!idle) {
                idle = true;
                // Fetch what the last pictures have to report, then sleep.
                take(window->wait(0.06));
                read_timings();
                publish();
                continue;
            }
            const std::vector<Event> events = preparing ? window->wait(0.05) : window->wait();
            take(events);
            if (std::ranges::any_of(events, [](const Event& e) { return e.type != Event::Type::woken; })) publish();
        }
        // Closed while it loads: what is being compiled cannot be broken off, so the window goes first.
        if (preparing) window->hide();
        stop_preparing();  // before the caller takes apart what it loads from
        close();
        return {};
    }
};

Viewer::Viewer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Viewer::~Viewer() = default;

Result<std::unique_ptr<Viewer>> Viewer::create(const ViewerDesc& desc, std::shared_ptr<render::LiveScene> scene, Logger& log) {
    auto impl = std::make_unique<Impl>(desc, std::move(scene), log);
    if (auto ok = impl->open(); !ok) return fail(std::move(ok.error()));
    return std::unique_ptr<Viewer>(new Viewer(std::move(impl)));
}

Result<void> Viewer::run() { return impl_->run(); }
void Viewer::choose_file(std::string kind, std::string endings, std::function<void(Result<std::optional<std::filesystem::path>>)> done) {
    Task task;
    task.file = FileWanted{std::move(kind), std::move(endings), std::move(done)};
    impl_->post(std::move(task));
}
void Viewer::stop() {
    impl_->stopping = true;
    impl_->window->wake();
}
Status Viewer::status() const { return impl_->status(); }
void Viewer::change(Change change, std::function<void(Result<Status>)> done) { impl_->post({.change = std::move(change), .changed = std::move(done), .record = {}, .recorded = {}}); }
void Viewer::record(RecordDesc desc, std::function<void(Result<Recording>)> done) { impl_->post({.change = {}, .changed = {}, .record = std::move(desc), .recorded = std::move(done)}); }
void Viewer::measure(std::uint32_t pictures, std::shared_ptr<const std::atomic<bool>> cancelled, std::function<void(Result<PassTimes>)> done) {
    impl_->post({.change = {}, .changed = {}, .record = {}, .recorded = {}, .measure = Measuring{.pictures = pictures, .cancelled = std::move(cancelled), .done = std::move(done)}});
}
Window& Viewer::window() { return *impl_->window; }

}  // namespace aether::window
