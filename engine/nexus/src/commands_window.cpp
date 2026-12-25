#include <algorithm>
#include <mutex>
#include <set>
#include <cmath>
#include <format>
#include <map>

#include "aether/assets/database.h"
#include "aether/platform/files.h"
#include "aether/window/control.h"
#include "render_state.h"

namespace aether::nexus {
namespace {

using render::RenderCamera;
using window::Control;

Result<Control*> the_window(const Engine::Impl& engine) {
    if (engine.window) return engine.window;
    return fail({.code = ErrorCode::not_found, .message = "this engine has no window", .hint = "Start it with `aether run`, without --headless"});
}

Json describe(const window::Display& d) { return Json(Json::Object{{"name", d.name}, {"hz", d.hz}, {"pixels_per_point", d.scale}, {"hdr_headroom", d.hdr_headroom}}); }
std::string_view timed_by(bool display) { return display ? "when the display showed each picture" : "when each picture was begun; this display does not report when it shows one"; }

constexpr std::string_view kWhyLater = "the CPU and then the GPU are done with a picture about when it is to be shown, so pictures are begun a frame earlier and shown a frame later, for an even pace (window.set even_pace false switches that off)";

std::string utc(std::chrono::system_clock::time_point t) { return std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::milliseconds>(t)); }

Json describe(const window::Status& s) {
    const Mat4& t = s.camera.transform;
    Json out = Json::make_object();
    out.set("mode", render::to_string(s.settings.mode));
    set_sizes(out, s.settings, s.pixels.width, s.pixels.height);
    out.set("upscaler", render::to_string(s.upscaler));
    out.set("display", describe(s.display)).set("visible", s.visible).set("focused", s.focused).set("fullscreen", s.fullscreen);
    out.set("position", Json(Json::Array{std::int64_t{s.position.first}, std::int64_t{s.position.second}}));
    Json pacing(Json::Object{{"even_pace", s.even_pace}, {"limited_by", window::to_string(s.limit)}, {"refreshes_per_picture", s.refreshes}});
    if (s.needed_ms > 0) pacing.set("needed_ms", s.needed_ms).set("possible_fps", 1000 / s.needed_ms);
    pacing.set("frame_latency", s.latency);
    if (s.to_done_ms > 0) pacing.set("to_gpu_done_ms", s.to_done_ms);
    if (s.latency > 1) pacing.set("why_a_frame_later", std::string(kWhyLater));
    out.set("max_fps", s.max_fps).set("pacing", std::move(pacing)).set("idle", s.idle).set("pictures", s.pictures).set("not_shown", s.not_shown);
    out.set("fps", s.pace.fps).set("frame_ms", Json(Json::Object{{"median", s.pace.median_ms}, {"max", s.pace.max_ms}})).set("gpu_ms", s.gpu_ms).set("timed_by", timed_by(s.display_times));
    out.set("camera", Json(Json::Object{{"follows_scene", !s.flying}, {"position", vector(Vec3{t.m[12], t.m[13], t.m[14]})}, {"direction", vector(Vec3{-t.m[8], -t.m[9], -t.m[10]})}, {"fov_y", s.camera.fov_y}}));
    if (s.first_picture) out.set("first_picture_ms", *s.first_picture * 1000);
    if (s.input_ms) out.set("input_ms", *s.input_ms);
    if (s.edit_ms) out.set("edit_ms", *s.edit_ms);
    if (s.recording != window::RecordingState::none) {
        Json recording(Json::Object{{"state", window::to_string(s.recording)}});
        if (s.recording_began) recording.set("first_picture_at", utc(*s.recording_began));
        out.set("recording", std::move(recording));
    }
    if (!s.problem.empty()) out.set("problem", s.problem);
    if (s.losses.count > 0) out.set("devices_lost", s.losses.count).set("last_loss", s.losses.last);
    if (!s.upscaler_problem.empty()) out.set("upscaler_problem", s.upscaler_problem);
    return out;
}

Reply when_changed(Control* control, window::Change change) {
    Reply reply;
    reply.later = [control, change = std::move(change)](std::function<void(Result<Reply>)> done) {
        control->change(change, [done](Result<window::Status> status) {
            if (!status) return done(fail(std::move(status.error())));
            Reply answer;
            answer.result = describe(*status);
            done(std::move(answer));
        });
    };
    return reply;
}

using Later = std::function<void(std::function<void(Result<Reply>)>)>;
// The status, once so many pictures more were drawn, with what their passes took.
Later with_passes(Control* control, std::uint32_t pictures, const std::atomic<bool>* flag, Later status) {
    return [control, pictures, flag, status = std::move(status)](std::function<void(Result<Reply>)> done) {
        // Whoever waits for the answer holds the flag, so it lives as long as `done`.
        const auto kept = std::make_shared<std::function<void(Result<Reply>)>>(std::move(done));
        control->measure(pictures, flag ? std::shared_ptr<const std::atomic<bool>>(kept, flag) : nullptr, [kept, status](Result<window::PassTimes> times) {
            if (!times) return (*kept)(fail(std::move(times.error())));
            Json passes = Json::make_object();
            for (const render::PassTime& p : times->passes) passes.set(p.name, p.ms);
            Json gpu(Json::Object{{"pictures", times->gpu_ms.size()}, {"gpu_ms", Json(Json::Object{{"median", window::percentile(times->gpu_ms, 0.5)}, {"p95", window::percentile(times->gpu_ms, 0.95)}, {"max", window::percentile(times->gpu_ms, 1)}})},
                                  {"passes_ms", std::move(passes)}});
            status([kept, gpu = std::move(gpu)](Result<Reply> now) {
                if (now) now->result.set("passes", gpu);
                (*kept)(std::move(now));
            });
        });
    };
}

Result<Reply> window_status(Call& call) {
    auto control = the_window(call.engine);
    if (!control) return fail(std::move(control.error()));
    Reply reply = when_changed(*control, {});
    const auto* database = call.engine.asset_database();
    Json issues(call.engine.asset_issues(call.engine.sim.world ? *call.engine.sim.world : call.engine.authored));
    reply.later = [ask = std::move(reply.later), previews = database ? database->previews() : 0, issues = std::move(issues)](std::function<void(Result<Reply>)> done) {
        ask([done = std::move(done), previews, issues](Result<Reply> status) {
            if (status) status->result.set("previews", previews).set("issues", issues);
            done(std::move(status));
        });
    };
    if (const auto pictures = number_in(call.args, "passes")) reply.later = with_passes(*control, static_cast<std::uint32_t>(*pictures), call.cancel_flag, std::move(reply.later));
    return reply;
}

Result<View> asked_view(Call& call, const window::Status& now) {
    call.engine.publish_live();
    const auto scene = render_state(call.engine).live->get().scene;
    if (!scene) return fail(ErrorCode::not_found, "there is no scene");
    const World& world = call.engine.sim.world ? *call.engine.sim.world : call.engine.authored;
    return viewpoint(call.args, world, *scene, static_cast<float>(now.pixels.width) / static_cast<float>(std::max(1u, now.pixels.height)));
}

Result<Reply> window_set(Call& call) {
    const Json& args = call.args;
    auto control = the_window(call.engine);
    if (!control) return fail(std::move(control.error()));
    window::Change change;
    const auto width = number_in(args, "width"), height = number_in(args, "height");
    if (width.has_value() != height.has_value()) return fail(ErrorCode::invalid_value, "give width and height together", width ? "height" : "width");
    if (width) change.pixels = window::Size{static_cast<std::uint32_t>(*width), static_cast<std::uint32_t>(*height)};
    if (const Json* v = args.find("fullscreen")) change.fullscreen = *v->as_bool();
    if (change.pixels && change.fullscreen.value_or(false)) return fail(ErrorCode::invalid_value, "a full screen has the size of its display", "width");
    if (const auto v = number_in(args, "max_fps")) change.max_fps = static_cast<std::uint32_t>(*v);
    if (const Json* v = args.find("even_pace")) change.even_pace = *v->as_bool();
    if (const auto v = number_in(args, "display")) change.display = static_cast<std::uint32_t>(*v);
    const bool place = args.find("view") || args.find("camera");
    if (const Json* v = args.find("follow_scene")) change.scene_camera = *v->as_bool();
    if (place && change.scene_camera) return fail(ErrorCode::invalid_value, "either follow the scene's camera or go to a view", "follow_scene");
    if (place) {
        auto view = asked_view(call, (*control)->status());
        if (!view) return fail(std::move(view.error()));
        change.camera = view->camera;
    }
    return when_changed(*control, std::move(change));
}

// How many refreshes of the display each picture stayed: {"1": 5990, "2": 4} is nearly even.
Json refreshes(const window::Recording& r) {
    std::map<long, std::uint64_t> count;
    for (const double ms : r.frame_ms) ++count[std::max(1L, std::lround(ms * r.display.hz / 1000))];
    Json out = Json::make_object();
    for (const auto& [n, pictures] : count) out.set(std::to_string(n), pictures);
    return out;
}

// How the rate was held back, so that it does not pass for the engine's speed.
Json pacing(const window::Recording& r) {
    std::uint64_t held = 0, later = 0;
    Json::Array changes, latencies;
    std::uint32_t last = 0, latency = 0;
    for (const auto& p : r.all) {
        held += p.refreshes > 1;
        if (p.refreshes != last) changes.push_back(Json(Json::Object{{"seconds", p.begun}, {"refreshes_per_picture", p.refreshes}}));
        last = p.refreshes;
        later += p.latency > 1;
        if (p.latency != latency) latencies.push_back(Json(Json::Object{{"seconds", p.begun}, {"frame_latency", p.latency}}));
        latency = p.latency;
    }
    Json out(Json::Object{{"even_pace", r.even_pace}, {"max_fps", r.max_fps}, {"pictures_held_back", held}, {"refreshes_per_picture", Json(std::move(changes))},
                          {"frame_latency", Json(std::move(latencies))}, {"pictures_a_frame_later", later}});
    if (later > 0) out.set("why_a_frame_later", std::string(kWhyLater));
    return out;
}

Json measured(const window::Recording& r) {
    const auto times = [](const std::vector<double>& ms) {
        return Json(Json::Object{{"median", window::percentile(ms, 0.5)}, {"p95", window::percentile(ms, 0.95)}, {"p99", window::percentile(ms, 0.99)}, {"max", window::percentile(ms, 1)}});
    };
    // CPU and GPU work on different pictures at the same time, so the slower of the two sets the pace. The display then
    // rounds the interval up to whole refreshes: 13 ms becomes 10 and 20 ms in turn at 100 Hz.
    std::vector<double> cpu, needed, to_done;
    for (const auto& p : r.all) {
        if (p.to_done_ms > 0) to_done.push_back(p.to_done_ms);
        cpu.push_back(p.cpu_ms);
        needed.push_back(std::max(p.cpu_ms, p.gpu_ms));
    }
    Json out(Json::Object{{"fps", r.pace.fps}, {"low_1_percent_fps", r.pace.low_1_fps}, {"seconds", r.pace.seconds},
                          {"frame_ms", Json(Json::Object{{"median", r.pace.median_ms}, {"p95", r.pace.p95_ms}, {"p99", r.pace.p99_ms}, {"max", r.pace.max_ms}})},
                          {"needed_ms", times(needed)}, {"cpu_ms", times(cpu)}, {"gpu_ms", times(r.gpu_ms)}, {"not_shown", r.not_shown}, {"not_encoded", r.not_encoded}, {"timed_by", timed_by(r.display_times)}});
    if (const double ms = window::percentile(needed, 0.5); ms > 0) out.set("possible_fps", 1000 / ms);
    if (r.display_times && r.display.hz > 0) out.set("pictures_by_refreshes", refreshes(r));
    if (!r.encode_ms.empty()) out.set("encode_ms", times(r.encode_ms));
    if (!r.input_ms.empty()) out.set("input_ms", times(r.input_ms));
    if (!to_done.empty()) out.set("to_gpu_done_ms", times(to_done));
    return out;
}

// Which assets were not final during a recording, and until when. Filled at ticks, read when the window is done.
struct Watch {
    std::mutex mutex;
    std::set<std::string> paths;
    double until = 0;  // seconds after the recording was asked for
    bool over = false;
};

std::shared_ptr<Watch> watch_assets(Engine::Impl& engine) {
    auto watch = std::make_shared<Watch>();
    const Clock::time_point start = Clock::now();
    const auto look = [&engine, watch, start](Clock::time_point now) {
        const std::lock_guard lock(watch->mutex);
        if (watch->over) return true;
        const auto paths = engine.incomplete_assets(engine.sim.world ? *engine.sim.world : engine.authored);
        watch->paths.insert(paths.begin(), paths.end());
        if (!paths.empty()) watch->until = std::chrono::duration<double>(now - start).count();
        return false;
    };
    look(start);
    engine.waiting.push_back(look);
    return watch;
}

Result<Reply> window_record(Call& call) {
    Engine::Impl& engine = call.engine;
    const Json& args = call.args;
    auto control = the_window(engine);
    if (!control) return fail(std::move(control.error()));
    if (waits_for_assets(call, engine.sim.world ? *engine.sim.world : engine.authored, false)) return after_assets(call, &window_record);
    RenderState& r = render_state(engine);
    auto name = capture_name(args, r);
    if (!name) return fail(std::move(name.error()));
    auto directory = capture_directory(engine);
    if (!directory) return fail(std::move(directory.error()));
    std::error_code error;
    std::filesystem::create_directories(*directory, error);
    if (error) return fail(ErrorCode::permission_denied, "cannot create " + directory->string() + ": " + error.message());

    const window::Status now = (*control)->status();
    const Json* const video = args.find("video");
    const bool film = !video || *video->as_bool();
    window::RecordDesc desc{.path = film ? *directory / (*name + ".mp4") : std::filesystem::path{}, .fps = now.display.hz > 0 ? now.display.hz : 60};
    const Json* const sound = args.find("sound");
    if (film && (!sound || *sound->as_bool())) desc.sound = audio_tap(engine);
    const bool moves = args.find("path") || args.find("orbit");
    Json view_json = *describe(now).find("camera");
    Movement movement_;
    if (moves || args.find("view") || args.find("camera")) {
        // Without a view of its own the movement starts where the window's camera is.
        View view{.camera = now.camera, .source = "window", .center = {}};
        if (args.find("view") || args.find("camera")) {
            auto asked = asked_view(call, now);
            if (!asked) return fail(std::move(asked.error()));
            view = std::move(*asked);
        }
        const auto scene = r.live->get().scene;
        if (!scene) return fail(ErrorCode::not_found, "there is no scene");
        auto path = movement(args, view, *scene);
        if (!path) return fail(std::move(path.error()));
        movement_ = std::move(*path);
        desc.seconds = movement_.seconds(args);
        view_json = describe(view);
        const std::optional<EntityId> follow = view.source == "camera" ? std::optional(view.camera.entity) : std::nullopt;
        desc.camera = [movement_, view, follow, seconds = desc.seconds](double t, const render::RenderScene& latest) {
            RenderCamera base = view.camera;
            if (follow)
                if (const RenderCamera* c = latest.camera(*follow)) base = *c;
            return movement_.at(base, t, seconds);
        };
    }
    desc.seconds = movement_.seconds(args);
    if (Clock::now() + std::chrono::duration<double>(desc.seconds) > call.deadline)
        return fail({.code = ErrorCode::invalid_value, .message = "the command's time limit is shorter than the video", .path = "seconds", .hint = "Raise timeout_ms"});

    Json::Array warnings;
    if (const auto scene = r.live->get().scene) scene_warnings(*scene, warnings);
    for (Json& issue : engine.asset_issues(engine.sim.world ? *engine.sim.world : engine.authored)) warnings.push_back(std::move(issue));
    Reply reply;
    reply.later = [&engine, control = *control, desc = std::move(desc), flag = call.cancel_flag, file = *directory / (*name + ".json"), view_json, warnings](std::function<void(Result<Reply>)> done) mutable {
        // Whoever waits for the answer holds the flag, so it lives as long as `done`.
        const auto kept = std::make_shared<std::function<void(Result<Reply>)>>(std::move(done));
        if (flag) desc.cancelled = std::shared_ptr<const std::atomic<bool>>(kept, flag);
        const std::string path = desc.path.string();
        const double hz = desc.fps;
        const auto watch = watch_assets(engine);
        control->record(std::move(desc), [watch, kept, file, path, hz, view_json, warnings](Result<window::Recording> ended) mutable {
            {
                const std::lock_guard lock(watch->mutex);
                watch->over = true;
            }
            if (!ended) return (*kept)(fail(std::move(ended.error())));
            const window::Recording& rec = *ended;
            Json out = Json::make_object();
            if (!path.empty()) out.set("path", path);
            if (rec.sound) out.set("sound", "the engine's own mix of the ticks that ran while it was recorded, as AAC in the file");
            out.set("how", path.empty() ? "the window's own pictures, measured but not recorded" : "the window's own pictures, captured in real time").set("realtime", true);
            out.set("mode", render::to_string(rec.settings.mode)).set("indirect_light", indirect_light(rec.settings));
            set_sizes(out, rec.settings, rec.pixels.width, rec.pixels.height);
            out.set("upscaler", render::to_string(rec.upscaler)).set("display", describe(rec.display)).set("fullscreen", rec.fullscreen).set("pacing", pacing(rec));
            out.set("first_picture", Json(Json::Object{{"at", utc(rec.began)}, {"after_ms", rec.waited * 1000}}));
            out.set("pictures", rec.pictures).set("measured", measured(rec));
            Json settings = to_json(rec.settings);
            settings.set("shadows", render::to_string(rec.shadows));
            out.set("settings", std::move(settings)).set("samples_per_picture", "1, with earlier pictures reprojected");
            if (!rec.switches.empty()) {
                Json::Array switches;
                for (const window::Recording::Switch& s : rec.switches) {
                    Json now = to_json(s.settings);
                    now.set("shadows", render::to_string(s.shadows));
                    Json changed_to(Json::Object{{"seconds", s.time}, {"settings", std::move(now)}});
                    set_sizes(changed_to, s.settings, rec.pixels.width, rec.pixels.height);
                    switches.push_back(std::move(changed_to));
                }
                out.set("settings_changes", Json(std::move(switches)));
                // The text was made from the settings of the start, and reads like the whole recording's.
                out.set("indirect_light", std::format("At the start only: the settings changed after {:.1f} s (see settings_changes). {}", rec.switches.front().time, indirect_light(rec.settings)));
                warnings.push_back(warning("settings_changed", "the render settings changed during the recording: `mode`, `internal_size`, `settings` and `indirect_light` are those of the start, and the rates are of all of it"));
            }
            out.set("scene_revision", Json(Json::Object{{"first", rec.first_revision}, {"last", rec.last_revision}})).set("view", view_json);
            out.set("ev100", Json(Json::Object{{"first", rec.first_ev100}, {"last", rec.last_ev100}})).set("gpu", rec.gpu);
            upscaler_warning(rec.upscaler_problem, warnings);
            const auto lost = rec.not_shown + rec.not_encoded;
            if (lost > 0) warnings.push_back(warning("pictures_lost", std::format("{} pictures are not in the video: {} the system did not show, {} the encoder was too slow for", lost, rec.not_shown, rec.not_encoded)));
            if (std::ranges::any_of(rec.all, [](const auto& p) { return p.refreshes > 1; }))
                warnings.push_back(warning("held_back", "pictures were held back for an even pace, so fps is not the engine's speed: see measured.needed_ms, or measure with window.set even_pace false"));
            if (rec.pace.fps < 0.95 * hz) warnings.push_back(warning("below_display_rate", std::format("{:.1f} pictures per second on a display of {:.0f} Hz; the video shows the real pace", rec.pace.fps, hz)));
            {
                const std::lock_guard lock(watch->mutex);
                if (watch->until > rec.waited) incomplete_warning({watch->paths.begin(), watch->paths.end()}, warnings, std::min(watch->until - rec.waited, rec.pace.seconds));
            }
            Json record_ = out;
            record_.set("warnings", Json(warnings));
            if (auto ok = platform::write_file_atomic(file, write_json(record_, JsonStyle::pretty) + "\n"); !ok) return (*kept)(fail(std::move(ok.error())));
            Reply answer;
            answer.result = std::move(out);
            answer.result.set("record", file.string());
            answer.warnings = std::move(warnings);
            (*kept)(std::move(answer));
        });
    };
    return reply;
}

}  // namespace

