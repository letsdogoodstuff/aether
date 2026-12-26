#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>

#include "aether/animation/player.h"
#include "aether/game_abi.h"
#include "aether/platform/files.h"
#include "aether/render/image.h"
#include "aether/render/renderer.h"
#include "render_state.h"
#ifdef AETHER_WINDOW
#include "aether/window/control.h"
#endif

namespace aether::nexus {
namespace {

using render::Buffer;

constexpr std::uint64_t kMaxPixels = 4096 * 4096;

}  // namespace

std::string text_of(const Json& object, std::string_view key) {
    const Json* v = object.find(key);
    return v && v->as_string() ? *v->as_string() : std::string();
}
std::optional<double> number_in(const Json& object, std::string_view key) {
    const Json* v = object.find(key);
    return v ? v->as_number() : std::nullopt;
}

const std::shared_ptr<const render::RenderScene>& RenderState::authored_scene(const Engine::Impl& engine) {
    if (!last_authored || last_authored->revision != engine.revision() || last_assets != engine.assets_version || last_meshes != engine.meshes_version) last_authored = authored.extract(engine.authored, engine.revision(), 0, &engine.poses(false));
    last_assets = engine.assets_version;
    last_meshes = engine.meshes_version;
    return last_authored;
}

RenderState& render_state(Engine::Impl& engine) {
    if (!engine.rendering) engine.rendering = std::make_shared<RenderState>(engine);
    RenderState& r = *engine.rendering;
    if (std::exchange(r.worlds, engine.worlds) != engine.worlds) {
        const std::uint64_t other = render::new_world();
        for (render::Extractor* e : {&r.authored, &r.running, &r.for_live}) e->replace(other);
    }
    // A new level has nothing to do with the last one, not even its light: its first picture has everything, and its exposure.
    if (std::exchange(r.levels, engine.levels) != engine.levels) {
        const std::uint64_t other = render::new_world();
        for (render::Extractor* e : {&r.running, &r.for_live}) e->replace(other);
    }
    return r;
}

Json vector(Vec3 v) { return Json(Json::Array{v.x, v.y, v.z}); }
Vec3 vector(const Json& v) {
    const auto c = [&](std::size_t i) { return static_cast<float>((*v.as_array())[i].as_number().value_or(0)); };
    return {c(0), c(1), c(2)};
}

static_assert(AETHER_MAX_LIGHTS == render::kMaxLights, "games in C++ are told another number of lights than the renderer takes: aether/game_abi.h");

// ---- settings

std::string_view indirect_light(const render::Settings& s, std::optional<bool> sees_sky) {
    return s.mode == render::Mode::radiance && s.reflections ? "global illumination for diffuse light, and traced reflections. In them, haze is missing"
           : s.mode == render::Mode::radiance ? "global illumination for diffuse light. Reflections of the scene are turned off: mirrors, metal and polish reflect only the sky, even indoors"
           : sees_sky.value_or(s.sky_visibility) ? "an approximation, not global illumination: sky ambient, dimmed by a coarse traced estimate of how open each place is to the sky, and by ambient occlusion. "
                        "Light that sunlit, lamplit or emissive surfaces give off is missing"
                      : "an approximation, not global illumination: sky ambient with ambient occlusion. It ignores walls, so rooms are far too bright under a sky";
}

void note_what_was_used(Json& result, const render::Settings& asked, render::Shadows shadows, bool sees_sky) {
    Json used = to_json(asked);
    used.set("shadows", render::to_string(shadows));
    if (asked.mode == render::Mode::fast) used.set("sky_visibility", sees_sky);
    const bool reflects = asked.mode == render::Mode::radiance && asked.reflections;
    used.set("reflections", reflects).set("fewer_rays", reflects && asked.fewer_rays);
    result.set("settings", std::move(used)).set("indirect_light", indirect_light(asked, sees_sky));
}

void set_sizes(Json& out, const render::Settings& s, std::uint32_t width, std::uint32_t height) {
    const render::Extent drawn = render::drawn_size(s, {width, height});
    out.set("internal_size", Json(Json::Array{drawn.width, drawn.height})).set("output_size", Json(Json::Array{width, height}));
}

void upscaler_warning(const std::string& problem, Json::Array& out) {
    if (!problem.empty()) out.push_back(warning("metalfx_unavailable", "our own upscaler also draws what moves, which is less sharp, because MetalFX cannot: " + problem));
}

Json to_json(const render::Settings& s) {
    return Json(Json::Object{{"mode", render::to_string(s.mode)}, {"resolution_scale", s.resolution_scale}, {"shadows", render::to_string(s.shadows)}, {"sky_visibility", s.sky_visibility}, {"ambient_occlusion", s.ambient_occlusion},
                             {"occlusion_radius", s.occlusion_radius}, {"tone_curve", render::to_string(s.tone_curve)},
                             {"exposure_compensation", s.exposure_compensation}, {"bloom", s.bloom}, {"local_exposure", s.local_exposure}, {"local_exposure_blur", s.local_exposure_blur}, {"local_exposure_blur_width", s.local_exposure_blur_width}, {"vignette", s.vignette}, {"aerial_perspective", s.aerial_perspective},
                             {"reflections", s.reflections}, {"fewer_rays", s.fewer_rays},
                             {"geometry_error_pixels", s.geometry_error_pixels}});
}

Result<render::Settings> changed(render::Settings s, const Json& args, const std::string&) {
    if (const std::string mode = text_of(args, "mode"); !mode.empty()) s.mode = mode == "radiance" ? render::Mode::radiance : render::Mode::fast;
    const std::string shadows = text_of(args, "shadows"), curve = text_of(args, "tone_curve");
    using render::Shadows;
    for (const Shadows each : {Shadows::automatic, Shadows::off, Shadows::maps, Shadows::rays})
        if (shadows == render::to_string(each)) s.shadows = each;
    if (!curve.empty()) s.tone_curve = curve == "linear" ? render::ToneCurve::linear : render::ToneCurve::filmic;
    if (const auto v = number_in(args, "resolution_scale")) s.resolution_scale = static_cast<float>(*v);
    if (const Json* v = args.find("sky_visibility")) s.sky_visibility = *v->as_bool();
    if (const Json* v = args.find("ambient_occlusion")) s.ambient_occlusion = *v->as_bool();
    if (const Json* v = args.find("reflections")) s.reflections = *v->as_bool();
    if (const Json* v = args.find("fewer_rays")) s.fewer_rays = *v->as_bool();
    if (const auto v = number_in(args, "occlusion_radius")) s.occlusion_radius = static_cast<float>(*v);
    if (const auto v = number_in(args, "exposure_compensation")) s.exposure_compensation = static_cast<float>(*v);
    if (const auto v = number_in(args, "bloom")) s.bloom = static_cast<float>(*v);
    if (const auto v = number_in(args, "local_exposure")) s.local_exposure = static_cast<float>(*v);
    if (const auto v = number_in(args, "local_exposure_blur")) s.local_exposure_blur = static_cast<float>(*v);
    if (const auto v = number_in(args, "local_exposure_blur_width")) s.local_exposure_blur_width = static_cast<float>(*v);
    if (const auto v = number_in(args, "vignette")) s.vignette = static_cast<float>(*v);
    if (const auto v = number_in(args, "aerial_perspective")) s.aerial_perspective = static_cast<float>(*v);
    if (const auto v = number_in(args, "geometry_error_pixels")) s.geometry_error_pixels = static_cast<float>(*v);
    return s;
}

namespace {
Result<Reply> render_settings(Call& call) {
    RenderState& r = render_state(call.engine);
    auto next = changed(r.settings, call.args, "");
    if (!next) return fail(std::move(next.error()));
    if (!call.dry_run) r.settings = *next;
    Reply reply;
    reply.result = to_json(*next);
    reply.result.set("indirect_light", indirect_light(*next));
#ifdef AETHER_WINDOW
    if (next->resolution_scale < 1 && call.engine.window) upscaler_warning(call.engine.window->status().upscaler_problem, reply.warnings);
#endif
    return reply;
}
}  // namespace

// ---- viewpoint

Result<float> angle(const Json& value, const std::string& path) {
    std::optional<double> v = value.as_number();
    if (value.as_object() && value.as_object()->size() == 1) {
        if (const auto deg = number_in(value, "deg")) v = *deg * std::numbers::pi / 180;
        if (const auto rad = number_in(value, "rad")) v = rad;
    }
    if (!v || !(*v >= 0.01 && *v <= 3.0)) return fail(ErrorCode::invalid_value, "expected radians from 0.01 to 3, or {\"deg\":45}", path);
    return static_cast<float>(*v);
}

bool apart(Vec3 a, Vec3 b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z) > 1e-6f; }

