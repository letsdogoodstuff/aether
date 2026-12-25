// Real windows on the attached displays, and an engine whose scene they show.
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <fstream>
#include <future>
#include <stop_token>

#include "aether/render/image.h"
#include "aether/window/viewer.h"
#include "caller.h"
#include "display.h"
#include "nexus/harness.h"
#include "support.h"
#include "system.h"
#include "testing.h"
#include "validation_layer.h"
#include "window/film.h"
#include "audio/wav.h"

using namespace test;
using namespace aether::window;

namespace {

void rest(double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }

std::uint32_t test_display() {
    const auto all = displays_for_windows();
    REQUIRE_FALSE(all.empty());
    return static_cast<std::uint32_t>(all.front());
}

void push(SDL_Event e) {
    e.common.timestamp = SDL_GetTicksNS();
    CHECK(SDL_PushEvent(&e));
}
void push_key(SDL_Scancode code, bool down) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.scancode = code;
    e.key.down = down;
    push(e);
}

// An engine on a thread of its own with a window on this one, as `aether run` has them. `script` runs on the engine's.
struct Show {
    TempDir dir;
    Engine engine;
    std::unique_ptr<Viewer> viewer;

    explicit Show(Size size = {320, 200}, std::function<void(render::Mode)> choose_mode = {}, std::optional<Loading> loading = {}, std::chrono::milliseconds slower = {})
        : engine({.project = dir.path, .slower_assets = slower}) {
        viewer = ok(Viewer::create({.window = {.title = "aether test", .pixels = size, .display = test_display(), .focus = false}, .shaders = AETHER_SHADER_DIR, .choose_mode = std::move(choose_mode), .loading = std::move(loading)}, engine.live_scene(), engine.log()));
        engine.set_window(viewer.get());
    }
    Json call(std::string_view command, std::string_view args = "{}") {
        Json out = engine.handle(1, Json(Json::Object{{"id", 1}, {"cmd", command}, {"args", J(args)}}));
        engine.advance(std::chrono::steady_clock::now());  // as the server does after each round of commands
        return out;
    }
    Json done(std::string_view command, std::string_view args = "{}") {
        Json response = call(command, args);
        REQUIRE_MESSAGE(at(response, "ok") == Json(true), write_json(response));
        return at(response, "result");
    }
    void run(const std::function<void()>& script) { ok(run_until_it_ends(script)); }
    Result<void> run_until_it_ends(const std::function<void()>& script) {
        std::exception_ptr failed;
        std::thread work([&] {
            engine.bind_thread();
            try {
                script();
            } catch (...) {
                failed = std::current_exception();  // a REQUIRE
            }
            viewer->stop();
        });
        auto ended = viewer->run();
        work.join();
        engine.bind_thread();
        if (failed) std::rethrow_exception(failed);
        return ended;
    }
    // For what only the main thread may do.
    void on_main(std::function<void(Window&)> f) {
        std::pair<std::function<void(Window&)>, Window*> both{std::move(f), &viewer->window()};
        CHECK(SDL_RunOnMainThread([](void* p) {
            auto& [g, w] = *static_cast<decltype(both)*>(p);
            g(*w);
        }, &both, true));
    }
    std::string title() {
        std::string text;
        on_main([&](Window&) {
            SDL_Window** const all = SDL_GetWindows(nullptr);
            text = SDL_GetWindowTitle(all[0]);
            SDL_free(all);
        });
        return text;
    }
    // Until a recording that was asked for has its first picture. That takes a while, as it needs an encoder.
    void until_recording() {
        Json s;
        for (const double end = Window::now() + 10; Window::now() < end && str(s, "recording.state") != "recording"; rest(0.01)) s = done("window.status");
        REQUIRE_MESSAGE(str(s, "recording.state") == "recording", write_json(s));
    }
    // Records, and also gives the title from shortly before the end.
    std::pair<Json, std::string> watched(double seconds) {
        std::string seen;
        std::thread look([&] {
            rest(seconds - 0.3);
            seen = title();
        });
        Json response = call("window.record", R"({"video":false,"orbit":{"degrees":2},"seconds":)" + std::to_string(seconds) + "}");  // about the same work in each
        look.join();
        REQUIRE_MESSAGE(at(response, "ok") == Json(true), write_json(response));
        return {std::move(response), std::move(seen)};
    }
    Json until_idle(double limit = 8) {
        for (const double end = Window::now() + limit;; rest(0.02)) {
            Json s = done("window.status");
            if (at(s, "idle") == Json(true)) return s;
            REQUIRE_MESSAGE(Window::now() < end, write_json(s));
        }
    }
    void a_scene() {
        done("entity.create", R"({"path":"/sun","set":{"DirectionalLight":{"lux":100000},"Transform":{"rotation":[-0.5,0,0,0.866]}}})");
        done("entity.create", R"({"path":"/wall","set":{"Transform":{"position":[0,0,0],"scale":[20,20,1]},"MeshRenderer":{"mesh":"asset:box"},"Material":{"base_color":[0.6,0.02,0.02]}}})");
        done("entity.create", R"({"path":"/camera","set":{"Camera":{"manual_exposure":true,"exposure_ev100":14},"Transform":{"position":[0,0,6]}}})");
    }
};

// Records through the window itself, with CPU work of `busy` milliseconds in every picture, as a game has, and a camera
// that moves a little, so that every picture costs the same to draw.
Recording loaded(Show& show, double seconds, std::function<double(double time, int picture)> busy) {
    std::promise<Result<Recording>> done;
    int picture = 0;
    show.viewer->record({.seconds = seconds, .camera = [&, busy](double time, const aether::render::RenderScene& scene) {
                             const double from = Window::now(), ms = busy(time, picture);
                             aether::render::RenderCamera camera = *scene.default_camera();
                             camera.transform.m[12] += static_cast<float>(++picture % 2) * 0.001f;
                             while (Window::now() < from + ms / 1000) {}
                             return camera;
                         }},
                        [&](Result<Recording> r) { done.set_value(std::move(r)); });
    return ok(done.get_future().get());
}

// Of the pictures that were begun from `from` on: the share that stayed for `refreshes` of the display.
double share_on_time(const Recording& r, double from, long refreshes) {
    std::vector<double> shown;
    for (const Recording::Picture& p : r.all)
        if (p.begun >= from && p.shown) shown.push_back(*p.shown);
    REQUIRE(shown.size() > 50);
    int on_time = 0;
    for (std::size_t i = 1; i < shown.size(); ++i) on_time += std::lround((shown[i] - shown[i - 1]) * r.display.hz) == refreshes;
    return on_time / static_cast<double>(shown.size() - 1);
}

// Half a second after the latency last changed.
double settled_from(const Recording& r) {
    double from = 0;
    for (std::size_t i = 1; i < r.all.size(); ++i)
        if (r.all[i].latency != r.all[i - 1].latency) from = r.all[i].begun + 0.5;
    return from;
}

// The pictures around each change of the latency: for each the refreshes since the one that was shown before it, or x if the
// display left it out.
std::string at_changes(const Recording& r) {
    std::string out;
    for (std::size_t i = 1; i < r.all.size(); ++i) {
        if (r.all[i].latency == r.all[i - 1].latency) continue;
        out += std::format("latency {} from {:.2f} s:", r.all[i].latency, r.all[i].begun);
        std::optional<double> before;
        for (std::size_t j = i > 6 ? i - 6 : 0; j < std::min(i + 7, r.all.size()); ++j) {
            const Recording::Picture& p = r.all[j];
            if (j == i) out += " |";
            if (p.shown && before) out += std::format(" {}", std::lround((*p.shown - *before) * r.display.hz));
            else if (!p.shown) out += " x";
            if (p.shown) before = p.shown;
        }
        out += "; ";
    }
    return out;
}

