#include <format>
#include <fstream>
#include <iterator>
#include <tuple>

#include "aether/nexus/registry.h"
#include "aether/scene/serialize.h"
#include "harness.h"

using namespace test;

namespace {
std::string saved(const Engine& engine) { return scene::save_scene(engine.authored()).value(); }
// The scene text without next_id, which moves even when a batch fails.
std::string content(const Engine& engine) {
    const std::string text = saved(engine);
    return text.substr(text.find("\"entities\""));
}
}  // namespace

TEST_CASE("every command has generated help and schemas") {
    for (const CommandSpec& spec : builtin_registry().all()) {
        CHECK(!spec.doc.empty());
        CHECK(spec.handler);
        CHECK(str(describe_command(spec), "args.type") == "object");
        CHECK(command_help(spec).find(spec.name) != std::string::npos);
    }
    Engine engine;
    Caller call{engine};
    CHECK(num(call("describe", R"({"command":"scene.query"})"), "result.args.properties.limit.maximum") == 200);
    CHECK(num(call("describe", R"({"component":"Material"})"), "result.fields.2.max") == 1);
    CHECK(str(call("nope"), "error.code") == "unknown_command");
    CHECK(str(call("scene.query", R"({"limit":201})"), "error.code") == "limit_exceeded");
    CHECK(str(call("scene.query", R"({"limt":1})"), "error.path") == "limt");
    CHECK(str(call("status", "{}", R"({"extra":1})"), "error.path") == "extra");
    CHECK(str(call("status", "{}", R"({"dry_run":true})"), "error.path") == "dry_run");
}

TEST_CASE("a batch builds a scene with aliases, scatter and duplicate") {
    Engine engine;
    Caller call{engine};
    const Json built = call("scene.apply", R"({"ops":[
      {"op":"create","as":"$inn","path":"/village/inn","set":{"Transform":{"position":[10,0,0]}}},
      {"op":"create","parent":"$inn","path":"lantern","set":{"PointLight":{"lumens":800,"color":{"srgb":"#ffb070"}}}},
      {"op":"scatter","set":{"Material":{}},"area":{"center":[0,0,0],"radius":80},"count":400,"seed":7,
       "name":"pine","parent":"/village","random_yaw":true,"scale_range":[0.8,1.2]},
      {"op":"duplicate","entity":"$inn","as":"$inn2","set":{"Transform":{"position":[-10,0,0]}}}
    ]})");
    REQUIRE_OK(built);
    // village, inn, lantern, 400 pines, the copy and its lantern
    CHECK(num(built, "result.created_total") == 405);
    CHECK(num(built, "affected_total") == 405);
    CHECK(at(built, "affected").as_array()->size() == 405);
    CHECK(num(call("scene.query", R"({"name":"pine_*","count_only":true})"), "result.total") == 400);
    CHECK(num(call("scene.query", R"({"path_prefix":"/village/inn","count_only":true})"), "result.total") == 2);
    CHECK(str(call("scene.query", R"({"ids":["/village/inn_2/lantern"]})"), "result.entities.0.path") ==
          "/village/inn_2/lantern");
    const Json lit = call("scene.query", R"({"with":["PointLight"],"fields":["PointLight.lumens","world_position"],
        "region":{"center":[10,0,0],"radius":1},"where":[{"field":"PointLight.lumens","op":"ge","value":800}]})");
    CHECK(num(lit, "result.total") == 1);
    CHECK(num(lit, "result.entities.0.world_position.0") == doctest::Approx(10));
    CHECK(num(lit, "result.entities.0.components.PointLight.lumens") == 800);

    // Paging visits everything once.
    std::size_t seen = 0;
    std::string after;
    for (int page = 0; page < 10; ++page) {
        const Json r = call("scene.query", after.empty() ? std::string(R"({"name":"pine_*","limit":150})")
                                                         : R"({"name":"pine_*","limit":150,"after":")" + after + "\"}");
        seen += at(r, "result.entities").as_array()->size();
        after = str(r, "result.next_after");
        if (after.empty()) break;
    }
    CHECK(seen == 400);

    // The same seed places the same way.
    Engine other;
    Caller again{other};
    REQUIRE_OK(again("scene.apply", R"({"ops":[{"op":"scatter","set":{},"count":5,"seed":7,"name":"p",
        "area":{"center":[0,0,0],"radius":80}}]})"));
    REQUIRE_OK(call("scene.apply", R"({"ops":[{"op":"scatter","set":{},"count":5,"seed":7,"name":"q",
        "area":{"center":[0,0,0],"radius":80}}]})"));
    CHECK(write_json(at(again("scene.query", R"({"name":"p_1","fields":["Transform.position"]})"),
                        "result.entities.0.components")) ==
          write_json(at(call("scene.query", R"({"name":"q_1","fields":["Transform.position"]})"),
                        "result.entities.0.components")));
}

