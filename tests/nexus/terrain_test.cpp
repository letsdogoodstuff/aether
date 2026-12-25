// The Terrain component in the engine: its strokes, what it is solid to, when a change in a run is taken.

#include <filesystem>
#include <fstream>

#include "harness.h"

using namespace aether;
using namespace aether::nexus;
using namespace test;

namespace {

struct Project {
    TempDir dir;
    Engine engine{{.project = dir.path}};
    Caller call{engine};
    Json ok(const char* command, const std::string& args = "{}") const {
        Json out = call(command, args);
        REQUIRE_OK(out);
        return out;
    }
    double number(const Json& from, const std::string& path) const {
        const Json found = at(from, path);
        REQUIRE_MESSAGE(found.as_number(), path << " in " << write_json(from));
        return *found.as_number();
    }
    double height(double x, double y, double z) const {
        const Json out = ok("terrain.query", R"({"terrain":"/ground","ask":"height","points":[)" + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) + "]}");
        return at(out, "result.heights.0").as_number().value_or(-1e9);
    }
    double down(double x, double z) const {
        const Json out = ok("sim.raycast", R"({"origin":[)" + std::to_string(x) + ",10," + std::to_string(z) + R"(],"direction":[0,-1,0]})");
        return 10 - at(out, "result.distance").as_number().value_or(1e9);
    }
    void step(int ticks) const { ok("sim.step", "{\"ticks\":" + std::to_string(ticks) + "}"); }
    void ground() const {
        ok("entity.create", R"({"path":"/ground","set":{"Transform":{"position":[0,1,0]},"Terrain":{"min":[-16,-4,-16],"max":[16,8,16],"materials":[{"name":"soil","color":[0.3,0.2,0.1]},{"name":"rock","color":[0.4,0.4,0.4]}],"strokes":[{"op":"add","material":"soil","shape":{"kind":"ground","from":[-16,-16],"to":[16,16],"height":0}}]}}})");
    }
};

const char* kMound = R"({"terrain":"/ground","strokes":[{"op":"add","material":"rock","blend":0,"shape":{"kind":"box","min":[2,-1,2],"max":[8,3,8]}}]})";

}  // namespace

TEST_CASE("strokes change what a terrain is, in the authored world, and undo takes them back") {
    Project p;
    p.ground();
    CHECK(p.height(5, 9, 5) == doctest::Approx(1).epsilon(0.05));  // the entity stands 1 m up
    const Json added = p.ok("terrain.add", kMound);
    CHECK(p.number(added, "result.first") == 1);
    CHECK(p.height(5, 9, 5) == doctest::Approx(4).epsilon(0.05));
    CHECK(p.height(-5, 9, -5) == doctest::Approx(1).epsilon(0.05));
    p.ok("txn.undo");
    CHECK(p.height(5, 9, 5) == doctest::Approx(1).epsilon(0.05));
    p.ok("terrain.add", kMound);
    CHECK(p.number(p.ok("terrain.remove", R"({"terrain":"/ground","from":1})"), "result.removed") == 1);
    CHECK(p.height(5, 9, 5) == doctest::Approx(1).epsilon(0.05));
    const Json refused = p.call("terrain.add", R"({"terrain":"/ground","strokes":[{"op":"add","material":"gold","shape":{"kind":"sphere","center":[0,0,0],"radius":1}}]})");
    CHECK_MESSAGE(write_json(refused).find("strokes[0].material") != std::string::npos, write_json(refused));
    const Json status = p.ok("terrain.status", R"({"terrain":"/ground"})");
    CHECK(p.number(status, "result.strokes") == 1);
    CHECK(p.number(status, "result.pieces") == 4);
}

TEST_CASE("in a run a change is solid three ticks after the tick that saw it, and bodies and rays meet it") {
    Project p;
    p.ground();
    p.ok("entity.create", R"({"path":"/person","set":{"Transform":{"position":[-5,3,-5]},"CharacterController":{}}})");
    p.step(60);
    CHECK(p.down(5, 5) == doctest::Approx(1).epsilon(0.05));
    const auto where = [&] {
        return at(p.ok("scene.query", R"({"ids":["/person"],"fields":["Transform.position"],"world":"running"})"), "result.entities.0.components.Transform.position.1").as_number().value_or(-99);
    };
    CHECK(where() == doctest::Approx(1.9).epsilon(0.1));  // standing on it
    p.ok("terrain.add", kMound);
    CHECK(p.down(5, 5) == doctest::Approx(1).epsilon(0.05));
    p.step(2);
    CHECK(p.down(5, 5) == doctest::Approx(1).epsilon(0.05));
    CHECK(p.height(5, 9, 5) == doctest::Approx(1).epsilon(0.05));
    p.step(1);
    CHECK(p.down(5, 5) == doctest::Approx(4).epsilon(0.05));
    CHECK(p.height(5, 9, 5) == doctest::Approx(4).epsilon(0.05));
    CHECK(p.number(p.ok("terrain.status", R"({"terrain":"/ground"})"), "result.delay_ticks") == 3);
    // A cave into it: a ray goes in and finds the floor, the ceiling is above.
    p.ok("terrain.add", R"({"terrain":"/ground","strokes":[{"op":"subtract","blend":0,"shape":{"kind":"box","min":[1,0,4],"max":[9,2,6]}}]})");
    p.step(4);
    const Json floors = p.ok("terrain.query", R"({"terrain":"/ground","ask":"surfaces","points":[5,5]})");
    CHECK(p.number(floors, "result.counts.0") == 2);
    p.ok("sim.reset");
    CHECK(p.height(5, 9, 5) == doctest::Approx(4).epsilon(0.05));  // the authored world kept the strokes
}

