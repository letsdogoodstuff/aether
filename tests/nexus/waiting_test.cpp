// No tick runs without the files that it reads: how long a disk takes decides nothing in the game.

#include <chrono>
#include <format>
#include <fstream>
#include <functional>
#include <thread>

#include "../animation/figure_gltf.h"
#include "aether/net/session.h"
#include "harness.h"

using namespace test;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// An engine that has read nothing yet: with files as they lie on the disk, `slower` for each.
struct Fresh {
    Engine engine;
    Caller call{engine};
    explicit Fresh(const fs::path& project, std::chrono::milliseconds slower, std::chrono::milliseconds wait = 60s)
        : engine({.project = (fs::remove_all(project / ".aether"), project), .asset_wait = wait, .slower_assets = slower}) {}
    Json ask(std::string_view command, std::string_view args = "{}") const {
        Json out = call(command, args);
        REQUIRE_OK(out);
        return out;
    }
    void step(int ticks) const { ask("sim.step", std::format(R"({{"ticks":{}}})", ticks)); }
    std::string hash() const { return write_json(at(ask("sim.hash"), "result")); }
    // The state after each of the next ticks.
    std::vector<std::string> run(int ticks) const {
        std::vector<std::string> out;
        for (int i = 0; i < ticks; ++i) {
            step(1);
            out.push_back(hash());
        }
        return out;
    }
    std::string without() const { return write_json(at(ask("sim.recording"), "result.without")); }
};

