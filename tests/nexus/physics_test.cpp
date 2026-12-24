#include <set>
#include <map>
#include <fstream>
#include <thread>

#include "harness.h"
#include "aether/nexus/registry.h"

using namespace test;

namespace {

void village_corner(const Caller& call) {
    REQUIRE_OK(call("entity.create", R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[40,1,40]},"Collider":{}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/crate","set":{"Transform":{"position":[0,3,0]},"Collider":{},"RigidBody":{}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/person","set":{"Transform":{"position":[-4,0.95,0]},"CharacterController":{}}})"));
}

TEST_CASE("physics runs in the simulation and is asked and told through commands") {
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    village_corner(call);
    CHECK_FALSE(ok(call("sim.raycast", R"({"origin":[0,9,0],"direction":[0,-1,0]})")));

    REQUIRE_OK(call("sim.step", R"({"ticks":120})"));
    const Json ray = call("sim.raycast", R"({"origin":[0,9,0],"direction":[0,-1,0]})");
    REQUIRE_OK(ray);
    CHECK(str(ray, "result.entity_path") == "/crate");
    CHECK(num(ray, "result.distance") == doctest::Approx(8).epsilon(0.02));
    const Json touching = call("sim.contacts", R"({"entity":"/crate"})");
    REQUIRE_OK(touching);
    CHECK(str(touching, "result.contacts.0.b_path") == "/floor");

    REQUIRE_OK(call("sim.impulse", R"({"entity":"/crate","impulse":[0,0,60]})"));
    CHECK_FALSE(ok(call("sim.impulse", R"({"entity":"/floor","impulse":[0,0,60]})")));
    REQUIRE_OK(call("sim.move", R"({"entity":"/person","velocity":[0,0,-3]})"));
    REQUIRE_OK(call("sim.step", R"({"ticks":60})"));
    const Json later = call("sim.raycast", R"({"origin":[-4,9,-3],"direction":[0,-1,0]})");
    CHECK(str(later, "result.entity_path") == "/person");
    CHECK(str(call("sim.raycast", R"({"origin":[0,9,0],"direction":[0,-1,0]})"), "result.entity_path") == "/floor");

    // The authored world is as it was, and a new run starts from it.
    REQUIRE_OK(call("sim.reset"));
    REQUIRE_OK(call("sim.step"));
    CHECK(str(call("sim.raycast", R"({"origin":[-4,9,0],"direction":[0,-1,0]})"), "result.entity_path") == "/person");
}

TEST_CASE("asking about many contacts and unknown layers") {
    TempDir dir;
    Engine engine({.project = dir.path, .max_page = 4});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[40,1,40]},"Collider":{}}})"));
    for (int i = 0; i < 6; ++i)
        REQUIRE_OK(call("entity.create", R"({"path":"/c)" + std::to_string(i) + R"(","set":{"Transform":{"position":[)" + std::to_string(3 * i - 8) + R"(,0.5,0]},"Collider":{},"RigidBody":{}}})"));
    REQUIRE_OK(call("sim.step"));
    // All six began in one tick; the last is told of though only four fit the page.
    const Json one = call("sim.contacts", R"({"entity":"/c5"})");
    CHECK(num(one, "result.events_total") == 1);
    CHECK(str(one, "result.events.0.a_path") == "/c5");
    CHECK(num(call("sim.contacts"), "result.events_total") == 6);

    const Json ray = call("sim.raycast", R"({"origin":[0,9,0],"direction":[0,-1,0],"layers":"ghost"})");
    REQUIRE_OK(ray);
    CHECK(at(ray, "result.hit").as_bool() == false);
    CHECK_MESSAGE(write_json(ray).find("there is no layer named 'ghost'; there are: default") != std::string::npos, write_json(ray));
    // Asking did not make it one.
    CHECK(write_json(call("sim.raycast", R"({"origin":[0,9,0],"direction":[0,-1,0],"layers":"ghost"})")).find("there are: default\"") != std::string::npos);
}