TEST_CASE("a game saved while a change is being built goes on as the one that was not stopped") {
    Project p;
    p.ground();
    p.ok("scene.save", R"({"path":"main.scene"})");
    p.step(10);
    p.ok("terrain.add", kMound);
    p.step(1);
    p.ok("game.save", R"({"slot":"one"})");
    const auto seen = [&] { return std::pair(p.height(5, 9, 5), p.down(5, 5)); };
    const auto run = [&] {
        std::vector<std::pair<double, double>> out{seen()};
        for (int i = 0; i < 4; ++i) p.step(1), out.push_back(seen());
        return out;
    };
    const auto first = run();
    CHECK(first.front().first == doctest::Approx(1).epsilon(0.05));
    CHECK(first.back().first == doctest::Approx(4).epsilon(0.05));
    const Json hash = p.ok("sim.hash");
    p.ok("game.load", R"({"slot":"one"})");
    CHECK(run() == first);
    CHECK(at(p.ok("sim.hash"), "result.all") == at(hash, "result.all"));
}

TEST_CASE("characters walk on a terrain, and a wall raised on it is walked around") {
    Project p;
    p.ground();
    p.ok("entity.create", R"({"path":"/person","set":{"Transform":{"position":[-6,2,0]},"CharacterController":{}}})");
    p.step(60);
    const char* way = R"({"from":[-6,1,0],"to":[6,1,0]})";
    const Json straight = p.ok("nav.path", way);
    REQUIRE_MESSAGE(at(straight, "result.found").as_bool() == true, write_json(straight));
    CHECK(p.number(straight, "result.length") == doctest::Approx(12).epsilon(0.05));
    p.ok("nav.go", R"({"entity":"/person","to":[6,1,0]})");
    p.ok("terrain.add", R"({"terrain":"/ground","strokes":[{"op":"add","material":"rock","blend":0,"shape":{"kind":"box","min":[-1,-1,-4],"max":[1,4,4]}}]})");
    p.step(20);  // the terrain's ticks, and those of navigation
    const Json around = p.ok("nav.path", way);
    REQUIRE_MESSAGE(at(around, "result.found").as_bool() == true, write_json(around));
    CHECK(p.number(around, "result.length") > 14);
    p.step(600);
    const Json there = p.ok("scene.query", R"({"ids":["/person"],"fields":["Transform.position"],"world":"running"})");
    CHECK(at(there, "result.entities.0.components.Transform.position.0").as_number().value_or(0) == doctest::Approx(6).epsilon(0.05));
}

TEST_CASE("a script digs and asks with typed arrays") {
    Project p;
    p.ground();
    std::filesystem::create_directories(p.dir.path / "scripts");
    std::ofstream(p.dir.path / "scripts" / "dig.ts") << R"(
export default script({
  state: { ticks: 0 },
  update() {
    this.state.ticks += 1
    if (this.state.ticks === 2) aether.call("terrain.add", { terrain: "/ground", strokes: [{ op: "subtract", blend: 0, shape: { kind: "box", min: [-2, -2, -2], max: [2, 2, 2] } }] })
    const asked = aether.call("terrain.query", { terrain: "/ground", ask: "height", points: new Float32Array([0, 9, 0]) })
    this.entity.transform.position = [asked.heights![0] as number, this.state.ticks, 0]
  },
})
)";
    p.ok("entity.create", R"({"path":"/digger","set":{"Transform":{},"Script":{"file":"scripts/dig.ts"}}})");
    const Json checked = p.ok("script.check", R"({"file":"scripts/dig.ts"})");
    CHECK_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    const auto x = [&] {
        return at(p.ok("scene.query", R"({"ids":["/digger"],"fields":["Transform.position"],"world":"running"})"), "result.entities.0.components.Transform.position.0").as_number().value_or(-99);
    };
    p.step(4);
    CHECK(x() == doctest::Approx(1).epsilon(0.05));
    p.step(3);
    CHECK_MESSAGE(x() == doctest::Approx(-1).epsilon(0.1), write_json(p.ok("script.status")));
}
