#include <cmath>
#include <fstream>
#include <sstream>

#include "harness.h"
#ifdef AETHER_RENDER
#include "aether/render/render_scene.h"
#endif
#include "aether/input/input.h"

using namespace test;

namespace {

std::string contents(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

struct Project {
    TempDir dir;
    Engine engine{{.project = dir.path}};
    Caller call{engine};
    void script(const char* name, const std::string& text) const {
        std::filesystem::create_directories(dir.path / "scripts");
        std::ofstream(dir.path / "scripts" / name, std::ios::binary) << text;
    }
    void docs_script(const char* name) const { script(name, contents(std::filesystem::path(AETHER_DOCS) / "scripting" / name)); }
    void create(const std::string& args) const { REQUIRE_OK(call("entity.create", args)); }
    std::array<double, 3> position(const char* path) const {
        const Json found = call("scene.query", std::string(R"({"ids":[")") + path + R"("],"fields":["Transform.position"],"world":"running"})");
        REQUIRE_OK(found);
        const Json p = at(found, "result.entities.0.components.Transform.position");
        REQUIRE_MESSAGE(p.as_array(), write_json(found));
        return {(*p.as_array())[0].as_number().value_or(-1e9), (*p.as_array())[1].as_number().value_or(-1e9), (*p.as_array())[2].as_number().value_or(-1e9)};
    }
    void step(int ticks) const { REQUIRE_OK(call("sim.step", "{\"ticks\":" + std::to_string(ticks) + "}")); }
    void input(const std::string& args) const { REQUIRE_OK(call("sim.input", args)); }
    std::string said() const { return write_json(call("log.query", "{}")); }
};

void hall(const Project& p) {
    p.docs_script("walk.ts");
    p.docs_script("follow_camera.ts");
    p.create(R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[60,1,60]},"Collider":{}}})");
    p.create(R"({"path":"/player","set":{"Transform":{"position":[0,0.95,0]},"CharacterController":{},"Script":{"file":"scripts/walk.ts"}}})");
    p.create(R"({"path":"/camera","set":{"Transform":{"position":[0,3,4]},"Camera":{},"Script":{"file":"scripts/follow_camera.ts"}}})");
}

TEST_CASE("the scripts of docs/scripting walk a character under a following camera, from sim.input alone") {
    Project p;
    hall(p);
    for (const char* file : {"scripts/walk.ts", "scripts/follow_camera.ts"}) {
        const Json checked = p.call("script.check", std::string(R"({"file":")") + file + "\"}");
        CHECK_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    }
    p.input(R"({"actions":{"move":[0,1]},"ticks":60})");
    p.step(60);
    const auto walked = p.position("/player");
    CHECK_MESSAGE(walked[2] == doctest::Approx(-3).epsilon(0.1), p.said());
    CHECK(walked[0] == doctest::Approx(0).epsilon(0.05));
    const auto eye = p.position("/camera");
    CHECK(eye[2] > walked[2] + 3);  // behind
    CHECK(eye[1] > 2);              // and above

    // Turned a quarter to the left, forward is -x.
    p.input(R"({"actions":{"look":[-90,0]}})");
    p.step(3);
    p.input(R"({"actions":{"move":[0,1],"run":true},"ticks":30})");
    p.step(30);
    CHECK(p.position("/player")[0] < -2);

    // A wall behind the player keeps the camera in front of it.
    const auto here = p.position("/player");
    REQUIRE_OK(p.call("entity.create", R"({"path":"/wall","set":{"Transform":{"position":[)" + std::to_string(here[0] + 1.5) +
                                             R"(,2,)" + std::to_string(here[2]) + R"(],"scale":[0.2,4,6]},"Collider":{}}})"));
    p.step(5);
    CHECK(p.position("/camera")[0] < here[0] + 1.4);
    CHECK_MESSAGE(p.said().find("switched off") == std::string::npos, p.said());
}

TEST_CASE("pressed is true for one tick, and a recording played back gives the same run") {
    Project p;
    hall(p);
    p.script("count.ts", R"(export default script({
  state: { pressed: 0, held: 0, released: 0 },
  update() {
    if (this.input.pressed("attack")) this.state.pressed++;
    if (this.input.held("attack")) this.state.held++;
    if (this.input.released("attack")) this.state.released++;
    this.entity.transform.position = [this.state.pressed, this.state.held, this.state.released];
  },
});
)");
    p.create(R"({"path":"/count","set":{"Transform":{},"Script":{"file":"scripts/count.ts"}}})");
    p.input(R"({"actions":{"attack":true},"at":3,"ticks":5})");
    p.input(R"({"actions":{"move":[0.5,0.5],"jump":true},"at":10,"ticks":20})");
    p.input(R"({"actions":{"look":[1.5,-2]},"at":12,"ticks":9})");
    p.step(60);
    CHECK(p.position("/count") == std::array<double, 3>{1, 5, 1});
    const auto player = p.position("/player"), camera = p.position("/camera");
    const Json recorded = p.call("sim.recording");
    REQUIRE_OK(recorded);

    REQUIRE_OK(p.call("sim.reset"));
    Json again = Json::make_object();
    again.set("runs", at(recorded, "result.runs"));
    p.input(write_json(again));
    p.step(60);
    CHECK(p.position("/player") == player);
    CHECK(p.position("/camera") == camera);
    CHECK(p.position("/count") == std::array<double, 3>{1, 5, 1});

    CHECK_FALSE(ok(p.call("sim.input", R"({"actions":{"attack":true},"player":1})")));
    CHECK_FALSE(ok(p.call("sim.input", R"({"actions":{"sing":true}})")));
}