TEST_CASE("acceptance 2: one invalid operation changes nothing and reports its path") {
    Engine engine;
    Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/a"})"));
    const std::string before = content(engine);
    const auto revision = engine.authored().revision();
    const Json failed = call("scene.apply", R"({"ops":[
        {"op":"create","path":"/b"},
        {"op":"patch","entity":"/a","patch":{"PointLight":{}}},
        {"op":"destroy","entity":"/a"},
        {"op":"create","path":"/c","set":{"Material":{"roughness":1.7}}}]})");
    CHECK(str(failed, "error.code") == "invalid_value");
    CHECK(str(failed, "error.path") == "ops[3].set.Material.roughness");
    CHECK(num(failed, "error.got") == doctest::Approx(1.7));
    CHECK(content(engine) == before);
    CHECK(engine.authored().revision() == revision);

    // Several errors come together.
    const Json several = call("scene.apply", R"({"ops":[
        {"op":"create","as":"$x","set":{"Bogus":{}}},
        {"op":"set","entity":"$x","set":{}},
        {"op":"set","entity":"/missing","set":{"Camera":{"fov_y":9}}},
        {"op":"fly"}]})");
    const Json errors = at(several, "error.errors");
    REQUIRE(errors.as_array());
    CHECK(errors.as_array()->size() == 4);
    CHECK(str(several, "error.errors.0.path") == "ops[0].set.Bogus");
    CHECK(str(several, "error.errors.1.path") == "ops[2].entity");
    CHECK(str(several, "error.errors.2.path") == "ops[2].set.Camera.fov_y");
    CHECK(str(several, "error.errors.3.path") == "ops[3].op");
    CHECK(str(call("entity.set", R"({"entity":"/a","set":{"Material":{"roughness":2}}})"), "error.path") ==
          "set.Material.roughness");
}

TEST_CASE("dry run reports and changes nothing") {
    Engine engine;
    Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/a"})"));
    const std::string before = content(engine);
    const Json dry = call("scene.apply", R"({"ops":[{"op":"destroy","entity":"/a"},{"op":"create","path":"/b"}]})",
                          R"({"dry_run":true})");
    REQUIRE_OK(dry);
    CHECK(num(dry, "result.would_change") == 2);
    CHECK(content(engine) == before);
    REQUIRE_OK(call("entity.create", R"({"path":"/b"})"));  // the dry run left no trace in the scratch world
}