TEST_CASE("bodies are told and asked during a run") {
    TempDir dir;
    std::ofstream(dir.path / "physics.json") << R"({"layers":["default","player"]})";
    Engine engine({.project = dir.path});
    const Caller call{engine};
    village_corner(call);
    REQUIRE_OK(call("sim.step", R"({"ticks":30})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/other","set":{"Transform":{"position":[4,0.95,0]},"CharacterController":{"layer":"player"}}})"));
    REQUIRE_OK(call("sim.move", R"({"entity":"/other","velocity":[1,0,0]})"));
    CHECK_FALSE(ok(call("sim.move", R"({"entity":"/other","velocity":[1e300,0,0]})")));
    CHECK_FALSE(ok(call("sim.place", R"({"entity":"/other","position":[1e300,0,0]})")));

    REQUIRE_OK(call("sim.place", R"({"entity":"/other","position":[8,0.95,0],"rotation":[0,90,0]})"));
    REQUIRE_OK(call("sim.step"));
    const Json placed = call("sim.raycast", R"({"origin":[8,9,0],"direction":[0,-1,0],"layers":"player"})");
    CHECK(str(placed, "result.entity_path") == "/other");

    REQUIRE_OK(call("sim.velocity", R"({"entity":"/crate","velocity":[0,4,0]})"));
    CHECK(num(call("sim.motion", R"({"entity":"/crate"})"), "result.velocity.1") == doctest::Approx(4));
    CHECK_FALSE(ok(call("sim.velocity", R"({"entity":"/floor","velocity":[0,4,0]})")));
    REQUIRE_OK(call("sim.place", R"({"entity":"/crate","position":[0,0.6,0]})"));
    bool landed = false;
    for (int i = 0; i < 30 && !landed; ++i) {
        REQUIRE_OK(call("sim.step"));
        const Json contacts = call("sim.contacts", R"({"entity":"/crate"})");
        landed = write_json(contacts).find("\"begin\":true") != std::string::npos;
    }
    CHECK(landed);

    REQUIRE_OK(call("entity.destroy", R"({"entity":"/other"})"));
    CHECK(str(call("sim.raycast", R"({"origin":[8,9,0],"direction":[0,-1,0]})"), "result.entity_path") == "/floor");
}


// Every string under a key that names an entity, anywhere in an answer.
void named(const Json& value, std::string_view key, std::vector<std::string>& out) {
    const bool names = key == "entity" || key == "a" || key == "b" || key == "parent" || key == "created" || key == "changed" ||
                       key == "destroyed" || key == "entities" || key == "affected";
    if (const std::string* text = value.as_string(); text && names) out.push_back(*text);
    if (const Json::Array* list = value.as_array())
        for (const Json& one : *list) named(one, key, out);
    if (const Json::Object* object = value.as_object())
        for (const auto& [k, v] : *object) named(v, key == "entities" && k == "id" ? std::string_view("entity") : std::string_view(k), out);
}