TEST_CASE("keys reported by a window reach the next tick") {
    Project p;
    hall(p);
    REQUIRE_OK(p.call("sim.play"));
    REQUIRE_OK(p.call("sim.pause"));
    const auto devices = p.engine.input_devices();
    devices->key("W", true);
    p.step(30);
    devices->release_all();
    CHECK(p.position("/player")[2] < -1);
}

#ifdef AETHER_RENDER
TEST_CASE("a camera that a script moves is drawn between two ticks") {
    scene::World world;
    auto id = world.create({scene::Transform{}, scene::Camera{}});
    REQUIRE(id);
    render::Extractor extractor;
    static_cast<void>(extractor.extract(world, 1, 1));
    REQUIRE(world.set(*id, scene::Transform{.position = {1, 0, 0}, .rotation = {0, 0.7071068f, 0, 0.7071068f}}));
    const auto next = extractor.extract(world, 2, 2);
    const auto half = render::between(next, 0.5f);
    REQUIRE(half->cameras.size() == 1);
    CHECK(half->cameras[0].transform.m[12] == doctest::Approx(0.5));
    CHECK(half->cameras[0].transform.m[0] == doctest::Approx(0.7071).epsilon(0.01));  // turned by 45 of the 90 degrees
}
#endif

}  // namespace

TEST_CASE("the pointer of sim.input reaches a script: its ray picks and zooms, a button on a screen keeps the click, and the run repeats") {
    Project p;
    p.docs_script("orbit.ts");
    p.create(R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[60,1,60]},"Collider":{}}})");
    p.create(R"({"path":"/stone","set":{"Transform":{"position":[0,0.5,0]},"Collider":{}}})");
    p.create(R"({"path":"/camera","set":{"Transform":{},"Camera":{},"Script":{"file":"scripts/orbit.ts"}}})");
    const Json checked = p.call("script.check", R"({"file":"scripts/orbit.ts"})");
    CHECK_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    const auto times = [&](std::string_view line) {
        const std::string all = p.said();
        std::size_t n = 0;
        for (std::size_t from = all.find(line); from != std::string::npos; from = all.find(line, from + 1)) ++n;
        return n;
    };
    const auto distance = [&] {
        const auto c = p.position("/camera");
        return std::hypot(c[0], c[1], c[2]);
    };
    p.step(2);
    CHECK(distance() == doctest::Approx(10).epsilon(0.01));

    // The middle of the picture looks at the stone; a button held for three ticks picks once.
    p.input(R"({"pointer":{"at":[0.5,0.5],"buttons":["left"]},"ticks":3})");
    p.step(3);
    CHECK_MESSAGE(times("picked /stone") == 1, p.said());
    p.step(1);
    p.input(R"({"pointer":{"at":[0.5,0.02],"buttons":["left"]}})");
    p.step(1);
    CHECK_MESSAGE(times("picked nothing") + times("picked /floor") == 1, p.said());

    // The wheel brings the camera nearer, towards what is under the pointer: to the right of the middle, so it moves right.
    p.step(1);
    p.input(R"({"pointer":{"at":[0.8,0.6],"wheel":2}})");
    p.step(2);
    const auto zoomed = p.position("/camera");
    CHECK(zoomed[0] > 0.3);
    CHECK(zoomed[1] == doctest::Approx(10 * 0.7225 * std::sin(40 * 3.14159265 / 180)).epsilon(0.15));
    // A drag with the right button turns it.
    p.input(R"({"pointer":{"at":[0.5,0.5],"buttons":["right"]}})");
    p.step(1);
    p.input(R"({"pointer":{"at":[0.7,0.5],"buttons":["right"]}})");
    p.step(2);
    CHECK(p.position("/camera")[0] < zoomed[0] - 2);

    // The same inputs, the same run.
    const std::string hash = write_json(at(p.call("sim.hash"), "result.parts"));
    const Json recorded = p.call("sim.recording");
    const auto ticks = static_cast<int>(*at(recorded, "result.tick").as_number());
    REQUIRE_OK(p.call("sim.reset"));
    p.input("{\"runs\":" + write_json(at(recorded, "result.runs")) + "}");
    p.step(ticks);
    CHECK(write_json(at(p.call("sim.hash"), "result.parts")) == hash);

    // Something to press in the middle of the screen takes the click there.
    REQUIRE_OK(p.call("sim.reset"));
    p.script("bag.ts", R"ts(export default script({
  update() {},
  ui() { return ui.box({ modal: false, style: { width: "100%", height: "100%", justifyContent: "center", alignItems: "center" } }, ui.button("Bag")) },
})
)ts");
    p.create(R"({"path":"/bag","set":{"Script":{"file":"scripts/bag.ts"}}})");
    const std::size_t before = times("picked");
    p.step(2);
    p.input(R"({"pointer":{"at":[0.5,0.5],"buttons":["left"]},"ticks":3})");
    p.step(3);
    CHECK_MESSAGE(times("picked") == before, p.said());

    const Json wrong = p.call("sim.input", R"({"pointer":{"at":[2,0]}})");
    CHECK(write_json(wrong).find("pointer.at") != std::string::npos);
}

TEST_CASE("while the cursor is held a script has no pointer") {
    Project p;
    p.script("look.ts", "export default script({ update() { this.entity.transform.position = [this.input.pointer ? 1 : 0, 0, 0] } })\n");
    p.create(R"({"path":"/look","set":{"Transform":{},"Script":{"file":"scripts/look.ts"}}})");
    p.input(R"({"pointer":{"at":[0.5,0.5]},"ticks":2})");
    p.step(2);
    CHECK(p.position("/look")[0] == 0);
    REQUIRE_OK(p.call("game.cursor", R"({"free":true})"));
    p.input(R"({"pointer":{"at":[0.5,0.5]}})");
    p.step(1);
    CHECK(p.position("/look")[0] == 1);
}