// main.scene and two.scene: a figure that plays a clip with a crate on its hand's socket, a crate that falls on a mesh, which only
// a Collider names, a model that is only drawn, and a picture. Every file is another one.
void build(const fs::path& project) {
    for (const char* name : {"figure.glb", "solid.glb", "drawn.glb", "later.glb"}) write(project / name, figure_glb());
    fs::create_directories(project / "textures");
    fs::copy_file(fs::path(AETHER_DOCS) / "../tests/render/references/room.png", project / "textures/wall.png");
    Fresh f(project, 0ms);
    f.ask("assets.import", R"({"path":"figure.glb"})");
    f.ask("assets.instantiate", R"({"asset":"figure.glb","name":"one"})");
    f.ask("entity.set", R"({"entity":"/one","set":{"Animator":{"clip":"figure.glb#animation/Lean","loop":false}}})");
    f.ask("entity.create", R"({"path":"/one/held","set":{"Socket":{"joint":"hand"},"Transform":{},"Collider":{"size":[0.3,0.3,0.3]},"RigidBody":{"kinematic":true}}})");
    f.ask("entity.create", R"({"path":"/ground","set":{"Transform":{"position":[5,0,1],"rotation":{"deg":[-90,0,0]},"scale":[20,1,1]},"Collider":{"shape":"mesh","mesh":"solid.glb#mesh/body"}}})");
    f.ask("entity.create", R"({"path":"/crate","set":{"Transform":{"position":[5,0.4,0]},"Collider":{"size":[0.5,0.5,0.5]},"RigidBody":{}}})");
    f.ask("entity.create", R"({"path":"/statue","set":{"MeshRenderer":{"mesh":"drawn.glb#mesh/body"},"Material":{"base_color_texture":"textures/wall.png"}}})");
    f.ask("scene.save", R"({"path":"main.scene"})");
    f.ask("scene.save", R"({"path":"two.scene"})");
    f.ask("scene.new", R"({"discard":true})");
    f.ask("scene.save", R"({"path":"empty.scene"})");
}

}  // namespace

TEST_CASE("the same ticks after scene.load, whether the files come at once or after two seconds") {
    TempDir dir;
    build(dir.path);
    std::vector<std::string> runs[2];
    for (const auto slower : {0ms, 2000ms}) {
        Fresh f(dir.path, slower);
        f.ask("scene.load", R"({"path":"main.scene"})");
        std::vector<std::string>& run = runs[slower == 0ms ? 0 : 1];
        run = f.run(40);
        CHECK(f.without() == "null");
        // What the hand holds has gone along, and the crate lies on the mesh.
        const Json found = f.ask("scene.query", R"({"ids":["/one/held","/crate"],"fields":["Transform.position"],"world":"running"})");
        CHECK(num(found, "result.entities.0.components.Transform.position.1") == doctest::Approx(0.5).epsilon(0.05));  // at 60 degrees
        CHECK(num(found, "result.entities.1.components.Transform.position.1") == doctest::Approx(0.25).epsilon(0.05));
        f.ask("game.restart");
        CHECK(f.run(40) == run);
    }
    CHECK(runs[0] == runs[1]);
}

TEST_CASE("the same ticks after a change of level and after game.load, however long the files take") {
    TempDir dir;
    build(dir.path);
    std::vector<std::string> levels[2], loads[2];
    for (const auto slower : {0ms, 500ms}) {
        const std::size_t i = slower == 0ms ? 0 : 1;
        {
            std::vector<std::string> on;
            {
                Fresh f(dir.path, slower);
                f.ask("scene.load", R"({"path":"empty.scene"})");
                f.step(5);
                f.ask("game.load_level", R"({"path":"two"})");
                levels[i] = f.run(20);
                // Made in the run, with a file that the scene does not name.
                f.ask("game.save", std::format(R"({{"slot":"in_{}"}})", i));
                on = f.run(10);
            }  // its engine has ended before the next one empties the project's .aether folder
            Fresh again(dir.path, slower);
            again.ask("scene.load", R"({"path":"empty.scene"})");
            again.ask("game.load", std::format(R"({{"slot":"in_{}"}})", i));
            CHECK(again.hash() == levels[i].back());
            CHECK(again.run(10) == on);
        }
        Fresh f(dir.path, slower);
        f.ask("scene.load", R"({"path":"main.scene"})");
        f.ask("game.load", R"({"slot":"in_0"})");
        loads[i] = f.run(10);
    }
    CHECK(levels[0] == levels[1]);
    CHECK(loads[0] == loads[1]);
}

TEST_CASE("a playing run stands until its files are there, and its engine goes on serving") {
    TempDir dir;
    build(dir.path);
    std::string at_ten[2];
    for (const auto slower : {0ms, 700ms}) {
        Fresh f(dir.path, slower);
        auto now = Clock::now();
        int held = 0;
        const auto until = [&](double tick) {
            for (int i = 0; i < 20'000; ++i) {
                f.engine.advance(now += 17ms);
                const double at_tick = num(f.ask("status"), "result.simulation.tick");
                if (at_tick >= tick) return;
                held += at_tick == 0 || at_tick == 3;
                std::this_thread::sleep_for(1ms);
            }
            FAIL("it never went on");
        };
        SUBCASE("sim.play") {
            f.ask("scene.load", R"({"path":"main.scene"})");
            f.ask("sim.play");
        }
        SUBCASE("game.load_level") {
            f.ask("scene.load", R"({"path":"empty.scene"})");
            f.step(3);
            f.ask("sim.play");
            f.ask("game.load_level", R"({"path":"two"})");
        }
        until(10);
        f.ask("sim.pause");
        f.step(15 - static_cast<int>(num(f.ask("status"), "result.simulation.tick")));
        at_ten[slower == 0ms ? 0 : 1] = f.hash();
        if (slower != 0ms) CHECK(held > 20);
    }
    CHECK(at_ten[0] == at_ten[1]);
}

TEST_CASE("what is only drawn does not hold the simulation") {
    TempDir dir;
    build(dir.path);
    Fresh f(dir.path, 3000ms);
    f.ask("scene.new");
    f.ask("entity.create", R"({"path":"/statue","set":{"MeshRenderer":{"mesh":"drawn.glb#mesh/body"},"Material":{"base_color_texture":"textures/wall.png"}}})");
    f.step(5);
    CHECK(f.engine.assets_loading());
    // Until something in the simulation needs it.
    f.ask("entity.set", R"({"entity":"/statue","set":{"Collider":{"shape":"mesh"}}})");
    f.step(1);
    CHECK(f.without() == "null");
    CHECK_FALSE(write_json(f.ask("status")).contains("is still loading"));
    CHECK(num(f.ask("sim.raycast", R"({"origin":[0,1,5],"direction":[0,0,-1]})"), "result.distance") == doctest::Approx(5));
}

TEST_CASE("a file that a script names in the run is there in the same tick") {
    TempDir dir;
    build(dir.path);
    write(dir.path / "scripts/makes.ts", R"(export default script({
  state: { ticks: 0, seen: "" },
  update() {
    this.state.ticks++
    if (this.state.ticks == 3) {
      aether.call("entity.create", { path: "/wall", set: { Transform: { position: [0, 0, -3] }, Collider: { shape: "mesh", mesh: "later.glb#mesh/body" } } })
      const hit = aether.call("sim.raycast", { origin: [0, 1, 0], direction: [0, 0, -1] })
      this.state.seen = hit.distance ? hit.distance.toFixed(2) : "nothing"
    }
    if (this.state.ticks == 4) console.log("seen " + this.state.seen)
  },
})
)");
    std::vector<std::string> runs[2];
    for (const auto slower : {0ms, 700ms}) {
        Fresh f(dir.path, slower);
        f.ask("scene.new");
        f.ask("entity.create", R"({"path":"/maker","set":{"Script":{"file":"scripts/makes.ts"}}})");
        runs[slower == 0ms ? 0 : 1] = f.run(6);
        const std::string said = write_json(f.ask("log.query", R"({"category":"script"})"));
        CHECK_MESSAGE(said.contains("seen 3.00"), said);
    }
    CHECK(runs[0] == runs[1]);
}

TEST_CASE("a model that a script places in the run is there in the same tick") {
    TempDir dir;
    build(dir.path);
    write(dir.path / "scripts/places.ts", R"(export default script({
  state: { ticks: 0 },
  update() {
    if (++this.state.ticks == 3) aether.call("assets.instantiate", { asset: "later.glb", name: "placed", collider: "box" })
    if (this.state.ticks < 3) return
    const hit = aether.call("sim.raycast", { origin: [0, 1, 5], direction: [0, 0, -1] })
    this.entity.transform.position = [0, 10, hit.distance ?? -1]
  },
}))");
    std::vector<std::string> runs[2];
    for (const auto slower : {0ms, 700ms}) {
        Fresh f(dir.path, slower);
        f.ask("scene.new");
        f.ask("entity.create", R"({"path":"/maker","set":{"Transform":{},"Script":{"file":"scripts/places.ts"}}})");
        runs[slower == 0ms ? 0 : 1] = f.run(6);
        const Json placed = f.ask("scene.query", R"({"ids":["/placed"],"world":"running"})");
        CHECK(at(placed, "result.entities").as_array()->size() == 1);
        CHECK(f.without() == "null");
    }
    CHECK(runs[0] == runs[1]);
}