// From the start of a picture until the display showed it, in the median.
// The share of the pictures begun in a stretch of a recording that were done only after `ms`.
double share_done_after(const Recording& r, double from, double to, double ms) {
    int all = 0, later = 0;
    for (const Recording::Picture& p : r.all)
        if (p.begun >= from && p.begun < to && p.to_done_ms > 0) ++all, later += p.to_done_ms > ms;
    return all ? static_cast<double>(later) / all : 0;
}

// Each time a frame of latency is added, pictures of the second before were done after `ms`: more than one in twenty, counted
// here from their own times. The rule hears of a picture some pictures after it was begun, hence the longer stretch and the
// count. And no two changes come within a second.
void check_returns(const Recording& r, double ms) {
    double changed = -10;
    for (std::size_t i = 1; i < r.all.size(); ++i) {
        const Recording::Picture& p = r.all[i];
        if (p.latency == r.all[i - 1].latency) continue;
        CHECK(p.begun - changed >= 0.9);
        changed = p.begun;
        if (p.latency != 2 || p.begun < 1.2) continue;  // what came before the recording is not in it
        int later = 0;
        for (const Recording::Picture& q : r.all)
            if (q.begun >= p.begun - 1.2 && q.begun < p.begun) later += q.to_done_ms > ms;
        INFO("a frame added at ", p.begun, " s");
        CHECK(later >= 3);
    }
}

double start_to_display_ms(const Recording& r, std::uint32_t latency) {
    std::vector<double> ms;
    for (const Recording::Picture& p : r.all)
        if (p.shown && p.latency == latency) ms.push_back((*p.shown - p.begun) * 1000);
    return percentile(std::move(ms), 0.5);
}

double number(const Json& j, std::string_view path) {
    const auto n = at(j, path).as_number();
    REQUIRE_MESSAGE(n, path, " in ", write_json(j));
    return *n;
}

}  // namespace

TEST_CASE("the system's events arrive translated and in order") {
    const auto w = ok(Window::create({.title = "aether test", .pixels = {320, 200}, .display = test_display(), .focus = false}));
    rest(0.3);
    (void)w->poll();
    CHECK(w->visible());
    CHECK_FALSE(w->focused());
    CHECK(w->pixels() == Size{320, 200});
    CHECK(w->display().hz >= 24);

    const double before = Window::now();
    push_key(SDL_SCANCODE_W, true);
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_WHEEL;
    e.wheel.y = 2;
    e.wheel.direction = SDL_MOUSEWHEEL_FLIPPED;
    push(e);
    e = {};
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_RIGHT;
    e.button.down = true;
    e.button.x = 12;
    push(e);
    e = {};
    e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    push(e);
    push_key(SDL_SCANCODE_W, false);
    std::vector<Event> all = w->poll();
    // Of the system's own events some may still arrive.
    std::erase_if(all, [](const Event& x) { return x.type != Event::Type::key && x.type != Event::Type::wheel && x.type != Event::Type::mouse_button && x.type != Event::Type::close; });
    REQUIRE(all.size() == 5);
    CHECK(all[0].type == Event::Type::key);
    CHECK(all[0].key == Key::w);
    CHECK(all[0].down);
    CHECK(all[0].time >= before);
    CHECK(all[0].time <= Window::now());
    CHECK(all[1].type == Event::Type::wheel);
    CHECK(all[1].dy == -2);
    CHECK(all[2].button == MouseButton::right);
    CHECK(all[2].x == 12);
    CHECK(all[3].type == Event::Type::close);
    CHECK_FALSE(all[4].down);
}

// SDL builds its virtual gamepads only with HIDAPI, which is left out, so this starts at SDL's own events.
TEST_CASE("a gamepad's events are translated") {
    const auto w = ok(Window::create({.title = "aether test", .pixels = {320, 200}, .display = test_display(), .focus = false}));
    (void)w->poll();
    SDL_Event e{};
    e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    e.gaxis.which = 77;
    e.gaxis.axis = SDL_GAMEPAD_AXIS_RIGHTX;
    e.gaxis.value = -32768;
    push(e);
    e = {};
    e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    e.gbutton.which = 77;
    e.gbutton.button = SDL_GAMEPAD_BUTTON_START;
    e.gbutton.down = true;
    push(e);
    e = {};
    e.type = SDL_EVENT_GAMEPAD_REMOVED;
    e.gdevice.which = 77;
    push(e);
    std::vector<Event> all = w->poll();
    std::erase_if(all, [](const Event& x) { return x.pad != 77; });
    REQUIRE(all.size() == 3);
    CHECK(all[0].pad_axis == PadAxis::right_x);
    CHECK(all[0].x == -1);
    CHECK(all[1].pad_button == PadButton::start);
    CHECK(all[1].down);
    CHECK(all[2].type == Event::Type::pad_removed);
}

TEST_CASE("with a loading picture the world's picture follows, radiance is made ready unseen, and the window closes while it loads") {
    const auto until = [](Show& show, const std::function<bool(const Status&)>& there) {
        Status s;
        for (const double end = Window::now() + 40; Window::now() < end; rest(0.02)) {
            show.done("window.status");  // and the engine publishes its world
            if (s = show.viewer->status(); there(s)) break;
        }
        return s;
    };
    {
        Show show({320, 200}, {}, Loading{.name = "Test"});
        CHECK_FALSE(show.viewer->status().ready);
        show.run([&] {
            const Status first = until(show, [](const Status& s) { return s.ready; });
            CHECK(first.ready);
            CHECK(first.pictures > 0);
            // The first change to radiance mode: the old mode stays until the new one is ready, and pictures go on.
            show.done("render.settings", R"({"mode":"radiance"})");
            const Status after = until(show, [](const Status& s) { return s.settings.mode == render::Mode::radiance; });
            CHECK(after.settings.mode == render::Mode::radiance);
            CHECK(after.ready);
            CHECK(after.problem.empty());
        });
    }
    // Closed before there is anything to show: it ends, with a renderer half made.
    Show show({320, 200}, {}, Loading{.name = "Test"});
    show.run([&] {
        show.done("render.settings", R"({"mode":"radiance"})");
        rest(0.05);
    });
}

TEST_CASE("a level that takes longer gets the loading picture, a quick one does not, and the world comes back") {
    Show show({320, 200}, {}, Loading{.name = "Test"});
    const auto live = show.engine.live_scene();
    const auto times_up = [&] {
        const Json found = show.done("log.query", R"({"contains":"the loading picture is up again","limit":1000})");
        return at(found, "records").as_array()->size();
    };
    const auto until_ready = [&] {
        for (const double end = Window::now() + 40; Window::now() < end; rest(0.02)) {
            show.done("window.status");
            if (show.viewer->status().ready && !show.engine.assets_loading()) return true;
        }
        return false;
    };
    // As the engine says it, for as long as this likes: the engine is not asked meanwhile, or it would take it back.
    const auto waits = [&](double seconds) {
        auto view = live->get();
        view.waiting = true;
        live->set(view);
        rest(seconds);
    };
    show.run([&] {
        REQUIRE(until_ready());
        waits(0.1);
        show.done("window.status");  // the engine says that it is there
        REQUIRE(until_ready());
        CHECK(times_up() == 0);
        waits(1.5);
        CHECK_FALSE(show.viewer->status().ready);
        CHECK(times_up() == 1);
        const std::uint64_t before = show.viewer->status().pictures;
        REQUIRE(until_ready());
        CHECK(show.viewer->status().pictures > before);
        CHECK(show.viewer->status().problem.empty());
        CHECK_FALSE(live->get().waiting);

        // The engine says it by itself for a level whose texture has yet to be read.
        std::vector<std::uint8_t> noise(2048 * 2048 * 4);
        for (std::uint32_t i = 0, x = 1; i < noise.size(); ++i) noise[i] = static_cast<std::uint8_t>((x = x * 1664525u + 1013904223u) >> 24);
        std::filesystem::create_directories(show.dir.path / "textures");
        std::ofstream(show.dir.path / "textures/wall.png", std::ios::binary) << render::encode_png(2048, 2048, noise);
        show.done("entity.create", R"({"path":"/wall","set":{"MeshRenderer":{"mesh":"builtin:cube"},"Material":{"base_color_texture":"textures/wall.png"}}})");
        show.done("scene.save", R"({"path":"two.scene"})");
        show.done("scene.new", R"({"discard":true})");
        std::filesystem::remove_all(show.dir.path / ".aether/cache");
        show.done("sim.play");
        show.done("game.load_level", R"({"path":"two"})");
        if (show.engine.assets_loading()) CHECK(live->get().waiting);
        REQUIRE(until_ready());
        CHECK_FALSE(live->get().waiting);
    });
}

