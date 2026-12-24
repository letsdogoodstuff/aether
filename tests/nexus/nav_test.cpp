// Navigation through the command API: a vault of two rooms with a 0.96 m doorway, a door and a low lintel.

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>

#include "harness.h"

using namespace test;

namespace {

using Point = std::array<double, 3>;

struct Project {
    TempDir dir;
    Engine engine{{.project = dir.path}};
    Caller call{engine};
    void script(std::string_view name, std::string_view text) const {
        std::filesystem::create_directories(dir.path / "scripts");
        std::ofstream(dir.path / "scripts" / name, std::ios::binary) << text;
    }
    void create(const std::string& args) const { REQUIRE_OK(call("entity.create", args)); }
    Point at_of(const std::string& path) const {
        const Json found = call("scene.query", R"({"ids":[")" + path + R"("],"fields":["Transform.position"],"world":"running"})");
        REQUIRE_OK(found);
        const Json p = at(found, "result.entities.0.components.Transform.position");
        REQUIRE_MESSAGE(p.as_array(), write_json(found));
        return {(*p.as_array())[0].as_number().value_or(-1e9), (*p.as_array())[1].as_number().value_or(-1e9), (*p.as_array())[2].as_number().value_or(-1e9)};
    }
    void step(int ticks) const { REQUIRE_OK(call("sim.step", "{\"ticks\":" + std::to_string(ticks) + "}")); }
    Json run(std::string_view cmd, const std::string& args = "{}") const {
        Json out = call(cmd, args);
        REQUIRE_MESSAGE(ok(out), write_json(out));
        return out;
    }
    std::string state(const std::string& path) const { return str(run("nav.state", R"({"entity":")" + path + "\"}"), "result.agents.0.state"); }
    // Steps until none is on the way; the ticks it took, or -1.
    int settle(int limit) const {
        for (int t = 1; t <= limit; ++t) {
            step(1);
            if (write_json(run("nav.state")).find("on_way") == std::string::npos) return t;
        }
        return -1;
    }
};

void box(const Project& p, const std::string& name, Point lo, Point hi, const std::string& more = "") {
    p.create(std::format(R"({{"path":"/vault/{}","set":{{"Transform":{{"position":[{},{},{}]}},"Collider":{{"size":[{},{},{}]}}{}}}}})", name,
                         (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2, hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], more));
}
// Two rooms, the near one at +x, the far one at -x; the floor's top at 5 cm.
void vault(const Project& p, bool door, double opening = 0.96) {
    const double half = opening / 2;
    p.create(R"({"path":"/vault","set":{"Transform":{}}})");
    box(p, "floor", {-6, -0.45, -4}, {6, 0.05, 4});
    box(p, "north", {-6, 0, -4.3}, {6, 2, -4});
    box(p, "south", {-6, 0, 4}, {6, 2, 4.3});
    box(p, "west", {-6.3, 0, -4}, {-6, 2, 4});
    box(p, "east", {6, 0, -4}, {6.3, 2, 4});
    box(p, "jamb_a", {-0.2, 0, -4}, {0.2, 2, -half});
    box(p, "jamb_b", {-0.2, 0, half}, {0.2, 2, 4});
    box(p, "lintel", {-0.2, 1.55, -half}, {0.2, 2, half});
    if (door) box(p, "door", {-0.06, 0.06, -0.47}, {0.06, 1.5, 0.47}, R"(,"RigidBody":{"kinematic":true})");
}
// Of the size of Ekadia's figures.
void knight(const Project& p, const std::string& name, double x, double z, const std::string& more = "") {
    p.create(std::format(R"({{"path":"/{}","set":{{"Transform":{{"position":[{},0.73,{}]}},"CharacterController":{{"radius":0.24,"height":1.35}}{}}}}})", name, x, z, more));
}
std::string go_to(const std::string& who, double x, double z) { return std::format(R"({{"entity":"/{}","to":[{},0.05,{}]}})", who, x, z); }
const std::string kThrough = R"({"from":[3,0.05,0],"to":[-3,0.05,0],"radius":0.24,"height":1.35})";
double flat(Point a, double x, double z) { return std::hypot(a[0] - x, a[2] - z); }

}  // namespace