TEST_CASE("a script's command has its second whole after a wait that took longer") {
    TempDir dir;
    build(dir.path);
    write(dir.path / "painted.gltf", R"({"asset":{"version":"2.0"},"materials":[{"name":"red"}],"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0,"name":"body"}],)"
                                     R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"material":0}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],)"
                                     R"("bufferViews":[{"buffer":0,"byteLength":36}],"buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA"}]})");
    write(dir.path / "scripts/asks.ts", R"(export default script({
  state: { ticks: 0 },
  update() {
    const n = ++this.state.ticks, ask = (command: string, args: any): any => (aether as any).call(command, args)
    if (n === 2) console.log("placed " + JSON.stringify(ask("assets.instantiate", { asset: "later.glb", name: "placed" }).bounds))
    if (n === 3) console.log("around " + JSON.stringify(ask("scene.query", { ids: ["/statue"], fields: ["bounds"] }).entities[0].bounds))
    if (n === 4) console.log("made " + ask("mesh.set", { name: "one", positions: [0, 0, 0, 1, 0, 0, 0, 0, 1], indices: [0, 1, 2], groups: [{ count: 3, material: "painted.gltf#material/red" }] }).triangles)
  },
}))");
    std::vector<std::string> runs[2];
    std::string said[2];
    for (const auto slower : {0ms, 1300ms}) {
        const std::size_t i = slower == 0ms ? 0 : 1;
        Fresh f(dir.path, slower);
        f.ask("scene.new");
        f.ask("entity.create", R"({"path":"/maker","set":{"Script":{"file":"scripts/asks.ts"}}})");
        runs[i] = f.run(1);
        f.ask("entity.create", R"({"path":"/statue","set":{"MeshRenderer":{"mesh":"drawn.glb#mesh/body"}}})");
        for (std::string& one : f.run(5)) runs[i].push_back(std::move(one));
        const Json log = f.ask("log.query", R"({"category":"script"})");
        for (const Json& one : *at(log, "result.records").as_array()) said[i] += str(one, "message") + "\n";
        CHECK(f.without() == "null");
    }
    CHECK(said[0] == said[1]);
    CHECK_MESSAGE(said[1].contains("placed {"), said[1]);
    CHECK(said[1].contains("around {"));
    CHECK(said[1].contains("made 1"));
    CHECK(runs[0] == runs[1]);
}