TEST_CASE("while the clock stands for a new level's picture the engine answers and the window can be closed") {
    Show show({320, 200}, {}, Loading{.name = "Test"}, std::chrono::seconds(4));
    std::filesystem::create_directories(show.dir.path / "textures");
    std::ofstream(show.dir.path / "textures/wall.png", std::ios::binary) << render::encode_png(16, 16, std::vector<std::uint8_t>(16 * 16 * 4, 200));
    show.done("entity.create", R"({"path":"/wall","set":{"MeshRenderer":{"mesh":"builtin:cube"},"Material":{"base_color_texture":"textures/wall.png"}}})");
    show.done("scene.save", R"({"path":"two.scene"})");
    show.done("scene.new", R"({"discard":true})");
    std::atomic<double> closed = 0;
    std::thread work([&] {
        show.engine.bind_thread();
        for (const double end = Window::now() + 40; Window::now() < end && !(show.viewer->status().ready && !show.engine.assets_loading()); rest(0.02)) show.done("window.status");
        // The texture is known from being saved, so the level gets another one.
        std::filesystem::copy_file(show.dir.path / "textures/wall.png", show.dir.path / "textures/other.png");
        {
            std::ifstream in(show.dir.path / "two.scene", std::ios::binary);
            std::string text{std::istreambuf_iterator<char>(in), {}};
            text.replace(text.find("wall.png"), 8, "other.png");
            std::ofstream(show.dir.path / "two.scene", std::ios::binary) << text;
        }
        show.done("sim.play");
        show.done("game.load_level", R"({"path":"two"})");
        const Json tick = at(show.done("status"), "simulation.tick");
        double slowest = 0;
        for (const double begun = Window::now(); Window::now() < begun + 1.5; rest(0.01)) {
            const double asked = Window::now();
            const Json status = show.done("status");
            slowest = std::max(slowest, Window::now() - asked);
            CHECK(at(status, "simulation.tick") == tick);
            CHECK(at(status, "simulation.loading.files_left") == Json(1));
        }
        MESSAGE("status while the clock stands: at most ", slowest * 1000, " ms");
        CHECK(slowest < 0.2);
        CHECK_FALSE(show.viewer->status().ready);  // the loading picture is up
        SDL_Event close{};
        close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
        show.on_main([&](Window&) {
            int count = 0;
            SDL_Window** all = SDL_GetWindows(&count);
            if (count > 0) close.window.windowID = SDL_GetWindowID(all[0]);
            SDL_free(all);
        });
        closed = Window::now();
        push(close);
        rest(2);
        show.viewer->stop();  // if that did nothing
    });
    CHECK(show.viewer->run());
    CHECK(Window::now() - closed < 1);
    CHECK(show.engine.assets_loading());
    work.join();
    show.engine.bind_thread();
}

TEST_CASE("waiting costs nothing and ends at once when woken") {
    const auto w = ok(Window::create({.title = "aether test", .pixels = {320, 200}, .display = test_display(), .focus = false}));
    rest(0.3);
    (void)w->wait(0.5);
    const double cpu = cpu_seconds(), start = Window::now();
    while (Window::now() < start + 1) (void)w->wait(start + 1 - Window::now());
    const double used = cpu_seconds() - cpu;
    MESSAGE("CPU while waiting a second: ", used * 1000, " ms");
    CHECK(used < 0.03);
    double woken = 0;
    std::thread other([&] {
        rest(0.2);
        woken = Window::now();
        w->wake();
    });
    bool found = false;
    while (!found)
        for (const Event& e : w->wait(5)) found |= e.type == Event::Type::woken;
    const double late = Window::now() - woken;
    other.join();
    MESSAGE("woken after ", late * 1000, " ms");
    CHECK(late < 0.05);
}

TEST_CASE("a new or loaded scene is another world to whoever shows it, an edited or running one is not") {
    TempDir dir;
    Engine engine{EngineOptions{.project = dir.path}};
    const auto live = engine.live_scene();
    const auto watching = render::LiveScene::watch(live);
    const auto world_after = [&](std::string_view command, std::string_view args = "{}") {
        const Json response = engine.handle(1, Json(Json::Object{{"id", 1}, {"cmd", command}, {"args", J(args)}}));
        REQUIRE_MESSAGE(at(response, "ok") == Json(true), write_json(response));
        engine.advance(std::chrono::steady_clock::now());
        REQUIRE(live->get().scene);
        return live->get().scene->world;
    };
    const auto first = world_after("entity.create", R"({"path":"/box","set":{"Transform":{}}})");
    CHECK(world_after("entity.create", R"({"path":"/lamp","set":{"PointLight":{}}})") == first);
    CHECK(world_after("scene.save", R"({"path":"a.scene"})") == first);
    CHECK(world_after("sim.play") == first);
    CHECK(world_after("sim.reset") == first);
    const auto second = world_after("scene.load", R"({"path":"a.scene","discard":true})");
    CHECK(second != first);
    CHECK(world_after("entity.destroy", R"({"entity":"/box"})") == second);
    const auto third = world_after("scene.new", R"({"discard":true})");
    CHECK(third != second);
    CHECK(third != first);
}

TEST_CASE("the window shows edits at once, and rests when nothing changes") {
    Show show;
    show.run([&] {
        CHECK(at(show.done("window.status"), "camera.follows_scene") == Json(true));
        show.a_scene();
        const Json first = show.until_idle();
        CHECK(number(first, "pictures") >= 128);
        const double cpu = cpu_seconds();
        rest(1);
        const double used = cpu_seconds() - cpu;
        const Json rested = show.done("window.status");
        std::string title;
        show.on_main([&](Window&) {
            SDL_Window** const all = SDL_GetWindows(nullptr);
            title = SDL_GetWindowTitle(all[0]);
            SDL_free(all);
        });
        CHECK(title == "Aether | idle | fast mode, 320x200 drawn, 320x200 shown");
        MESSAGE("CPU while idle for a second: ", used * 1000, " ms");
        CHECK(used < 0.05);
        CHECK(number(rested, "pictures") == number(first, "pictures"));

        show.done("entity.patch", R"({"entity":"/wall","patch":{"Material":{"base_color":[0.02,0.02,0.6]}}})");
        rest(0.1);
        CHECK(number(show.done("window.status"), "pictures") > number(first, "pictures"));
        const Json edited = show.until_idle();
        if (const auto ms = at(edited, "edit_ms").as_number()) {  // else the display does not tell
            MESSAGE("from the edit to the display: ", *ms, " ms, at ", number(edited, "display.hz"), " Hz");
            CHECK(*ms < 100);
        }

        // A scene without any light rests too. Its pictures are black, so no exposure is ever measured.
        show.done("scene.new", R"({"discard":true})");
        show.done("entity.create", R"({"path":"/nothing","set":{"Transform":{}}})");
        const Json dark = show.until_idle();
        rest(0.3);
        CHECK(number(show.done("window.status"), "pictures") == number(dark, "pictures"));
    });
}