Result<View> viewpoint(const Json& args, const World& world, const render::RenderScene& scene, float aspect) {
    if (const Json* name = args.find("camera")) {
        if (args.find("view")) return fail(ErrorCode::invalid_value, "give camera or view, not both", "view");
        auto id = world.resolve(*name->as_string());
        if (!id) {
            for (Error& e : id.error()) e.path = "camera";
            return fail(std::move(id.error()));
        }
        const render::RenderCamera* camera = scene.camera(*id);
        if (!camera) return fail({.code = ErrorCode::invalid_value, .message = "the entity has no Camera component", .path = "camera", .got = *name});
        return View{*camera, "camera", {}};
    }
    const Json* view = args.find("view");
    if (!view && scene.default_camera()) return View{*scene.default_camera(), "camera", {}};
    const Json none = Json::make_object();
    if (!view) view = &none;

    float fov = 0.7f;
    if (const Json* v = view->find("fov_y")) {
        auto parsed = angle(*v, "view.fov_y");
        if (!parsed) return fail(std::move(parsed.error()));
        fov = *parsed;
    }
    std::optional<render::Bounds> shown;
    if (const Json* name = view->find("frame")) {
        auto id = world.resolve(*name->as_string());
        if (!id) {
            for (Error& e : id.error()) e.path = "view.frame";
            return fail(std::move(id.error()));
        }
        const std::vector<EntityId> below = subtree(world, *id);
        const std::set<EntityId> wanted(below.begin(), below.end());
        for (const render::RenderInstance& i : scene.instances)
            if (wanted.contains(i.entity)) shown = shown ? merge(*shown, i.bounds) : i.bounds;
        if (!shown) return fail({.code = ErrorCode::invalid_value, .message = "nothing at or below this entity is visible", .path = "view.frame", .got = *name});
    }
    const Json *from = view->find("position"), *at = view->find("look_at");
    const Vec3 direction = view->find("direction") ? vector(*view->find("direction")) : Vec3{-0.5f, -0.28f, -1};
    const Vec3 back{-direction.x, -direction.y, -direction.z};
    render::RenderCamera camera;
    std::optional<Vec3> center;
    if (from) {
        const Vec3 eye = vector(*from);
        Vec3 target{eye.x + direction.x, eye.y + direction.y, eye.z + direction.z};
        if (at) target = vector(*at);
        else if (shown) target = {(shown->min.x + shown->max.x) / 2, (shown->min.y + shown->max.y) / 2, (shown->min.z + shown->max.z) / 2};
        if (!apart(eye, target))
            return fail({.code = ErrorCode::invalid_value, .message = "the view has no direction: it looks at the point where it is", .path = at ? "view.look_at" : "view.direction", .got = at ? *at : Json()});
        camera = render::look_at(eye, target, fov);
        if (at || shown) center = target;
    } else {
        if (at) return fail(ErrorCode::invalid_value, "look_at needs a position to look from; use frame to have one chosen", "view.look_at");
        if (!shown) shown = render::subject(scene);
        const render::Bounds all = shown.value_or(render::Bounds{{-1, -1, -1}, {1, 1, 1}});
        camera = render::frame(all, back, fov, aspect);
        center = Vec3{(all.min.x + all.max.x) / 2, (all.min.y + all.max.y) / 2, (all.min.z + all.max.z) / 2};
    }
    if (const auto height = number_in(*view, "ortho_height")) {
        camera.orthographic = true;
        camera.ortho_height = static_cast<float>(*height);
    }
    return View{camera, args.find("view") ? "view" : "automatic", center};
}