TEST_CASE("waiting for files is no way round a script's limits, nor a tick's") {
    TempDir dir;
    build(dir.path);
    const auto took = [&](std::string_view script, std::chrono::milliseconds slower, std::chrono::milliseconds wait, std::string& said, std::string& without) {
        write(dir.path / "scripts/greedy.ts", script);
        Fresh f(dir.path, slower, wait);
        f.ask("scene.new");
        f.ask("entity.create", R"({"path":"/maker","set":{"Script":{"file":"scripts/greedy.ts"}}})");
        f.step(1);
        const auto began = Clock::now();
        f.step(1);
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
        said = write_json(f.ask("log.query", R"({"category":"script"})"));
        without = f.without();
        return ms;
    };
    std::string said, without;
    SUBCASE("work after a wait is counted") {
        const double ms = took(R"(export default script({ state: { n: 0 }, update() {
  if (++this.state.n < 2) return
  aether.call("scene.query", { with: ["Transform"], limit: 1 })
  aether.call("assets.instantiate", { asset: "later.glb", name: "placed" })
  for (;;) {}
} }))", 1300ms, 60s, said, without);
        CHECK_MESSAGE(said.contains("steps of work in one call"), said);
        CHECK(ms > 1200);
        CHECK(ms < 3000);
    }
    SUBCASE("one file again and again is waited for once") {
        const double ms = took(R"(export default script({ state: { n: 0 }, update() {
  if (++this.state.n < 2) return
  aether.call("entity.create", { path: "/wall", set: { Transform: {}, MeshRenderer: { mesh: "later.glb#mesh/body" } } })
  for (;;) aether.call("scene.query", { ids: ["/wall"], fields: ["bounds"] })
} }))", 1300ms, 60s, said, without);
        CHECK_MESSAGE(said.contains("switched off"), said);
        CHECK(ms > 1200);
        CHECK(ms < 6000);
        CHECK(without == "null");
    }
    SUBCASE("many files") {
        for (int i = 0; i < 12; ++i) write(dir.path / std::format("many{}.glb", i), figure_glb());
        constexpr std::string_view kMany = R"(export default script({ state: { n: 0 }, update() {
  if (++this.state.n !== 2) return
  let placed = 0
  for (let i = 0; i < 12; i++) try { aether.call("assets.instantiate", { asset: `many${i}.glb` }); placed++ } catch (e) {}
  console.log("placed " + placed)
} }))";
        // Each comes in time, all of them together take three times as long.
        const double fine = took(kMany, 200ms, 800ms, said, without);
        CHECK_MESSAGE(said.contains("placed 12"), said);
        CHECK(without == "null");
        CHECK(fine > 2300);
        // None comes in time: the tick stands still once, not twelve times.
        const double stuck = took(kMany, 4000ms, 500ms, said, without);
        CHECK_MESSAGE(said.contains("placed 0"), said);
        CHECK(stuck > 450);
        CHECK(stuck < 2500);
        CHECK_MESSAGE(without.contains(R"({"at":2,"file":"many11.glb","error":"it was not read, nor was any other file for 0.5 s"})"), without);
    }
}