TEST_CASE("the window tells what every pass of the GPU takes, if it is asked, also at rest") {
    Show show;
    show.run([&] {
        show.a_scene();
        const Json before = show.until_idle();
        CHECK(at(before, "passes").is_null());
        const Json asked = show.done("window.status", R"({"passes":20})");
        CHECK(number(asked, "passes.pictures") == 20);
        CHECK(number(asked, "pictures") >= number(before, "pictures") + 20);
        double sum = 0;
        for (const auto& [name, ms] : *at(asked, "passes.passes_ms").as_object()) sum += *ms.as_number();
        const double whole = number(asked, "passes.gpu_ms.median");
        MESSAGE(write_json(at(asked, "passes")));
        CHECK(number(asked, "passes.passes_ms.geometry") > 0);
        CHECK(number(asked, "passes.passes_ms.combine") > 0);
        CHECK(sum == doctest::Approx(whole).epsilon(0.2));  // medians of parts are not the parts of a median
        CHECK(whole <= number(asked, "passes.gpu_ms.p95"));
        CHECK(number(asked, "passes.gpu_ms.p95") <= number(asked, "passes.gpu_ms.max"));
        const Json after = show.until_idle();
        rest(0.3);
        CHECK(number(show.done("window.status"), "pictures") == number(after, "pictures"));

        // Two at once, each with pictures of its own number.
        std::promise<Json> more;
        show.engine.submit(1, J(R"({"id":2,"cmd":"window.status","args":{"passes":30}})"), nullptr, [&](Json j) { more.set_value(std::move(j)); });
        CHECK(number(show.done("window.status", R"({"passes":5})"), "passes.pictures") == 5);
        CHECK(number(more.get_future().get(), "result.passes.pictures") == 30);
        CHECK(at(show.call("window.status", R"({"passes":0})"), "error.code") == Json("invalid_value"));
    });
}

TEST_CASE("a recording has the window's own pictures at the times they were shown" * doctest::skip(!kFilms)) {
    Show show;
    show.run([&] {
        show.a_scene();
        show.until_idle();
        // An edit in the middle of it. Commands go on while the answer is still to come.
        std::promise<Json> promise;
        show.engine.submit(1, J(R"({"id":2,"cmd":"window.record","args":{"seconds":1.5,"name":"film"}})"), nullptr, [&](Json j) { promise.set_value(std::move(j)); });
        show.until_recording();
        show.done("entity.patch", R"({"entity":"/wall","patch":{"Material":{"base_color":[0.02,0.02,0.6]}}})");
        const Json response = promise.get_future().get();
        REQUIRE_MESSAGE(at(response, "ok") == Json(true), write_json(response));
        const Json r = at(response, "result");
        MESSAGE(write_json(at(r, "measured")));
        const double fps = number(r, "measured.fps"), hz = number(r, "display.hz");
        CHECK(fps == doctest::Approx(hz).epsilon(0.05));
        CHECK(number(r, "measured.low_1_percent_fps") <= fps * 1.001);
        CHECK(number(r, "scene_revision.last") == number(r, "scene_revision.first") + 1);
        CHECK(at(r, "mode") == Json("fast"));
        CHECK(number(r, "output_size.0") == 320);
        CHECK(std::filesystem::exists(*at(r, "record").as_string()));
        // Measuring alone makes no video.
        const Json measured = show.done("window.record", R"({"seconds":0.5,"name":"numbers","video":false,"orbit":{"degrees":90}})");
        CHECK_FALSE(at(measured, "path").as_string());
        CHECK_FALSE(std::filesystem::exists(show.dir.path / ".aether/captures/numbers.mp4"));
        CHECK(number(measured, "measured.fps") > 0.8 * hz);

        const std::vector<Frame> frames = decode(*at(r, "path").as_string());
        REQUIRE(frames.size() == static_cast<std::size_t>(number(r, "pictures")));
        CHECK(frames.back().time - frames.front().time == doctest::Approx(number(r, "measured.seconds")).epsilon(0.01));
        for (const Frame& f : {frames.front(), frames[frames.size() / 2], frames.back()}) MESSAGE(f.time, ": ", f.center[0], " ", f.center[1], " ", f.center[2]);
        const auto red = [](const Frame& f) { return f.center[0] > f.center[2]; };
        CHECK(red(frames.front()));
        CHECK_FALSE(red(frames.back()));
        // From red to blue within one picture, and never back.
        const auto change = std::ranges::find_if_not(frames, red);
        CHECK(std::none_of(change, frames.end(), red));
    });
}

TEST_CASE("a recording begins and ends beside a moving picture, and holds it up no more than happens without one" * doctest::skip(!kFilms)) {
    Show show;
    show.run([&] {
        show.a_scene();
        show.until_idle();
        struct Seen {
            long late = 0;            // refreshes of the display that brought no new picture
            double longest = 0;       // milliseconds that one picture stayed
            std::uint32_t meant = 1;  // refreshes that each picture was to stay
            std::string text() const { return std::format("{} late, longest {:.2f} ms", late, longest) + (meant == 1 ? "" : std::format(", meant for {} refreshes each", meant)); }
        };
        // Of two seconds, or as many more as it takes until `over`. The window tells about its last second twice in each.
        const auto look = [&](const std::function<bool()>& over) {
            Seen seen;
            double from = Window::now() + 0.5;
            for (int seconds = 0; seconds < 2 || !over(); ++seconds) {
                REQUIRE(seconds < 15);
                rest(from - Window::now());
                const std::uint64_t drawn = show.viewer->status().pictures;
                while (show.viewer->status().pictures == drawn) rest(0.004);
                const Status s = show.viewer->status();
                from = Window::now() + 0.98;
                seen.meant = std::max(seen.meant, s.refreshes);
                seen.late += std::lround(s.pace.seconds * s.display.hz) - static_cast<long>(s.pace.intervals);
                seen.longest = std::max(seen.longest, s.pace.max_ms);
            }
            return seen;
        };
        const auto refresh = [&] { return 1000 / show.viewer->status().display.hz; };
        // Other programs can hold the window up as well. What lies between two calm stretches is the recording's.
        const auto calm = [&](const Seen& alone) { return alone.meant == 1 && alone.late <= 2 && alone.longest < 2.5 * refresh(); };
        Seen without, with;
        const auto add = [](Seen& all, const Seen& one) {
            all.late += one.late;
            all.longest = std::max(all.longest, one.longest);
        };
        int flights = 0;
        // False if the window was held up without a recording; `held_up` then says how.
        const auto turn = [&](std::string_view args, std::string& held_up) {
            const SDL_Scancode key = flights++ % 2 == 0 ? SDL_SCANCODE_S : SDL_SCANCODE_W;
            push_key(key, true);
            rest(1.3);
            const Seen before = look([] { return true; });
            if (!calm(before)) {
                push_key(key, false);
                held_up += std::format("\n  before a recording {}", before.text());
                show.until_idle();
                return false;
            }

            std::promise<Json> promise;
            std::future<Json> answer = promise.get_future();
            std::atomic<double> answered = 0;
            const double asked = Window::now();
            show.engine.submit(1, J(std::format(R"({{"id":2,"cmd":"window.record","args":{}}})", args)), nullptr, [&](Json j) {
                answered = Window::now();
                promise.set_value(std::move(j));
            });
            std::vector<std::string> states;
            std::jthread note([&](const std::stop_token& stop) {
                while (!stop.stop_requested()) {
                    const std::string state(to_string(show.viewer->status().recording));
                    if (states.empty() || states.back() != state) states.push_back(state);
                    rest(0.01);
                }
            });
            const Seen beside = look([&] { return answered > 0 && Window::now() > answered + 0.5; });
            note.request_stop();
            note.join();
            rest(0.5);  // the next stretch begins where this one ended
            const Seen after = look([] { return true; });
            push_key(key, false);
            const Json response = answer.get();
            REQUIRE_MESSAGE(at(response, "ok") == Json(true), write_json(response));
            std::string all_states;
            for (const std::string& s : states) all_states += s + " ";
            MESSAGE(args, ": ", beside.text(), "; before it ", before.text(), "; after it ", after.text(), "; first picture after ", num(response, "result.first_picture.after_ms"), " ms, answer after ", (answered - asked) * 1000, " ms; ", all_states);
            CHECK(num(response, "result.first_picture.after_ms") > 0);
            CHECK(num(response, "result.first_picture.after_ms") < (answered - asked) * 1000 - 650);
            CHECK(str(response, "result.first_picture.at").ends_with("Z"));
            CHECK(std::ranges::find(states, "starting") < std::ranges::find(states, "recording"));
            CHECK(states.back() == "none");
            show.until_idle();
            if (!calm(after)) {
                held_up += std::format("\n  after a recording {} (before it {})", after.text(), before.text());
                return false;
            }
            CHECK(beside.meant == 1);
            add(without, before);
            add(with, beside);
            return true;
        };
        for (const std::string_view args : {R"({"seconds":0.7,"name":"beside"})", R"({"seconds":0.7,"name":"beside","orbit":{"degrees":5}})", R"({"seconds":0.7,"video":false})"}) {
            std::string held_up;
            int tries = 1;
            while (tries <= 3 && !turn(args, held_up)) ++tries;
            if (tries > 3) FAIL("the window alone was held up: ", held_up);
        }
        CHECK(with.longest < 2.5 * refresh());
        CHECK(with.late <= without.late + 2);  // the window alone has had two in such a stretch
    });
}

