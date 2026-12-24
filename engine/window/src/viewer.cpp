#include "aether/window/viewer.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <format>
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

// Encodes on a thread of its own, so that the window does not wait for it.
class Encoder {
public:
    static Result<std::unique_ptr<Encoder>> create(const video::VideoWriter::Desc& desc) {
        auto writer = video::VideoWriter::create(desc);
        if (!writer) return fail(std::move(writer.error()));
        return std::unique_ptr<Encoder>(new Encoder(std::move(*writer)));
    }
    ~Encoder() { join(); }

    // False if it is too far behind. What it takes of `sound` it empties; the rest waits for the next picture.
    bool add(render::LivePicture picture, double seconds, std::vector<std::int16_t>& sound) {
        const std::lock_guard lock(mutex_);
        if (queue_.size() >= kMaxQueued) return false;
        queue_.push_back({std::move(picture), seconds, std::exchange(sound, {})});
        wake_.notify_one();
        return true;
    }
    Result<void> finish(double seconds, std::span<const std::int16_t> sound) {
        join();
        if (error_ && !sound.empty()) error_ = writer_->add_sound(sound);
        if (!error_) return fail(std::move(error_.error()));
        return writer_->finish(seconds);
    }
    std::vector<double> take_ms() { return std::move(ms_); }  // after finish()

private:
    explicit Encoder(std::unique_ptr<video::VideoWriter> writer) : writer_(std::move(writer)), thread_([this] { run(); }) {}
    void join() {
        {
            const std::lock_guard lock(mutex_);
            ending_ = true;
        }
        wake_.notify_one();
        if (thread_.joinable()) thread_.join();
    }
    void run() {
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return ending_ || !queue_.empty(); });
            if (queue_.empty()) return;
            // Kept in the queue until it is written, so that the limit counts it.
            const auto& [picture, seconds, sound] = queue_.front();
            lock.unlock();
            const double begin = Window::now();
            if (error_) error_ = writer_->add(picture.rgba, picture.pitch, seconds);
            if (error_ && !sound.empty()) error_ = writer_->add_sound(sound);
            ms_.push_back((Window::now() - begin) * 1000);
            lock.lock();
            queue_.pop_front();
        }
    }

    std::unique_ptr<video::VideoWriter> writer_;
    Result<void> error_;
    std::vector<double> ms_;
    std::mutex mutex_;
    std::condition_variable wake_;
    struct Queued {
        render::LivePicture picture;
        double seconds = 0;
        std::vector<std::int16_t> sound;
    };
    std::deque<Queued> queue_;
    bool ending_ = false;
    std::thread thread_;
};

struct Task {
    std::optional<Change> change;
    std::function<void(Result<Status>)> changed;
    std::optional<RecordDesc> record;
    std::function<void(Result<Recording>)> recorded;
    void refuse(Error error) {
        if (changed) changed(fail(error));
        if (recorded) recorded(fail(error));
    }
};

// A picture that was drawn and presented, until its fate is known.
struct Drawn {
    std::uint64_t present = 0;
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

struct Running {  // a recording
    RecordDesc desc;
    std::function<void(Result<Recording>)> done;
    std::unique_ptr<Encoder> encoder;  // null: only measuring
    Recording result;
    int warm_up = kWarmUp;             // still to be drawn
    int skip = kWarmUp;                // of the pictures that come back, those from warming up
    std::optional<double> start;       // of the first picture after warming up, when begun
    std::deque<Drawn> drawn;           // not yet encoded, in order
    std::deque<render::LivePicture> pictures;
    std::vector<double> gpu_ms;        // of the pictures as they finish, from warming up on
    std::vector<double> times;         // of those in the file or left out by the encoder
    std::vector<std::int16_t> sound;   // taken for the file and not yet handed to the encoder
    std::chrono::steady_clock::time_point sound_origin{};
    double sound_lag = 0;              // a tick, if a simulation runs
    bool ending = false;               // nothing more is drawn for it
    double last = Window::now();       // when its last picture was drawn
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

    mutable std::mutex mutex;
    std::deque<Task> tasks;  // guarded by mutex, as `closed` and `public_status`
    bool closed = false;
    Status public_status;