Json describe(const View& view) {
    const render::RenderCamera& c = view.camera;
    const auto& m = c.transform.m;
    Json out = Json::make_object();
    out.set("source", view.source);
    if (c.entity) out.set("entity", to_string(c.entity));
    out.set("position", vector(Vec3{m[12], m[13], m[14]})).set("forward", vector(Vec3{-m[8], -m[9], -m[10]}));
    if (c.orthographic) out.set("ortho_height", c.ortho_height);
    else out.set("fov_y", c.fov_y);
    out.set("near", c.near_plane).set("far", c.far_plane);
    return out;
}

Result<Exposure> exposure(const Json& args, const View& view) {
    const bool has_camera = view.source == "camera";
    const auto from_camera = [&] { return Exposure{view.camera.ev100 ? "camera" : "auto", view.camera.ev100}; };
    const Json* v = args.find("exposure");
    if (!v) return has_camera ? from_camera() : Exposure{"auto", {}};
    if (const auto n = v->as_number(); n && *n >= -20 && *n <= 30) return Exposure{"given", static_cast<float>(*n)};
    if (v->as_string() && *v->as_string() == "auto") return Exposure{"auto", {}};
    if (!v->as_string() || *v->as_string() != "camera") return fail(ErrorCode::invalid_value, "expected \"camera\", \"auto\" or an EV100 from -20 to 30", "exposure");
    if (!has_camera) return fail(ErrorCode::invalid_value, "this view has no camera; use \"auto\" or a number", "exposure");
    return from_camera();
}

// ---- files