TEST_CASE("a recording that is given up before it began leaves no file, and the next of the same name is whole" * doctest::skip(!kFilms)) {
    Show show;
    show.run([&] {
        show.a_scene();
        show.until_idle();
        const std::filesystem::path file = show.dir.path / "twice.mp4";
        std::promise<Result<Recording>> given_up, whole;
        const auto cancelled = std::make_shared<std::atomic<bool>>(false);
        show.viewer->record({.path = file, .seconds = 1, .cancelled = cancelled}, [&](Result<Recording> r) { given_up.set_value(std::move(r)); });
        rest(0.05);  // its encoder is being set up
        *cancelled = true;
        CHECK(errors(given_up.get_future().get()).front().code == ErrorCode::cancelled);
        CHECK_FALSE(std::filesystem::exists(file));
        show.viewer->record({.path = file, .seconds = 0.5}, [&](Result<Recording> r) { whole.set_value(std::move(r)); });
        const Recording r = ok(whole.get_future().get());
        CHECK(r.pictures > 10);
        CHECK(decode(file).size() == r.pictures);
        CHECK_FALSE(std::filesystem::exists(show.dir.path / "twice.mp4.partial.mp4"));
        CHECK(r.gpu_ms.size() == r.all.size());
    });
}

TEST_CASE("flying changes the view but not the scene, and leads back") {
    Show show;
    show.run([&] {
        show.a_scene();
        const Json before = show.until_idle();
        const Json scene = show.done("scene.query");
        push_key(SDL_SCANCODE_S, true);
        rest(0.4);
        push_key(SDL_SCANCODE_S, false);
        const Json after = show.until_idle();
        CHECK(at(after, "camera.follows_scene") == Json(false));
        const double z = number(after, "camera.position.2");
        MESSAGE("flew ", z - 6, " m in 0.4 s; input to display ", at(after, "input_ms").as_number().value_or(-1), " ms");
        CHECK(z - 6 > 1.2);
        CHECK(z - 6 < 2.2);
        CHECK(write_json(show.done("scene.query")) == write_json(scene));
        push_key(SDL_SCANCODE_HOME, true);
        push_key(SDL_SCANCODE_HOME, false);
        rest(0.1);
        const Json home = show.until_idle();
        CHECK(at(home, "camera.follows_scene") == Json(true));
        CHECK(number(home, "camera.position.2") == 6);

        for (int i = 0; i < 4; ++i) {  // an edit is not forgotten while it is not drawn yet
            show.done("scene.new", R"({"discard":true})");
            show.until_idle();
            show.a_scene();
            CHECK(at(show.done("window.status"), "idle") == Json(false));
            CHECK(number(show.until_idle(), "camera.position.2") == 6);
        }

        // The same by command.
        const Json there = show.done("window.set", R"({"view":{"position":[3,2,8],"look_at":[0,0,0]}})");
        CHECK(at(there, "camera.follows_scene") == Json(false));
        CHECK(number(there, "camera.position.0") == 3);
        CHECK(at(show.done("window.set", R"({"follow_scene":true})"), "camera.follows_scene") == Json(true));
    });
}

TEST_CASE("a flight starts at the scene's camera, even if the key is down before the first picture") {
    Show show;
    show.a_scene();
    push_key(SDL_SCANCODE_S, true);
    show.run([&] {
        rest(0.3);
        push_key(SDL_SCANCODE_S, false);
        const Json after = show.until_idle();
        CHECK(at(after, "camera.follows_scene") == Json(false));
        CHECK(number(after, "camera.position.2") > 6);
        CHECK(number(after, "camera.position.2") < 8);
    });
}

TEST_CASE("M and a gamepad's upper button switch the render mode, for every client") {
    std::optional<aether::Caller> caller;  // as in `aether run`
    Show show({320, 200}, [&](render::Mode mode) { caller->send("render.settings", Json(Json::Object{{"mode", render::to_string(mode)}})); });
    show.a_scene();
    const auto server = ok(Server::start(show.engine, {.socket = show.dir.path / "s"}));
    show.run([&] {
        std::thread serving([&] { server->run(); });
        caller.emplace(server->socket(), show.engine.log());
        try {
            Rpc client(server->socket());
            const auto mode_becomes = [&](std::string_view mode) {
                for (const double end = Window::now() + 5; Window::now() < end; rest(0.02))
                    if (at(client("render.settings"), "result.mode") == Json(mode) && at(client("window.status"), "result.mode") == Json(mode)) return true;
                return false;
            };
            CHECK(mode_becomes("fast"));
            push_key(SDL_SCANCODE_M, true);
            push_key(SDL_SCANCODE_M, false);
            CHECK(mode_becomes("radiance"));
            CHECK(show.title().contains("radiance mode"));
            SDL_Event e{};
            e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
            e.gbutton.which = 77;
            e.gbutton.button = SDL_GAMEPAD_BUTTON_NORTH;
            e.gbutton.down = true;
            push(e);
            CHECK(mode_becomes("fast"));
            CHECK(show.title().contains("fast mode"));

            // Fewer pixels drawn than shown: at once, and stated everywhere.
            client("render.settings", R"({"resolution_scale":0.5})");
            for (const double end = Window::now() + 5; Window::now() < end && !show.title().contains("160x100 drawn, 320x200 shown");) rest(0.02);
            CHECK(show.title().contains("160x100 drawn, 320x200 shown"));
            const Json small = at(client("window.status"), "result");
            CHECK(number(small, "internal_size.0") == 160);
            CHECK(number(small, "output_size.0") == 320);
            client("render.settings", R"({"resolution_scale":1})");

            // A change during a recording is told, and not mixed up with the settings of the start.
            client.post("window.record", R"({"seconds":1,"video":false,"name":"switched"})");
            rest(0.5);
            push_key(SDL_SCANCODE_M, true);
            push_key(SDL_SCANCODE_M, false);
            const Json r = at(client.receive(), "result");
            CHECK(at(r, "mode") == Json("fast"));
            CHECK(at(r, "settings_changes.0.settings.mode") == Json("radiance"));
            CHECK(number(r, "settings_changes.0.seconds") < 1);
            REQUIRE(at(r, "indirect_light").as_string());
            CHECK(at(r, "indirect_light").as_string()->starts_with("At the start only"));
            CHECK(number(r, "measured.needed_ms.max") > 0);
        } catch (...) {
            server->stop();
            serving.join();
            throw;
        }
        server->stop();
        serving.join();
        show.engine.bind_thread();
    });
    caller.reset();
}