TEST_CASE("entity commands: patch, remove, reparent, destroy") {
    Engine engine;
    Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/a","set":{"Transform":{"position":[1,2,3]}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/p","set":{"Transform":{"position":[10,0,0],"scale":[2,2,2],
        "rotation":{"deg":[0,90,0]}}}})"));
    REQUIRE_OK(call("entity.reparent", R"({"entity":"/a","parent":"/p","keep":"world"})"));
    const Json a = call("scene.query", R"({"ids":["/p/a"],"fields":["world_position"]})");
    CHECK(num(a, "result.entities.0.world_position.0") == doctest::Approx(1));
    CHECK(num(a, "result.entities.0.world_position.1") == doctest::Approx(2));
    CHECK(num(a, "result.entities.0.world_position.2") == doctest::Approx(3));
    REQUIRE_OK(call("entity.patch", R"({"entity":"/p/a","patch":{"Material":{"metallic":1}}})"));
    REQUIRE_OK(call("entity.remove", R"({"entity":"/p/a","components":["Material"]})"));
    CHECK(str(call("entity.remove", R"({"entity":"/p/a","components":["Material"]})"), "error.path") ==
          "components[0]");
    CHECK(str(call("entity.reparent", R"({"entity":"/p","parent":"/p/a"})"), "error.code") == "invalid_value");
    const Json gone = call("entity.destroy", R"({"entity":"/p"})");
    CHECK(num(gone, "result.destroyed") == 2);
    CHECK(engine.authored().size() == 0);
    CHECK(str(call("entity.create", R"({"path":"/x//y"})"), "error.path") == "path");
}

TEST_CASE("acceptance 3: two sessions, same component conflicts, different components both commit") {
    Engine engine;
    Caller alice{engine, 1}, bob{engine, 2};
    REQUIRE_OK(alice("session.open", R"({"name":"alice"})"));
    REQUIRE_OK(bob("session.open", R"({"name":"bob"})"));
    REQUIRE_OK(alice("entity.create", R"({"path":"/lamp","set":{"PointLight":{"lumens":100}}})"));
    const auto txn = [](const Caller& c) { return R"({"txn":")" + str(c("txn.begin"), "result.txn") + "\"}"; };
    const auto commit = [](const Caller& c, const std::string& extra) {
        return c("txn.commit", R"({"txn":")" + str(J(extra), "txn") + "\"}");
    };

    // Different components.
    std::string a = txn(alice), b = txn(bob);
    REQUIRE_OK(alice("entity.patch", R"({"entity":"/lamp","patch":{"PointLight":{"lumens":200}}})", a));
    REQUIRE_OK(bob("entity.patch", R"({"entity":"/lamp","patch":{"Transform":{"position":[0,3,0]}}})", b));
    // Private until committed.
    CHECK(num(alice("scene.query", R"({"ids":["/lamp"],"fields":["PointLight.lumens"]})"),
              "result.entities.0.components.PointLight.lumens") == 100);
    CHECK(num(alice("scene.query", R"({"ids":["/lamp"],"fields":["PointLight.lumens"]})", a),
              "result.entities.0.components.PointLight.lumens") == 200);
    REQUIRE_OK(commit(alice, a));
    REQUIRE_OK(commit(bob, b));
    const Json both = alice("scene.query", R"({"ids":["/lamp"],"fields":["PointLight.lumens","Transform.position"]})");
    CHECK(num(both, "result.entities.0.components.PointLight.lumens") == 200);
    CHECK(num(both, "result.entities.0.components.Transform.position.1") == 3);

    // The same component.
    a = txn(alice);
    b = txn(bob);
    REQUIRE_OK(alice("entity.patch", R"({"entity":"/lamp","patch":{"PointLight":{"lumens":300}}})", a));
    REQUIRE_OK(bob("entity.patch", R"({"entity":"/lamp","patch":{"PointLight":{"lumens":400}}})", b));
    REQUIRE_OK(commit(alice, a));
    const Json conflict = commit(bob, b);
    CHECK(str(conflict, "error.code") == "conflict");
    CHECK(str(conflict, "error.got.component") == "PointLight");
    CHECK(str(conflict, "error.got.session") == "alice");
    CHECK(num(conflict, "error.got.base.lumens") == 200);
    CHECK(num(conflict, "error.got.current.lumens") == 300);
    CHECK(num(conflict, "error.got.proposed.lumens") == 400);
    CHECK(str(commit(bob, b), "error.code") == "not_found");  // the transaction is closed

    // A read protects too.
    b = txn(bob);
    REQUIRE_OK(bob("scene.query", R"({"ids":["/lamp"],"fields":["PointLight"]})", b));
    REQUIRE_OK(bob("entity.create", R"({"path":"/note"})", b));
    REQUIRE_OK(alice("entity.patch", R"({"entity":"/lamp","patch":{"PointLight":{"lumens":1}}})"));
    CHECK(str(commit(bob, b), "error.code") == "conflict");
    CHECK(!engine.authored().find_path("/note"));

    // A transaction belongs to its session.
    a = txn(alice);
    CHECK(str(bob("entity.create", "{}", a), "error.code") == "permission_denied");
}

