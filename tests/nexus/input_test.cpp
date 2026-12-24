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