Result<std::string> capture_name(const Json& args, RenderState& state) {
    std::string name = text_of(args, "name");
    if (name.empty()) {
        const auto now = std::chrono::time_point_cast<std::chrono::seconds>(std::chrono::system_clock::now());
        return std::format("{:%Y%m%d-%H%M%S}-{}", now, ++state.captures);
    }
    if (!std::ranges::all_of(name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'; }))
        return fail(ErrorCode::invalid_value, "a name has only letters, digits, - and _", "name");
    return name;
}

Result<std::filesystem::path> capture_directory(const Engine::Impl& engine) { return platform::resolve_within(engine.options.project, ".aether/captures"); }

Json warning(std::string_view code, std::string message) { return Json(Json::Object{{"code", code}, {"message", std::move(message)}}); }

void scene_warnings(const render::RenderScene& scene, Json::Array& out) {
    if (scene.lights.empty() && scene.sky.kind == render::RenderSky::Kind::none) {
        const bool glows = std::ranges::any_of(scene.materials, [](const auto& m) { return m.emissive.x + m.emissive.y + m.emissive.z > 0; });
        if (!glows) out.push_back(warning("no_light", "nothing gives light, so the image is black; add a DirectionalLight (which also makes a sky), a SkyLight with nits or a lamp"));
    }
    for (const auto& issue : scene.issues) out.push_back(Json(Json::Object{{"code", "not_shown"}, {"entity", to_string(issue.entity)}, {"message", issue.message}}));
    if (scene.issue_count > scene.issues.size()) out.push_back(warning("not_shown", std::format("and {} more entities are not shown as authored", scene.issue_count - scene.issues.size())));
}

// ---- the scene as it changes

std::shared_ptr<render::LiveScene> Engine::live_scene() {
    RenderState& r = render_state(*impl_);
    return r.live;
}

Json Engine::Impl::gpu_status() const {
    Json out;
    const auto add = [&](std::string_view who, const render::DeviceLosses& l) {
        if (l.count == 0) return;
        if (out.is_null()) out = Json::make_object();
        out.set(who, Json(Json::Object{{"devices_lost", l.count}, {"reason", l.last}, {"works_again", l.replaced}}));
    };
    if (rendering) add("captures", rendering->service.losses());
#ifdef AETHER_WINDOW
    if (window) add("window", window->status().losses);
#endif
    return out;
}

bool Engine::Impl::live_outdated() const {
    if (!watched()) return false;
    if (rendering->live->get().waiting != (sim.loading_until || !sim.undrawn.empty())) return true;
    // ui() may make another screen without any of the rest having changed: a loaded game, a script file saved anew.
    if (scripts && ui_picture(const_cast<Impl&>(*this)) != rendering->live->get().ui) return true;
    return rendering->shown != RenderState::Shown{revision(), assets_version, sim.world ? sim.tick : 0, meshes_version, sim.world.has_value(), rendering->settings};
}

bool Engine::Impl::watched() const { return rendering && rendering->live->watched(); }

void Engine::Impl::publish_waiting() {
    if (!watched()) return;
    auto view = rendering->live->get();
    if (!std::exchange(view.waiting, true)) rendering->live->set(std::move(view));
}

void Engine::Impl::publish_live() {
    devices->set_active(sim.state == Simulation::State::playing && !filming.on);  // a film takes no keys
    if (!live_outdated()) return;
    RenderState& r = render_state(*this);
    // The last scene stays; whoever shows it is told that another is on its way.
    if (sim.loading_until || !sim.undrawn.empty()) return publish_waiting();
    const RenderState::Shown now{revision(), assets_version, sim.world ? sim.tick : 0, meshes_version, sim.world.has_value(), r.settings};
    auto scene = r.live->get().scene;
    // Settings alone leave the scene as it is.
    if (!scene || !r.shown || r.shown->revision != now.revision || r.shown->assets != now.assets || r.shown->tick != now.tick || r.shown->running != now.running) {
        if (r.shown && r.shown->running != now.running) r.for_live.reset();
        scene = r.for_live.extract(sim.world ? *sim.world : authored, now.revision, now.tick, &poses(now.running), now.running ? sim.clock(options.tick_hz) : 0.0);
    }
    // Only a new tick starts the way between two ticks anew; an edit within one must not set the picture back.
    const bool ticked = !r.shown || r.shown->tick != now.tick || r.shown->running != now.running;
    const auto before = r.live->get();
    render::LiveScene::View view{std::move(scene), r.settings, before.since, before.step, ui_picture(*this)};
    if (view.scene != before.scene && ticked) {
        view.since = std::chrono::steady_clock::now();
        view.step = sim.state == Simulation::State::playing ? 1.0 / options.tick_hz : 0;
    }
    r.shown = now;
    r.live->set(std::move(view));
}

// ---- waiting for assets

// While there is a run it is what a picture or a film shows, unless the authored world is asked for.
bool shows_run(const Engine::Impl& engine, const Txn* txn, const Json& args) {
    return !txn && engine.sim.world && text_of(args, "world") != "authored";
}

namespace {
constexpr double kLongestWait = 30;

const World* world_of(const Engine::Impl& engine, const Txn* txn, const Json& args) {
    if (txn) return &txn->overlay;
    return shows_run(engine, txn, args) ? &*engine.sim.world : &engine.authored;
}
}  // namespace

std::vector<Field> wait_shape(bool waits_by_default) {
    using namespace shape;
    return {{"wait_for_assets", boolean(std::string("Wait, without holding up other commands, until the textures of everything the scene uses are final. Default ") +
                                        (waits_by_default ? "true" : "false"))},
            {"wait_limit_s", number("How long at most; then it goes on with the warning textures_incomplete. Default 30", 0, kLongestWait)}};
}

bool waits_for_assets(const Call& call, const World& world, bool by_default) {
    const Json* wait = call.args.find("wait_for_assets");
    call.engine.check_pixels();  // a cooked file gone since the upload is made again, and waited for
    return (wait ? *wait->as_bool() : by_default) && !call.engine.incomplete_assets(world).empty();
}

void incomplete_warning(const std::vector<std::string>& paths, Json::Array& out, std::optional<double> until) {
    if (paths.empty()) return;
    Json list = Json::make_array();
    for (const std::string& path : paths) list.push(path);
    std::string message = std::to_string(paths.size()) + " assets were still loading, or their textures reduced or not yet compressed, so this looks worse than it will";
    Json out_warning = warning("textures_incomplete", until ? std::format("{}: until about second {:.1f} of the recording", message, *until) : std::move(message));
    out_warning.set("paths", std::move(list));
    if (until) out_warning.set("until_seconds", *until);
    out.push_back(std::move(out_warning));
}

Reply after_assets(Call& call, Result<Reply> (*handler)(Call&)) {
    Json args = call.args;
    args.set("wait_for_assets", false);
    const Clock::time_point now = Clock::now();
    const auto limit = std::chrono::duration<double>(number_in(args, "wait_limit_s").value_or(kLongestWait));
    // Some of the command's own time must be left for the picture.
    const Clock::time_point until = std::min(now + std::chrono::duration_cast<Clock::duration>(limit), now + (call.deadline - now) * 3 / 4);
    Reply reply;
    reply.later = [&engine = call.engine, args = std::move(args), handler, until, connection = call.connection, session = call.session,
                   txn = call.txn ? call.txn->id : std::string(), cancel = call.cancel_flag, deadline = call.deadline](std::function<void(Result<Reply>)> done) {
        engine.waiting.push_back([&engine, args, handler, until, now = Clock::now(), connection, session, txn, cancel, deadline, done = std::move(done)](Clock::time_point tick) mutable {
            const bool cancelled = cancel && cancel->load(std::memory_order_relaxed);
            Txn* open = nullptr;
            if (!txn.empty()) {
                const auto found = engine.transactions.find(txn);
                if (found == engine.transactions.end()) {
                    done(fail(ErrorCode::not_found, "the transaction ended while the command waited for assets", "txn"));
                    return true;
                }
                open = found->second.get();
                open->last_used = tick;
            }
            if (!cancelled && tick < until && !engine.incomplete_assets(*world_of(engine, open, args)).empty()) return false;
            Call again{.engine = engine, .args = args, .connection = connection, .session = session, .txn = open, .cancel_flag = cancel, .deadline = deadline};
            again.waited_assets_s = std::chrono::duration<double>(tick - now).count();
            Result<Reply> reply = fail(ErrorCode::internal, "no answer");
            try {
                if (auto live = again.checkpoint(); !live) reply = fail(std::move(live.error()));
                else reply = handler(again);
            } catch (const std::exception& e) {
                reply = fail(ErrorCode::internal, std::format("the command failed: {}", e.what()));
            }
            if (reply && reply->later) reply->later(std::move(done));
            else done(std::move(reply));
            return true;
        });
    };
    return reply;
}

// ---- capture

namespace {

std::string_view unit_of(Buffer b) {
    switch (b) {
        case Buffer::hdr: case Buffer::emissive: case Buffer::direct: case Buffer::indirect: return "cd/m2";
        case Buffer::depth: return "m";
        case Buffer::motion: return "pixels";
        case Buffer::final: return "sRGB, 0 to 1";
        default: return "1";
    }
}

Json numbers_of(const render::Statistics& s) {
    Json low = Json::make_array(), high = Json::make_array(), mean = Json::make_array();
    for (const auto& c : s.channels) {
        low.push(c.min);
        high.push(c.max);
        mean.push(c.mean);
    }
    return Json(Json::Object{{"min", std::move(low)}, {"max", std::move(high)}, {"mean", std::move(mean)}, {"nan_count", s.nan_count}, {"infinite_count", s.infinite_count}});
}

// What the thread that renders needs to finish the answer.
struct Capture {
    double waited_assets_s = 0;
    std::filesystem::path directory;
    std::string name;
    std::size_t shown = 0;     // leading buffers that the client asked for; the rest are only checked
    std::uint32_t inline_size = 0;
    bool exr = true;
    render::Settings settings;
    float metered_warning = 0;  // stops off the metered exposure that are worth a warning; 0: none
    Json result = Json::make_object();
    Json::Array warnings;
    Clock::time_point started = Clock::now();
};

Result<Reply> finish(Capture& c, Result<render::RenderResult> rendered, const std::string& gpu) {
    if (!rendered) return fail(std::move(rendered.error()));
    render::RenderResult& r = *rendered;
    std::error_code error;
    std::filesystem::create_directories(c.directory, error);
    if (error) return fail(ErrorCode::permission_denied, "cannot create " + c.directory.string() + ": " + error.message());

    Json images = Json::make_array();
    std::uint64_t bad = 0;
    for (std::size_t i = 0; i < r.images.size(); ++i) {
        const render::Image& image = r.images[i];
        const render::Statistics numbers = render::statistics(image);
        bad += numbers.nan_count + numbers.infinite_count;
        if (i >= c.shown) continue;
        const std::string file = c.name + "." + std::string(render::to_string(image.buffer));
        Json out = Json::make_object();
        out.set("buffer", render::to_string(image.buffer)).set("width", image.width).set("height", image.height).set("unit", unit_of(image.buffer));
        render::Pixels pixels{image.width, image.height, render::to_display(image, r.ev100, render::ToneCurve::filmic)};
        const auto png = c.directory / (file + ".png");
        if (auto ok = platform::write_file_atomic(png, render::encode_png(pixels.width, pixels.height, pixels.rgba)); !ok) return fail(std::move(ok.error()));
        out.set("path", png.string());
        if (image.buffer != Buffer::final && c.exr) {
            const auto exr = c.directory / (file + ".exr");
            if (auto ok = platform::write_file_atomic(exr, render::encode_exr(image)); !ok) return fail(std::move(ok.error()));
            out.set("exr", exr.string());
        }
        out.set("statistics", numbers_of(numbers));
        if (c.inline_size != 0) {
            pixels = render::downscale(std::move(pixels), c.inline_size);
            out.set("inline", Json(Json::Object{{"mime_type", "image/png"}, {"width", pixels.width}, {"height", pixels.height},
                                                {"base64", render::base64(render::encode_png(pixels.width, pixels.height, pixels.rgba))}}));
        }
        images.push(std::move(out));
    }

    Json& out = c.result;
    out.set("images", std::move(images));
    note_what_was_used(out, c.settings, r.shadows, r.sky_visibility);
    out.set("upscaler", render::to_string(r.upscaler)).set("frames", r.frames).set("frames_before", r.frames_before).set("nan_pixels", bad);
    Json exposure = *out.find("exposure");
    exposure.set("ev100", r.ev100).set("metered_ev100", r.measured_ev100 ? Json(*r.measured_ev100) : Json());
    out.set("exposure", std::move(exposure));
    Json every = Json::make_object(), once = Json::make_object();
    for (const render::PassTime& p : r.passes) (p.every_frame ? every : once).set(p.name, p.ms);
    out.set("gpu", Json(Json::Object{{"name", gpu}, {"frame_ms", r.gpu_ms}, {"passes_ms", std::move(every)}, {"once_ms", std::move(once)}, {"frames_measured", r.frames_measured}}));
    out.set("drawn", Json(Json::Object{{"instances", r.instances_drawn}, {"of_instances", r.instances}, {"triangles", r.triangles_drawn}, {"draws", r.draws},
                                       {"lights", r.lights}, {"shadow_maps", r.shadow_views}}));
    out.set("total_ms", std::chrono::duration<double, std::milli>(Clock::now() - c.started).count());
    out.set("seconds", Json(Json::Object{{"assets", c.waited_assets_s}, {"queued", r.queued_s}, {"setup", r.setup_s}, {"drawing", r.drawing_s}}));

    for (std::string& w : r.warnings) {
        constexpr std::string_view kIncomplete = "textures_incomplete: ";
        if (w.starts_with(kIncomplete)) c.warnings.push_back(warning("textures_incomplete", w.substr(kIncomplete.size())));
        else c.warnings.push_back(warning("render", std::move(w)));
    }
    if (bad != 0) c.warnings.push_back(warning("not_finite", std::format("{} pixels are not finite numbers", bad)));
    if (r.instances_drawn == 0) c.warnings.push_back(warning("nothing_visible", r.instances == 0 ? "there is nothing to draw; add entities with a MeshRenderer" : "the camera sees none of the meshes"));
    if (c.metered_warning > 0 && r.measured_ev100 && std::fabs(*r.measured_ev100 - r.ev100) > c.metered_warning) {
        c.warnings.push_back(warning("exposure", std::format("the image is {} at EV100 {:.1f}; metering suggests {:.1f}. Pass exposure=\"auto\", or for a camera change exposure_ev100 or turn manual_exposure off",
                                                             *r.measured_ev100 < r.ev100 ? "very dark" : "very bright", r.ev100, *r.measured_ev100)));
    }
    Reply reply;
    reply.result = std::move(out);
    reply.warnings = std::move(c.warnings);
    // The numbers stay beside the pictures, without the pictures in them.
    Json record = reply.result;
    Json::Array bare;
    for (const Json& image : *record.find("images")->as_array()) {
        Json copy = Json::make_object();
        for (const auto& [key, value] : *image.as_object())
            if (key != "inline") copy.set(key, value);
        bare.push_back(std::move(copy));
    }
    record.set("images", Json(std::move(bare))).set("warnings", Json(reply.warnings));
    const auto file = c.directory / (c.name + ".json");
    if (auto ok = platform::write_file_atomic(file, write_json(record, JsonStyle::pretty) + "\n"); !ok) return fail(std::move(ok.error()));
    reply.result.set("record", file.string());
    return reply;
}

Result<Reply> capture(Call& call) {
    Engine::Impl& engine = call.engine;
    const Json& args = call.args;
    RenderState& r = render_state(engine);
    if (text_of(args, "world") == "running" && !engine.sim.world) {
        return fail({.code = ErrorCode::not_found, .message = "simulation is stopped, so there is no running world", .path = "world", .hint = "Use sim.play or sim.step first"});
    }
    if (text_of(args, "world") == "running" && call.txn) return fail(ErrorCode::invalid_value, "a transaction shows its own scene, not the running world", "world");
    if (waits_for_assets(call, *world_of(engine, call.txn, args), true)) return after_assets(call, &capture);
    const bool running = shows_run(engine, call.txn, args);

    render::RenderRequest request;
    const Json* with_ui = args.find("ui");
    request.width = static_cast<std::uint32_t>(number_in(args, "width").value_or(1280));
    request.height = static_cast<std::uint32_t>(number_in(args, "height").value_or(720));
    if (std::uint64_t{request.width} * request.height > kMaxPixels) return fail(ErrorCode::limit_exceeded, std::format("an image has at most {} pixels", kMaxPixels), "width");
    request.frames = static_cast<std::uint32_t>(number_in(args, "frames").value_or(16));
    request.settings = r.settings;
    if (const Json* v = args.find("settings")) {
        auto own = changed(r.settings, *v, "settings.");
        if (!own) return fail(std::move(own.error()));
        request.settings = *own;
    }
    auto job = std::make_shared<Capture>();
    if (const Json* v = args.find("buffers")) {
        request.buffers.clear();
        for (const Json& name : *v->as_array()) {
            const Buffer b = *render::parse_buffer(*name.as_string());
            if (std::ranges::find(request.buffers, b) == request.buffers.end()) request.buffers.push_back(b);
        }
    }
    job->settings = request.settings;
    job->waited_assets_s = call.waited_assets_s;
    job->shown = request.buffers.size();
    // Always checked for values that are not finite.
    if (std::ranges::find(request.buffers, Buffer::hdr) == request.buffers.end()) request.buffers.push_back(Buffer::hdr);
    job->inline_size = static_cast<std::uint32_t>(number_in(args, "inline_size").value_or(0));
    job->exr = !args.find("exr") || *args.find("exr")->as_bool();

    auto name = capture_name(args, r);
    if (!name) return fail(std::move(name.error()));
    job->name = std::move(*name);
    auto directory = capture_directory(engine);
    if (!directory) return fail(std::move(directory.error()));
    job->directory = std::move(*directory);

    const World& world = call.txn ? call.txn->overlay : running ? *engine.sim.world : engine.authored;
    if (call.txn) {
        animation::Player poses(engine.clips());
        request.scene = render::Extractor(&r.source).extract(world, engine.revision(), 0, &poses);
    } else if (running) {
        request.scene = r.running.extract(world, engine.revision(), engine.sim.tick, &engine.poses(true), engine.sim.clock(engine.options.tick_hz));
    } else {
        request.scene = r.authored_scene(engine);
    }
    const render::RenderScene& scene = *request.scene;
    // What the scripts show belongs to the game that runs.
    if (running && !call.txn && (!with_ui || *with_ui->as_bool())) request.overlay = r.painter.paint(ui_picture(engine), request.width, request.height);
    auto view = viewpoint(args, world, scene, static_cast<float>(request.width) / static_cast<float>(request.height));
    if (!view) return fail(std::move(view.error()));
    request.camera = view->camera;

    auto exposed = exposure(args, *view);
    if (!exposed) return fail(std::move(exposed.error()));
    request.ev100 = exposed->ev100;
    if (exposed->source != "auto") job->metered_warning = 3;

    Json& out = job->result;
    out.set("images", Json::make_array()).set("mode", render::to_string(request.settings.mode)).set("indirect_light", indirect_light(request.settings));
    set_sizes(out, request.settings, request.width, request.height);
    out.set("frames", request.frames).set("settings", to_json(request.settings)).set("ui", request.overlay != nullptr);
    out.set("world", call.txn ? "transaction" : running ? "running" : "authored").set("scene_revision", scene.revision).set("tick", scene.tick);
    out.set("view", describe(*view)).set("exposure", Json(Json::Object{{"source", exposed->source}}));

    scene_warnings(scene, job->warnings);
    incomplete_warning(engine.incomplete_assets(world), job->warnings);
    for (Json& issue : engine.asset_issues(world)) job->warnings.push_back(std::move(issue));

    // The flag outlives the work: whoever waits for the answer holds it.
    request.checkpoint = [cancel = call.cancel_flag, deadline = call.deadline]() -> Result<void> {
        if (cancel && cancel->load(std::memory_order_relaxed)) return fail(ErrorCode::cancelled, "the capture was cancelled");
        if (Clock::now() > deadline)
            return fail(Error{.code = ErrorCode::timeout, .message = "the capture ran out of time", .hint = "Ask for fewer frames or pixels, or raise timeout_ms", .retryable = true});
        return {};
    };
    Reply reply;
    reply.later = [service = &r.service, request = std::move(request), job](std::function<void(Result<Reply>)> done) {
        auto accepted = service->submit(request, [job, done](Result<render::RenderResult> result, const std::string& gpu) { done(finish(*job, std::move(result), gpu)); });
        if (!accepted) done(fail(std::move(accepted.error())));
    };
    return reply;
}

}  // namespace

Shape settings_shape(std::string doc) {
    using namespace shape;
    return object({{"mode", one_of({"fast", "radiance"}, "fast: direct light, shadows and sky ambient. radiance: global illumination and reflections by traced rays, also from emissive surfaces; needs a GPU that traces rays")},
                   {"resolution_scale", number("How much of the output's width and height is drawn. Less than 1 is faster; earlier pictures add the detail, so things that move or were just uncovered look softer. Default 1. Results state internal_size and output_size", 0.5, 1)},
                   {"reflections", boolean("Radiance mode: smooth surfaces and metal show the scene. Off, they show only the sky, even indoors, which is faster. Default true")},
                   {"fewer_rays", boolean("Radiance mode: trace fewer rays for reflections, which is a little faster and adds noise to polished surfaces. Default false")},
                   {"geometry_error_pixels", number("Models with levels of detail are drawn and traced with the coarsest one that lies within this many pixels of the output from the full one. Default 1; 0: every triangle. Skinned models and what lets light through are always full", 0, 16)},
                   {"shadows", one_of({"auto", "off", "maps", "rays"}, "auto: rays where the GPU traces them, else shadow maps")},
                   {"sky_visibility", boolean("Fast mode: dim sky light where little sky can be reached, as in rooms, by a coarse estimate; needs a GPU that traces rays. Default true")},
                   {"ambient_occlusion", boolean("Fast mode: darken sky light in corners")},
                   {"occlusion_radius", number("How far it looks, in metres. Default 1", 0.01, 100)},
                   {"tone_curve", one_of({"filmic", "linear"}, "For the final image")},
                   {"exposure_compensation", number("Stops; positive is brighter", -10, 10)},
                   {"bloom", number("The share of all light that spreads around bright things, as in a lens or an eye. Default 0.05; 0: off", 0, 1)},
                   {"local_exposure", number("How much closer dark and bright areas come to middle grey, as a share of the stops between; the contrast within them stays. Default 0.2; 0: off", 0, 1)},
                   {"local_exposure_blur", number("The share of a plain blur in what local exposure takes for an area. More of it leaves small shadows in the sun deeper and draws faint halos along borders of areas. Default 0.6; 0: areas end at their borders", 0, 1)},
                   {"local_exposure_blur_width", number("The standard deviation of that blur, as a share of the picture's width. Default 0.05; 0: no blur", 0, 0.25)},
                   {"vignette", number("How much of a lens's falloff towards the corners there is. Default 0.85, which takes two fifths of the light there; automatic exposure makes up for it. 0: off", 0, 1)},
                   {"aerial_perspective", number("Factor on the haze that the air of a computed sky puts in front of distant surfaces, from 100 m on, and on the light haze near the ground that it has where the scene has no HeightFog. Default 1, as in the sky; 0: off", 0, 100)}}, std::move(doc));
}
Shape point_shape(std::string doc) { return shape::array(shape::number("", -1e7, 1e7), std::move(doc), 3, 3); }
Shape view_shape() {
    using namespace shape;
    return object({{"position", point_shape("Where the eye is, in metres")}, {"look_at", point_shape("The point it looks at")},
                   {"direction", point_shape("Or the direction it looks in. Default [-0.5,-0.28,-1]")},
                   {"frame", string("ID or /path: look at this entity and what is below it, from a distance that shows all of it unless position is given")},
                   {"fov_y", any("Vertical field of view, radians or {\"deg\":40}. Default 0.7")},
                   {"ortho_height", number("Orthographic view of this height in metres", 0.001, 1e6)}}, "A viewpoint without an entity; {} shows the whole scene");
}

void register_render_commands(Registry& registry) {
    using namespace shape;
    registry.add({.name = "render.settings", .game = true, .doc = "Change how captures are rendered, for all sessions, and read the settings. Without arguments it only reads.",
                  .kind = CommandKind::mutation, .args = settings_shape(""),
                  .result = object({{"mode", string("")}, {"resolution_scale", number("")}, {"shadows", string("")}, {"sky_visibility", boolean("")}, {"ambient_occlusion", boolean("")}, {"occlusion_radius", number("")},
                                    {"tone_curve", string("")}, {"exposure_compensation", number("")}, {"bloom", number("")}, {"local_exposure", number("")}, {"local_exposure_blur", number("")}, {"local_exposure_blur_width", number("")}, {"vignette", number("")}, {"aerial_perspective", number("")}, {"reflections", boolean("")}, {"fewer_rays", boolean("")}, {"geometry_error_pixels", number("")}, {"indirect_light", string("What stands in for indirect light")}}),
                  .permission = "render.settings", .dry_run = true, .handler = &render_settings});

    std::vector<std::string> buffers;
    for (std::size_t i = 0; i < static_cast<std::size_t>(Buffer::count); ++i) buffers.emplace_back(render::to_string(static_cast<Buffer>(i)));
    CommandSpec still{
        .name = "capture",
         .doc = "Render the scene to image files under .aether/captures, with statistics, GPU times and all settings used. Shows a camera entity, a given view, or "
                "by default the active camera, or a view of the whole scene if there is no camera. Inside a transaction it shows the transaction's scene.",
         .args = object({{"camera", string("ID or /path of an entity with a Camera")},
                         {"view", view_shape()},
                         {"width", integer("Pixels. Default 1280", 16, render::kMaxImageSize)}, {"height", integer("Pixels. Default 720", 16, render::kMaxImageSize)},
                         {"frames", integer("Averaged for smooth edges and soft shadows. Default 16", 1, 1024)},
                         {"buffers", array(one_of(buffers, ""), "What to save. Default [\"final\"]. hdr, direct, indirect and emissive are in cd/m2, depth in metres, motion in pixels "
                                                                "since the last captured tick. All but final and hdr have the size drawn, see resolution_scale", 1, 8)},
                         {"exposure", any("\"camera\" (default for a camera entity: automatic unless it has manual_exposure), \"auto\" (default for a view), or an EV100 number")},
                         {"settings", settings_shape("As render.settings, for this image only")},
                         {"world", one_of({"authored", "running"}, "running: the simulation's copy. authored: the scene as saved and edited. Default: running while there is a run; the result says which was shown")},
                         {"name", string("File name without ending; an existing file is replaced. Default: time and number", 100)},
                         {"ui", boolean("Draw what ui() of the scripts shows over final, in pictures of the running world. Default true")},
                         {"exr", boolean("Also write buffers other than final as linear 32-bit EXR. Default true")},
                         {"inline_size", integer("Also return PNGs in the answer, no larger than this. Default 0: none", 0, 2048)}}),
         .result = object({{"images", array(any(""), "Per buffer: path, exr, unit, statistics")}, {"record", string("File with this result")}, {"mode", string("")},
                           {"indirect_light", string("")}, {"internal_size", array(integer(""), "Pixels rendered")}, {"upscaler", string("none, or own: our accumulation")}, {"output_size", array(integer(""), "")}, {"frames", integer("")}, {"ui", boolean("final has the screens of ui() over it")},
                           {"frames_before", integer("Radiance mode: drawn first and not averaged, while light spreads")}, {"settings", map("As used")}, {"world", string("")}, {"scene_revision", integer("")}, {"tick", integer("")}, {"view", map("")},
                           {"exposure", map("source, ev100 and what metering suggests")}, {"nan_pixels", integer("Not finite, in any buffer")},
                           {"gpu", map("Time of one frame and of each pass, in milliseconds")}, {"drawn", map("")}, {"total_ms", number("From the request to the files")}}),
         .in_txn = true, .handler = &capture};
    for (Field& f : wait_shape(true)) still.args.fields.push_back(std::move(f));
    registry.add(std::move(still));
    register_video_commands(registry);
}

}  // namespace aether::nexus
