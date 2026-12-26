#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>

#include "aether/platform/files.h"
#include "aether/render/image.h"
#include "aether/video/video_writer.h"
#include "render_state.h"

namespace aether::nexus {

// ---- movement

namespace {
Result<std::vector<render::PathKey>> path_of(const Json& given, const render::RenderCamera& start) {
    std::vector<render::PathKey> out;
    float fov = start.fov_y;
    for (std::size_t i = 0; const Json& k : *given.as_array()) {
        const std::string at = std::format("path[{}]", i++);
        const Json *look = k.find("look_at"), *direction = k.find("direction");
        if ((look != nullptr) == (direction != nullptr)) return fail(ErrorCode::invalid_value, "give look_at or direction, one of them", at);
        if (const Json* f = k.find("fov_y")) {
            auto parsed = angle(*f, at + ".fov_y");
            if (!parsed) return fail(std::move(parsed.error()));
            fov = *parsed;
        }
        const Vec3 eye = vector(*k.find("position")), v = vector(look ? *look : *direction);
        const render::PathKey key{.time = *number_in(k, "time"), .position = eye, .look_at = look ? v : Vec3{eye.x + v.x, eye.y + v.y, eye.z + v.z}, .fov_y = fov};
        if (!apart(key.position, key.look_at)) return fail(ErrorCode::invalid_value, "the camera looks at the point where it is", at);
        if (!out.empty() && key.time <= out.back().time) return fail(ErrorCode::invalid_value, "times must ascend", at + ".time");
        out.push_back(key);
    }
    return out;
}

}  // namespace

render::RenderCamera Movement::at(render::RenderCamera base, double time, double seconds) const {
    if (!path.empty()) {
        const render::RenderCamera on_path = render::along(path, time);
        base.transform = on_path.transform;
        base.fov_y = on_path.fov_y;
        base.orthographic = false;
    }
    return turn ? render::orbit(base, turn->first, turn->second * static_cast<float>(std::clamp(time / seconds, 0.0, 1.0))) : base;
}

double Movement::seconds(const Json& args) const {
    if (const auto given = number_in(args, "seconds")) return *given;
    return path.empty() ? 5 : std::clamp(path.back().time, 0.1, kMaxVideoSeconds);
}

Result<Movement> movement(const Json& args, const View& view, const render::RenderScene& scene) {
    Movement out;
    if (const Json* p = args.find("path")) {
        auto keys = path_of(*p, view.camera);
        if (!keys) return fail(std::move(keys.error()));
        out.path = std::move(*keys);
    }
    if (const Json* o = args.find("orbit")) {
        std::optional<Vec3> center = view.center;
        if (const Json* c = o->find("center")) center = vector(*c);
        if (!center)
            if (const auto b = render::subject(scene)) center = Vec3{(b->min.x + b->max.x) / 2, (b->min.y + b->max.y) / 2, (b->min.z + b->max.z) / 2};
        out.turn = {center.value_or(Vec3{}), static_cast<float>(number_in(*o, "degrees").value_or(90) * std::numbers::pi / 180)};
    }
    return out;
}

std::vector<Field> movement_shape() {
    using namespace shape;
    return {{"path", array(object({{"time", number("Seconds", 0, kMaxVideoSeconds), true}, {"position", point_shape("Where the eye is, in metres"), true}, {"look_at", point_shape("The point it looks at")},
                                   {"direction", point_shape("Or the direction it looks in")}, {"fov_y", any("As in view. Default: as before")}}), "The camera moves smoothly through these", 2, 200)},
            {"orbit", object({{"degrees", number("In all; positive moves the camera to its right. Default 90", -3600, 3600)}, {"center", point_shape("Default: what the view shows")}}, "Turn around a point at constant speed")},
            {"seconds", number("Default 5, or the length of path", 0.1, kMaxVideoSeconds)}};
}

// ---- videos

namespace {

constexpr int kWarmUp = 8;  // pictures of the first view before the clock starts

using render::RenderCamera;

struct Video {
    std::filesystem::path directory;
    std::string name;
    bool realtime = true, png = false, ui = true;
    std::uint32_t width = 0, height = 0, frames = 16;
    double seconds = 0, fps = 60;
    render::Settings settings;
    bool sky_visibility = false;  // as drawn
    std::optional<float> ev100;
    bool camera_exposes = false;  // the exposure is the followed camera's, as it is at each picture

