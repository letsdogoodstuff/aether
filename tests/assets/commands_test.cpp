// assets.* through the engine, as a client drives them: commands, then advance() as the server's loop does.

#include <chrono>
#include <thread>

#include "aether/nexus/engine.h"
#include "aether/nexus/registry.h"
#include "gltf_builder.h"

using namespace aether;
using namespace std::chrono_literals;
using test::json;
using test::ok;

namespace {

std::string lamp() {
    test::Gltf g;
    g.add("materials", json(R"({"name":"brass","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})"));
    Json image = Json::make_object();
    image.set("uri", "data:image/png;base64," + test::base64(test::png(16, 16, std::vector<std::uint8_t>(1024, 90))));
    g.add("images", image);
    g.add("textures", json(R"({"source":0})"));
    test::add_grid(g, test::grid(4), 0);
    return g.glb();
}

struct Client {
    nexus::Engine& engine;
    std::uint64_t connection = 1;

    Json operator()(std::string_view cmd, const std::string& args = "{}", std::string_view extra = "{}") const {
        Json envelope = json(std::string(extra));
        envelope.set("cmd", cmd).set("args", json(args));
        return engine.handle(connection, envelope);
    }
};

const Json& field(const Json& value, std::initializer_list<std::string_view> path) {
    static const Json none;
    const Json* at = &value;
    for (const auto key : path) {
        at = at->find(key);
        if (!at) return none;
    }
    return *at;
}
std::string text(const Json& value, std::initializer_list<std::string_view> path) {
    const Json& v = field(value, path);
    return v.as_string() ? *v.as_string() : std::string();
}
double number(const Json& value, std::initializer_list<std::string_view> path) {
    return field(value, path).as_number().value_or(-1);
}
bool succeeded(const Json& response) { return field(response, {"ok"}).as_bool().value_or(false); }

// Ticks until no import or encode is outstanding.
void settle(const Client& call) {
    for (int i = 0; i < 2000; ++i) {
        call.engine.advance(std::chrono::steady_clock::now());
        const Json status = call("status");
        if (number(status, {"result", "assets", "pending"}) == 0 && number(status, {"result", "assets", "encoding"}) == 0) return;
        std::this_thread::sleep_for(5ms);
    }
    FAIL("imports did not finish");
}

}  // namespace