TEST_CASE("structural conflicts") {
    Engine engine;
    Caller alice{engine, 1}, bob{engine, 2};
    REQUIRE_OK(alice("scene.apply", R"({"ops":[{"op":"create","path":"/a"},{"op":"create","path":"/b"}]})"));
    const auto begin = [&] { return str(alice("txn.begin"), "result.txn"); };
    const auto in = [](const std::string& t) { return R"({"txn":")" + t + "\"}"; };
    const auto commit = [&](const std::string& t) { return alice("txn.commit", R"({"txn":")" + t + "\"}"); };

    // Attaching to an entity someone else destroyed.
    std::string t = begin();
    REQUIRE_OK(alice("entity.create", R"({"parent":"/a","path":"child"})", in(t)));
    REQUIRE_OK(bob("entity.destroy", R"({"entity":"/a"})"));
    Json r = commit(t);
    CHECK(str(r, "error.code") == "conflict");
    CHECK(str(r, "error.got.session") == "client-2");

    // Destroying something that has since gained a child.
    t = begin();
    REQUIRE_OK(alice("entity.destroy", R"({"entity":"/b"})", in(t)));
    REQUIRE_OK(bob("entity.create", R"({"path":"/b/kid"})"));
    CHECK(str(commit(t), "error.code") == "conflict");
    CHECK(engine.authored().find_path("/b/kid"));

    // Two siblings given the same name.
    t = begin();
    REQUIRE_OK(alice("entity.create", R"({"path":"/same"})", in(t)));
    REQUIRE_OK(bob("entity.create", R"({"path":"/same"})"));
    CHECK(str(commit(t), "error.code") == "conflict");

    // Moves that would form a cycle together.
    REQUIRE_OK(alice("scene.apply", R"({"ops":[{"op":"create","path":"/x"},{"op":"create","path":"/y"}]})"));
    t = begin();
    REQUIRE_OK(alice("entity.reparent", R"({"entity":"/x","parent":"/y"})", in(t)));
    REQUIRE_OK(bob("entity.reparent", R"({"entity":"/y","parent":"/x"})"));
    CHECK(str(commit(t), "error.code") == "conflict");

    // A failed call inside a transaction leaves it usable, without false conflicts.
    t = begin();
    CHECK(!ok(alice("scene.apply", R"({"ops":[{"op":"patch","entity":"/x","patch":{"Material":{}}},
        {"op":"destroy","entity":"/nothing"}]})", in(t))));
    REQUIRE_OK(alice("entity.patch", R"({"entity":"/x","patch":{"Material":{"metallic":1}}})", in(t)));
    REQUIRE_OK(commit(t));
}

TEST_CASE("history, undo, redo and snapshots") {
    Engine engine;
    Caller alice{engine, 1}, bob{engine, 2};
    REQUIRE_OK(alice("session.open", R"({"name":"alice"})"));
    REQUIRE_OK(bob("session.open", R"({"name":"bob"})"));
    REQUIRE_OK(alice("scene.apply", R"({"ops":[{"op":"create","path":"/room/lamp","set":{"PointLight":{}}}],
                                        "label":"build"})"));
    const std::string built = content(engine);
    REQUIRE_OK(alice("snapshot.create", R"({"name":"v1"})"));
    REQUIRE_OK(alice("entity.destroy", R"({"entity":"/room"})"));
    REQUIRE_OK(alice("txn.undo"));
    CHECK(content(engine) == built);
    REQUIRE_OK(alice("txn.redo"));
    CHECK(engine.authored().size() == 0);
    REQUIRE_OK(alice("txn.undo"));
    CHECK(content(engine) == built);

    // Undo refuses to overwrite somebody else's later change.
    REQUIRE_OK(alice("entity.patch", R"({"entity":"/room/lamp","patch":{"PointLight":{"lumens":5}}})"));
    REQUIRE_OK(bob("entity.patch", R"({"entity":"/room/lamp","patch":{"PointLight":{"lumens":6}}})"));
    const Json refused = alice("txn.undo");
    CHECK(str(refused, "error.code") == "conflict");
    CHECK(str(refused, "error.got.session") == "bob");
    CHECK(str(bob("txn.undo"), "result.by") == "bob");
    REQUIRE_OK(alice("txn.undo"));
    CHECK(content(engine) == built);

    const Json history = alice("txn.history", R"({"limit":100})");
    CHECK(str(history, "result.entries.0.kind") == "undo");
    CHECK(num(history, "result.entries.0.entry") > num(history, "result.entries.1.entry"));

    REQUIRE_OK(alice("entity.create", R"({"path":"/room/chair"})"));
    CHECK(str(alice("txn.redo"), "error.code") == "not_found");  // a new change ends the redo chain
    const Json diff = alice("snapshot.diff", R"({"from":"v1"})");
    CHECK(num(diff, "result.added_total") == 1);
    REQUIRE_OK(alice("snapshot.restore", R"({"name":"v1"})"));
    CHECK(content(engine) == built);
    REQUIRE_OK(alice("txn.undo"));
    CHECK(engine.authored().find_path("/room/chair"));
}