TEST_CASE("pictures keep an even, slower pace if asked to") {
    Show show;
    show.run([&] {
        show.a_scene();
        const double hz = number(show.until_idle(), "display.hz");
        const auto limit = std::to_string(static_cast<int>(std::lround(hz / 2)));
        CHECK(number(show.done("window.set", R"({"max_fps":)" + limit + "}"), "max_fps") == std::lround(hz / 2));
        const auto [response, title] = show.watched(1.5);
        const Json r = at(response, "result");
        CHECK(number(r, "measured.fps") == doctest::Approx(hz / 2).epsilon(0.05));
        CHECK(number(r, "pacing.max_fps") == std::lround(hz / 2));
        CHECK(number(r, "pacing.pictures_held_back") == 0);  // it was asked for
        CHECK(at(show.done("window.status"), "pacing.limited_by") == Json("max_fps"));
        CHECK_MESSAGE(title.contains("limited by max_fps"), title);
        show.done("window.set", R"({"max_fps":0})");
        CHECK(number(show.done("window.record", R"({"seconds":1,"video":false,"orbit":{"degrees":90}})"), "measured.fps") == doctest::Approx(hz).epsilon(0.05));
    });
}

TEST_CASE("pictures that do not fit the display are held back, unless that is switched off, and everything says so") {
    Show show({1280, 720});
    show.run([&] {
        show.a_scene();
        const double refresh = 1000 / number(show.until_idle(), "display.hz");
        CHECK(at(show.done("window.status"), "pacing.even_pace") == Json(true));
        CHECK(at(show.done("window.set", R"({"even_pace":false})"), "pacing.even_pace") == Json(false));
        show.done("render.settings", R"({"mode":"radiance"})");
        // More lights, each with a shadow ray for every pixel, until this GPU needs between one refresh and two.
        // Enough that pictures are done about when they are due: with less, in a calm second the frame is rightly given back.
        double status_ms = 0;
        int lights = 0;
        // A figure of many refreshes is from a picture that waited for a pipeline to be built, not from the lights.
        while (lights < 120 && (status_ms < refresh * 1.55 || status_ms > refresh * 20)) {
            // The first step is large: fewer than 30 lights are nowhere near on the M4, which needs 48.
            for (const int upto = lights == 0 ? 30 : lights + 6; lights < upto; ++lights)
                show.done("entity.create", R"({"path":"/lamp)" + std::to_string(lights) + R"(","set":{"PointLight":{"lumens":2000},"Transform":{"position":[)" + std::to_string(lights % 8 - 4) + "," + std::to_string(lights / 8 - 3) + ",3]}}}");
            rest(1.2);
            status_ms = number(show.done("window.status"), "pacing.needed_ms");
        }
        MESSAGE(lights, " lights: ", status_ms, " ms");
        const auto [plain, title_off] = show.watched(3);
        const Json off = at(plain, "result");
        CHECK_FALSE(title_off.contains("held back"));
        CHECK(at(off, "pacing.even_pace") == Json(false));
        CHECK(number(off, "pacing.pictures_held_back") == 0);
        const double needed = number(off, "measured.needed_ms.median");
        MESSAGE("needs ", needed, " ms of ", refresh, "; without an even pace: ", write_json(at(off, "measured.pictures_by_refreshes")));
        show.done("window.set", R"({"even_pace":true})");
        // Recorded once it has slowed down, so that every picture that is counted was drawn at the pace that it chose.
        double chosen = 1;
        if (needed > refresh * 1.1) {
            for (const double end = Window::now() + 6; chosen < 2 && Window::now() < end; rest(0.02)) {
                const Json status = show.done("window.status");
                chosen = number(status, "pacing.refreshes_per_picture");
                if (chosen < 2 && at(status, "idle") == Json(true))  // no pictures, so nothing to choose from
                    show.done("entity.patch", R"({"entity":"/wall","patch":{"Material":{"base_color":[0.6,0.02,0.02]}}})");
            }
            rest(1.2);
        }
        const auto [response, title_on] = show.watched(3);
        const Json on = at(response, "result");
        MESSAGE("with it: ", write_json(at(on, "measured.pictures_by_refreshes")), " ", write_json(at(on, "pacing")));
        MESSAGE("to gpu done ", write_json(at(on, "measured.to_gpu_done_ms")), " cpu ", write_json(at(on, "measured.cpu_ms")), " gpu ", write_json(at(on, "measured.gpu_ms")), " input ",
                write_json(at(on, "measured.input_ms")));
        CHECK(number(on, "measured.possible_fps") == doctest::Approx(1000 / number(on, "measured.needed_ms.median")));
        const bool held = number(on, "pacing.pictures_held_back") > 0;
        CHECK(write_json(at(response, "warnings")).contains("\"held_back\"") == held);
        if (needed > refresh * 1.1) {
            CHECK(held);
            CHECK(at(show.done("window.status"), "pacing.limited_by") == Json("even_pace"));
            // It slows down once, and stays there.
            const Json::Array paces = *at(on, "pacing.refreshes_per_picture").as_array();
            REQUIRE(paces.size() == 1);
            CHECK(number(paces.front(), "refreshes_per_picture") == chosen);
            // Pictures that are done on both sides of the time they are due keep the added frame all along. Those that are done a
            // fifth of a refresh before it, in a second of this recording, give it back by right, once.
            const Json::Array latencies = *at(on, "pacing.frame_latency").as_array();
            if (number(on, "measured.to_gpu_done_ms.p95") > 1.9 * refresh) CHECK(latencies.size() == 1);
            CHECK(latencies.size() <= 2);
            if (number(on, "measured.to_gpu_done_ms.p95") > 2 * refresh) CHECK(number(latencies.front(), "frame_latency") == 2);
            if (needed < refresh * 1.7) {  // nearer to two refreshes, a picture may need the third by right
                CHECK(chosen == 2);
                double all = 0, on_time = 0;
                const Json counts = at(on, "measured.pictures_by_refreshes");
                for (const auto& [refreshes, pictures] : *counts.as_object()) {
                    all += pictures.as_number().value_or(0);
                    if (refreshes == "2") on_time = pictures.as_number().value_or(0);
                }
                MESSAGE("on time: ", on_time, " of ", all);
                CHECK(on_time >= all * 0.8);
            }
            CHECK_MESSAGE(title_on.contains("held back for an even pace"), title_on);
        } else {
            MESSAGE("this GPU is too fast for the test, or its display too slow");
        }
        // What is drawn now is something else, so it starts anew.
        show.done("render.settings", R"({"mode":"fast"})");
        const Json fast = show.done("window.record", R"({"seconds":1,"video":false,"orbit":{"degrees":90}})");
        if (number(fast, "measured.needed_ms.median") < refresh * 0.95) CHECK(number(fast, "pacing.pictures_held_back") == 0);
    });
}