TEST_CASE("assets are imported in the background, listed, placed and undone") {
    test::TempDir dir;
    dir.write("models/lamp.glb", lamp());
    dir.write("broken.glb", "glTF....");
    nexus::Engine engine({.project = dir.path});
    const Client call{engine};

    CHECK(number(call("status"), {"result", "assets", "registered"}) == 0);
    const Json started = call("assets.import", R"({"path":"models/lamp.glb"})");
    REQUIRE(succeeded(started));
    const std::string id = text(started, {"result", "id"});
    CHECK(text(started, {"result", "status"}) == "pending");
    // Nothing is swapped in until the tick, and placing it says to wait.
    const Json early = call("assets.instantiate", R"({"asset":")" + id + R"("})");
    CHECK(text(early, {"error", "code"}) == "conflict");
    CHECK(engine.next_wakeup().has_value());
    settle(call);
    CHECK_FALSE(engine.next_wakeup().has_value());  // idle: nothing to wake for

    const Json seen = call("assets.inspect", R"({"asset":"models/lamp.glb"})");
    CHECK(text(seen, {"result", "id"}) == id);
    CHECK(text(seen, {"result", "status"}) == "ready");
    CHECK(number(seen, {"result", "triangles"}) == 32);
    CHECK(number(call("assets.search", R"({"type":"texture"})"), {"result", "total"}) == 1);
    CHECK(text(call("assets.inspect", R"({"asset":"models/lamp.glb#texture/image0"})"), {"result", "texture", "format"}) == "bc7");

    CHECK(number(call("assets.unused"), {"result", "total"}) == 4);
    const Json dry = call("assets.instantiate", R"({"asset":")" + id + R"("})", R"({"dry_run":true})");
    CHECK(succeeded(dry));
    const double before = number(call("status"), {"result", "scene", "entities"});
    CHECK(before == 0);
    const Json placed = call("assets.instantiate", R"({"asset":")" + id + R"(","position":[1,2,3]})");
    REQUIRE(succeeded(placed));
    CHECK(text(placed, {"result", "path"}) == "/lamp");
    const double created = number(placed, {"result", "created_total"});
    CHECK(number(call("status"), {"result", "scene", "entities"}) == created);
    CHECK(text(call("assets.instantiate", R"({"asset":"models/lamp.glb"})"), {"result", "path"}) == "/lamp_2");
    CHECK(number(call("assets.dependencies", R"({"asset":")" + id + R"("})"), {"result", "used_by_total"}) >= 1);
    CHECK(number(call("assets.unused"), {"result", "total"}) == 0);
    CHECK(succeeded(call("txn.undo")));
    CHECK(succeeded(call("txn.undo")));
    CHECK(number(call("status"), {"result", "scene", "entities"}) == 0);

    CHECK(text(call("assets.instantiate", R"({"asset":"models/lamp.glb#material/brass"})"), {"error", "code"}) == "invalid_value");
    CHECK(text(call("assets.instantiate", R"({"asset":")" + id + R"(","position":[1]})"), {"error", "code"}) == "invalid_value");
    CHECK(number(call("status"), {"result", "scene", "entities"}) == 0);

    REQUIRE(succeeded(call("assets.import", R"({"path":"broken.glb"})")));
    settle(call);
    CHECK(text(call("assets.inspect", R"({"asset":"broken.glb"})"), {"result", "status"}) == "failed");
    CHECK_FALSE(text(call("assets.inspect", R"({"asset":"broken.glb"})"), {"result", "error", "message"}).empty());
    CHECK(field(call("status"), {"result", "assets", "failed"}).as_array()->size() == 1);

    CHECK(text(call("assets.inspect", R"({"asset":"a_999"})"), {"error", "code"}) == "not_found");
    CHECK(text(call("assets.import", R"({"path":"../outside.glb"})"), {"error", "code"}) == "permission_denied");
    CHECK(text(call("assets.import", R"({"path":"nothing.glb"})"), {"error", "code"}) == "not_found");
    CHECK(text(call("assets.scan", R"({"path":"/"})"), {"error", "code"}) == "permission_denied");
}

TEST_CASE("asset commands respect scopes; a scan returns at once; a changed file is re-imported") {
    test::TempDir dir;
    dir.write("models/lamp.glb", lamp());
    dir.write("other/lamp.glb", lamp());
    dir.write("textures/loose.png", test::png(4, 4, std::vector<std::uint8_t>(64, 1)));
    nexus::Engine engine({.project = dir.path});
    const Client owner{engine, 1}, scoped{engine, 2};
    REQUIRE(succeeded(scoped("session.open", R"({"name":"modeller","scopes":["asset.write:models/**","scene.write:/stage/**"]})")));
    CHECK(text(scoped("assets.import", R"({"path":"other/lamp.glb"})"), {"error", "code"}) == "permission_denied");
    CHECK(text(scoped("assets.scan"), {"error", "code"}) == "permission_denied");
    const Json scan = scoped("assets.scan", R"({"path":"models"})");
    REQUIRE(succeeded(scan));
    CHECK(number(scan, {"result", "queued_total"}) == 1);
    settle(owner);
    CHECK(text(scoped("assets.instantiate", R"({"asset":"models/lamp.glb"})"), {"error", "code"}) == "permission_denied");
    CHECK(number(owner("status"), {"result", "scene", "entities"}) == 0);

    CHECK(number(owner("assets.scan"), {"result", "queued_total"}) == 1);  // images follow the models
    settle(owner);
    CHECK(number(owner("assets.search", R"({"text":"loose"})"), {"result", "total"}) == 1);
    CHECK(number(owner("assets.duplicates"), {"result", "total"}) >= 2);

    // The watcher, driven by the engine's ticks.
    const double version = number(owner("assets.inspect", R"({"asset":"textures/loose.png"})"), {"result", "version"});
    dir.write("textures/loose.png", test::png(8, 8, std::vector<std::uint8_t>(256, 2)));
    auto now = std::chrono::steady_clock::now();
    for (int i = 0; i < 400; ++i) {
        engine.advance(now += 1s);
        if (number(owner("assets.inspect", R"({"asset":"textures/loose.png"})"), {"result", "version"}) > version) break;
        std::this_thread::sleep_for(5ms);
    }
    CHECK(number(owner("assets.inspect", R"({"asset":"textures/loose.png"})"), {"result", "version"}) > version);

    for (const char* name : {"assets.import", "assets.scan", "assets.search", "assets.inspect", "assets.dependencies",
                             "assets.unused", "assets.duplicates", "assets.instantiate"}) {
        const nexus::CommandSpec* spec = nexus::builtin_registry().find(name);
        REQUIRE(spec != nullptr);
        CHECK(spec->doc.size() > 40);
        CHECK(succeeded(owner("describe", std::string(R"({"command":")") + name + R"("})")));
    }
}

TEST_CASE("inspect shows a material's extensions, and a changed file changes them") {
    const auto pane = [](double transmission) {
        test::Gltf g;
        g.add("materials", json(R"({"name":"pane","extensions":{"KHR_materials_transmission":{"transmissionFactor":)" +
                                std::to_string(transmission) + R"(},"KHR_materials_ior":{"ior":1.25}}})"));
        g.doc.set("extensionsUsed", json(R"(["KHR_materials_transmission","KHR_materials_ior"])"));
        test::add_grid(g, test::grid(2), 0);
        return g.glb();
    };
    test::TempDir dir;
    dir.write("pane.glb", pane(0.5));
    nexus::Engine engine({.project = dir.path});
    const Client call{engine};
    REQUIRE(succeeded(call("assets.import", R"({"path":"pane.glb"})")));
    settle(call);
    const std::string material = R"({"asset":"pane.glb#material/pane"})";
    const Json before = call("assets.inspect", material);
    CHECK(number(before, {"result", "material", "transmission"}) == 0.5);
    CHECK(number(before, {"result", "material", "ior"}) == 1.25);
    CHECK(number(before, {"result", "material", "clearcoat"}) == 0);

    dir.write("pane.glb", pane(0.875));
    REQUIRE(succeeded(call("assets.import", R"({"path":"pane.glb"})")));
    settle(call);
    const Json after = call("assets.inspect", material);
    CHECK(number(after, {"result", "material", "transmission"}) == 0.875);
    CHECK(number(after, {"result", "version"}) == number(before, {"result", "version"}) + 1);
}