    std::shared_ptr<const render::RenderScene> scene;
    std::shared_ptr<render::LiveScene> live;  // set: the scene is the latest of these
    std::shared_ptr<void> watching;
    RenderCamera start;
    std::optional<EntityId> follow;  // a camera that the simulation may move
    Movement movement;

    std::shared_ptr<const std::atomic<bool>> cancelled;
    const std::atomic<bool>* cancel_flag = nullptr;
    Clock::time_point deadline;
    Json result = Json::make_object();
    Json::Array warnings;
    Logger* log = nullptr;  // of the engine

    RenderCamera camera(double t, const render::RenderScene& now) const {
        RenderCamera base = start;
        if (follow)
            if (const RenderCamera* c = now.camera(*follow)) base = *c;
        return movement.at(base, t, seconds);
    }
    Result<void> go_on(const std::atomic<bool>& stopping) const {
        if (stopping) return fail(ErrorCode::cancelled, "the engine is shutting down");
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) return fail(ErrorCode::cancelled, "the capture was cancelled");
        if (Clock::now() > deadline)
            return fail(Error{.code = ErrorCode::timeout, .message = "the video ran out of time", .hint = "Raise timeout_ms, or ask for less", .retryable = true});
        return {};
    }
    void draws_with(const render::LiveResult& drawn) {
        result.set("upscaler", render::to_string(drawn.upscaler));
        if (!drawn.upscaler_problem.empty() && std::exchange(upscaler_problem, drawn.upscaler_problem).empty()) upscaler_warning(drawn.upscaler_problem, warnings);
    }
    std::string upscaler_problem;
};

double percentile(std::vector<double> v, double share) {
    if (v.empty()) return 0;
    const auto at = v.begin() + static_cast<std::ptrdiff_t>(share * static_cast<double>(v.size() - 1) + 0.5);
    std::ranges::nth_element(v, at);
    return *at;
}

Result<void> make_directory(const std::filesystem::path& path) {
    std::error_code error;
    std::filesystem::create_directories(path, error);
    if (error) return fail(ErrorCode::permission_denied, "cannot create " + path.string() + ": " + error.message());
    return {};
}

double since(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

// Draws as a window would, against the clock, and records each picture at the time it shows.
Result<void> record(Video& v, render::Renderer& renderer, const std::atomic<bool>& stopping) {
    const auto file = v.directory / (v.name + ".mp4");
    auto writer = video::VideoWriter::create({.path = file, .width = v.width, .height = v.height, .fps = v.fps, .realtime = true});
    if (!writer) return fail(std::move(writer.error()));

    std::vector<double> times, gpu, writing;
    render::Shadows shadows{};
    std::vector<float> ev;
    std::size_t written = 0;
    const auto take = [&](render::LiveResult& r) -> Result<void> {
        for (const render::LivePicture& p : r.pictures) {
            if (p.number < kWarmUp) continue;
            const auto begin = Clock::now();
            if (auto ok = (*writer)->add(p.rgba, p.pitch, times.at(static_cast<std::size_t>(p.number) - kWarmUp)); !ok) return ok;
            writing.push_back(since(begin) * 1000);
            ++written;
        }
        return {};
    };
    ui::Painter painter{v.log};
    std::shared_ptr<const ui::Picture> screens;  // of the simulation, with its latest scene
    bool shown = false;
    const auto draw = [&](double t, double step, bool cut) -> Result<void> {
        if (v.live) {
            const render::LiveScene::View now = v.live->get();
            v.scene = now.scene;
            screens = now.ui;
        }
        auto overlay = v.ui ? painter.paint(screens, v.width, v.height) : nullptr;
        shown = shown || overlay != nullptr;
        const RenderCamera camera = v.camera(t, *v.scene);
        auto drawn = renderer.live({.scene = v.scene, .camera = camera, .width = v.width, .height = v.height, .ev100 = v.camera_exposes ? camera.ev100 : v.ev100,
                                    .seconds = static_cast<float>(step), .settings = v.settings, .cut = cut, .read_back = true, .overlay = std::move(overlay)});
        if (!drawn) return fail(std::move(drawn.error()));
        shadows = drawn->shadows;
        v.sky_visibility = drawn->sky_visibility;
        v.draws_with(*drawn);
        ev.push_back(drawn->ev100);
        if (!times.empty()) gpu.insert(gpu.end(), drawn->gpu_ms.begin(), drawn->gpu_ms.end());
        return take(*drawn);
    };
    // Uploads, first uses and the first exposure happen before the clock starts.
    for (int i = 0; i < kWarmUp; ++i)
        if (auto ok = draw(0, 1 / v.fps, i == 0); !ok) return ok;
    ev.clear();

    const auto start = Clock::now();
    std::uint64_t slot = 0, missed = 0;
    for (double now = 0; now < v.seconds; now = since(start)) {
        if (auto ok = v.go_on(stopping); !ok) return ok;
        const double step = times.empty() ? 1 / v.fps : now - times.back();
        times.push_back(now);
        if (auto ok = draw(now, step, false); !ok) return ok;
        const auto next = std::max(slot + 1, static_cast<std::uint64_t>(since(start) * v.fps));  // the slot under way may still be used
        missed += next - slot - 1;
        slot = next;
        std::this_thread::sleep_until(start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(static_cast<double>(slot) / v.fps)));
    }
    auto rest = renderer.finish_live();
    if (!rest) return fail(std::move(rest.error()));
    const double elapsed = since(start);  // until the last picture was complete
    gpu.insert(gpu.end(), rest->gpu_ms.begin(), rest->gpu_ms.end());
    if (auto ok = take(*rest); !ok) return ok;
    if (auto ok = (*writer)->finish(v.seconds); !ok) return ok;

    std::vector<double> steps;
    for (std::size_t i = 1; i < times.size(); ++i) steps.push_back((times[i] - times[i - 1]) * 1000);
    v.result.set("path", file.string()).set("pictures", written).set("samples_per_picture", "1, with earlier pictures reprojected");
    v.result.set("measured", Json(Json::Object{{"fps", static_cast<double>(times.size()) / std::max(elapsed, 1e-9)}, {"seconds", elapsed}, {"missed", missed},
                                               {"frame_ms", Json(Json::Object{{"median", percentile(steps, 0.5)}, {"p95", percentile(steps, 0.95)}, {"p99", percentile(steps, 0.99)}, {"max", percentile(steps, 1)}})},
                                               {"gpu_ms", Json(Json::Object{{"median", percentile(gpu, 0.5)}, {"p95", percentile(gpu, 0.95)}, {"max", percentile(gpu, 1)}})},
                                               {"encode_ms", Json(Json::Object{{"median", percentile(writing, 0.5)}, {"max", percentile(writing, 1)}})}}));
    if (missed * 50 > times.size())
        v.warnings.push_back(warning("too_slow", std::format("{} of {} pictures came too late for {} per second; the video shows the real pace", missed, slot, v.fps)));
    v.result.set("ev100", Json(Json::Object{{"first", ev.front()}, {"last", ev.back()}}));
    note_what_was_used(v.result, v.settings, shadows, v.sky_visibility);
    v.result.set("ui", shown);
    return {};
}

// Takes as long as it takes for each picture.
Result<void> render_offline(Video& v, render::Renderer& renderer, const std::atomic<bool>& stopping) {
    const auto count = static_cast<std::size_t>(std::max(1.0, std::round(v.seconds * v.fps)));
    const auto folder = v.directory / v.name;
    const auto file = v.directory / (v.name + ".mp4");
    std::unique_ptr<video::VideoWriter> writer;
    if (v.png) {
        if (auto ok = make_directory(folder); !ok) return ok;
        // An earlier, longer sequence of this name must not live on behind the new one.
        std::error_code ignored;
        for (const auto& old : std::filesystem::directory_iterator(folder, ignored)) {
            const std::string name = old.path().filename().string();
            if (name.starts_with("frame_") && name.ends_with(".png")) std::filesystem::remove(old.path(), ignored);
        }
    } else {
        auto made = video::VideoWriter::create({.path = file, .width = v.width, .height = v.height, .fps = v.fps});
        if (!made) return fail(std::move(made.error()));
        writer = std::move(*made);
    }
    const auto start = Clock::now();
    std::optional<float> metered;
    std::vector<double> gpu;
    std::vector<float> ev;
    render::Shadows shadows{};
    std::uint64_t bad = 0;
    for (std::size_t i = 0; i < count; ++i) {
        render::RenderRequest request{.scene = v.scene, .camera = v.camera(static_cast<double>(i) / v.fps, *v.scene), .width = v.width, .height = v.height, .frames = v.frames};
        request.ev100 = v.ev100 ? v.ev100 : metered;
        request.metered = !v.ev100;
        request.settings = v.settings;
        request.buffers = {render::Buffer::final, render::Buffer::hdr};
        request.checkpoint = [&] { return v.go_on(stopping); };
        auto drawn = renderer.render(request);
        if (!drawn) return fail(std::move(drawn.error()));
        // Exposure follows as it does in real time.
        if (!metered) metered = drawn->ev100 + v.settings.exposure_compensation;
        if (drawn->measured_ev100) metered = render::adapted_ev100(*metered, *drawn->measured_ev100 + v.settings.exposure_compensation, static_cast<float>(1 / v.fps));
        gpu.push_back(drawn->gpu_ms);
        ev.push_back(drawn->ev100);
        shadows = drawn->shadows;
        v.sky_visibility = drawn->sky_visibility;
        v.result.set("upscaler", render::to_string(drawn->upscaler));
        const auto numbers = render::statistics(drawn->images[1]);
        bad += numbers.nan_count + numbers.infinite_count;
        const render::Image& image = drawn->images[0];
        Result<void> kept;
        if (v.png) kept = platform::write_file_atomic(folder / std::format("frame_{:05}.png", i), render::encode_png(image.width, image.height, image.bytes));
        else kept = writer->add(std::as_bytes(std::span(image.bytes)), image.width * 4, static_cast<double>(i) / v.fps);
        if (!kept) return kept;
    }
    if (writer)
        if (auto ok = writer->finish(static_cast<double>(count) / v.fps); !ok) return ok;
    v.result.set("path", v.png ? folder.string() : file.string()).set("pictures", count).set("samples_per_picture", v.frames).set("nan_pixels", bad);
    v.result.set("offline", Json(Json::Object{{"seconds", since(start)}, {"gpu_ms_per_sample", percentile(gpu, 0.5)}}));
    v.result.set("ev100", Json(Json::Object{{"first", ev.front()}, {"last", ev.back()}}));
    if (bad != 0) v.warnings.push_back(warning("not_finite", std::format("{} pixels are not finite numbers", bad)));
    note_what_was_used(v.result, v.settings, shadows, v.sky_visibility);
    return {};
}

Result<Reply> capture_video(Call& call) {
    Engine::Impl& engine = call.engine;
    const Json& args = call.args;
    RenderState& r = render_state(engine);
    auto v = std::make_shared<Video>();
    v->log = &engine.logger;
    const bool asked_running = text_of(args, "world") == "running";
    const auto flag = [&](std::string_view key, bool otherwise) { return args.find(key) ? *args.find(key)->as_bool() : otherwise; };
    v->realtime = flag("realtime", true);
    v->png = text_of(args, "format") == "png";
    if (asked_running && !engine.sim.world)
        return fail({.code = ErrorCode::not_found, .message = "simulation is stopped, so there is no running world", .path = "world", .hint = "Use sim.play or sim.step first"});
    if (asked_running && call.txn) return fail(ErrorCode::invalid_value, "a transaction shows its own scene, not the running world", "world");
    const bool running = shows_run(engine, call.txn, args);  // as capture
    if (running && !v->realtime)
        return fail({.code = ErrorCode::invalid_value, .message = "the simulation runs in real time, so its video must too", .path = "realtime",
                     .hint = "world \"authored\" films the scene as edited offline; while there is a run, a video without world is of the run"});
    if (v->realtime && v->png) return fail({.code = ErrorCode::invalid_value, .message = "PNG files cannot be written in real time", .path = "format", .hint = "Use realtime=false, or format mp4"});
    // A simulation goes on while one waits, so its video starts at once unless asked otherwise.
    if (waits_for_assets(call, running ? *engine.sim.world : engine.authored, !running)) return after_assets(call, &capture_video);
    if (v->realtime && args.find("frames")) return fail(ErrorCode::invalid_value, "in real time there is one sample per picture; frames needs realtime=false", "frames");
    v->width = static_cast<std::uint32_t>(number_in(args, "width").value_or(1280));
    v->height = static_cast<std::uint32_t>(number_in(args, "height").value_or(720));
    if (v->width % 2 != 0 || v->height % 2 != 0) return fail(ErrorCode::invalid_value, "a video's width and height must be even", v->width % 2 != 0 ? "width" : "height");
    v->frames = static_cast<std::uint32_t>(number_in(args, "frames").value_or(16));
    v->fps = number_in(args, "fps").value_or(60);
    v->settings = r.settings;
    if (const Json* s = args.find("settings")) {
        auto own = changed(r.settings, *s, "settings.");
        if (!own) return fail(std::move(own.error()));
        v->settings = *own;
    }
    auto name = capture_name(args, r);
    if (!name) return fail(std::move(name.error()));
    v->name = std::move(*name);
    auto directory = capture_directory(engine);
    if (!directory) return fail(std::move(directory.error()));
    v->directory = std::move(*directory);

    if (running) {
        v->live = r.live;
        v->watching = render::LiveScene::watch(r.live);
        engine.publish_live();
        v->scene = r.live->get().scene;
        v->ui = !args.find("ui") || *args.find("ui")->as_bool();
    } else {
        v->scene = r.authored_scene(engine);
    }
    const render::RenderScene& scene = *v->scene;
    auto view = viewpoint(args, running ? *engine.sim.world : engine.authored, scene, static_cast<float>(v->width) / static_cast<float>(v->height));
    if (!view) return fail(std::move(view.error()));
    v->start = view->camera;
    if (view->source == "camera") v->follow = view->camera.entity;
    auto exposed = exposure(args, *view);
    if (!exposed) return fail(std::move(exposed.error()));
    v->ev100 = exposed->ev100;
    const Json* asked = args.find("exposure");  // neither a number nor "auto"
    v->camera_exposes = v->follow && (!asked || (asked->as_string() && *asked->as_string() == "camera"));

    auto moves = movement(args, *view, scene);
    if (!moves) return fail(std::move(moves.error()));
    v->movement = std::move(*moves);
    v->seconds = v->movement.seconds(args);
    v->cancel_flag = call.cancel_flag;
    v->deadline = call.deadline;
    if (v->realtime && Clock::now() + std::chrono::duration<double>(v->seconds) > call.deadline)
        return fail({.code = ErrorCode::invalid_value, .message = "the command's time limit is shorter than the video", .path = "seconds", .hint = "Raise timeout_ms"});

    Json& out = v->result;
    out.set("path", "").set("how", v->realtime ? "captured in real time" : "rendered offline, not in real time").set("realtime", v->realtime);
    out.set("mode", render::to_string(v->settings.mode)).set("indirect_light", indirect_light(v->settings));
    set_sizes(out, v->settings, v->width, v->height);
    out.set("fps", v->fps).set("seconds", v->seconds).set("settings", to_json(v->settings)).set("world", running ? "running" : "authored");
    out.set("scene_revision", scene.revision).set("view", describe(*view)).set("exposure", exposed->source);
    scene_warnings(scene, v->warnings);
    incomplete_warning(engine.incomplete_assets(running ? *engine.sim.world : engine.authored), v->warnings);
    for (Json& issue : engine.asset_issues(running ? *engine.sim.world : engine.authored)) v->warnings.push_back(std::move(issue));

    Reply reply;
    reply.later = [service = &r.service, v](std::function<void(Result<Reply>)> done) {
        const auto work = [v](render::Renderer& renderer, const std::atomic<bool>& stopping) -> Result<void> {
            if (auto ok = v->go_on(stopping); !ok) return ok;
            if (auto ok = make_directory(v->directory); !ok) return ok;
            auto ended = v->realtime ? record(*v, renderer, stopping) : render_offline(*v, renderer, stopping);
            if (!ended) (void)renderer.finish_live();
            return ended;
        };
        auto accepted = service->submit(work, [v, done](Result<void> ended, const std::string& gpu) {
            v->watching = nullptr;
            if (!ended) return done(fail(std::move(ended.error())));
            v->result.set("gpu", gpu);
            const auto file = v->directory / (v->name + ".json");
            Json record_ = v->result;
            record_.set("warnings", Json(v->warnings));
            if (auto ok = platform::write_file_atomic(file, write_json(record_, JsonStyle::pretty) + "\n"); !ok) return done(fail(std::move(ok.error())));
            Reply answer;
            answer.result = std::move(v->result);
            answer.result.set("record", file.string());
            answer.warnings = std::move(v->warnings);
            done(std::move(answer));
        });
        if (!accepted) done(fail(std::move(accepted.error())));
    };
    return reply;
}

}  // namespace