    Impl(ViewerDesc d, std::shared_ptr<render::LiveScene> scene, Logger& logger) : desc(std::move(d)), live(std::move(scene)), log(logger), max_fps(desc.max_fps) {}
    ~Impl() {
        live->on_change({});
        close();
        renderer.reset();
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
        renderer.reset();
        swapchain = {};
        device.reset();
        auto gpu_device = rhi::Device::create({.logger = &log, .label = "window"});
        if (!gpu_device) return fail(std::move(gpu_device.error()));
        device.emplace(std::move(*gpu_device));
        const Size size = window->pixels();
        hz = window->display().hz;
        chain = {.native_layer = window->native_layer(), .format = rhi::Format::bgra8_unorm, .width = size.width, .height = size.height, .vsync = desc.vsync, .max_fps = rate(), .frame_latency = even.latency()};
        auto images = device->create_swapchain(chain);
        if (!images) return fail(std::move(images.error()));
        swapchain = std::move(*images);
        auto drawing = render::Renderer::create(*device, {.shaders = desc.shaders});
        if (!drawing) return fail(std::move(drawing.error()));
        renderer = std::move(*drawing);
        device_since = Window::now();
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
                if (e.key == Key::escape) {
                    if (e.down) hold_mouse(false);
                    return true;
                }
                if (!e.repeat) d.key(input::key_name(static_cast<std::uint16_t>(e.key)), e.down);
                if (!input && !e.repeat) input = e.time;
                return true;
            case mouse_button: {
                const auto at = static_cast<std::size_t>(e.button);
                if (!holding) {  // the click that takes the mouse is not the game's
                    if (e.down) hold_mouse(true);
                } else if (at < std::size(kMouse) && kMouse[at]) {
                    d.mouse_button(kMouse[at], e.down);
                }
                return true;
            }
            case mouse_move:
                if (holding) {
                    d.mouse_move(e.dx, e.dy);
                    if (!input) input = e.time;
                }
                return true;
            case wheel: return true;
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
                d.release_all();
                pad_axes = {};
                return false;
            default: return false;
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
        if (recording) end_recording(fail(ErrorCode::conflict, "the window changed its size while it was recorded"));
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
        if (auto rest = renderer->finish_live(); !rest) problem = rest.error().front().message;
        if (auto ok = device->configure_swapchain(swapchain, next); !ok) problem = ok.error().front().message;
        else chain = next;
        stale = true;
    }

    bool wanted() {
        const render::LiveScene::View now = live->get();
        if (!now.scene) return false;
        const bool changed = now.scene != shown.scene || now.ui != shown.ui || !(now.settings == shown.settings) || blending;
        if (!problem.empty()) return changed || stale;  // the same again would fail again
        return changed || stale || !settled || recording || fly.moving();
    }

    // Draws and presents one picture. False if the system had no image for it.
    bool draw(bool in_resize = false) {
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
        const auto step = static_cast<float>(std::clamp(begun - last_begun, 0.0, 0.1));
        if (!flying) {
            find_camera(*now.scene);
            if (cut) fly.place(camera.transform);  // before the first step, if a key is held already
        }
        if (fly.move(step)) flying = true;
        if (flying) camera.transform = fly.transform();
        else fly.place(camera.transform);  // where the user will take over

        Running* const r = recording && !recording->ending ? recording.get() : nullptr;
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
        ++presents;
        Drawn mark{.present = presents - presents_before, .begun = begun, .waited = begun - asked, .cpu = Window::now() - begun, .refreshes = even.refreshes(), .latency = chain.frame_latency, .input = std::exchange(input, std::nullopt)};
        if (edit > 0) mark.edit = edit;
        recent.push_back(mark);
        for (const double ms : drawn->gpu_ms) {
            gpu.emplace_back(begun, ms);
            needed.emplace_back(begun, std::max(ms, mark.cpu * 1000));
            if (desc.even_pace && desc.vsync) even.add(begun, needed.back().second, hz > 0 ? 1000 / hz : 0);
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
                r->result.last_ev100 = drawn->ev100;
                r->result.last_revision = now.scene->revision;
                if (!drawn->upscaler_problem.empty()) r->result.upscaler_problem = drawn->upscaler_problem;
                if (begun - *r->start >= r->desc.seconds) r->ending = true;
            }
            r->gpu_ms.insert(r->gpu_ms.end(), drawn->gpu_ms.begin(), drawn->gpu_ms.end());
            keep(*r, std::move(drawn->pictures));
        }
        return true;
    }

