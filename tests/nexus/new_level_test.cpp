// A window that shows a run waits for the whole picture of a new level: no tick becomes another by that, nobody at a table waits
// for it, and the engine goes on answering.

#include <chrono>
#include <format>
#include <fstream>
#include <functional>
#include <thread>

#include "../animation/figure_gltf.h"
#include "aether/net/session.h"
#include "aether/render/live_scene.h"
#include "harness.h"

using namespace test;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

double ms_since(Clock::time_point then) { return std::chrono::duration<double, std::milli>(Clock::now() - then).count(); }

void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// An engine that has read nothing yet, and somebody who looks at its scene as a window does.
struct Shown {
    Engine engine;
    Caller call{engine};
    std::shared_ptr<render::LiveScene> live = engine.live_scene();
    std::shared_ptr<void> watching;
    Shown(const fs::path& project, std::chrono::milliseconds slower, bool watched = true, std::chrono::milliseconds wait = 60s)
        : engine({.project = (fs::remove_all(project / ".aether"), project), .asset_wait = wait, .slower_assets = slower}) {
        if (watched) watching = render::LiveScene::watch(live);
        ask("scene.load", R"({"path":"empty.scene"})");
    }
    Json ask(std::string_view command, std::string_view args = "{}") const {
        Json out = call(command, args);
        REQUIRE_OK(out);
        return at(out, "result");
    }
    double tick() const { return num(ask("status"), "simulation.tick"); }
    Json loading() const { return at(ask("status"), "simulation.loading"); }
    bool waiting() const { return live->get().waiting; }
    // One round of the server.
    void round() {
        engine.advance(Clock::now());
        std::this_thread::sleep_for(2ms);
    }
    void until(const std::function<bool()>& there) {
        for (const auto from = Clock::now(); !there(); round()) REQUIRE(ms_since(from) < 20'000);
    }
};

// two.scene: a crate that falls on a floor, both without files, and a statue with a model and a picture, which are only drawn.
void build(const fs::path& project) {
    for (const char* name : {"drawn.glb", "later.glb"}) write(project / name, figure_glb());
    write(project / "broken.glb", "glTF, but not really");
    write(project / "network.json", R"({"enabled": true})");
    fs::create_directories(project / "textures");
    fs::copy_file(fs::path(AETHER_DOCS) / "../tests/render/references/room.png", project / "textures/wall.png");
    write(project / "empty.scene", R"({"format":"aether.scene","version":3,"next_id":"e_0000000000000001","entities":[]})");
    Shown s(project, 0ms, false);
    s.ask("entity.create", R"({"path":"/floor","set":{"Transform":{},"Collider":{"size":[20,0.2,20]}}})");
    s.ask("entity.create", R"({"path":"/crate","set":{"Transform":{"position":[0,3,0]},"Collider":{"size":[0.5,0.5,0.5]},"RigidBody":{}}})");
    s.ask("scene.save", R"({"path":"plain.scene"})");
    s.ask("entity.create", R"({"path":"/statue","set":{"MeshRenderer":{"mesh":"drawn.glb#mesh/body"},"Material":{"base_color_texture":"textures/wall.png"}}})");
    s.ask("scene.save", R"({"path":"two.scene"})");
    s.ask("scene.load", R"({"path":"plain.scene"})");
    s.ask("entity.create", R"({"path":"/gone","set":{"MeshRenderer":{"mesh":"gone.glb#mesh/body"}}})");
    s.ask("entity.create", R"({"path":"/broken","set":{"MeshRenderer":{"mesh":"broken.glb#mesh/body"}}})");
    s.ask("scene.save", R"({"path":"faulty.scene"})");
}

}  // namespace

TEST_CASE("the clock stands until a watched level is all there, and the ticks are those of a run without a window") {
    TempDir dir;
    build(dir.path);
    std::string change = R"(game.load_level {"path":"two"})";
    SUBCASE("game.load_level") {}
    SUBCASE("game.load") {
        change = R"(game.load {"slot":"there"})";
        Shown s(dir.path, 0ms, false);
        s.ask("sim.step");
        s.ask("game.load_level", R"({"path":"two"})");
        s.ask("sim.step", R"({"ticks":3})");
        s.ask("game.save", R"({"slot":"there"})");
    }
    const std::size_t space = change.find(' ');
    std::string at_sixty[2];
    for (const bool watched : {false, true}) {
        Shown s(dir.path, 1500ms, watched);
        s.ask("sim.step", R"({"ticks":3})");
        s.ask(change.substr(0, space), change.substr(space + 1));
        const auto from = Clock::now();
        const double before = s.tick();
        s.ask("sim.play");
        double slowest = 0;
        int seen = 0;
        s.until([&] {
            const auto asked = Clock::now();
            const Json loading = s.loading();
            slowest = std::max(slowest, ms_since(asked));
            if (s.tick() > before) return true;
            if (!watched) return false;
            // The first word of it comes with the first round.
            if (num(loading, "files_left") == 2) {
                CHECK(write_json(at(loading, "files")) == R"(["drawn.glb","textures/wall.png"])");
                CHECK(str(loading, "needed_by") == "picture");
                CHECK(at(loading, "clock_stands").as_bool() == true);
                CHECK(num(loading, "at_most_s") > 50);
                seen += s.waiting();
            }
            return false;
        });
        CHECK(s.engine.assets_loading() != watched);
        if (watched) {
            CHECK(ms_since(from) >= 1400);
            CHECK(seen > 20);
            MESSAGE("status while the clock stands: at most ", slowest, " ms");
            CHECK(slowest < 200);
        }
        s.round();
        CHECK_FALSE(s.waiting());
        CHECK(s.loading().is_null());
        s.ask("sim.pause");
        s.ask("sim.step", std::format(R"({{"ticks":{}}})", 60 - static_cast<int>(s.tick())));
        at_sixty[watched] = write_json(s.ask("sim.hash"));
        CHECK(at(s.ask("sim.recording"), "without").is_null());
    }
    CHECK(at_sixty[0] == at_sixty[1]);
}

TEST_CASE("at a table the picture waits and the clock goes on, for who hosts and for who plays along") {
    TempDir host_dir, player_dir;
    build(host_dir.path);
    build(player_dir.path);
    for (const bool host_is_slow : {true, false}) {
        CAPTURE(host_is_slow);
        const auto carrier = net::memory_carrier();
        Shown host(host_dir.path, host_is_slow ? 1500ms : 0ms), player(player_dir.path, host_is_slow ? 0ms : 1500ms);
        const auto both = [&](const std::function<bool()>& there) {
            host.until([&] {
                player.engine.advance(Clock::now());
                return there();
            });
        };
        for (Shown* s : {&host, &player}) {
            s->engine.set_network(carrier);
            s->ask("sim.play");
        }
        both([&] { return host.tick() > 0 && player.tick() > 0; });
        host.ask("net.host", R"({"name":"gm","players":2})");
        player.ask("net.join", write_json(Json(Json::Object{{"address", "localhost"}, {"name", "ann"}, {"code", str(host.ask("net.code"), "code")}})));
        const auto peers = [&] { return write_json(host.ask("net.peers")) + write_json(player.ask("net.peers")); };
        both([&] { return peers().contains("ann") && peers().contains("gm"); });
        const std::string table = peers();

        Shown &slow = host_is_slow ? host : player, &other = host_is_slow ? player : host;
        slow.ask("game.load_level", R"({"path":"two"})");
        const double slow_from = slow.tick(), other_from = other.tick();
        int waits = 0;
        double during = 0;
        both([&] {
            if (!slow.engine.assets_loading()) return true;
            waits += slow.waiting();
            const Json loading = slow.loading();
            if (!loading.is_null()) CHECK(at(loading, "clock_stands").as_bool() == false);
            during = slow.tick() - slow_from;
            return false;
        });
        // A second and a half are 90 ticks.
        CHECK(waits > 20);
        CHECK(during > 45);
        CHECK(other.tick() - other_from > 45);
        CHECK(peers() == table);
        both([&] { return !slow.waiting(); });
        CHECK(slow.loading().is_null());
    }
}

TEST_CASE("what is imported or placed in the run never holds the clock") {
    TempDir dir;
    build(dir.path);
    Shown s(dir.path, 1500ms);
    s.ask("sim.play");
    SUBCASE("in a run") {
        s.until([&] { return s.tick() > 0; });
        s.ask("entity.create", R"({"path":"/placed","set":{"MeshRenderer":{"mesh":"later.glb#mesh/body"}}})");
        const double from = s.tick();
        s.until([&] { return s.tick() > from + 30; });
        CHECK(s.engine.assets_loading());
        CHECK_FALSE(s.waiting());
        CHECK(s.loading().is_null());
    }
    SUBCASE("while a level is awaited") {
        s.ask("game.load_level", R"({"path":"two"})");
        const double from = s.tick();
        for (const auto begun = Clock::now(); ms_since(begun) < 800;) s.round();
        s.ask("assets.import", R"({"path":"later.glb"})");
        CHECK(num(s.loading(), "files_left") == 2);
        s.until([&] { return s.tick() > from; });
        CHECK(s.engine.assets_loading());
        CHECK_FALSE(write_json(s.ask("assets.search", R"({"text":"later"})")).contains(R"("status":"ready")"));
    }
}

TEST_CASE("a model placed with assets.instantiate holds neither the first tick nor the clock") {
    TempDir dir;
    build(dir.path);
    Shown s(dir.path, 1500ms);
    constexpr std::string_view kPlace = R"({"asset":"later.glb","name":"placed","collider":"box"})";
    // The command answers when the model has been read, and its rounds are the run's.
    const auto there = [&] {
        CHECK(s.ask("scene.query", R"({"ids":["/placed"],"world":"running"})").find("entities")->as_array()->size() == 1);
        CHECK_FALSE(s.waiting());
        CHECK(s.loading().is_null());
        const double from = s.tick();
        s.until([&] { return s.tick() > from; });
        CHECK(at(s.ask("sim.recording"), "without").is_null());
    };
    SUBCASE("before the first tick") {
        s.ask("sim.play");
        REQUIRE(s.tick() == 0);
        s.ask("assets.instantiate", kPlace);
        CHECK(s.tick() > 45);  // a second and a half are 90
        there();
    }
    SUBCASE("right after a change of level") {
        s.ask("sim.play");
        s.ask("game.load_level", R"({"path":"plain"})");
        s.ask("assets.instantiate", kPlace);
        CHECK(s.tick() > 45);
    }
    SUBCASE("while the picture of a level is awaited") {
        s.ask("sim.play");
        s.ask("game.load_level", R"({"path":"two"})");
        const double from = s.tick();
        for (const auto begun = Clock::now(); ms_since(begun) < 800;) s.round();
        REQUIRE(s.tick() == from);
        s.ask("assets.instantiate", kPlace);
        // The level's files came 0.8 s before this one: 48 ticks.
        CHECK(s.tick() - from > 20);
        CHECK_FALSE(s.waiting());
    }
}

TEST_CASE("the wait has an end: after its time with a line in the log, for files that cannot be read at once") {
    TempDir dir;
    build(dir.path);
    SUBCASE("too slow") {
        Shown s(dir.path, 2000ms, true, 300ms);
        s.ask("sim.play");
        s.ask("game.load_level", R"({"path":"two"})");
        const double from = s.tick();
        s.until([&] { return s.tick() > from + 5; });
        CHECK(s.engine.assets_loading());
        CHECK_FALSE(s.waiting());
        const Json said = at(s.ask("log.query", R"({"contains":"the new level is shown without"})"), "records");
        REQUIRE(said.as_array()->size() == 1);
        CHECK(str(said, "0.message") == "no file has come for 0.3 s: the new level is shown without 2 that are still being read: drawn.glb, textures/wall.png");
    }
    SUBCASE("many files that come one after another are waited for, however long they take together") {
        {
            Shown s(dir.path, 0ms, false);
            for (int i = 0; i < 60; ++i) {
                write(dir.path / std::format("many{}.glb", i), figure_glb());
                s.ask("entity.create", std::format(R"({{"path":"/many{0}","set":{{"MeshRenderer":{{"mesh":"many{0}.glb#mesh/body"}}}}}})", i));
            }
            s.ask("scene.save", R"({"path":"crowd.scene"})");
        }
        Shown s(dir.path, 500ms, true, 800ms);
        s.ask("sim.play");
        s.ask("game.load_level", R"({"path":"crowd"})");
        const double from = s.tick();
        const auto begun = Clock::now();
        s.until([&] { return s.tick() > from; });
        MESSAGE("60 files of half a second each, in ", ms_since(begun), " ms");
        CHECK_FALSE(s.engine.assets_loading());
        CHECK(at(s.ask("log.query", R"({"contains":"the new level is shown without"})"), "records").as_array()->empty());
    }
    SUBCASE("missing and broken") {
        Shown s(dir.path, 0ms);
        s.ask("sim.play");
        s.ask("game.load_level", R"({"path":"faulty"})");
        const double from = s.tick();
        const auto begun = Clock::now();
        s.until([&] { return s.tick() > from; });
        CHECK(ms_since(begun) < 5000);
        CHECK_FALSE(s.waiting());
        CHECK(at(s.ask("log.query", R"({"contains":"the new level is shown without"})"), "records").as_array()->empty());
    }
}

TEST_CASE("a run whose clock stands is stepped, ended and left like any other") {
    TempDir dir;
    build(dir.path);
    Shown s(dir.path, 1500ms);
    s.ask("sim.play");
    s.ask("game.load_level", R"({"path":"two"})");
    const double from = s.tick();
    for (int i = 0; i < 20; ++i) s.round();
    REQUIRE(s.waiting());
    REQUIRE(s.tick() == from);
    SUBCASE("a step that is asked for comes at once") {
        s.ask("sim.pause");
        s.ask("sim.step", R"({"ticks":2})");
        CHECK(s.tick() == from + 2);
        CHECK(s.engine.assets_loading());
    }
    SUBCASE("game.quit") {
        s.ask("game.quit");
        s.round();
        CHECK(str(s.ask("status"), "simulation.state") == "stopped");
        CHECK_FALSE(s.waiting());
    }
    SUBCASE("game.restart") {
        s.ask("game.restart");
        s.until([&] { return s.tick() > 0; });
        CHECK(s.engine.assets_loading());
        CHECK_FALSE(s.waiting());
    }
    SUBCASE("the window is closed") {
        s.watching.reset();
        s.until([&] { return s.tick() > from; });
        CHECK(s.engine.assets_loading());
    }
}

TEST_CASE("a new level is another world for the picture, which a quick load or a restart within it is not") {
    TempDir dir;
    build(dir.path);
    Shown s(dir.path, 0ms);
    const auto world = [&] {
        s.round();
        s.until([&] { return s.live->get().scene && !s.waiting(); });
        return s.live->get().scene->world;
    };
    s.ask("sim.step");
    const auto first = world();
    s.ask("game.save", R"({"slot":"first"})");
    s.ask("game.load_level", R"({"path":"two"})");
    const auto two = world();
    CHECK(two != first);
    s.ask("sim.step", R"({"ticks":3})");
    s.ask("game.save", R"({"slot":"second"})");
    s.ask("sim.step", R"({"ticks":3})");
    CHECK(world() == two);
    s.ask("game.load", R"({"slot":"second"})");
    CHECK(world() == two);
    s.ask("game.load", R"({"slot":"first"})");
    const auto back = world();
    CHECK(back != two);
    s.ask("game.load", R"({"slot":"second"})");
    const auto again = world();
    CHECK(again != back);
    s.ask("game.restart");  // out of the level
    const auto restarted = world();
    CHECK(restarted != again);
    s.ask("sim.step", R"({"ticks":3})");
    s.ask("game.restart");  // within the authored scene
    CHECK(world() == restarted);
}