TEST_CASE("a level on a slow disk begins with all of its files, however long they take together") {
    TempDir dir;
    build(dir.path);
    {
        Fresh f(dir.path, 0ms);
        f.ask("scene.new");
        for (int i = 0; i < 60; ++i) {
            write(dir.path / std::format("many{}.glb", i), figure_glb());
            f.ask("entity.create", std::format(R"({{"path":"/many{0}","set":{{"Transform":{{"position":[{0},0,0]}},"Collider":{{"shape":"mesh","mesh":"many{0}.glb#mesh/body"}}}}}})", i));
        }
        f.ask("scene.save", R"({"path":"crowd.scene"})");
    }
    std::string runs[2];
    for (const auto slower : {0ms, 500ms}) {
        Fresh f(dir.path, slower, 800ms);
        f.ask("scene.load", R"({"path":"empty.scene"})");
        f.step(1);
        const auto began = Clock::now();
        f.ask("game.load_level", R"({"path":"crowd"})");
        f.step(1);
        MESSAGE("60 files, each ", slower.count(), " ms longer: ", std::chrono::duration<double, std::milli>(Clock::now() - began).count(), " ms");
        CHECK(f.without() == "null");
        runs[slower == 0ms ? 0 : 1] = f.hash();
    }
    CHECK(runs[0] == runs[1]);
}

TEST_CASE("a script that places what is missing or broken hears so at once, in its own words") {
    TempDir dir;
    build(dir.path);
    write(dir.path / "broken.glb", "glTF, but not really");
    write(dir.path / "scripts/places.ts", R"(export default script({ start() {
  for (const asset of ["gone.glb", "broken.glb"]) try { aether.call("assets.instantiate", { asset }) } catch (e) { console.log(asset + ": " + e) }
} }))");
    Fresh f(dir.path, 0ms);
    f.ask("scene.new");
    f.ask("entity.create", R"({"path":"/maker","set":{"Script":{"file":"scripts/places.ts"}}})");
    f.ask("script.check");  // the compiler's time is not the tick's
    const auto began = Clock::now();
    f.step(1);
    CHECK(std::chrono::duration<double, std::milli>(Clock::now() - began).count() < 5000);
    const std::string said = write_json(f.ask("log.query", R"({"category":"script"})"));
    CHECK_MESSAGE(said.contains("there is no file gone.glb in the project"), said);
    CHECK_MESSAGE(said.contains("broken.glb: Error: assets.instantiate: asset: the model was never imported: only GLB"), said);
    CHECK_FALSE(said.contains("ran out of time"));
}