TEST_CASE("nav: with the door closed the far room is out of reach and the door is named; open, one walks there") {
    Project p;
    vault(p, true);
    knight(p, "knight", 3, 1.5);
    const Json closed = p.run("nav.path", kThrough);
    CHECK_MESSAGE(at(closed, "result.found").as_bool() == false, write_json(closed));
    CHECK_MESSAGE(str(closed, "result.reason") == "blocked", write_json(closed));
    CHECK_MESSAGE(str(closed, "result.blocked_by.0.path") == "/vault/door", write_json(closed));
    CHECK(num(closed, "result.nearest.0") > 0);

    p.step(1);
    const Json went = p.run("nav.go", go_to("knight", -3, 0));
    CHECK(at(went, "result.reaches").as_bool() == false);
    REQUIRE(p.settle(600) > 0);
    const Json stopped = p.run("nav.state");
    CHECK_MESSAGE(str(stopped, "result.agents.0.state") == "no_path", write_json(stopped));
    CHECK_MESSAGE(str(stopped, "result.agents.0.blocked_by.0.path") == "/vault/door", write_json(stopped));
    CHECK(str(stopped, "result.agents.0.path") == "/knight");
    CHECK(p.at_of("/knight")[0] > 0.2);  // on this side, as near as it gets
    CHECK(p.at_of("/knight")[0] < 1.0);

    // Opened (lifted out of the doorway): it sets off again by itself.
    REQUIRE_OK(p.call("sim.place", R"({"entity":"/vault/door","position":[0,3.5,0]})"));
    p.step(40);
    CHECK(p.state("/knight") == "on_way");
    REQUIRE(p.settle(600) > 0);
    CHECK_MESSAGE(p.state("/knight") == "arrived", write_json(p.run("nav.state")));
    CHECK(flat(p.at_of("/knight"), -3, 0) < 0.3);
    const Json open = p.run("nav.path", kThrough);
    CHECK_MESSAGE(at(open, "result.found").as_bool() == true, write_json(open));
    CHECK(num(open, "result.length") == doctest::Approx(6).epsilon(0.05));
    CHECK(at(open, "result.blocked_by").is_null());

    // And closed again it blocks again.
    REQUIRE_OK(p.call("sim.place", R"({"entity":"/vault/door","position":[0,0.78,0]})"));
    p.step(40);
    CHECK(at(p.run("nav.path", kThrough), "result.found").as_bool() == false);
}

TEST_CASE("nav: the doorway is walked through, not the wall, and a person of 1.8 m does not fit under its lintel") {
    Project p;
    vault(p, false);
    knight(p, "knight", 3, 3);
    p.step(1);
    p.run("nav.go", go_to("knight", -3, 3));
    bool crossed = false;
    for (int t = 0; t < 600 && p.state("/knight") == "on_way"; ++t) {
        p.step(1);
        const Point at_now = p.at_of("/knight");
        if (std::abs(at_now[0]) < 0.2) {
            crossed = true;
            CHECK(std::abs(at_now[2]) < 0.25);
        }
    }
    CHECK(crossed);
    CHECK(p.state("/knight") == "arrived");

    const Json tall = p.run("nav.path", R"({"from":[3,0.05,0],"to":[-3,0.05,0]})");
    CHECK_MESSAGE(at(tall, "result.found").as_bool() == false, write_json(tall));
    CHECK_MESSAGE(write_json(at(tall, "result.blocked_by")).find("/vault/lintel") != std::string::npos, write_json(tall));
    const Json rounded = p.run("nav.path", R"({"from":[3,0.05,0],"to":[4,0.05,0],"radius":0.26,"height":1.81,"step_height":0.33,"max_slope":0.87})");
    CHECK(num(rounded, "result.size.radius") == doctest::Approx(0.3));
    CHECK(num(rounded, "result.size.height") == doctest::Approx(1.85));
    CHECK(num(rounded, "result.size.step_height") == doctest::Approx(0.3));
    CHECK(num(rounded, "result.size.max_slope") == doctest::Approx(0.85));
}

TEST_CASE("nav: two who meet in the 0.96 m doorway from both sides both get where they go within 10 s") {
    // Also 0.8 m, where two cannot pass at all and one has to wait.
    for (const auto& [opening, z] : {std::pair{0.96, 0.0}, {0.96, 0.1}, {0.96, 1.5}, {0.8, 0.0}, {0.8, 0.1}, {0.8, 1.5}}) {
        CAPTURE(opening);
        CAPTURE(z);
        Project p;
        vault(p, false, opening);
        knight(p, "a", 2.5, z);
        knight(p, "b", -2.5, 0);
        p.step(1);
        p.run("nav.go", go_to("a", -2.5, z));
        p.run("nav.go", go_to("b", 2.5, 0));
        const int ticks = p.settle(600);
        CHECK_MESSAGE(ticks > 0, write_json(p.run("nav.state")), " a ", p.at_of("/a")[0], " ", p.at_of("/a")[2], " b ", p.at_of("/b")[0], " ", p.at_of("/b")[2]);
        CHECK_MESSAGE(p.state("/a") == "arrived", write_json(p.run("nav.state")));
        CHECK_MESSAGE(p.state("/b") == "arrived", write_json(p.run("nav.state")));
        MESSAGE("ticks ", ticks);
    }
}

