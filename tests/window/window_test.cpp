// Real windows on the attached displays, and an engine whose scene they show.
#include <SDL3/SDL.h>
#include <sys/resource.h>

#include <atomic>
#include <cmath>
#include <future>

#include "aether/window/viewer.h"
#include "caller.h"
#include "nexus/harness.h"
#include "support.h"
#include "window/film.h"

using namespace test;
using namespace aether::window;

namespace {

double cpu_seconds() {
    rusage u{};
    ::getrusage(RUSAGE_SELF, &u);
    const auto s = [](timeval t) { return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_usec) * 1e-6; };
    return s(u.ru_utime) + s(u.ru_stime);
}
void rest(double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }

// The display with the highest refresh rate; a virtual one may not say when it shows a picture.
std::uint32_t fastest_display() {
    int count = 0;
    SDL_DisplayID* all = SDL_GetDisplays(&count);
    std::uint32_t best = 0;
    float hz = 0;
    for (int i = 0; i < count; ++i)
        if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(all[i]); m && m->refresh_rate > hz) hz = m->refresh_rate, best = static_cast<std::uint32_t>(i);
    SDL_free(all);
    return best;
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
    Engine engine{EngineOptions{.project = dir.path}};
    std::unique_ptr<Viewer> viewer;

    explicit Show(Size size = {320, 200}, std::function<void(render::Mode)> choose_mode = {}) {
        SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");  // or this would take the keyboard from the user
        REQUIRE(SDL_Init(SDL_INIT_VIDEO));              // to look at the displays first
        viewer = ok(Viewer::create({.window = {.title = "aether test", .pixels = size, .display = fastest_display(), .focus = false}, .shaders = AETHER_SHADER_DIR, .choose_mode = std::move(choose_mode)}, engine.live_scene(), engine.log()));
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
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
    void run(const std::function<void()>& script) {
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
        ok(viewer->run());
        work.join();
        engine.bind_thread();
        if (failed) std::rethrow_exception(failed);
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

double number(const Json& j, std::string_view path) {
    const auto n = at(j, path).as_number();
    REQUIRE_MESSAGE(n, path, " in ", write_json(j));
    return *n;
}

}  // namespace

TEST_CASE("the system's events arrive translated and in order") {
    const auto w = ok(Window::create({.title = "aether test", .pixels = {320, 200}, .focus = false}));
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
    const auto w = ok(Window::create({.title = "aether test", .pixels = {320, 200}, .focus = false}));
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

TEST_CASE("waiting costs nothing and ends at once when woken") {
    const auto w = ok(Window::create({.title = "aether test", .pixels = {320, 200}, .focus = false}));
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

TEST_CASE("a recording has the window's own pictures at the times they were shown") {
    Show show;
    show.run([&] {
        show.a_scene();
        show.until_idle();
        // An edit in the middle of it. Commands go on while the answer is still to come.
        std::promise<Json> promise;
        show.engine.submit(1, J(R"({"id":2,"cmd":"window.record","args":{"seconds":1.5,"name":"film"}})"), nullptr, [&](Json j) { promise.set_value(std::move(j)); });
        rest(0.8);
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
        double status_ms = 0;
        int lights = 0;
        while (lights < 120 && status_ms < refresh * 1.4) {
            for (int i = 0; i < 6; ++i, ++lights)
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
        const auto [response, title_on] = show.watched(4);
        const Json on = at(response, "result");
        MESSAGE("with it: ", write_json(at(on, "measured.pictures_by_refreshes")), " ", write_json(at(on, "pacing")));
        CHECK(number(on, "measured.possible_fps") == doctest::Approx(1000 / number(on, "measured.needed_ms.median")));
        const bool held = number(on, "pacing.pictures_held_back") > 0;
        CHECK(write_json(at(response, "warnings")).contains("\"held_back\"") == held);
        if (needed > refresh * 1.1) {
            CHECK(held);
            CHECK(at(show.done("window.status"), "pacing.limited_by") == Json("even_pace"));
            // It slows down once, and stays there.
            CHECK(at(on, "pacing.refreshes_per_picture").as_array()->size() <= 2);
            if (needed > refresh * 1.3 && needed < refresh * 1.7) CHECK(number(on, "measured.pictures_by_refreshes.2") > number(off, "measured.pictures_by_refreshes.2"));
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

TEST_CASE("closing the window ends it, and what waited for it is told") {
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