TEST_CASE("sim.sees does not look through a slit between two door leaves, and leaves out the bodies of both ends") {
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    // Two leaves with 2 cm between them, a watcher on one side and a knight on the other.
    REQUIRE_OK(call("entity.create", R"({"path":"/left","set":{"Transform":{"position":[-0.51,1,0]},"Collider":{"size":[1,2,0.1]}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/right","set":{"Transform":{"position":[0.51,1,0]},"Collider":{"size":[1,2,0.1]}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[20,1,20]},"Collider":{}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/watcher","set":{"Transform":{"position":[0,0.95,3]},"CharacterController":{}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/knight","set":{"Transform":{"position":[0,0.95,-3]},"CharacterController":{}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/zone","set":{"Transform":{"position":[0,1,2]},"Collider":{"sensor":true,"size":[4,2,1]}}})"));
    CHECK_FALSE(ok(call("sim.sees", R"({"from":"/watcher","to":"/knight"})")));  // no run
    REQUIRE_OK(call("sim.step", R"({"ticks":2})"));

    CHECK(str(call("sim.raycast", R"({"origin":[0,1,3],"direction":[0,0,-1],"ignore":"/watcher"})"), "result.entity_path") == "/knight");  // the slit
    const Json blocked = call("sim.sees", R"({"from":"/watcher","to":"/knight"})");
    REQUIRE_OK(blocked);
    CHECK(at(blocked, "result.sees").as_bool() == false);
    CHECK_MESSAGE((str(blocked, "result.entity_path") == "/left" || str(blocked, "result.entity_path") == "/right"), write_json(blocked));
    CHECK(num(blocked, "result.distance") == doctest::Approx(2.91).epsilon(0.02));
    CHECK(at(call("sim.sees", R"({"from":"/watcher","to":"/knight","radius":0})"), "result.sees").as_bool() == true);
    CHECK(at(call("sim.sees", R"({"from":"/watcher","to":"/knight","ignore":["/left","/right"]})"), "result.sees").as_bool() == true);
    // Points have no bodies to leave out: from within the watcher, the watcher is in the way.
    CHECK(str(call("sim.sees", R"({"from":[0,1,3],"to":[0,1,1]})"), "result.entity_path") == "/watcher");
    CHECK(at(call("sim.sees", R"({"from":[0,1,2],"to":[0,1,1]})"), "result.sees").as_bool() == true);  // through the sensor
    CHECK_FALSE(ok(call("sim.sees", R"({"from":"/nobody","to":"/knight"})")));
    // Over a wall of 1.5 m: the middle of a character of 1.8 m does not see, its eyes do.
    REQUIRE_OK(call("entity.create", R"({"path":"/wall","set":{"Transform":{"position":[0,0.75,-1.5]},"Collider":{"size":[4,1.5,0.1]}}})"));
    REQUIRE_OK(call("entity.destroy", R"({"entity":"/left"})"));
    REQUIRE_OK(call("entity.destroy", R"({"entity":"/right"})"));
    REQUIRE_OK(call("sim.step"));
    CHECK(str(call("sim.sees", R"({"from":"/watcher","to":"/knight"})"), "result.entity_path") == "/wall");
    const Json over = call("sim.sees", R"({"from":"/watcher","to":"/knight","eye_height":1.65})");
    CHECK_MESSAGE(at(over, "result.sees").as_bool() == true, write_json(over));
    CHECK(at(call("sim.sees", R"({"from":[0,1,3],"to":"/knight","ignore":"/watcher","eye_height":1.65})"), "result.sees").as_bool() == false);
}

TEST_CASE("an ID in an answer is one the next command takes, for every command there is") {
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[20,1,20]},"Collider":{}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/crate","set":{"Transform":{"position":[0,0.5,0]},"Collider":{},"RigidBody":{}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/man","set":{"Transform":{"position":[3,0.95,0]},"CharacterController":{}}})"));
    REQUIRE_OK(call("sim.step", R"({"ticks":2})"));

    // What a command needs besides nothing at all, to say something about entities.
    const std::map<std::string, std::string> args = {
        {"sim.raycast", R"({"origin":[0,9,0],"direction":[0,-1,0]})"}, {"sim.motion", R"({"entity":"/crate"})"},
        {"sim.move", R"({"entity":"/man"})"},                           {"sim.velocity", R"({"entity":"/crate","velocity":[0,0,0]})"},
        {"sim.place", R"({"entity":"/man","position":[3,0.95,0]})"},    {"sim.impulse", R"({"entity":"/crate","impulse":[0,0,0]})"},
        {"scene.query", R"({"world":"running"})"},                      {"entity.create", R"({"path":"/more"})"},
        {"sim.sees", R"({"from":[0,9,0],"to":[0,-9,0]})"},
    };
    // These replace the scene or end the run.
    const std::set<std::string> left_out = {"scene.new", "scene.load", "snapshot.restore", "sim.reset", "sim.play", "sim.pause", "capture.video"};
    int seen = 0;
    const auto check = [&](const std::string& command, const Json& answer) {
        std::vector<std::string> ids;
        if (const Json* result = answer.find("result")) named(*result, "", ids);
        for (const std::string& id : ids) {
            if (id.starts_with('/')) continue;
            ++seen;
            INFO(command << " said " << id);
            REQUIRE(parse_entity_id(id));
            // Straight into the next command. What entity.create made is in the authored world only.
            const char* world = command == "entity.create" ? "authored" : "running";
            const Json found = call("scene.query", R"({"ids":[")" + id + R"("],"world":")" + world + R"("})");
            CHECK_MESSAGE(ok(found), write_json(found));
        }
    };
    // Those with arguments first: among the rest are ones that end the run.
    for (const bool with_args : {true, false})
    for (const CommandSpec& spec : builtin_registry().all()) {
        const auto given = args.find(spec.name);
        if (left_out.contains(spec.name) || (given != args.end()) != with_args) continue;
        const Json answer = call(spec.name, given == args.end() ? "{}" : std::string_view(given->second));
        if (given != args.end()) CHECK_MESSAGE(ok(answer), spec.name << ": " << write_json(answer));
        check(spec.name, answer);
    }
    CHECK(seen > 6);
    REQUIRE_OK(call("sim.reset"));
    REQUIRE_OK(call("sim.step"));

    // And one that was deleted keeps a name that can be asked with.
    const Json hit = call("sim.raycast", R"({"origin":[0,9,0],"direction":[0,-1,0]})");
    const std::string crate = str(hit, "result.entity");
    REQUIRE_OK(call("sim.impulse", R"({"entity":")" + crate + R"(","impulse":[0,1,0]})"));
}