TEST_CASE("nav: four from each side all get through the doorway") {
    Project p;
    vault(p, false);
    const auto place = [](int i) { return -2.0 + i; };
    for (int i = 0; i < 4; ++i) knight(p, "a" + std::to_string(i), 2, place(i)), knight(p, "b" + std::to_string(i), -2, place(i));
    p.step(2);
    for (int i = 0; i < 4; ++i) p.run("nav.go", go_to("a" + std::to_string(i), -2, place(i))), p.run("nav.go", go_to("b" + std::to_string(i), 2, place(i)));
    const int ticks = p.settle(900);
    const std::string state = write_json(p.run("nav.state"));
    CHECK_MESSAGE(ticks > 0, state);
    CHECK_MESSAGE(state.find("no_path") == std::string::npos, state);
}

TEST_CASE("nav: a crate at rest is built around and named, one lower than a step is not") {
    Project p;
    vault(p, false);
    box(p, "crate", {-0.4, 0.05, -0.45}, {0.4, 0.85, 0.45}, R"(,"RigidBody":{})");
    knight(p, "knight", 3, 0);
    const Json full = p.run("nav.path", kThrough);
    CHECK_MESSAGE(at(full, "result.found").as_bool() == false, write_json(full));
    CHECK_MESSAGE(str(full, "result.blocked_by.0.path") == "/vault/crate", write_json(full));
    REQUIRE_OK(p.call("entity.patch", R"({"entity":"/vault/crate","patch":{"Transform":{"position":[0,0.15,0]},"Collider":{"size":[0.8,0.2,0.9]}}})"));
    const Json low = p.run("nav.path", kThrough);
    CHECK_MESSAGE(at(low, "result.found").as_bool() == true, write_json(low));
}

TEST_CASE("nav: one who stands in the doorway is tried again, then reported") {
    Project p;
    vault(p, false);
    knight(p, "guard", 0, 0);
    knight(p, "knight", 3, 0);
    p.step(5);
    p.run("nav.go", go_to("knight", -3, 0));
    const int ticks = p.settle(900);
    REQUIRE(ticks > 0);
    CHECK(ticks > 240);  // two times two seconds
    const Json state = p.run("nav.state");
    CHECK_MESSAGE(str(state, "result.agents.0.reason") == "stuck", write_json(state));
    CHECK_MESSAGE(str(state, "result.agents.0.blocked_by.0.path") == "/guard", write_json(state));
}

TEST_CASE("nav: a follower keeps after its target, and says when that is gone") {
    Project p;
    vault(p, false);
    knight(p, "leader", 3, 2);
    knight(p, "dog", 4.5, -2);
    p.step(1);
    p.run("nav.go", R"({"entity":"/dog","follow":"/leader"})");
    REQUIRE(p.settle(600) > 0);
    CHECK(flat(p.at_of("/dog"), 3, 2) < 1.3);
    p.run("nav.go", go_to("leader", -3, -2));
    p.step(600);
    const Point leader = p.at_of("/leader");
    CHECK(leader[0] < -2.5);
    CHECK(flat(p.at_of("/dog"), leader[0], leader[2]) < 1.6);
    CHECK(p.state("/dog") == "arrived");
    CHECK(str(p.run("nav.state", R"({"entity":"/dog"})"), "result.agents.0.follow.path") == "/leader");
    REQUIRE_OK(p.call("sim.place", R"({"entity":"/leader","position":[3,0.73,2]})"));
    p.step(20);
    CHECK(p.state("/dog") == "on_way");
    p.run("sim.move", R"({"entity":"/dog","velocity":[1,0,0]})");  // which takes over
    CHECK(num(p.run("nav.state", R"({"entity":"/dog"})"), "result.total") == 0);
    p.run("nav.go", R"({"entity":"/dog","follow":"/leader"})");
    p.run("nav.stop");
    CHECK(num(p.run("nav.state"), "result.total") == 0);
}