TEST_CASE("at a table a player's message may wait for a file, and what is worked out for it is the player's share") {
    TempDir dir, other;
    build(dir.path);
    write(dir.path / "network.json", R"({"enabled": true})");
    write(other.path / "network.json", R"({"enabled": true})");
    write(dir.path / "scripts/table.ts", R"(export default script({
  state: { ticks: 0 },
  update() { this.state.ticks++ },
  on_net(e: NetEvent) {
    if (e.type === "error") console.log(`error of ${e.peer} at ${this.state.ticks}`)
    if (e.data === "after") console.log(`heard after at ${this.state.ticks}`)
    if (e.data !== "place") return
    aether.call("assets.instantiate", { asset: "later.glb", name: "placed" })
    console.log(`placed at ${this.state.ticks}`)
    for (;;) {}
  },
}))");
    std::string said[2];
    for (const auto slower : {0ms, 1300ms}) {
        const auto carrier = net::memory_carrier();
        Fresh host(dir.path, slower), player(other.path, 0ms);
        host.engine.set_network(carrier);
        player.engine.set_network(carrier);
        host.ask("scene.new");
        host.ask("entity.create", R"({"path":"/table","set":{"Script":{"file":"scripts/table.ts"}}})");
        host.step(1);
        player.step(1);
        host.ask("net.host", R"({"name":"gm","players":2})");
        player.ask("net.join", write_json(Json(Json::Object{{"address", "localhost"}, {"name", "ann"}, {"code", str(host.ask("net.code"), "result.code")}})));
        player.step(1);
        host.step(1);
        player.step(1);
        player.ask("net.send", R"({"data":"place"})");
        player.ask("net.send", R"({"data":"after"})");
        // How long the next message waits depends on the processor time that the endless loop took, so on how busy this computer
        // is. Had the wait for the file counted as the player's, it would be thousands of ticks.
        for (int i = 0; i < 300 && !write_json(host.ask("log.query", R"({"category":"script"})")).contains("heard after at "); ++i) host.step(1);
        std::string& all = said[slower == 0ms ? 0 : 1];
        const Json log = host.ask("log.query", R"({"category":"script"})");
        for (const Json& one : *at(log, "result.records").as_array()) all += str(one, "message") + "\n";
        CHECK(host.without() == "null");
        CHECK(at(host.ask("scene.query", R"({"ids":["/placed"],"world":"running"})"), "result.entities").as_array()->size() == 1);
    }
    CAPTURE(said[0]);
    CAPTURE(said[1]);
    const auto tick_of = [](const std::string& all, std::string_view what) {
        const std::size_t from = all.find(what);
        REQUIRE(from != std::string::npos);
        return std::stoi(all.substr(from + what.size()));
    };
    for (const std::string& all : said) {
        CHECK(all.contains("steps of work in one call"));
        CHECK(tick_of(all, "heard after at ") - tick_of(all, "placed at ") >= 3);  // 5000 steps at 1000 a tick
    }
}

TEST_CASE("a missing and a broken file hold nothing up; the log and the recording name them") {
    TempDir dir;
    build(dir.path);
    fs::remove(dir.path / "solid.glb");
    write(dir.path / "figure.glb", "glTF, but not really");
    std::vector<std::string> runs[2];
    for (const auto slower : {0ms, 500ms}) {
        Fresh f(dir.path, slower);
        f.ask("scene.load", R"({"path":"main.scene"})");
        const Json stepped = f.ask("sim.step");
        CHECK_MESSAGE(write_json(stepped).contains("the simulation goes on without solid.glb"), write_json(stepped));
        runs[slower == 0ms ? 0 : 1] = f.run(20);
        const Json files = at(f.ask("sim.recording"), "result.without");
        CAPTURE(write_json(files));
        REQUIRE(files.as_array());
        REQUIRE(files.as_array()->size() == 2);  // the drawn model is not among them, and none twice
        CHECK(str(files, "0.file") == "figure.glb");
        CHECK(str(files, "1.file") == "solid.glb");
        for (const char* i : {"0", "1"}) {
            CHECK(num(files, std::string(i) + ".at") == 1);
            CHECK_FALSE(str(files, std::string(i) + ".error").empty());
        }
    }
    CHECK(runs[0] == runs[1]);
}

TEST_CASE("a file that takes too long is gone without, and noted again when it comes") {
    TempDir dir;
    build(dir.path);
    Fresh f(dir.path, 1500ms, 100ms);
    f.ask("scene.load", R"({"path":"main.scene"})");
    f.step(4);
    const std::string late = f.without();
    CHECK_MESSAGE(late.contains(R"({"at":1,"file":"solid.glb","error":"it was not read, nor was any other file for 0.1 s"})"), late);
    for (int i = 0; i < 2000 && f.engine.assets_loading(); ++i) {
        f.engine.advance(Clock::now());
        std::this_thread::sleep_for(5ms);
    }
    const std::string came = f.without();
    CHECK_MESSAGE(came.contains(R"({"at":5,"file":"solid.glb","came":true})"), came);
    f.step(2);
    CHECK(f.without() == came);
    f.ask("game.restart");
    f.step(1);
    CHECK(f.without() == "null");
}