TEST_CASE("CPU work that brings pictures to the limit costs a frame of latency, not their evenness, and the frame comes back") {
    Show show({1280, 720});
    show.run([&] {
        show.a_scene();
        const double refresh = 1000 / number(show.done("window.status"), "display.hz"), budget = 2 * refresh;
        const auto half = std::to_string(static_cast<int>(std::lround(500 / refresh)));
        show.done("window.set", R"({"max_fps":)" + half + "}");  // two refreshes a picture, whatever the GPU needs
        show.done("render.settings", R"({"mode":"radiance"})");
        const Recording light = loaded(show, 1, [](double, int) { return 0.0; });
        std::vector<double> to_done;
        for (const Recording::Picture& p : light.all) to_done.push_back(p.to_done_ms);
        const double base = percentile(to_done, 0.5);
        MESSAGE("done ", base, " ms after the start without load, of ", budget);
        if (!light.display_times || base <= 0 || base > budget * 0.7) {
            MESSAGE("this GPU is too slow for the test, or its display does not say when it shows a picture");
            return;
        }

        // Work that puts some pictures before the limit and some after it.
        const double onto = budget - base;
        // What the calibration did to the rule's memory is forgotten: the frame is then held no longer than at first.
        show.done("window.set", R"({"even_pace":false})");
        show.done("window.set", R"({"even_pace":true})");
        const Recording heavy = loaded(show, 3, [&](double time, int i) { return time < 0.5 ? 0 : onto + (i % 5 - 2) * refresh * 0.1; });
        MESSAGE("with load: on time ", share_on_time(heavy, settled_from(heavy), 2), ", ", at_changes(heavy));
        MESSAGE("from the start of a picture to the display: ", start_to_display_ms(heavy, 1), " ms, and a frame later ", start_to_display_ms(heavy, 2));
        CHECK(heavy.all.back().latency == 2);
        check_returns(heavy, budget - refresh * 0.1);
        CHECK(share_on_time(heavy, settled_from(heavy), 2) >= 0.8);
        const Json status = show.done("window.status");
        CHECK(number(status, "pacing.frame_latency") == 2);
        CHECK(at(status, "pacing.why_a_frame_later").as_string());

        // The frame is given back within three seconds of the times allowing it: from the first second after the load in which
        // hardly a picture is done near the limit. It comes back only for a second in which pictures were. On a machine with
        // other work there may be no such second, and then only the latter can be asked.
        const double ends = 2;
        const Recording after = loaded(show, 8, [&](double time, int i) { return time < ends ? onto + (i % 5 - 2) * refresh * 0.1 : 0; });
        std::optional<double> calm, given;
        std::vector<double> done;
        for (std::size_t i = 0; i < after.all.size(); ++i) {
            const Recording::Picture& p = after.all[i];
            if (p.begun < ends) continue;
            done.push_back(p.to_done_ms);
            if (p.latency == 1 && !given) given = p.begun - ends;
            if (!calm && p.begun + 1 <= after.all.back().begun && share_done_after(after, p.begun, p.begun + 1, budget - refresh * 0.2) <= 0.05) calm = p.begun - ends;
        }
        MESSAGE("without load: done ", percentile(done, 0.5), " ms in the median, ", percentile(done, 0.95), " at the 95th percentile; given back after ", given.value_or(-1), " s, ", at_changes(after));
        check_returns(after, budget - refresh * 0.1);
        if (calm && *calm + 3 < after.all.back().begun - ends) {
            REQUIRE(given.has_value());
            CHECK(*given <= *calm + 3);
            CHECK(share_on_time(after, ends + *given + 0.5, 2) >= 0.8);
        } else {
            MESSAGE("too much else runs on this machine to say when the frame is given back: no calm second after the load");
        }

        // Switched off, nothing is added.
        show.done("window.set", R"({"even_pace":false})");
        const Recording off = loaded(show, 1, [&](double, int i) { return onto + (i % 5 - 2) * refresh * 0.1; });
        for (const Recording::Picture& p : off.all) REQUIRE(p.latency == 1);
    });
}

TEST_CASE("at one refresh a picture, CPU work of nine tenths of it leaves the pictures even") {
    Show show({1280, 720});
    show.run([&] {
        show.a_scene();
        const double refresh = 1000 / number(show.done("window.status"), "display.hz");
        show.done("render.settings", R"({"mode":"radiance","resolution_scale":0.5})");
        const Recording light = loaded(show, 1, [](double, int) { return 0.0; });
        std::vector<double> cpu, gpu;
        for (const Recording::Picture& p : light.all) cpu.push_back(p.cpu_ms), gpu.push_back(p.gpu_ms);
        const double work = percentile(cpu, 0.5), drawing = percentile(gpu, 0.5);
        MESSAGE("cpu ", work, " ms, gpu ", drawing, " ms of ", refresh);
        if (!light.display_times || drawing > refresh * 0.9 || work > refresh * 0.8) {
            MESSAGE("this GPU is too slow for the test, or its display does not say when it shows a picture");
            return;
        }
        const Recording heavy = loaded(show, 2.5, [&](double, int) { return std::max(0.0, refresh * 0.9 - work); });
        MESSAGE("with load: on time ", share_on_time(heavy, std::max(1.0, settled_from(heavy)), 1), " latency ", heavy.all.back().latency, ", ", at_changes(heavy));
        CHECK(share_on_time(heavy, std::max(1.0, settled_from(heavy)), 1) >= 0.8);
    });
}

TEST_CASE("resizing, minimising and full screen") {
    Show show;
    show.run([&] {
        show.a_scene();
        const Json sized = show.done("window.set", R"({"width":641,"height":300})");
        CHECK(number(sized, "output_size.0") == 641);
        CHECK(number(sized, "output_size.1") == 300);
        const Json odd = show.call("window.record", R"({"seconds":0.5})");
        CHECK(at(odd, "error.code") == Json("invalid_value"));
        show.until_idle();

        show.on_main([](Window& w) { w.minimise(); });
        rest(1.2);
        const Json hidden = show.done("window.status");
        CHECK(at(hidden, "visible") == Json(false));
        show.done("entity.patch", R"({"entity":"/wall","patch":{"Material":{"base_color":[0.02,0.6,0.02]}}})");
        rest(0.3);
        CHECK(number(show.done("window.status"), "pictures") == number(hidden, "pictures"));
        CHECK(at(show.call("window.record", R"({"seconds":0.5})"), "ok") == Json(false));
        CHECK(at(show.call("window.status", R"({"passes":5})"), "error.code") == Json("conflict"));
        show.on_main([](Window& w) { w.restore(); });
        rest(1);
        CHECK(number(show.until_idle(), "pictures") > number(hidden, "pictures"));

        // While an edge is dragged, SDL sends this from within the system's loop, and no other event comes through.
        const double before = number(show.done("window.status"), "pictures");
        show.on_main([](Window&) {
            SDL_Event e{};
            e.type = SDL_EVENT_WINDOW_EXPOSED;
            e.window.data1 = 1;
            int count = 0;
            SDL_Window** const all = SDL_GetWindows(&count);
            REQUIRE(count == 1);
            e.window.windowID = SDL_GetWindowID(all[0]);
            SDL_free(all);
            push(e);
        });
        CHECK(number(show.done("window.status"), "pictures") > before);

        const Json full = show.done("window.set", R"({"fullscreen":true})");
        CHECK(at(full, "fullscreen") == Json(true));
        CHECK(number(full, "output_size.0") > 641);
        rest(0.3);
        const Json back = show.done("window.set", R"({"fullscreen":false})");
        CHECK(at(back, "fullscreen") == Json(false));
        CHECK(number(back, "output_size.0") == 641);
        CHECK_FALSE(at(show.until_idle(), "problem").as_string());
    });
}