TEST_CASE("nav: scripts send, and hear of arriving and of no path") {
    Project p;
    vault(p, true);
    p.script("walker.ts", R"(export default script({
  params: { x: 0, z: 0 },
  start() { aether.call("nav.go", { entity: this.entity.path, to: [this.params.x, 0.05, this.params.z] }) },
  on_arrive(at) { console.log("arrived", this.entity.path, Math.round(at[0]), Math.round(at[2])) },
  on_no_path(why) { console.log("no_path", this.entity.path, why.reason, why.blocked_by[0].path) },
})
)");
    knight(p, "near", 3, 2, R"(,"Script":{"file":"scripts/walker.ts","params":{"x":2,"z":-2}})");
    knight(p, "far", 3, 0, R"(,"Script":{"file":"scripts/walker.ts","params":{"x":-3,"z":0}})");
    const Json checked = p.run("script.check", R"({"file":"scripts/walker.ts"})");
    CHECK_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    p.step(400);
    const std::string log = write_json(p.run("log.query", R"({"limit":100,"category":"script"})"));
    CHECK_MESSAGE(log.find("arrived /near 2 -2") != std::string::npos, log);
    CHECK_MESSAGE(log.find("no_path /far blocked /vault/door") != std::string::npos, log);
    CHECK_MESSAGE(log.find("switched off") == std::string::npos, log);
    CHECK(log.find("arrived /far") == std::string::npos);
}

TEST_CASE("nav: a script that stands still at every tick can be sent; one that walks takes over") {
    Project p;
    vault(p, false);
    p.script("idle.ts", R"(export default script({
  params: { vx: 0 },
  update() { aether.call("sim.move", { entity: this.entity.id, velocity: [this.params.vx, 0, 0] }) },
})
)");
    knight(p, "idle", 3, 0, R"(,"Script":{"file":"scripts/idle.ts"})");
    knight(p, "busy", 3, 2, R"(,"Script":{"file":"scripts/idle.ts","params":{"vx":0.5}})");
    p.step(2);
    p.run("nav.go", go_to("idle", -3, 0));
    p.run("nav.go", go_to("busy", -3, 2));
    REQUIRE(p.settle(600) > 0);
    CHECK_MESSAGE(p.state("/idle") == "arrived", write_json(p.run("nav.state")));
    CHECK(flat(p.at_of("/idle"), -3, 0) < 0.3);
    CHECK(num(p.run("nav.state", R"({"entity":"/busy"})"), "result.total") == 0);
    CHECK(p.at_of("/busy")[0] > 3);
    CHECK(write_json(p.run("log.query", R"({"limit":100,"category":"script"})")).find("switched off") == std::string::npos);
}

TEST_CASE("nav: the same inputs give the same run, played twice and from sim.recording") {
    Project p;
    vault(p, false);
    p.script("sent.ts", R"(export default script({
  params: { x: 0, z: 0 },
  update() {
    if (this.input.pressed("jump")) aether.call("nav.go", { entity: this.entity.path, to: [this.params.x, 0.05, this.params.z] })
    if (this.input.pressed("attack")) aether.call("nav.go", { entity: this.entity.path, to: [this.params.x, 0.05, 2] })
  },
})
)");
    const auto sent = [](double x, double z) { return std::format(R"(,"Script":{{"file":"scripts/sent.ts","params":{{"x":{},"z":{}}}}})", x, z); };
    knight(p, "a", 2.5, 0, sent(-2.5, 0));
    knight(p, "b", -2.5, 0.1, sent(2.5, 0));
    knight(p, "c", 3, 1, sent(-3, -1));
    const auto places = [&] { return std::array{p.at_of("/a"), p.at_of("/b"), p.at_of("/c")}; };
    const auto played = [&](const std::string& input) {
        p.run("sim.reset");
        p.run("sim.input", input);
        p.step(300);
        return places();
    };
    const std::string jump = R"({"actions":{"jump":true},"at":5,"ticks":1})";
    const auto first = played(jump);
    CHECK(flat(first[0], 2.5, 0) > 1);  // something happened
    const Json recorded = p.run("sim.recording");
    CHECK(played(jump) == first);
    Json again = Json::make_object();
    again.set("runs", at(recorded, "result.runs"));
    CHECK(played(write_json(again)) == first);
    // The comparison does tell runs apart.
    CHECK(played(R"({"actions":{"attack":true},"at":5,"ticks":1})") != first);
}

