#include "aether/window/viewer.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <format>
#include <thread>

#include "aether/render/framing.h"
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

    bool add(render::LivePicture picture, double seconds) {  // false if it is too far behind
        const std::lock_guard lock(mutex_);
        if (queue_.size() >= kMaxQueued) return false;
        queue_.emplace_back(std::move(picture), seconds);
        wake_.notify_one();
        return true;
    }
    Result<void> finish(double seconds) {
        join();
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
            const auto& [picture, seconds] = queue_.front();
            lock.unlock();
            const double begin = Window::now();
            if (error_) error_ = writer_->add(picture.rgba, picture.pitch, seconds);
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
    std::deque<std::pair<render::LivePicture, double>> queue_;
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
    std::optional<double> input, edit;  // the oldest event and the oldest edit of the scene that it is the first to show
    std::optional<double> shown;
    bool known = false;               // the display has reported, or never will
};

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
    std::vector<double> times;         // of those in the file or left out by the encoder
    bool ending = false;               // nothing more is drawn for it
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
    rhi::SwapchainDesc chain;

    std::atomic<bool> stopping = false;
    std::atomic<double> edited = 0;  // when the scene changed, if no picture has begun since
    FlyCamera fly;
    bool flying = false;
    render::RenderCamera camera;
    std::optional<float> ev100;
    EntityId followed{};
    bool cut = true;

    render::LiveScene::View shown;  // what the last picture was drawn from
    bool settled = false, stale = true;
    bool idle = false;
    std::string problem;
    double last_begun = 0, last_title = 0;
    std::optional<double> input;  // the oldest event since the last picture
    std::uint64_t presents = 0;
    std::deque<Drawn> recent;     // the last second of pictures
    std::deque<std::pair<double, double>> gpu;  // when it was reported, milliseconds
    std::deque<double> latencies, edit_latencies;
    bool display_reports = false;
    std::unique_ptr<Running> recording;

    mutable std::mutex mutex;
    std::deque<Task> tasks;  // guarded by mutex, as `closed` and `public_status`
    bool closed = false;
    Status public_status;

    Impl(ViewerDesc d, std::shared_ptr<render::LiveScene> scene, Logger& logger) : desc(std::move(d)), live(std::move(scene)), log(logger) {}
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
        auto gpu_device = rhi::Device::create({.logger = &log, .label = "window"});
        if (!gpu_device) return fail(std::move(gpu_device.error()));
        device.emplace(std::move(*gpu_device));
        const Size size = window->pixels();
        chain = {.native_layer = window->native_layer(), .format = rhi::Format::bgra8_unorm, .width = size.width, .height = size.height, .vsync = desc.vsync};
        auto images = device->create_swapchain(chain);
        if (!images) return fail(std::move(images.error()));
        swapchain = std::move(*images);
        auto drawing = render::Renderer::create(*device, {.shaders = desc.shaders});
        if (!drawing) return fail(std::move(drawing.error()));
        renderer = std::move(*drawing);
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

    // ---- input and camera

    void take(const std::vector<Event>& events) {
        for (const Event& e : events) {
            using enum Event::Type;
            switch (e.type) {
                case close: stopping = true; break;
                case shown: case resized: case display_changed: case fullscreen_changed: stale = true; break;
                case key:
                    if (e.down && !e.repeat && e.key == Key::home) follow_scene();
                    if (e.down && !e.repeat && e.key == Key::f) (void)window->set_fullscreen(!window->fullscreen());
                    break;
                default: break;
            }
            const bool was_turning = fly.turning();
            if (!fly.handle(e)) continue;
            if (fly.turning() != was_turning) window->capture_mouse(fly.turning());
            if (!input && (e.type == key || e.type == mouse_move || e.type == pad_axis) && !e.repeat) input = e.time;
        }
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
        if (auto rest = renderer->finish_live(); !rest) problem = rest.error().front().message;
        rhi::SwapchainDesc next = chain;
        next.width = size.width;
        next.height = size.height;
        if (auto ok = device->configure_swapchain(swapchain, next); !ok) problem = ok.error().front().message;
        else chain = next;
        stale = true;
    }

    bool wanted() {
        const render::LiveScene::View now = live->get();
        if (!now.scene) return false;
        const bool changed = now.scene != shown.scene || !(now.settings == shown.settings);
        if (!problem.empty()) return changed || stale;  // the same again would fail again
        return changed || stale || !settled || recording || fly.moving();
    }

    // Draws and presents one picture. False if the system had no image for it.
    bool draw(bool in_resize = false) {
        // Waits for the display. Input is read after that, and is as fresh as can be.
        const auto image = device->acquire(swapchain);
        if (!image) {
            if (!image.error().front().retryable) give_up(image.error());
            return false;
        }
        const double begun = Window::now();
        if (!in_resize) take(window->poll());
        // In this order, so that the scene has what the time says.
        const double edit = edited.exchange(0);
        const render::LiveScene::View now = live->get();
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
                                     .settings = now.settings, .cut = std::exchange(cut, false), .read_back = r != nullptr && r->encoder != nullptr}, swapchain);
        last_begun = begun;
        shown = now;
        stale = false;
        if (!drawn) {
            give_up(drawn.error());
            return true;
        }
        problem.clear();
        settled = drawn->settled;
        ++presents;
        Drawn mark{.present = presents, .begun = begun, .input = std::exchange(input, std::nullopt)};
        if (edit > 0) mark.edit = edit;
        recent.push_back(mark);
        for (const double ms : drawn->gpu_ms) gpu.emplace_back(begun, ms);
        if (r) {
            if (r->warm_up > 0) {
                --r->warm_up;
            } else {
                if (!r->start) {
                    r->start = begun;
                    r->result.first_ev100 = drawn->ev100;
                    r->result.first_revision = now.scene->revision;
                }
                r->drawn.push_back(mark);
                r->result.last_ev100 = drawn->ev100;
                r->result.last_revision = now.scene->revision;
                r->result.shadows = drawn->shadows;
                r->result.settings = now.settings;
                r->result.gpu_ms.insert(r->result.gpu_ms.end(), drawn->gpu_ms.begin(), drawn->gpu_ms.end());
                if (begun - *r->start >= r->desc.seconds) r->ending = true;
            }
            keep(*r, std::move(drawn->pictures));
        }
        return true;
    }

    void give_up(const Errors& errors) {
        problem = errors.front().message;
        say(LogLevel::error, "cannot draw: " + problem);
        (void)renderer->finish_live();
        cut = true;
        if (recording) end_recording(fail(errors));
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
                return &*it;
            };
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
        while (!gpu.empty() && gpu.front().first < newest - 1) gpu.pop_front();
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
            auto made = Encoder::create({.path = task.record->path, .width = chain.width, .height = chain.height, .fps = task.record->fps, .realtime = true});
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
        if (r.ending) {
            auto rest = renderer->finish_live();
            if (!rest) return end_recording(fail(std::move(rest.error())));
            r.result.gpu_ms.insert(r.result.gpu_ms.end(), rest->gpu_ms.begin(), rest->gpu_ms.end());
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
            if (!r.encoder || r.encoder->add(std::move(picture), time - r.times.front())) ++r.result.pictures;
            else ++r.result.not_encoded;
        }
        if (!r.ending) return;
        if (r.times.empty()) return end_recording(fail(ErrorCode::timeout, "the display showed no picture in this time"));
        r.result.pace = pace_of(r.times);
        for (std::size_t i = 1; i < r.times.size(); ++i) r.result.frame_ms.push_back((r.times[i] - r.times[i - 1]) * 1000);
        r.result.display_times = display_reports;
        r.result.pixels = {chain.width, chain.height};
        r.result.display = window->display();
        r.result.fullscreen = window->fullscreen();
        r.result.gpu = device->name();
        if (r.encoder) {
            const double last = r.times.back() - r.times.front() + r.result.pace.median_ms / 1000;
            if (auto ok = r.encoder->finish(last); !ok) return end_recording(fail(std::move(ok.error())));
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
            if (recording && (c.pixels || c.fullscreen || c.display)) return fail(ErrorCode::conflict, "the window is being recorded");
            if (c.display)
                if (auto ok = window->move_to_display(*c.display); !ok) return ok;
            if (c.pixels)
                if (auto ok = window->resize(*c.pixels); !ok) return ok;
            if (c.fullscreen)
                if (auto ok = window->set_fullscreen(*c.fullscreen); !ok) return ok;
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
                 .idle = idle && !(window->visible() && wanted()), .flying = flying, .camera = camera, .settings = shown.settings, .pictures = presents, .not_shown = not_shown_};
        if (first_picture_ > 0) s.first_picture = first_picture_;
        std::vector<double> times, ms;
        for (const Drawn& d : recent)
            if (d.shown || !display_reports) times.push_back(d.shown.value_or(d.begun));
        s.pace = pace_of(times);
        s.display_times = display_reports;
        for (const auto& [when, value] : gpu) ms.push_back(value);
        s.gpu_ms = percentile(ms, 0.5);
        if (!latencies.empty()) s.input_ms = percentile({latencies.begin(), latencies.end()}, 0.5);
        if (!edit_latencies.empty()) s.edit_ms = percentile({edit_latencies.begin(), edit_latencies.end()}, 0.5);
        s.problem = problem;

        const std::string sizes = std::format("{} mode, {}x{} drawn, {}x{} shown", render::to_string(shown.settings.mode), chain.width, chain.height, chain.width, chain.height);
        if (!problem.empty()) window->set_title(std::format("{} | cannot draw: {}", desc.title, problem));
        else if (idle) window->set_title(std::format("{} | idle | {}", desc.title, sizes));
        else window->set_title(std::format("{} | {:.0f} fps, {:.1f} ms, GPU {:.1f} ms | {}{}", desc.title, s.pace.fps, s.pace.median_ms, s.gpu_ms, sizes, recording ? " | recording" : ""));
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

    void run() {
        while (!stopping) {
            work();
            resize();
            const bool visible = window->visible();
            if ((visible || recording) && wanted()) {
                if (std::exchange(idle, false)) {  // the pause is not a slow picture
                    recent.clear();
                    gpu.clear();
                }
                draw();
                read_timings();
                if (recording) advance_recording();
                if (const double now = Window::now(); now - last_title > 0.5) {
                    last_title = now;
                    publish();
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
    }
};

Viewer::Viewer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Viewer::~Viewer() = default;

Result<std::unique_ptr<Viewer>> Viewer::create(const ViewerDesc& desc, std::shared_ptr<render::LiveScene> scene, Logger& log) {
    auto impl = std::make_unique<Impl>(desc, std::move(scene), log);
    if (auto ok = impl->open(); !ok) return fail(std::move(ok.error()));
    return std::unique_ptr<Viewer>(new Viewer(std::move(impl)));
}

Result<void> Viewer::run() {
    impl_->run();
    return {};
}
void Viewer::stop() {
    impl_->stopping = true;
    impl_->window->wake();
}
Status Viewer::status() const { return impl_->status(); }
void Viewer::change(Change change, std::function<void(Result<Status>)> done) { impl_->post({.change = std::move(change), .changed = std::move(done), .record = {}, .recorded = {}}); }
void Viewer::record(RecordDesc desc, std::function<void(Result<Recording>)> done) { impl_->post({.change = {}, .changed = {}, .record = std::move(desc), .recorded = std::move(done)}); }
Window& Viewer::window() { return *impl_->window; }

}  // namespace aether::window