// A square of 10 m at height y, seen from above.
std::string square(const char* name, double y, double x = 0) {
    const auto corner = [&](double cx, double cz) { return std::to_string(x + cx) + "," + std::to_string(y) + "," + std::to_string(cz); };
    return std::string(R"({"name":")") + name + R"(","positions":[)" + corner(-5, -5) + "," + corner(-5, 5) + "," + corner(5, 5) + "," + corner(5, -5) + R"(],"indices":[0,1,2,0,2,3]})";
}

TEST_CASE("a mesh made while the game runs is collided with, replaced in pieces and dropped with the run") {
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    for (const char* piece : {"west", "east"})
        REQUIRE_OK(call("entity.create", std::string(R"({"path":"/)") + piece + R"(","set":{"Transform":{},"MeshRenderer":{"mesh":"runtime:ground/)" + piece + R"("},"Collider":{"shape":"mesh"}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/crate","set":{"Transform":{"position":[0,1,0]},"Collider":{},"RigidBody":{}}})"));
    const auto height = [&](double x, double z = 3) {
        const Json ray = call("sim.raycast", std::string(R"({"origin":[)") + std::to_string(x) + ",9," + std::to_string(z) + R"(],"direction":[0,-1,0]})");
        REQUIRE_OK(ray);
        return at(ray, "result.hit").as_bool() == false ? -1000.0 : 9 - num(ray, "result.distance");
    };

    CHECK_FALSE(ok(call("mesh.set", square("ground/west", 0))));  // nothing runs
    REQUIRE_OK(call("sim.step"));
    const Json made = call("mesh.set", square("ground/west", 0));
    REQUIRE_OK(made);
    CHECK(str(made, "result.mesh") == "runtime:ground/west");
    CHECK(num(made, "result.triangles") == 2);
    REQUIRE_OK(call("mesh.set", square("ground/east", 0, 20)));
    CHECK(height(0) == doctest::Approx(0));
    CHECK(height(20) == doctest::Approx(0));
    REQUIRE_OK(call("sim.step", R"({"ticks":90})"));
    CHECK(num(call("sim.motion", R"({"entity":"/crate"})"), "result.velocity.1") == doctest::Approx(0));
    CHECK(height(0, 0) == doctest::Approx(1).epsilon(0.02));  // the crate on it

    // The ground is lowered under the crate, which rests: it notices. The other piece is as it was.
    REQUIRE_OK(call("mesh.set", square("ground/west", -3)));
    CHECK(height(20) == doctest::Approx(0));
    REQUIRE_OK(call("sim.step", R"({"ticks":120})"));
    CHECK(height(0) == doctest::Approx(-3));
    CHECK(height(0, 0) == doctest::Approx(-2).epsilon(0.02));
    const Json found = call("scene.query", R"({"ids":["/west"],"fields":["bounds"],"world":"running"})");
    REQUIRE_OK(found);
    CHECK_MESSAGE(write_json(found).find("[-5.0,-3.0,-5.0]") != std::string::npos, write_json(found));
    CHECK(num(call("mesh.list"), "result.meshes.1.vertices") == 4);
    CHECK(str(call("mesh.list"), "result.meshes.1.mesh") == "runtime:ground/west");

    CHECK(at(call("mesh.remove", R"({"name":"ground/east"})"), "result.removed").as_bool() == true);
    CHECK(at(call("mesh.remove", R"({"name":"ground/east"})"), "result.removed").as_bool() == false);
    CHECK(height(20) == -1000);

    REQUIRE_OK(call("sim.reset"));
    REQUIRE_OK(call("sim.step"));
    CHECK(at(call("mesh.list"), "result.meshes").as_array()->empty());
    CHECK(height(3) == -1000);
}

TEST_CASE("a mesh that cannot be made says why") {
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("sim.step"));
    const auto told = [&](const std::string& args, const char* words) {
        const Json reply = call("mesh.set", args);
        CHECK_FALSE(ok(reply));
        CHECK_MESSAGE(write_json(reply).find(words) != std::string::npos, write_json(reply));
    };
    const std::string tri = R"("positions":[0,0,0,1,0,0,0,1,0],"indices":[0,1,2])";
    told(R"({"name":"a b",)" + tri + "}", "a mesh's name");
    told(R"({"name":"a","positions":[0,0,0,1,0,0,0,1,0],"indices":[0,1,3]})", "the vertices are 0 to 2");
    told(R"({"name":"a","positions":[0,0,0,1,0],"indices":[0,1,2]})", "not 3 to a vertex");
    told(R"({"name":"a","positions":[0,0,0,1,0,0,0,1,0],"indices":[0,1]})", "three to a triangle");
    told(R"({"name":"a",)" + tri + R"(,"uvs":[0,0]})", "3 vertices need 6");
    told(R"({"name":"a",)" + tri + R"(,"groups":[{"count":6}]})", "3 are left");
    told(R"({"name":"a","positions":[1e300,0,0,1,0,0,0,1,0],"indices":[0,1,2]})", "too large");
    REQUIRE_OK(call("mesh.set", R"({"name":"a",)" + tri + R"(,"uvs":[0,0,1,0,0,1],"normals":[0,0,1,0,0,1,0,0,1],"colors":[1,0,0,1,0,1,0,1,0,0,1,1],"groups":[{"count":3}]})"));
}

}  // namespace