TEST_CASE("nav: what it refuses") {
    Project p;
    vault(p, false);
    knight(p, "knight", 3, 0);
    CHECK_FALSE(ok(p.call("nav.go", go_to("knight", 1, 1))));  // no run
    p.step(1);
    CHECK_FALSE(ok(p.call("nav.go", R"({"entity":"/knight"})")));
    CHECK_FALSE(ok(p.call("nav.go", R"({"entity":"/knight","to":[0,0,0],"follow":"/vault"})")));
    CHECK_FALSE(ok(p.call("nav.go", R"({"entity":"/knight","follow":"/knight"})")));
    CHECK_FALSE(ok(p.call("nav.go", R"({"entity":"/vault/floor","to":[0,0,0]})")));
    const Json off = p.run("nav.path", R"({"from":[30,0,0],"to":[1,0.05,0]})");
    CHECK(str(off, "result.reason") == "no_ground_at_from");
    const Json beyond = p.run("nav.path", R"({"from":[3,0.05,0],"to":[30,0.05,0],"height":1.35})");
    CHECK_MESSAGE(str(beyond, "result.reason") == "no_ground_at_to", write_json(beyond));
    // A point against a wall, nearer to it than the character can stand: it goes as close as the ground does.
    p.run("nav.go", go_to("knight", 5.95, 0));
    REQUIRE(p.settle(300) > 0);
    CHECK_MESSAGE(p.state("/knight") == "arrived", write_json(p.run("nav.state")));
    CHECK(p.at_of("/knight")[0] > 5.5);
}

TEST_CASE("the floor of a new scene is solid everywhere and walked on around the middle") {
    const Project p;
    const Caller& call = p.call;
    REQUIRE_OK(call("scene.new", R"({"content":"default"})"));
    REQUIRE_OK(call("sim.step"));
    CHECK(str(call("sim.raycast", R"({"origin":[400,5,-400],"direction":[0,-1,0]})"), "result.entity_path") == "/floor");
    const Json near = call("nav.path", R"({"from":[0,0,0],"to":[60,0,60]})");
    CHECK(at(near, "result.found") == Json(true));
    CHECK(num(near, "result.tiles") <= 4096);
    const Json far = call("nav.path", R"({"from":[0,0,0],"to":[300,0,0]})");
    CHECK(at(far, "result.found") == Json(false));
    CHECK(str(far, "warnings.0.code") == "outside_walked_area");
    REQUIRE_OK(call("entity.create", R"({"path":"/walker","set":{"Transform":{"position":[0,0.9,0]},"CharacterController":{}}})"));
    REQUIRE_OK(call("sim.reset"));
    REQUIRE_OK(call("sim.step"));
    const Json sent = call("nav.go", R"({"entity":"/walker","to":[300,0,0]})");
    REQUIRE_OK(sent);
    CHECK(write_json(sent).contains("outside_walked_area"));
}

TEST_CASE("nav: a walker is turned to where it goes, at the speed asked for, unless that is 0") {
    Project p;
    vault(p, false);
    knight(p, "turns", 3, 2);
    knight(p, "slow", 3, -2);
    knight(p, "still", 4, 0);
    p.step(1);
    // All walk towards +x from facing +z: a quarter turn to the left.
    const auto yaw = [&](const std::string& who) {
        const Json found = p.run("scene.query", R"({"ids":["/)" + who + R"("],"fields":["Transform.rotation"],"world":"running"})");
        const Json q = at(found, "result.entities.0.components.Transform.rotation");
        const auto v = [&](std::size_t i) { return (*q.as_array())[i].as_number().value_or(0); };
        return std::atan2(2 * (v(0) * v(2) + v(3) * v(1)), 1 - 2 * (v(0) * v(0) + v(1) * v(1))) * 57.29578;
    };
    p.run("nav.go", R"({"entity":"/turns","to":[5,0.05,2]})");
    p.run("nav.go", R"({"entity":"/slow","to":[5,0.05,-2],"turn":90})");
    p.run("nav.go", R"({"entity":"/still","to":[5.5,0.05,0],"turn":0})");
    p.step(5);
    CHECK(yaw("turns") == doctest::Approx(45).epsilon(0.1));  // 540 degrees/s
    CHECK(yaw("slow") == doctest::Approx(7.5).epsilon(0.2));
    CHECK(yaw("still") == doctest::Approx(0));
    p.step(15);
    CHECK(yaw("turns") == doctest::Approx(90).epsilon(0.05));
}