void register_video_commands(Registry& registry) {
    using namespace shape;
    CommandSpec spec
        {.name = "capture.video",
         .doc = "Record a video, or a sequence of images, under .aether/captures. By default in real time, as a window would show it, with the frame rate measured; "
                "realtime=false renders each picture for as long as it takes. The camera stands still unless path or orbit moves it.",
         .args = object({{"camera", string("ID or /path of an entity with a Camera; followed while the simulation moves it")}, {"view", view_shape()},
                         {"fps", number("Pictures per second. Default 60", 1, 120)},
                         {"width", integer("Pixels, even. Default 1280", 16, 4096)}, {"height", integer("Pixels, even. Default 720", 16, 2304)},
                         {"realtime", boolean("Default true")}, {"frames", integer("With realtime=false: averaged for each picture. Default 16", 1, 1024)},
                         {"format", one_of({"mp4", "png"}, "png: a folder of numbered images, only with realtime=false. Default mp4 (H.264)")},
                         {"exposure", any("\"camera\" (default for a camera entity: automatic unless it has manual_exposure), \"auto\" (default for a view, adapts like an eye), or an EV100 number")},
                         {"settings", settings_shape("As render.settings, for this video only")},
                         {"world", one_of({"authored", "running"}, "running: the simulation, as it goes on, filmed in real time only. authored: the scene as saved and edited. Default, as capture: running while there is a run, also a stepped or paused one; the result says which was filmed")},
                         {"name", string("File name without ending; an existing file is replaced. Default: time and number", 100)},
                         {"ui", boolean("Of the running world: draw what ui() of the scripts shows over the picture. Default true")}}),
         .result = object({{"path", string("The video, or the folder of images")}, {"record", string("File with this result")}, {"how", string("Whether in real time")}, {"realtime", boolean("")}, {"ui", boolean("The pictures have the screens of ui() over them")},
                           {"mode", string("")}, {"indirect_light", string("")}, {"internal_size", array(integer(""), "Pixels rendered")}, {"upscaler", string("none, own, or metalfx: Apple's while something moves, and our own accumulation at rest")}, {"output_size", array(integer(""), "")},
                           {"fps", number("As asked for")}, {"measured", map("In real time: fps reached, missed pictures, times per frame, GPU and encoder")}, {"offline", map("")}, {"pictures", integer("")},
                           {"samples_per_picture", any("")}, {"seconds", number("")}, {"settings", map("As used")}, {"world", string("")}, {"scene_revision", integer("")}, {"view", map("At the start")},
                           {"exposure", string("")}, {"ev100", map("")}, {"nan_pixels", integer("Only with realtime=false; pictures in real time are not checked")}, {"gpu", string("")}}),
         .handler = &capture_video};
    for (Field& f : movement_shape()) spec.args.fields.push_back(std::move(f));
    for (Field& f : wait_shape(true)) spec.args.fields.push_back(std::move(f));
    registry.add(std::move(spec));
}

}  // namespace aether::nexus