    void give_up(const Errors& errors) {
        problem = errors.front().message;
        say(LogLevel::error, "cannot draw: " + problem);
        (void)renderer->finish_live();
        cut = true;
        if (recording && !device->lost()) end_recording(fail(errors));  // else replace_lost_device does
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
                if (recording) recording->result.input_ms.push_back(latencies.back());
            }
        }
        const double newest = recent.empty() ? 0 : recent.back().begun;
        while (!recent.empty() && recent.front().begun < newest - 1) recent.pop_front();
        for (auto* list : {&gpu, &needed})
            while (!list->empty() && list->front().first < newest - 1) list->pop_front();
    }
    double first_picture_ = 0;
    std::uint64_t not_shown_ = 0;

    // ---- recording

    void begin_recording(Task task) {
        const auto refuse = [&](ErrorCode code, std::string text, std::string hint = {}) { task.refuse({.code = code, .message = std::move(text), .hint = std::move(hint)}); };
        if (recording) return refuse(ErrorCode::conflict, "the window is being recorded already");
        if (!live->get().scene) return refuse(ErrorCode::not_found, "there is no scene");
        if (!window->visible()) return refuse(ErrorCode::conflict, "the window is hidden, minimised or covered, so the system shows none of its pictures", "Uncover it, or use capture.video");
        if (!task.record->path.empty() && (chain.width % 2 != 0 || chain.height % 2 != 0))
            return refuse(ErrorCode::invalid_value, std::format("a video's width and height must be even, and the window is {}x{}", chain.width, chain.height), "Use window.set");
        std::unique_ptr<Encoder> encoder;
        if (!task.record->path.empty()) {
            auto made = Encoder::create({.path = task.record->path, .width = chain.width, .height = chain.height, .fps = task.record->fps, .realtime = true,
                                         .sound = static_cast<bool>(task.record->sound)});
            if (!made) return task.recorded(fail(std::move(made.error())));
            encoder = std::move(*made);
        }
        recording = std::make_unique<Running>();
        recording->desc = std::move(*task.record);
        recording->done = std::move(task.recorded);
        recording->encoder = std::move(encoder);
        // None from before arrive after this.
        (void)renderer->finish_live();
        cut = true;
    }
    void keep(Running& r, std::vector<render::LivePicture> pictures) {
        for (render::LivePicture& p : pictures) {
            if (r.skip > 0) --r.skip;
            else r.pictures.push_back(std::move(p));
        }
    }
    void advance_recording() {
        Running& r = *recording;
        if (r.desc.cancelled && r.desc.cancelled->load()) return end_recording(fail(ErrorCode::cancelled, "the recording was cancelled"));
        if (!r.ending && !window->visible()) return end_recording(fail(ErrorCode::conflict, "the window was hidden or covered while it was recorded"));
        // A window can count as visible and still get no images to draw to.
        if (!r.ending && Window::now() - r.last > kStalled) return end_recording(fail(ErrorCode::timeout, std::format("the display asked for no picture for {} seconds", kStalled)));
        if (r.ending) {
            auto rest = renderer->finish_live();
            if (!rest) return end_recording(fail(std::move(rest.error())));
            r.gpu_ms.insert(r.gpu_ms.end(), rest->gpu_ms.begin(), rest->gpu_ms.end());
            keep(r, std::move(rest->pictures));
            // The display reports the last ones some refreshes later.
            for (const double end = Window::now() + 0.3; Window::now() < end && std::ranges::any_of(r.drawn, [](const Drawn& d) { return !d.known; });) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                read_timings();
            }
            for (Drawn& d : r.drawn) d.known = true;
        }
        while (!r.drawn.empty() && r.drawn.front().known && (!r.encoder || !r.pictures.empty())) {
            const Drawn d = r.drawn.front();
            r.drawn.pop_front();
            r.result.all.push_back({.begun = d.begun - *r.start, .shown = d.shown, .waited_ms = d.waited * 1000, .cpu_ms = d.cpu * 1000, .refreshes = d.refreshes, .latency = d.latency, .to_done_ms = d.to_done_ms});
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
        if (!r.ending) return;
        // One GPU time came back for each picture, in order.
        r.gpu_ms.erase(r.gpu_ms.begin(), r.gpu_ms.begin() + std::min<std::ptrdiff_t>(kWarmUp, std::ssize(r.gpu_ms)));
        for (std::size_t i = 0; i < std::min(r.gpu_ms.size(), r.result.all.size()); ++i) r.result.all[i].gpu_ms = r.gpu_ms[i];
        r.result.gpu_ms = std::move(r.gpu_ms);
        if (r.times.empty()) return end_recording(fail(ErrorCode::timeout, "the display showed no picture in this time"));
        r.result.pace = pace_of(r.times);
        for (std::size_t i = 1; i < r.times.size(); ++i) r.result.frame_ms.push_back((r.times[i] - r.times[i - 1]) * 1000);
        r.result.display_times = display_reports;
        r.result.pixels = {chain.width, chain.height};
        r.result.display = window->display();
        r.result.fullscreen = window->fullscreen();
        r.result.max_fps = max_fps;
        r.result.even_pace = desc.even_pace;
        r.result.gpu = device->name();
        if (r.encoder) {
            const double last = r.times.back() - r.times.front() + r.result.pace.median_ms / 1000;
            if (r.desc.sound) r.desc.sound(r.sound_origin, last, true, r.sound);
            r.result.sound = static_cast<bool>(r.desc.sound);
            if (auto ok = r.encoder->finish(last, r.sound); !ok) return end_recording(fail(std::move(ok.error())));
            r.result.encode_ms = r.encoder->take_ms();
        }
        end_recording(std::move(r.result));
    }
    void end_recording(Result<Recording> result) {
        const auto ended = std::move(recording);
        // Without another change the picture would stay one from the recording's camera.
        stale = true;
        if (ended->desc.camera) cut = true;
        ended->done(std::move(result));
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
            if (task.record) begin_recording(std::move(task));
            else apply(std::move(task));
        }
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

        const render::Extent drawn = render::drawn_size(shown.settings, {chain.width, chain.height});
        const std::string sizes = std::format("{} mode, {}x{} drawn, {}x{} shown", render::to_string(shown.settings.mode), drawn.width, drawn.height, chain.width, chain.height);
        if (!problem.empty()) window->set_title(std::format("{} | cannot draw: {}", desc.title, problem));
        else if (idle) window->set_title(std::format("{} | idle | {}", desc.title, sizes));
        else {
            // The rate alone would pass for the engine's speed.
            const std::string held = s.limit == Limit::none || s.needed_ms <= 0 ? "" : std::format(" ({}, {:.0f} possible)", s.limit == Limit::even_pace ? "held back for an even pace" : "limited by max_fps", 1000 / s.needed_ms);
            window->set_title(std::format("{} | {:.0f} fps{}, {:.1f} ms, GPU {:.1f} ms | {}{}", desc.title, s.pace.fps, held, s.pace.median_ms, s.gpu_ms, sizes, recording ? " | recording" : ""));
        }
        const std::lock_guard lock(mutex);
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
            const bool visible = window->visible();
            if ((visible || recording) && wanted()) {
                if (std::exchange(idle, false)) {  // the pause is not a slow picture
                    recent.clear();
                    gpu.clear();
                    needed.clear();
                }
                draw();
                read_timings();
                if (recording && !device->lost()) advance_recording();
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
            const std::vector<Event> events = window->wait();
            take(events);
            if (std::ranges::any_of(events, [](const Event& e) { return e.type != Event::Type::woken; })) publish();
        }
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
void Viewer::stop() {
    impl_->stopping = true;
    impl_->window->wake();
}
Status Viewer::status() const { return impl_->status(); }
void Viewer::change(Change change, std::function<void(Result<Status>)> done) { impl_->post({.change = std::move(change), .changed = std::move(done), .record = {}, .recorded = {}}); }
void Viewer::record(RecordDesc desc, std::function<void(Result<Recording>)> done) { impl_->post({.change = {}, .changed = {}, .record = std::move(desc), .recorded = std::move(done)}); }
Window& Viewer::window() { return *impl_->window; }

}  // namespace aether::window