TEST_CASE("session scopes") {
    Engine engine;
    Caller owner{engine, 1}, village{engine, 2};
    REQUIRE_OK(owner("entity.create", R"({"path":"/castle"})"));
    REQUIRE_OK(village("session.open", R"({"name":"v","scopes":["scene.write:/village/**"]})"));
    REQUIRE_OK(village("entity.create", R"({"path":"/village/hut"})"));
    CHECK(str(village("entity.create", R"({"path":"/other"})"), "error.code") == "permission_denied");
    CHECK(str(village("entity.destroy", R"({"entity":"/castle"})"), "error.code") == "permission_denied");
    CHECK(str(village("entity.reparent", R"({"entity":"/village/hut","parent":"/castle"})"), "error.code") ==
          "permission_denied");
    CHECK(str(village("entity.patch", R"({"entity":"/village","patch":{"Name":{"value":"town"}}})"), "error.code") ==
          "permission_denied");
    CHECK(str(village("scene.new", R"({"discard":true})"), "error.code") == "permission_denied");
    CHECK(str(village("sim.play"), "error.code") == "permission_denied");
    CHECK(str(village("status", "{}", R"({"session":"root"})"), "error.code") == "permission_denied");
    CHECK(str(village("session.open", R"({"name":"w"})"), "error.code") == "permission_denied");
    const std::string t = str(village("txn.begin"), "result.txn");
    CHECK(str(village("entity.create", R"({"path":"/nope"})", R"({"txn":")" + t + "\"}"), "error.code") ==
          "permission_denied");
    REQUIRE_OK(village("txn.commit", R"({"txn":")" + t + "\"}"));
    CHECK(!engine.authored().find_path("/nope"));
    CHECK(engine.authored().find_path("/castle"));
}

TEST_CASE("transactions expire and roll back on disconnect") {
    Engine engine({.max_transactions = 2, .txn_timeout = std::chrono::seconds(5)});
    Caller call{engine, 7};
    const std::string t = str(call("txn.begin"), "result.txn");
    REQUIRE(engine.next_wakeup());
    engine.advance(std::chrono::steady_clock::now() + std::chrono::seconds(10));
    const Json r = call("txn.commit", R"({"txn":")" + t + "\"}");
    CHECK(str(r, "error.message").find("expired") != std::string::npos);

    REQUIRE_OK(call("txn.begin"));
    REQUIRE_OK(call("txn.begin"));
    CHECK(str(call("txn.begin"), "error.code") == "limit_exceeded");
    engine.disconnect(7);
    CHECK(at(Caller{engine, 8}("status"), "result.open_transactions").as_array()->empty());
}

TEST_CASE("cancellation and limits roll back") {
    Engine engine({.max_batch_ops = 1000});
    Caller call{engine};
    std::atomic<bool> cancelled = true;
    Json r = engine.handle(1, envelope("entity.create", "{}"), &cancelled);
    CHECK(str(r, "error.code") == "cancelled");
    r = call("scene.apply", R"({"ops":[{"op":"scatter","set":{},"count":5000,"area":{"center":[0,0,0],"radius":1}}]})");
    CHECK(str(r, "error.code") == "limit_exceeded");
    CHECK(str(r, "error.path") == "ops[0].count");
    CHECK(engine.authored().size() == 0);
    r = call("scene.apply", R"({"ops":[{"op":"create","path":"/a"},
        {"op":"scatter","set":{},"count":900,"area":{"center":[0,0,0],"radius":1}}]})", R"({"timeout_ms":0})");
    CHECK(str(r, "error.code") == "timeout");
    CHECK(engine.authored().size() == 0);
}

TEST_CASE("commands are refused off the owning thread") {
    Engine engine;
    Json r;
    std::thread([&] { r = engine.handle(1, envelope("status", "{}")); }).join();
    CHECK(str(r, "error.code") == "internal");
}

namespace {
// Test-only simulation: entities named "faller" drop one metre per tick.
class Gravity final : public SimSystem {
public:
    std::string_view name() const override { return "test.gravity"; }
    void tick(SimContext& context) override {
        const scene::ComponentType name_type = scene::ComponentType::name;
        for (const EntityId id : context.world().query({&name_type, 1})) {
            if (context.world().get<scene::Name>(id)->value != "faller") continue;
            scene::Transform t = *context.world().get<scene::Transform>(id);
            t.position.y -= 1;
            REQUIRE(context.set(id, t));
        }
    }
};
}  // namespace

TEST_CASE("simulation runs a fork, forwards edits and keeps chosen values") {
    Engine engine;
    engine.add_system(std::make_unique<Gravity>());
    Caller call{engine};
    REQUIRE_OK(call("scene.apply", R"({"ops":[{"op":"create","path":"/faller"},{"op":"create","path":"/still"}]})"));
    const std::string before = content(engine);
    CHECK(str(call("sim.pause"), "error.code") == "invalid_value");
    CHECK(num(call("sim.step", R"({"ticks":3})"), "result.tick") == 3);
    const auto y = [&](const char* path, const char* world) {
        return num(call("scene.query", std::string(R"({"ids":[")") + path + R"("],"fields":["Transform.position"],
                        "world":")" + world + "\"}"),
                   "result.entities.0.components.Transform.position.1");
    };
    CHECK(y("/faller", "running") == -3);
    CHECK(y("/faller", "authored") == 0);
    CHECK(content(engine) == before);

    // Edits made during play reach the running world, except what simulation drives.
    const Json edit = call("scene.apply", R"({"ops":[
        {"op":"patch","entity":"/faller","patch":{"Transform":{"position":[0,100,0]},"Material":{"metallic":1}}},
        {"op":"patch","entity":"/still","patch":{"Transform":{"position":[0,5,0]}}},
        {"op":"create","path":"/new"}]})");
    REQUIRE_OK(edit);
    CHECK(num(edit, "result.running.not_forwarded_total") == 1);
    CHECK(str(edit, "result.running.not_forwarded.0.component") == "Transform");
    CHECK(y("/faller", "running") == -3);
    CHECK(y("/still", "running") == 5);
    CHECK(num(call("scene.query", R"({"ids":["/faller"],"with":["Material"],"world":"running"})"), "result.total") == 1);
    CHECK(num(call("scene.query", R"({"ids":["/new"],"world":"running"})"), "result.total") == 1);

    // sim.keep copies back as an undoable commit.
    REQUIRE_OK(call("sim.step"));
    REQUIRE_OK(call("sim.keep", R"({"entities":["/faller"],"components":["Transform"]})"));
    CHECK(y("/faller", "authored") == -4);
    REQUIRE_OK(call("txn.undo"));
    CHECK(y("/faller", "authored") == 100);

    REQUIRE_OK(call("sim.reset"));
    CHECK(!engine.running());
    CHECK(str(call("scene.query", R"({"world":"running"})"), "error.code") == "not_found");

    // Playing advances with the clock.
    REQUIRE_OK(call("sim.play"));
    engine.advance(std::chrono::steady_clock::now() + std::chrono::milliseconds(40));
    CHECK(num(call("sim.pause"), "result.tick") >= 2);
}

TEST_CASE("scene files stay inside the project and unsaved work is protected") {
    TempDir dir;
    Engine engine({.project = dir.path});
    Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/a","set":{"Camera":{"active":true}}})"));
    CHECK(str(call("scene.new"), "error.code") == "conflict");
    CHECK(str(call("scene.save"), "error.path") == "path");
    CHECK(str(call("scene.save", R"({"path":"../out.scene"})"), "error.code") == "permission_denied");
    REQUIRE_OK(call("scene.save", R"({"path":"levels/a.scene"})"));
    CHECK(!at(call("status"), "result.scene.dirty").as_bool().value());
    const Json revision = at(call("status"), "revision");
    REQUIRE_OK(call("scene.new"));
    CHECK(num(call("status"), "revision") > revision.as_number().value());
    REQUIRE_OK(call("scene.load", R"({"path":"levels/a.scene"})"));
    CHECK(engine.authored().find_path("/a"));
    CHECK(str(call("txn.undo"), "error.code") == "not_found");
    const Json valid = call("scene.validate");
    CHECK(str(valid, "warnings.0") == "the scene has no lights");
    std::ofstream(dir.path / "bad.scene") << "{}";
    CHECK(!at(call("scene.validate", R"({"path":"bad.scene"})"), "result.valid").as_bool().value());
    CHECK(str(call("scene.load", R"({"path":"bad.scene"})"), "error.path") == "format");
    CHECK(engine.authored().find_path("/a"));
    REQUIRE_OK(call("log.query", R"({"contains":"failed"})"));
}

TEST_CASE("a scene file holds what differs from the defaults, and every answer all fields") {
    TempDir dir;
    Engine engine({.project = dir.path});
    Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/lamp","set":{"PointLight":{"lumens":750},"Material":{}}})"));
    REQUIRE_OK(call("scene.save", R"({"path":"a.scene"})"));
    const auto text = [&] {
        std::ifstream in(dir.path / "a.scene", std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const std::string first = text();
    CHECK_MESSAGE(first.contains(R"("components":{"Name":{"value":"lamp"},"Transform":{},"Material":{},"PointLight":{"lumens":750.0}})"), first);
    REQUIRE_OK(call("scene.load", R"({"path":"a.scene"})"));
    const std::size_t lamp = scene::find_component("PointLight")->fields.size(), material = scene::find_component("Material")->fields.size();
    const Json asked = call("scene.query", R"({"ids":["/lamp"],"fields":["PointLight","Material"]})");
    CHECK(at(asked, "result.entities.0.components.PointLight").as_object()->size() == lamp);
    CHECK(at(asked, "result.entities.0.components.Material").as_object()->size() == material);
    REQUIRE_OK(call("snapshot.create", R"({"name":"before"})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/other","set":{"PointLight":{}}})"));
    const Json changed = call("snapshot.diff", R"({"from":"before"})");
    CHECK_MESSAGE(at(changed, "result.diff.added.0.components.PointLight").as_object()->size() == lamp, write_json(changed));
    // Set back to the default, a value is nobody's choice any more. The same scene is the same file.
    REQUIRE_OK(call("entity.destroy", R"({"entity":"/other"})"));
    REQUIRE_OK(call("entity.patch", R"({"entity":"/lamp","patch":{"PointLight":{"lumens":800}}})"));
    REQUIRE_OK(call("scene.save"));
    CHECK(text().contains(R"("PointLight":{}})"));
    REQUIRE_OK(call("entity.patch", R"({"entity":"/lamp","patch":{"PointLight":{"lumens":750}}})"));
    REQUIRE_OK(call("scene.save"));
    CHECK(text().substr(text().find("\"entities\"")) == first.substr(first.find("\"entities\"")));
}

TEST_CASE("a new scene is empty, or has a floor, a sun and a camera as they come") {
    TempDir dir;
    Engine engine({.project = dir.path});
    Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/a"})"));
    const EntityId old = *engine.authored().find_path("/a");
    REQUIRE_OK(call("scene.new", R"({"content":"default","discard":true})"));
    CHECK(engine.authored().size() == 3);
    CHECK(!at(call("status"), "result.scene.dirty").as_bool().value());
    const Json valid = call("scene.validate");
    CHECK((valid.find("warnings") == nullptr || valid.find("warnings")->as_array()->empty()));
    CHECK(at(valid, "result").find("hints") == nullptr);
    for (const char* path : {"/sun", "/floor", "/camera"}) {
        const auto id = engine.authored().find_path(path);
        REQUIRE(id);
        CHECK(*id > old);  // IDs never repeat
    }
    CHECK(*engine.authored().get<scene::DirectionalLight>(*engine.authored().find_path("/sun")) == scene::DirectionalLight{});
    CHECK_FALSE(engine.authored().get<scene::Camera>(*engine.authored().find_path("/camera"))->manual_exposure);
    // A tinted sun tints the sky that it makes, but not one of a given brightness.
    REQUIRE_OK(call("entity.patch", R"({"entity":"/sun","patch":{"DirectionalLight":{"color":{"srgb":"#fff1de"}}}})"));
    CHECK(str(call("scene.validate"), "result.hints.0").find("tint") != std::string::npos);
    CHECK((call("scene.validate").find("warnings") == nullptr || call("scene.validate").find("warnings")->as_array()->empty()));
    REQUIRE_OK(call("entity.create", R"({"path":"/sky","set":{"SkyLight":{"nits":100}}})"));
    CHECK(at(call("scene.validate"), "result").find("hints") == nullptr);
    // Its floor has tiles and the colour and gloss of Unreal's, or is of one grey for measurements. Nothing else differs.
    const auto parts = [&](const char* content) {
        REQUIRE_OK(call("scene.new", std::format(R"({{"content":"{}","discard":true}})", content)));
        CHECK(engine.authored().size() == 3);
        const auto part = [&]<class T>(const char* path, T) { return *engine.authored().get<T>(*engine.authored().find_path(path)); };
        return std::tuple(part("/floor", scene::Material{}), part("/floor", scene::Transform{}), part("/floor", scene::MeshRenderer{}),
                          part("/sun", scene::DirectionalLight{}), part("/sun", scene::Transform{}), part("/camera", scene::Camera{}), part("/camera", scene::Transform{}));
    };
    auto tiled = parts("default");
    const auto plain = parts("plain");
    CHECK(std::get<0>(tiled).base_color_texture == "asset:tiles");
    CHECK(std::get<0>(plain).base_color_texture.empty());
    CHECK(std::get<0>(plain).base_color == Vec3{0.18f, 0.18f, 0.18f});
    CHECK(std::get<0>(tiled).base_color == Vec3{0.21f, 0.21f, 0.21f});
    CHECK(std::get<0>(tiled).roughness == 0.565f);
    CHECK(std::get<0>(plain).roughness == 0.8f);
    std::get<0>(tiled) = std::get<0>(plain);
    CHECK((tiled == plain));
    REQUIRE_OK(call("scene.new", R"({"discard":true})"));
    CHECK(engine.authored().size() == 0);
    CHECK(str(call("scene.new", R"({"content":"other"})"), "error.path") == "content");
}

TEST_CASE("a project without scenes opens the default scene, any other stays as it is") {
    TempDir dir;
    {
        Engine engine({.project = dir.path});
        Caller call{engine};
        engine.enable_recovery();
        engine.open_default_scene();
        CHECK(engine.authored().size() == 3);
        CHECK_FALSE(at(call("status"), "result.scene.dirty").as_bool().value());
        // Creating what is there says what to do instead.
        const Json reply = call("entity.create", R"({"path":"/sun","set":{"DirectionalLight":{}}})");
        CHECK(str(reply, "error.path") == "path");
        CHECK(str(reply, "error.hint").contains("entity.set"));
        CHECK(str(reply, "error.hint").contains("--empty"));
        REQUIRE_OK(call("entity.create", R"({"path":"/house"})"));
        CHECK_FALSE(str(call("entity.create", R"({"path":"/house"})"), "error.hint").contains("--empty"));
        engine.shutdown();  // keeps the unsaved work
    }
    {
        Engine engine({.project = dir.path});
        engine.enable_recovery();
        CHECK(engine.authored().size() == 4);
        engine.open_default_scene();
        CHECK(engine.authored().size() == 4);
        Caller call{engine};
        REQUIRE_OK(call("scene.new", R"({"discard":true})"));
        REQUIRE_OK(call("scene.save", R"({"path":"levels/first"})"));
        engine.shutdown();
    }
    Engine engine({.project = dir.path});
    engine.enable_recovery();
    engine.open_default_scene();
    CHECK(engine.authored().size() == 0);  // there is a scene to load
}

TEST_CASE("the entity limit is reported before any work, and echoes stay small") {
    Engine engine({.max_entities = 10});
    Caller call{engine};
    Json r = call("scene.apply", R"({"ops":[{"op":"scatter","set":{},"count":11,"area":{"center":[0,0,0],"radius":1}}]})");
    CHECK(str(r, "error.code") == "limit_exceeded");
    CHECK(str(r, "error.path") == "ops[0].count");
    REQUIRE_OK(call("scene.apply", R"({"ops":[{"op":"scatter","set":{},"count":9,"name":"n","area":{"center":[0,0,0],"radius":1}}]})"));
    REQUIRE_OK(call("entity.duplicate", R"({"entity":"/n_1"})"));
    CHECK(str(call("entity.duplicate", R"({"entity":"/n_1"})"), "error.code") == "limit_exceeded");
    CHECK(str(call("entity.create"), "error.code") == "limit_exceeded");
    CHECK(engine.authored().size() == 10);
    // Room made earlier in the same batch counts.
    REQUIRE_OK(call("scene.apply", R"({"ops":[{"op":"destroy","entity":"/n_1"},{"op":"create"}]})"));

    const std::string long_text(100'000, 'x');
    CHECK(write_json(call("scene.query", "{}", R"({"txn":")" + long_text + "\"}")).size() < 2000);
    CHECK(write_json(call(long_text)).size() < 2000);
    CHECK(str(call("txn.begin", R"({"label":")" + long_text + "\"}"), "error.path") == "label");
    CHECK(write_json(call("status", "{}", R"({"id":")" + long_text + "\"}")).size() < 2000);
}

TEST_CASE("an unusable name for copies is refused at once") {
    Engine engine;
    Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/a"})"));
    for (const char* args : {R"({"entity":"/a","name":"x/y"})", R"({"entity":"/a","name":""})",
                             R"({"entity":"/a","name":".."})"}) {
        const Json r = call("entity.duplicate", args);
        CHECK(str(r, "error.code") == "invalid_value");
        CHECK(str(r, "error.path") == "name");
    }
    const Json r = call("scene.apply",
                        R"({"ops":[{"op":"scatter","set":{},"count":2,"name":"x/y","area":{"center":[0,0,0],"radius":1}}]})");
    CHECK(str(r, "error.path") == "ops[0].name");
    // Long names are cut between characters, not inside one.
    std::string name;
    for (int i = 0; i < 127; ++i) name += "\xc3\xa9";
    REQUIRE_OK(call("scene.apply", R"({"ops":[{"op":"scatter","set":{},"count":2,"name":")" + name +
                                       R"(","area":{"center":[0,0,0],"radius":1}}]})"));
}