void Engine::set_window(window::Control* window) { impl_->window = window; }

void register_window_commands(Registry& registry) {
    using namespace shape;
    const auto status = object({{"mode", string("")}, {"internal_size", array(integer(""), "Pixels rendered")}, {"upscaler", string("none, own, or metalfx: Apple's while something moves, and our own accumulation at rest")}, {"upscaler_problem", string("Why our own upscaler stands in for MetalFX, if it does; what moves is less sharp then")}, {"output_size", array(integer(""), "Pixels of the window")}, {"display", map("Name, refresh rate, scale, HDR headroom")},
                                {"visible", boolean("false: hidden, minimised or covered; nothing is drawn then")}, {"focused", boolean("Has the keyboard")}, {"fullscreen", boolean("")}, {"position", array(integer(""), "Of its top left on the desktop, in points")}, {"max_fps", integer("As asked for; 0: as fast as the display")},
                                {"pacing", map("even_pace (as asked for), limited_by (none, max_fps or even_pace: what holds the rate back), refreshes_per_picture, frame_latency (2: pictures are begun and shown a frame later, see why_a_frame_later), to_gpu_done_ms (from the start of a picture until the GPU was done, 95th percentile), needed_ms (for a picture on the CPU or the GPU, whichever took longer), possible_fps (what that would allow; a GPU that is held back clocks down, so without it there may be more)")}, {"idle", boolean("Nothing changes, so nothing is drawn")},
                                {"pictures", integer("Drawn since the start")}, {"not_shown", integer("Of those, dropped by the system")}, {"fps", number("During the last second in which it drew")}, {"frame_ms", map("")}, {"gpu_ms", number("")},
                                {"timed_by", string("What fps and frame_ms are measured from")}, {"camera", map("What the window looks from; not an entity once it was flown")}, {"first_picture_ms", number("From the start of the process to the first picture on the display")},
                                {"input_ms", number("Median from an input event to the display showing its effect")}, {"edit_ms", number("The same from a change of the scene")}, {"recording", map("Of a window.record under way: state (starting: until its first picture was shown, recording, finishing), and first_picture_at")}, {"problem", string("Why nothing is drawn")}, {"devices_lost", integer("How often the GPU failed, if it did; the window then goes on with a new device")}, {"last_loss", string("Why")}, {"previews", integer("Models whose textures are still reduced")}, {"issues", array(map("code, entity, reference, message"), "Asset references that show nothing, or not yet")}});
    Shape timed = status;
    timed.fields.push_back({"passes", map("If asked for: pictures (that were measured), gpu_ms (of a whole picture: median, p95, max), and passes_ms: the median of every pass, in the order they run")});
    registry.add({.name = "window.status", .doc = "What the engine's window shows, and how fast. With `passes`, also where the GPU's time goes, while the game runs as it does.",
                  .args = object({{"passes", integer("Measure every pass of the GPU in so many pictures from now on, and answer when they were drawn. Costs nothing unless it is asked for", 1, 600)}}),
                  .result = timed, .handler = &window_status});
    registry.add({.name = "window.set", .doc = "Change the window: its size, display, or where its camera is. The scene and its cameras stay as they are.",
                  .args = object({{"width", integer("Pixels", 16, 8192)}, {"height", integer("Pixels", 16, 8192)}, {"fullscreen", boolean("")}, {"display", integer("0 is the main one", 0, 63)},
                                  {"max_fps", integer("Pictures per second at most, which the display rounds to a rate that it can keep evenly; 0: as fast as the display", 0, 1000)},
                                  {"even_pace", boolean("When pictures steadily need longer than one refresh of the display, show each for two (or three, ...) instead of one and two in turn. false: always as fast as possible, as for measuring")},
                                  {"camera", string("ID or /path of a camera to go to")}, {"view", view_shape()}, {"follow_scene", boolean("true: back to the scene's own camera")}}),
                  .result = status, .handler = &window_set});
    CommandSpec record{.name = "window.record",
                       .doc = "Record what the window shows, as it shows it, to an MP4 file under .aether/captures, with the measured frame rate beside it. For a video that is truly real time; "
                              "capture.video needs no window. The window keeps following its camera unless view, camera, path or orbit is given. "
                              "It begins when the encoder is ready, a quarter of a second later or more, while the window goes on: window.status says `recording.state` starting until then, and the answer when that was.",
                       .args = object({{"camera", string("ID or /path of an entity with a Camera")}, {"view", view_shape()}, {"video", boolean("false: only measure, and write the result file. Default true")},
                                       {"sound", boolean("The engine's mix in the file, whether or not there is a device to hear it. Default true")},
                                       {"name", string("File name without ending; an existing file is replaced. Default: time and number", 100)}}),
                       .result = object({{"path", string("The video")}, {"record", string("File with this result")}, {"how", string("")}, {"realtime", boolean("")}, {"sound", string("What the sound track holds; absent without one")}, {"mode", string("")}, {"indirect_light", string("")},
                                         {"internal_size", array(integer(""), "Pixels rendered")}, {"upscaler", string("none, own, or metalfx: Apple's while something moves, and our own accumulation at rest")}, {"output_size", array(integer(""), "")}, {"display", map("")}, {"fullscreen", boolean("")}, {"pacing", map("even_pace and max_fps as asked for, pictures_held_back, pictures_a_frame_later, and refreshes_per_picture and frame_latency from when on")}, {"first_picture", map("The video's beginning: at (UTC, when the display showed it) and after_ms (since the command)")}, {"pictures", integer("In the video, or measured")},
                                         {"measured", map("fps, low_1_percent_fps (the rate during the slowest hundredth of the frames), frame_ms (between two pictures on the display, in whole refreshes), needed_ms (for one picture, on the CPU or the GPU, whichever took longer), possible_fps (what the median of that would allow), cpu_ms, gpu_ms, encode_ms, input_ms, pictures_by_refreshes (how many stayed for one, two, ... refreshes of the display), pictures lost, and what they are timed by")},
                                         {"settings", map("As used, at the start")}, {"settings_changes", array(map("seconds, settings"), "If they were changed meanwhile")}, {"samples_per_picture", any("")}, {"scene_revision", map("")}, {"view", map("At the start")}, {"ev100", map("")}, {"gpu", string("")}}),
                       .handler = &window_record};
    for (Field& f : movement_shape()) record.args.fields.push_back(std::move(f));
    for (Field& f : wait_shape(false)) record.args.fields.push_back(std::move(f));
    registry.add(std::move(record));
}

}  // namespace aether::nexus