TEST_CASE("closing the window ends it, and what waited for it is told" * doctest::skip(!kFilms)) {
    Show show;
    show.run([&] {
        show.a_scene();
        std::promise<Json> promise;
        show.engine.submit(1, J(R"({"id":2,"cmd":"window.record","args":{"seconds":5}})"), nullptr, [&](Json j) { promise.set_value(std::move(j)); });
        rest(0.3);
        SDL_Event e{};
        e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
        push(e);
        CHECK(at(promise.get_future().get(), "error.code") == Json("cancelled"));
        CHECK(at(show.call("window.status"), "error.code") == Json("cancelled"));
    });
    Engine none;
    const Json r = none.handle(1, J(R"({"id":1,"cmd":"window.status","args":{}})"));
    CHECK(at(r, "error.code") == Json("not_found"));
}

TEST_CASE("a recording has the engine's own sound, in step with its pictures" * doctest::skip(!kFilms)) {
    Show show;
    write_wav(show.dir.path / "sounds/click.wav", noise(0.3, 0.8));
    std::filesystem::create_directories(show.dir.path / "scripts");
    // In one tick the wall turns blue and a sound starts, a second and a half after the bell was moved.
    std::ofstream(show.dir.path / "scripts/bang.ts") << R"(export default script({
  state: { t: 0 },
  update() {
    if (this.entity.transform.position[1] === 0 || ++this.state.t !== 90) return
    find("/wall").get("Material")!.base_color = [0.02, 0.02, 0.6]
    this.entity.play("sounds/click.wav")
  },
}))";
    show.run([&] {
        show.a_scene();
        show.done("entity.create", R"({"path":"/bell","set":{"Transform":{"position":[0,0,6]},"Script":{"file":"scripts/bang.ts"}}})");
        // The first tick waits for the compiler, which takes long in debug. Neither that nor how long the recording takes to begin
        // may use up its three seconds.
        const double first = num(show.done("sim.step", R"({"times":true})"), "times.0.ms");
        show.until_idle();
        show.done("sim.play");
        std::promise<Json> promise;
        std::future<Json> answer = promise.get_future();
        show.engine.submit(1, J(R"({"id":2,"cmd":"window.record","args":{"seconds":3,"name":"bang"}})"), nullptr, [&](Json j) { promise.set_value(std::move(j)); });
        show.until_recording();
        const double moved = num(show.done("status"), "simulation.tick");
        show.done("entity.patch", R"({"entity":"/bell","patch":{"Transform":{"position":[0,0.5,6]}}})");
        // As the server does while it waits: the clock runs.
        while (answer.wait_for(std::chrono::milliseconds(2)) != std::future_status::ready) show.engine.advance(std::chrono::steady_clock::now());
        const Json response = answer.get();
        REQUIRE_MESSAGE(at(response, "ok") == Json(true), write_json(response));
        const Json r = at(response, "result");
        CHECK(at(r, "sound").as_string());

        const std::vector<Frame> frames = decode(*at(r, "path").as_string());
        const std::vector<float> sound = decode_sound(*at(r, "path").as_string());
        const std::string ticks = std::format("the first tick took {:.0f} ms; {} ticks from the bell to the end", first, num(show.done("status"), "simulation.tick") - moved);
        INFO(ticks);
        REQUIRE(!frames.empty());
        REQUIRE(!sound.empty());
        const auto blue = std::ranges::find_if(frames, [](const Frame& f) { return f.center[2] > f.center[0]; });
        const auto loud = std::ranges::find_if(sound, [](float v) { return std::abs(v) > 0.1f; });
        REQUIRE(blue != frames.end());
        REQUIRE(loud != sound.end());
        const double seen = blue->time, heard = static_cast<double>(loud - sound.begin()) / 48000;
        MESSAGE("the wall turns at ", seen, " s, the sound starts at ", heard, " s: ", (heard - seen) * 1000, " ms later, at ", number(r, "display.hz"), " Hz; ", ticks);
        CHECK(std::abs(heard - seen) < 0.06);
        CHECK(static_cast<double>(sound.size()) / 48000 == doctest::Approx(frames.back().time).epsilon(0.05));
    });
}

TEST_CASE("when the GPU fails, the window goes on with a new device, and ends if that one fails soon as well") {
    Show show;
    show.a_scene();
    const Json scene = at(show.done("status"), "scene.entities");
    const auto ended = show.run_until_it_ends([&] {
        const double drawn = num(show.until_idle(), "pictures");
        CHECK(drawn > 0);
        show.done("sim.play");
        std::promise<Json> promise;
        show.engine.submit(1, J(R"({"id":2,"cmd":"window.record","args":{"video":false,"orbit":{"degrees":2},"seconds":3}})"), nullptr, [&](Json j) { promise.set_value(std::move(j)); });
        show.until_recording();
        CHECK(rhi::testing::lose("window", "made up by a test") == 1);
        const Json refused = promise.get_future().get();
        INFO(write_json(refused));
        CHECK(str(refused, "error.code") == "device_lost");
        CHECK(at(refused, "error.retryable") == Json(true));
        Json now;
        for (const double end = Window::now() + 8; Window::now() < end && !(num(now, "pictures") > drawn && num(now, "devices_lost") == 1); rest(0.02)) now = show.done("window.status");
        INFO(write_json(now));
        CHECK(num(now, "devices_lost") == 1);
        CHECK(num(now, "pictures") > drawn);
        CHECK(at(now, "problem").is_null());
        CHECK(str(now, "last_loss") == "made up by a test");
        // It measures again, so the display shows what the new device draws, and the simulation never stopped.
        const Json again = show.done("window.record", R"({"video":false,"orbit":{"degrees":2},"seconds":0.5})");
        CHECK(num(again, "pictures") > 5);
        const Json status = show.done("status");
        CHECK(str(status, "simulation.state") == "playing");
        CHECK(at(status, "gpu_failures.window.works_again") == Json(true));

        CHECK(rhi::testing::lose("window", "made up again") == 1);
        show.done("entity.patch", R"({"entity":"/wall","patch":{"Material":{"base_color":[0.02,0.02,0.6]}}})");
        rest(2);  // the window has ended by itself long before the script does
    });
    const auto e = errors(ended).front();
    CHECK(e.code == ErrorCode::device_lost);
    CHECK_MESSAGE(e.message.contains("failed again within 10 seconds"), e.message);
    CHECK(e.message.contains("made up again"));
    CHECK(at(show.done("status"), "scene.entities") == scene);
}

TEST_CASE("a window that does without MetalFX after the GPU failed says why, and so do its recordings") {
    struct Allowed {
        ~Allowed() { rhi::testing::allow_scalers(); }
    } allowed;
    Show show;
    complete_validation_layer();
    show.a_scene();
    show.run([&] {
        show.done("render.settings", R"({"resolution_scale":0.5})");
        const auto record = [&] { return show.call("window.record", R"({"video":false,"orbit":{"degrees":5},"seconds":0.3})"); };
        const auto unavailable = [](const Json& answer) { return write_json(at(answer, "warnings")).contains("metalfx_unavailable"); };
        const Json with = record();
        INFO(write_json(with));
        REQUIRE(ok(with));
        if (write_json(with).contains("does not offer it")) return skip("MetalFX");
        CHECK(str(with, "result.upscaler") == "metalfx");
        CHECK_FALSE(unavailable(with));
        CHECK(at(show.done("window.status"), "upscaler_problem").is_null());

        CHECK(rhi::testing::lose("window", "made up by a test") == 1);
        Json without = record();
        if (str(without, "error.code") == "device_lost") without = record();  // the window had not noticed yet
        INFO(write_json(without));
        REQUIRE(ok(without));
        CHECK(str(without, "result.upscaler") == "own");
        CHECK(unavailable(without));
        constexpr std::string_view kWhy = "the GPU failed within 10 s of making a MetalFX scaler";
        CHECK(write_json(at(without, "warnings")).contains(kWhy));
        CHECK(str(show.done("window.status"), "upscaler_problem").contains(kWhy));
        CHECK(unavailable(show.call("render.settings", R"({"resolution_scale":0.5})")));
    });
}
