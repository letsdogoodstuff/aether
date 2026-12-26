// A project's C++ (game/): built, loaded, swapped, what it keeps, what it may do. Needs a compiler, as a developer has.
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "aether/gamecode.h"
#include "aether/net/session.h"
#include "aether/nexus/guard.h"
#include "aether/platform/library.h"
#include "aether/platform/process.h"
#include "harness.h"

using namespace test;

namespace {

void write(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

struct Project {
    TempDir dir, user;
    std::filesystem::path identity{};  // the player's key file; empty: a key of this run
    bool snapshots = false;
    Engine engine{{.project = dir.path, .identity = identity, .trust_code = true, .user_folder = user.path, .snapshots = snapshots}};
    Caller call{engine};
    void file(std::string_view name, std::string_view text) const {
        write(dir.path / name, text);
        if (const char* sanitize = std::getenv("AETHER_TEST_SANITIZE")) write(dir.path / "game" / "build.json", std::string(R"({"sanitize":")") + sanitize + "\"}");
    }
    void create(const std::string& args) const { REQUIRE_OK(call("entity.create", args)); }
    void step(int ticks) const { REQUIRE_OK(call("sim.step", "{\"ticks\":" + std::to_string(ticks) + "}")); }
    Json built() const {
        const Json out = call("game.build");
        REQUIRE_OK(out);
        return at(out, "result");
    }
    Json game(const std::string& name, const std::string& args = "{}") const {
        const Json out = call("game.call", R"({"name":")" + name + R"(","args":)" + args + "}");
        REQUIRE_OK(out);
        return at(out, "result.value");
    }
    std::string view() const {
        const Json out = call("game.read");
        REQUIRE_OK(out);
        return write_json(at(out, "result.value"));
    }
};

constexpr const char* kState = R"(
#pragma once
#include <map>
#include <string>
struct Shape {
    virtual ~Shape() = default;
    virtual int sides() const { return 3; }
};
struct State {
    std::map<std::string, int> bag;
    std::string title = "a title that is too long for the string's own room, so it is on the heap";
    Shape shape;
    int gold = 0;
};
)";

std::string code(int step) {
    return R"(
#include <aether/game.h>
#include <cmath>
#include "state.h"
static int calls() { static int n = 0; return ++n; }
struct Flat { int a = 1; int b = 2; };
AETHER_FIELDS(Flat, a, b)
AETHER_GAME(game) {
    auto& state = game.keep<State>("state");
    game.fn("add", [&](aether::Args a) { state.gold += )" + std::to_string(step) + R"(; state.bag[std::string(a["item"].string())] += 1; return state.gold; });
    game.fn("statics", [](aether::Args) { return calls(); });
    game.fn("sides", [&](aether::Args) { return static_cast<const Shape&>(state.shape).sides(); });
    game.fn("throws", [](aether::Args) { throw std::runtime_error("on purpose"); });
    game.on_tick([&game](float dt) {
        aether::Entity box = game.find("/box");
        aether::Transform t;
        if (box.get(t)) t.position.x += )" + std::to_string(step) + R"( * dt, box.set(t);
    });
    game.on_ui([&](const aether::UiEvent& e) { if (e.kind == "click") state.bag["clicked " + std::string(e.name)] += 1; });
    game.view([&](aether::Out out) {
        aether::Out all = out.object();
        all.number("gold", state.gold).string("title", state.title);
        aether::Out bag = all.object("bag");
        for (const auto& [name, n] : state.bag) bag.number(name, n);
    });
}
)";
}

}  // namespace

TEST_CASE("C++ of a project is built, run, swapped with its state kept, and a mistake leaves the old code") {
    Project p;
    p.file("game/state.h", kState);
    p.file("game/game.cpp", "#include <stdexcept>\n" + code(1));
    p.create(R"({"path":"/box","set":{"Transform":{}}})");
    p.create(R"({"path":"/menu","set":{"Script":{"file":"scripts/menu.ts"}}})");
    p.file("scripts/menu.ts", R"js(
export default script({
  state: {},
  ui() {
    const s = game.read()
    return ui.box({ modal: false }, ui.button("gold " + (s ? s.gold : "?"), { name: "go" }))
  },
})
)js");
    const Json first = p.built();
    CHECK_MESSAGE(at(first, "errors").as_array()->empty(), write_json(first));
    p.step(60);
    const auto x = [&] {
        const Json found = p.call("scene.query", R"({"ids":["/box"],"fields":["Transform.position"],"world":"running"})");
        return num(found, "result.entities.0.components.Transform.position.0");
    };
    CHECK(x() == doctest::Approx(1.0).epsilon(0.05));
    CHECK(p.game("add", R"({"item":"rope"})").as_number() == 1);
    CHECK(p.game("statics").as_number() == 1);
    CHECK(p.game("statics").as_number() == 2);
    REQUIRE_OK(p.call("ui.press", R"({"name":"go"})"));
    p.step(2);
    CHECK_MESSAGE(p.view().find(R"("clicked go":1)") != std::string::npos, p.view());

    // Another .cpp: the object is the same one, with its map and string; a function's static begins again.
    p.file("game/game.cpp", "#include <stdexcept>\n" + code(10));
    const Json second = p.built();
    CHECK_MESSAGE(at(second, "errors").as_array()->empty(), write_json(second));
    CHECK(p.game("add", R"({"item":"rope"})").as_number() == 11);
    CHECK(p.view().find(R"("rope":2)") != std::string::npos);
    CHECK(p.view().find("on the heap") != std::string::npos);
    CHECK(p.game("statics").as_number() == 1);
    CHECK(p.game("sides").as_number() == 3);
    CHECK_MESSAGE(write_json(at(second, "notes")).find("virtual") == std::string::npos, write_json(second));  // State itself has none

    // A mistake: file and line, and the code from before goes on.
    p.file("game/game.cpp", "int broken() { return nothing; }\n");
    const Json broken = p.built();
    CHECK(str(broken, "errors.0.file") == "game/game.cpp");
    CHECK(num(broken, "errors.0.line") == 1);
    CHECK(p.game("add", R"({"item":"rope"})").as_number() == 21);

    // An exception stays inside; that function rests and the others work.
    p.file("game/game.cpp", "#include <stdexcept>\n" + code(10));
    p.built();
    for (int i = 0; i < 2; ++i) CHECK(str(p.call("game.call", R"({"name":"throws"})"), "error.message").find("threw: on purpose") != std::string::npos);
    CHECK(p.game("statics").as_number() >= 1);

    // A changed header: a type without save() starts fresh, and the status says so.
    p.file("game/state.h", std::string(kState) + "// changed\n");
    const Json header = p.built();
    CHECK_MESSAGE(write_json(at(header, "notes")).find("started fresh") != std::string::npos, write_json(header));
    CHECK(p.game("add", R"({"item":"rope"})").as_number() == 10);
    // A new run keeps nothing.
    REQUIRE_OK(p.call("game.restart"));
    p.step(2);
    CHECK(p.game("add", R"({"item":"rope"})").as_number() == 10);
}

TEST_CASE("kept objects are carried over by their fields, or save and load, when a header changes") {
    Project p;
    const auto header = [](const char* extra) {
        return std::string(R"(
#pragma once
#include <aether/game.h>
#include <cstring>
struct Flat { int a = 1; )") + extra + R"(int b = 2; };
AETHER_FIELDS(Flat, a, b)
struct Own {
    int n = 0;
    void save(aether::Bytes& out) const { out.write(&n, sizeof n); }
    bool load(std::span<const std::uint8_t> in) { if (in.size() != sizeof n) return false; std::memcpy(&n, in.data(), sizeof n); return true; }
};
)";
    };
    p.file("game/kept.h", header(""));
    p.file("game/game.cpp", R"(
#include "kept.h"
AETHER_GAME(game) {
    auto& flat = game.keep<Flat>("flat");
    auto& own = game.keep<Own>("own");
    game.fn("set", [&](aether::Args) { flat.a = 7, flat.b = 8, own.n = 9; });
    game.fn("get", [&](aether::Args) { return flat.a * 100 + flat.b * 10 + own.n; });
}
)");
    CHECK(at(p.built(), "errors").as_array()->empty());
    p.game("set");
    p.file("game/kept.h", header("int added = 5; "));
    const Json after = p.built();
    CHECK_MESSAGE(at(after, "errors").as_array()->empty(), write_json(after));
    CHECK_MESSAGE(p.game("get").as_number() == 789, write_json(after));
    CHECK(write_json(at(after, "notes")).find("2 of 2 fields carried over") != std::string::npos);
    CHECK(write_json(at(after, "notes")).find("saved and loaded") != std::string::npos);
}

TEST_CASE("ten thousand transforms are read and written in a tick") {
    Project p;
    p.file("game/game.cpp", R"(
#include <aether/game.h>
#include <chrono>
#include <vector>
AETHER_GAME(game) {
    game.fn("move", [&](aether::Args) {
        std::vector<aether::Entity> all(20000);
        all.resize(game.query(std::span<aether::Entity>(all), "Transform"));
        std::vector<aether::Transform> t(all.size());
        double best = 1e9;
        for (int i = 0; i < 9; ++i) {
            const auto from = std::chrono::steady_clock::now();
            game.get(all, t);
            for (auto& one : t) one.position.x += 0.01f;
            game.set(all, t);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
            if (ms < best) best = ms;
        }
        aether::log("");
        return best;
    });
}
)");
    for (int i = 0; i < 10000; ++i) p.create(R"({"set":{"Transform":{}}})");
    p.step(1);
    const double ms = p.game("move").as_number().value_or(-1);
    MESSAGE("10000 Transforms read and written: " << ms << " ms");
    CHECK(ms >= 0);
}

TEST_CASE("a view of a thousand things: what it costs a tick to show and to read in a script") {
    Project p;
    p.file("game/game.cpp", R"(
#include <aether/game.h>
AETHER_GAME(game) {
    game.view([](aether::Out out) {
        aether::Out all = out.array();
        for (int i = 0; i < 1000; ++i) all.object().number("id", i).number("x", i * 0.5).number("y", 2).string("name", "a piece on the table").boolean("seen", true);
    });
}
)");
    p.create(R"({"path":"/menu","set":{"Script":{"file":"scripts/menu.ts"}}})");
    const auto ticks = [&](const char* body) {
        p.file("scripts/menu.ts", std::string("export default script({ state: { n: 0 }, ui() {") + body + " } })");
        p.step(1);
        REQUIRE_OK(p.call("game.restart"));
        p.step(10);
        const auto from = std::chrono::steady_clock::now();
        p.step(200);
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count() / 200;
    };
    REQUIRE(at(p.built(), "errors").as_array()->empty());
    const double without = ticks("return ui.box({ modal: false }, ui.text('0'))");
    const double with = ticks("const v = game.read(); return ui.box({ modal: false }, ui.text('' + v.length))");
    MESSAGE("a tick without reading " << without << " ms, with a view of 1000 things " << with << " ms; " << write_json(p.call("script.status")).substr(0, 300));
}

TEST_CASE("a kept type that is defined in a .cpp is pointed out") {
    Project p;
    p.file("game/game.cpp", R"(
#include <aether/game.h>
struct Loose { int n = 0; };
AETHER_GAME(game) {
    game.keep<Loose>("loose");
    game.fn("ok", [](aether::Args) { return 1; });
}
)");
    CHECK(at(p.built(), "errors").as_array()->empty());
    CHECK(p.game("ok").as_number() == 1);
    const Json out = p.call("game.status");
    CHECK_MESSAGE(write_json(out).find("Loose is defined in game.cpp") != std::string::npos, write_json(out));
}

TEST_CASE("a project's C++ runs only after the person has allowed it, and the answer is kept outside the project") {
    TempDir dir, user;
    write(dir.path / "game/game.cpp", R"(
#include <aether/game.h>
AETHER_GAME(game) { game.fn("ok", [](aether::Args) { return 1; }); }
)");
    {
        Engine engine{{.project = dir.path, .user_folder = user.path}};
        Caller call{engine};
        const Json built = call("game.build");
        REQUIRE_OK(built);
        CHECK(at(built, "result.allowed").as_bool() == false);
        CHECK(at(built, "result.loaded").as_bool() == false);
        CHECK(str(built, "result.errors.0.text").find("--trust-code") != std::string::npos);
        const Json refused = call("game.call", R"({"name":"ok"})");
        CHECK_FALSE(ok(refused));
        CHECK(str(refused, "error.code") == "permission_denied");
        REQUIRE_OK(call("sim.step", R"({"ticks":2})"));
        CHECK_FALSE(std::filesystem::exists(dir.path / ".aether/game"));
    }
    {
        Engine engine{{.project = dir.path, .trust_code = true, .user_folder = user.path}};
        Caller call{engine};
        CHECK(at(call("game.build"), "result.loaded").as_bool() == true);
    }
    Engine engine{{.project = dir.path, .user_folder = user.path}};
    Caller call{engine};
    CHECK(at(call("game.build"), "result.allowed").as_bool() == true);
    CHECK(num(call("game.call", R"({"name":"ok"})"), "result.value") == 1);
}

TEST_CASE("pieces of work on the workers, and longer work that lands at its tick") {
    Project p;
    p.file("game/game.cpp", R"(
#include <aether/game.h>
#include <numeric>
#include <vector>
struct Out { std::vector<int>* landed = new std::vector<int>; };
AETHER_GAME(game) {
    game.fn("sum", [&game](aether::Args) {
        std::vector<long long> parts(100);
        game.parallel(100000, 1000, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) parts[i / 1000] += static_cast<long long>(i);
            game.find("/nobody");  // not for a piece: refused, and said once
        });
        return static_cast<double>(std::accumulate(parts.begin(), parts.end(), 0LL));
    });
    game.fn("boom", [&game](aether::Args) {
        game.parallel(10, 1, [](std::size_t begin, std::size_t) { if (begin == 7) throw std::runtime_error("seventh"); });
    });
    static std::uint64_t asked = 0, landed = 0;
    static int got = 0;
    game.fn("ask", [&game](aether::Args) {
        asked = game.tick();
        game.later(5, [] { return 42; }, [&game](int& r) { got = r, landed = game.tick(); });
    });
    game.fn("got", [](aether::Args) { return got; });
    game.fn("after", [](aether::Args) { return static_cast<double>(landed - asked); });
}
)");
    CHECK(at(p.built(), "errors").as_array()->empty());
    p.step(1);
    CHECK(p.game("sum").as_number() == 4999950000.0);
    const Json boom = p.call("game.call", R"({"name":"boom"})");
    CHECK_FALSE(ok(boom));
    CHECK(str(boom, "error.message").find("seventh") != std::string::npos);
    p.game("ask");
    p.step(4);
    CHECK(p.game("got").as_number() == 0);
    p.step(1);
    CHECK(p.game("got").as_number() == 42);
    CHECK(p.game("after").as_number() == 5);
}

TEST_CASE("what happens at the table reaches the C++, and it answers") {
    const auto carrier = net::memory_carrier();
    constexpr const char* kCode = R"(
#include <aether/game.h>
#include <string>
AETHER_GAME(game) {
    static std::string heard;
    game.on_net([&game](const aether::NetEvent& e) {
        using Type = aether::NetEvent::Type;
        if (e.type == Type::message) {
            heard += std::string(e.bytes ? "b" : "t") + std::to_string(e.peer) + ":" + std::to_string(e.data.size()) + ";";
            if (!e.bytes) game.send(e.peer, e.data);
        }
    });
    game.fn("heard", [](aether::Args) { return heard; });
    game.fn("say", [&game](aether::Args) { return game.send_text(0, "hello"); });
}
)";
    Project host, player;
    for (Project* p : {&host, &player}) {
        p->file("network.json", R"({"enabled": true})");
        p->file("game/game.cpp", kCode);
        p->engine.set_network(carrier);
        CHECK(at(p->built(), "errors").as_array()->empty());
        p->step(1);
    }
    REQUIRE_OK(host.call("net.host", R"({"name":"gm"})"));
    host.step(1);
    REQUIRE_OK(player.call("net.join", write_json(Json(Json::Object{{"address", "localhost"}, {"name", "ann"}, {"code", str(host.call("net.code"), "result.code")}}))));
    player.step(1);
    host.step(1);
    CHECK(player.game("say").as_bool() == true);
    host.step(1);
    player.step(1);
    CHECK(host.game("heard") == Json("t2:5;"));
    CHECK(player.game("heard") == Json("b1:5;"));
}

TEST_CASE("the C++ hears who a player is, the table's id, and that one is back") {
    const auto carrier = net::memory_carrier();
    constexpr const char* kCode = R"(
#include <aether/game.h>
#include <string>
AETHER_GAME(game) {
    static std::string heard;
    game.on_net([](const aether::NetEvent& e) {
        using Type = aether::NetEvent::Type;
        if (e.type == Type::hosting) heard += "table " + std::to_string(e.table.size()) + ";";
        if (e.type == Type::join) heard += "join " + std::to_string(e.peer) + " " + std::string(e.who) + ";";
        if (e.type == Type::back) heard += "back " + std::to_string(e.peer) + " " + std::string(e.who) + ";";
        if (e.type == Type::leave) heard += "leave;";
    });
    game.fn("heard", [](aether::Args) { return heard; });
}
)";
    TempDir keys;
    // ann twice, with one key file; bo with another key.
    Project host, first{.identity = keys.path / "player.key"}, second{.identity = keys.path / "player.key"}, bo;
    for (Project* p : {&host, &first, &second, &bo}) {
        p->file("network.json", R"({"enabled": true})");
        p->file("game/game.cpp", kCode);
        p->engine.set_network(carrier);
        CHECK(at(p->built(), "errors").as_array()->empty());
        p->step(1);
    }
    REQUIRE_OK(host.call("net.host", R"({"name":"gm"})"));
    host.step(1);
    const std::string join = write_json(Json(Json::Object{{"address", "localhost"}, {"name", "ann"}, {"code", str(host.call("net.code"), "result.code")}}));
    for (Project* p : {&first, &bo, &second}) {
        REQUIRE_OK(p->call("net.join", join));
        p->step(1);
        host.step(1);
    }
    const std::string heard = *host.game("heard").as_string();
    const auto joined = heard.find("join 2 "), back = heard.find("back 2 ");
    CHECK(heard.starts_with("table 32;"));
    REQUIRE(joined != std::string::npos);
    REQUIRE(back != std::string::npos);
    CHECK(heard.substr(joined + 7, 32) == heard.substr(back + 7, 32));
    const auto other = heard.find("join 3 ");
    REQUIRE(other != std::string::npos);
    CHECK(heard.substr(other + 7, 32) != heard.substr(joined + 7, 32));
    CHECK(heard.find("leave") == std::string::npos);
}

TEST_CASE("a library built for another version of the border is not loaded, and the engine says so") {
    Project p;
    // What a library of ABI 3 does when an engine of today loads it.
    p.file("game/game.cpp", R"(
#include <aether/game_abi.h>
#undef AETHER_GAME_ABI
#define AETHER_GAME_ABI 3
#include <aether/game.h>
AETHER_GAME(game) { game.fn("ok", [](aether::Args) { return 1; }); }
)");
    const auto refused = [&](const std::string& its) {
        const std::string said = str(p.built(), "errors.0.text");
        INFO(said);
        CHECK(said.contains("built for another engine"));
        CHECK(said.contains("version " + its + " of the interface"));
        CHECK(said.contains("this engine version " + std::to_string(AETHER_GAME_ABI)));
    };
    refused("3");
    CHECK_FALSE(ok(p.call("game.call", R"({"name":"ok"})")));
    CHECK(write_json(p.call("log.query", R"({"limit":1000})")).find("built for another engine") != std::string::npos);

    // A library of 4 and before does not say its number, and would do whatever it does if it were called.
    constexpr const char* kFour = R"(
#include <aether/game_abi.h>
#include <filesystem>
#include <fstream>
#ifdef _WIN32
#define SHOWN __declspec(dllexport)
#else
#define SHOWN __attribute__((visibility("default")))
#endif
extern "C" SHOWN int aether_game_load(const AetherHost*, AetherModule*) {
    std::ofstream(std::filesystem::path(__FILE__).parent_path() / "called");
    return 1;
}
)";
    p.file("game/game.cpp", kFour);
    refused("4 or older");
    p.step(1);
    CHECK_FALSE(std::filesystem::exists(p.dir.path / "game/called"));
    CHECK_FALSE(ok(p.call("game.call", R"({"name":"ok"})")));

    // One of today is taken, and goes on when such a one comes after it.
    p.file("game/game.cpp", "#include <aether/game.h>\nAETHER_GAME(game) { game.fn(\"ok\", [](aether::Args) { return 1; }); }\n");
    CHECK(at(p.built(), "errors").as_array()->empty());
    CHECK(p.game("ok").as_number() == 1);
    p.file("game/game.cpp", kFour);
    refused("4 or older");
    CHECK(p.game("ok").as_number() == 1);
}

TEST_CASE("what was compiled for another version of the border is compiled anew, whatever the files' times say") {
    Project p;
    p.file("game/game.cpp", "#include <aether/game.h>\nAETHER_GAME(game) { game.fn(\"ok\", [](aether::Args) { return 1; }); }\n");
    CHECK(num(p.built(), "compiled") == 1);
    CHECK(num(p.built(), "compiled") == 0);
    // As the engine before left it.
    int found = 0;
    for (const auto& file : std::filesystem::recursive_directory_iterator(p.dir.path / ".aether/game")) {
        if (file.path().extension() != ".words") continue;
        std::ifstream in(file.path(), std::ios::binary);
        std::string text{std::istreambuf_iterator<char>(in), {}};
        const std::string now = "interface " + std::to_string(AETHER_GAME_ABI);
        if (!text.starts_with(now)) continue;
        write(file.path(), "interface 4" + text.substr(now.size()));
        ++found;
    }
    CHECK(found == 1);
    CHECK(num(p.built(), "compiled") == 1);
    CHECK(p.game("ok").as_number() == 1);
}

TEST_CASE("the C++ reads how a body moves without JSON, and how many lights are shown") {
    Project p;
    p.file("game/game.cpp", R"cpp(
#include <aether/game.h>
#include <array>
AETHER_GAME(game) {
    static std::array<aether::Entity, aether::kMaxLights> lamps;
    game.fn("lights", [](aether::Args) { return lamps.size(); });
    game.fn("motion", [&game](aether::Args args, aether::Out out) {
        const aether::Motion m = game.motion(game.find(args["of"].string()));
        aether::Out o = out.object();
        o.boolean("present", bool(m)).boolean("on_ground", m.on_ground);
        o.number("x", m.velocity.x).number("y", m.velocity.y).number("z", m.velocity.z);
        o.number("ax", m.angular.x).number("ay", m.angular.y).number("az", m.angular.z);
    });
    // One that this very call has made is there too.
    game.fn("fresh", [&game](aether::Args) {
        game.call("entity.create", R"({"path":"/late","set":{"Transform":{"position":[9,50,0]},"RigidBody":{},"Collider":{"size":[1,1,1]}}})");
        return bool(game.motion(game.find("/late")));
    });
    game.fn("pieces", [&game](aether::Args) {
        const aether::Entity die = game.find("/die");
        bool there = true;
        game.parallel(1, 1, [&](std::size_t, std::size_t) { there = bool(game.motion(die)); });
        return there;
    });
}
)cpp");
    p.create(R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0]},"Collider":{"size":[40,1,40]}}})");
    p.create(R"({"path":"/die","set":{"Transform":{"position":[0,50,0]},"RigidBody":{},"Collider":{"size":[1,1,1]}}})");
    p.create(R"({"path":"/walker","set":{"Transform":{"position":[4,0.05,0]},"CharacterController":{}}})");
    p.create(R"({"path":"/lamp","set":{"Transform":{}}})");
    const Json built = p.built();
    CHECK_MESSAGE(at(built, "errors").as_array()->empty(), write_json(built));
    p.step(1);
    REQUIRE_OK(p.call("sim.velocity", R"({"entity":"/die","velocity":[1,2,-3],"angular":[0.5,-1,4]})"));
    const auto same = [&](const char* path) {
        const Json said = p.call("sim.motion", std::string(R"({"entity":")") + path + "\"}");
        REQUIRE_OK(said);
        const Json m = p.game("motion", std::string(R"({"of":")") + path + "\"}");
        INFO(write_json(m), write_json(said));
        CHECK(at(m, "present").as_bool() == true);
        CHECK(at(m, "on_ground").as_bool() == at(said, "result.on_ground").as_bool());
        const char* names[] = {"x", "y", "z", "ax", "ay", "az"};
        for (int i = 0; i < 6; ++i)
            CHECK(num(m, names[i]) == doctest::Approx(num(said, std::string("result.") + (i < 3 ? "velocity." : "angular.") + std::to_string(i % 3))));
        return m;
    };
    const Json die = same("/die");
    CHECK(num(die, "x") == doctest::Approx(1));
    CHECK(num(die, "y") == doctest::Approx(2));
    CHECK(num(die, "z") == doctest::Approx(-3));
    CHECK(num(die, "ax") == doctest::Approx(0.5));
    CHECK(num(die, "az") == doctest::Approx(4));
    p.step(20);
    CHECK(num(same("/die"), "y") < 2);  // it falls
    CHECK(at(same("/walker"), "on_ground").as_bool() == true);
    // No body, and no such entity.
    CHECK(at(p.game("motion", R"({"of":"/lamp"})"), "present").as_bool() == false);
    CHECK(at(p.game("motion", R"({"of":"/nobody"})"), "present").as_bool() == false);
    CHECK(p.game("fresh").as_bool() == true);
    CHECK(p.game("pieces").as_bool() == false);
    CHECK(write_json(p.call("log.query", R"({"category":"game"})")).contains("motion is not for the pieces of game.parallel"));
    CHECK(p.game("lights").as_number() == AETHER_MAX_LIGHTS);
}

TEST_CASE("models that will be needed are read side by side, and a missing one stops none of the others") {
    const std::string model = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0,"name":"body"}],)"
                              R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],)"
                              R"("bufferViews":[{"buffer":0,"byteLength":36}],"buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA"}]})";
    TempDir dir, user;
    for (int i = 0; i < 6; ++i) write(dir.path / ("models/m" + std::to_string(i) + ".gltf"), model);
    write(dir.path / "models/broken.gltf", "{ this is no model");
    write(dir.path / "models/notes.txt", "x");
    write(dir.path / "game/game.cpp", R"cpp(
#include <aether/game.h>
#include <string>
AETHER_GAME(game) {
    static constexpr std::string_view kModels[] = {"models/m0.gltf", "models/gone.gltf", "models/m1.gltf", "models/m2.gltf", "models/notes.txt",
                                                   "models/m3.gltf", "../outside.gltf", "models/m4.gltf", "models/m5.gltf", "models/broken.gltf"};
    game.fn("prefetch", [&game](aether::Args, aether::Out out) {
        aether::Text why[10];
        aether::Out o = out.object();
        o.number("coming", static_cast<double>(game.prefetch(kModels, why)));
        aether::Out list = o.array("why");
        for (const aether::Text& w : why) list.string(w.ok() ? std::string_view("") : w.view());
    });
    game.fn("aloud", [&game](aether::Args) { return game.prefetch(kModels); });
    game.fn("place", [&game](aether::Args) {
        int placed = 0;
        for (int i = 0; i < 6; ++i) placed += game.instantiate("models/m" + std::to_string(i) + ".gltf").id != 0;
        return placed;
    });
    game.fn("broken", [&game](aether::Args) { return game.instantiate("models/broken.gltf").id != 0; });
    game.fn("beside", [&game](aether::Args) {
        game.later(1, [&game] { return std::string(game.prefetch(kModels) == 0 ? "refused" : "taken"); }, [](const std::string& said) { aether::log("beside: " + said); });
        return true;
    });
}
)cpp");
    // Each file takes a second and a half to read.
    constexpr double kEach = 1.5;
    Engine engine{{.project = dir.path, .trust_code = true, .user_folder = user.path, .slower_assets = std::chrono::milliseconds(static_cast<int>(kEach * 1000))}};
    const Caller call{engine};
    const auto game = [&](const char* name) {
        const Json out = call("game.call", std::string(R"({"name":")") + name + "\"}");
        REQUIRE_OK(out);
        return at(out, "result.value");
    };
    const auto log = [&] { return write_json(call("log.query", R"({"category":"game","limit":1000})")); };
    REQUIRE_OK(call("entity.create", R"({"path":"/table"})"));
    const Json built = call("game.build");
    CHECK_MESSAGE(at(built, "result.errors").as_array()->empty(), write_json(built));
    REQUIRE_OK(call("sim.step"));

    const auto began = std::chrono::steady_clock::now();
    const auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); };
    const Json first = game("prefetch");
    CHECK_MESSAGE(seconds() < kEach, seconds());  // it waits for none
    INFO(write_json(first));
    CHECK(num(first, "coming") == 7);  // what is wrong in a file is not known before it has been read
    for (int i = 0; i < 10; ++i) CHECK(str(first, "why." + std::to_string(i)).empty() == (i != 1 && i != 4 && i != 6));
    CHECK(str(first, "why.1") == "prefetch models/gone.gltf: there is no such file in the project");
    CHECK(str(first, "why.4").contains("not the file of a model"));
    CHECK_FALSE(log().contains("models/gone.gltf"));  // the game was told
    // One after the other they would take nine seconds.
    CHECK(game("place").as_number() == 6);
    CHECK_MESSAGE(seconds() < kEach * 6 * 0.75, seconds());
    CHECK(game("broken").as_bool() == false);

    // Again: nothing is read a second time, and now it is known what is wrong with the last one.
    const std::string before = write_json(at(call("assets.search"), "result"));
    const Json second = game("prefetch");
    CHECK(num(second, "coming") == 6);
    CHECK_FALSE(str(second, "why.9").empty());
    CHECK(write_json(at(call("assets.search"), "result")) == before);
    // Without a place for the reasons the log has them.
    CHECK(game("aloud").as_number() == 6);
    CHECK(log().contains("prefetch models/gone.gltf: there is no such file in the project"));
    CHECK(game("beside").as_bool() == true);
    REQUIRE_OK(call("sim.step", R"({"ticks":2})"));
    CHECK(log().contains("beside: refused"));
}

TEST_CASE("a player's flood reaches the C++ at the player's share, also in a game without a script") {
    const auto carrier = net::memory_carrier();
    constexpr const char* kCode = R"(
#include <aether/game.h>
#include <chrono>
#include <string>
AETHER_GAME(game) {
    static int heard = 0;
    static int slow = 0, per_tick = 0, ticks_seen = 0, order = 0;
    static bool work = false;
    game.on_net([&game](const aether::NetEvent& e) {
        if (e.type != aether::NetEvent::Type::message) return;
        ++heard;
        order = ticks_seen;
        if (work) game.later(30, [] { return 0; }, [](int) {});
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(slow);
        while (std::chrono::steady_clock::now() < until) {}
    });
    // How many ticks had run when the last message came: on_net is before on_tick, so one less than after the tick.
    game.on_tick([](float) { ++ticks_seen; });
    game.fn("order", [](aether::Args) { return ticks_seen - order; });
    game.fn("heard", [](aether::Args) { return heard; });
    game.fn("slow", [](aether::Args a) { slow = static_cast<int>(a["ms"].number()); return true; });
    game.fn("work", [](aether::Args a) { work = a["on"].boolean(); return true; });
    game.fn("one", [&game](aether::Args) { return game.send_text(0, "hello"); });
    game.fn("flood", [&game](aether::Args) {
        for (int i = 0; i < 100; ++i) game.send_text(0, "hello");
        return true;
    });
}
)";
    Project host, player;
    for (Project* p : {&host, &player}) {
        p->file("network.json", R"({"enabled": true})");
        p->file("game/game.cpp", kCode);
        p->engine.set_network(carrier);
        CHECK(at(p->built(), "errors").as_array()->empty());
        p->step(1);
    }
    REQUIRE_OK(host.call("net.host", R"({"name":"gm"})"));
    host.step(1);
    REQUIRE_OK(player.call("net.join", write_json(Json(Json::Object{{"address", "localhost"}, {"name", "ann"}, {"code", str(host.call("net.code"), "result.code")}}))));
    player.step(1);
    host.step(2);
    const auto heard = [&] { return host.game("heard").as_number().value_or(-1); };

    player.game("one");
    host.step(1);
    CHECK(heard() == 1);
    CHECK(host.game("order") == Json(1));
    player.game("flood");
    host.step(1);
    CHECK(heard() > 1);
    CHECK(heard() <= 13);  // 1000 steps a tick, 100 a short message
    host.step(20);
    CHECK(heard() == 101);

    // What the C++ takes is not counted in steps: the clock holds the player back.
    // Work beside the game: four pieces out, and the player waits until they land.
    host.game("work", R"({"on":true})");
    player.game("flood");
    host.step(10);
    CHECK(heard() == 105);
    host.step(30);
    CHECK(heard() == 109);
    host.step(1000);
    CHECK(heard() == 201);
    host.game("work", R"({"on":false})");

    // Less than the allowance in each tick is not free for ever.
    host.game("slow", R"({"ms":2})");
    for (int i = 0; i < 30; ++i) {
        player.game("one");
        host.step(1);
    }
    CHECK(write_json(at(host.call("sim.recording"), "result.runs")).find(R"("type":"debt")") != std::string::npos);

    // What the C++ takes is not counted in steps: the clock holds the player back.
    host.step(200);
    host.game("slow", R"({"ms":6})");
    const double before = heard();
    player.game("flood");
    host.step(20);
    CHECK(heard() - before > 0);
    CHECK(heard() - before <= 40);  // by price alone all 100 would be heard
}

TEST_CASE("on_tick runs once a tick also when the code opens a table or leaves it") {
    Project p;
    p.file("network.json", R"({"enabled": true})");
    p.file("game/game.cpp", R"X(
#include <aether/game.h>
AETHER_GAME(game) {
    static int ticks = 0;
    game.on_tick([&game](float) {
        ++ticks;
        if (ticks == 3) game.call("net.host", R"({"name":"gm"})");
    });
    game.on_net([&game](const aether::NetEvent& e) {
        if (e.type == aether::NetEvent::Type::hosting) game.call("net.leave", "{}");
    });
    game.fn("ticks", [](aether::Args) { return ticks; });
}
)X");
    p.engine.set_network(net::memory_carrier());
    CHECK(at(p.built(), "errors").as_array()->empty());
    p.step(10);
    CHECK(p.game("ticks") == Json(10));
}

TEST_CASE("a save says once that it does not hold what the C++ keeps") {
    Project p;
    p.file("game/state.h", "#pragma once\nstruct State { int n = 0; };\n");
    p.file("game/game.cpp", R"(
#include <aether/game.h>
#include "state.h"
AETHER_GAME(game) { game.keep<State>("state"); }
)");
    CHECK(at(p.built(), "errors").as_array()->empty());
    p.step(2);
    REQUIRE_OK(p.call("game.save", R"({"slot":"a"})"));
    REQUIRE_OK(p.call("game.save", R"({"slot":"b"})"));
    const Json records = p.call("log.query", R"({"category":"game","limit":100})");
    const std::string log = write_json(records);
    const auto first = log.find("does not hold what the C++ keeps");
    REQUIRE_MESSAGE(first != std::string::npos, log);
    CHECK(log.find("does not hold what the C++ keeps", first + 1) == std::string::npos);
}

TEST_CASE("what the first game on the interface asked for") {
    Project p;
    // A list of sources replaces the look through game/: what lies beside them is left alone.
    p.file("game/build.json", R"({"sources":["src"]})");
    p.file("game/tests/broken.cpp", "this is not C++");
    p.file("data/catalog.json", R"({"knights":2})");
    const std::string model = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0,"name":"body"}],)"
                              R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],)"
                              R"("bufferViews":[{"buffer":0,"byteLength":36}],"buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA"}]})";
    p.file("models/knight.gltf", model);
    // file() writes a build.json of its own when a sanitizer is asked for: this test's goes over it.
    const char* sanitize = std::getenv("AETHER_TEST_SANITIZE");
    write(p.dir.path / "game" / "build.json", std::string(R"({"sources":["src"])") + (sanitize ? std::string(R"(,"sanitize":")") + sanitize + "\"}" : "}"));
    write(p.dir.path / "game/src/game.cpp", R"cpp(
#include <aether/game.h>
#include <string>
AETHER_GAME(game) {
    game.fn("made", [&game](aether::Args) {
        const float positions[] = {0, 0, 0, 1, 0, 0, 0, 0, 1};
        const std::uint32_t indices[] = {0, 1, 2};
        return game.mesh(R"({"name":"tri"})", positions, indices);
    });
    game.fn("wrong", [&game](aether::Args) { return std::string(game.call("entity.create", R"({"set":{"Name":{}}})").view()); });
    game.fn("catalog", [&game](aether::Args) { return std::string(game.text("data/catalog.json").view()); });
    game.fn("outside", [&game](aether::Args) { return game.text("../../etc/hosts").ok(); });
    game.fn("place", [&game](aether::Args) {
        const aether::Transform at{.position = {2, 0, 0}};
        const aether::Entity one = game.instantiate("models/knight.gltf", game.find("/table"), "mine", &at);
        return one.id != 0;
    });
    game.fn("height", [&game](aether::Args) { return game.pointer().height; });
}
)cpp");
    p.create(R"({"path":"/table"})");
    const Json built = p.built();
    CHECK_MESSAGE(at(built, "errors").as_array()->empty(), write_json(built));
    p.step(1);
    CHECK(p.game("made").as_bool() == true);
    CHECK(p.game("catalog") == Json(R"({"knights":2})"));
    CHECK(p.game("outside").as_bool() == false);
    CHECK_MESSAGE(p.game("place").as_bool() == true, write_json(p.call("log.query", R"({"category":"game"})")));
    p.step(1);
    const Json found = p.call("scene.query", R"({"ids":["/table/mine"],"fields":["Transform.position"],"world":"running"})");
    REQUIRE_OK(found);
    CHECK(num(found, "result.entities.0.components.Transform.position.0") == 2);
    REQUIRE_OK(p.call("game.cursor", R"({"free":true})"));
    // An input is for the next tick.
    REQUIRE_OK(p.call("sim.input", R"({"pointer":{"at":[0.5,0.5],"height":1440}})"));
    p.step(1);
    CHECK(p.game("height").as_number() == 1440);

    // From a disk that takes longer than the second that a command of the game has.
    std::filesystem::remove_all(p.dir.path / ".aether/cache");
    Engine slow{{.project = p.dir.path, .trust_code = true, .user_folder = p.user.path, .slower_assets = std::chrono::milliseconds(1500)}};
    const Caller call{slow};
    REQUIRE_OK(call("entity.create", R"({"path":"/table"})"));
    REQUIRE_OK(call("game.build"));
    REQUIRE_OK(call("sim.step"));
    const Json placed = call("game.call", R"({"name":"place"})");
    CHECK_MESSAGE(at(placed, "result.value").as_bool() == true, write_json(placed), write_json(call("log.query", R"({"category":"game"})")));
}

TEST_CASE("a thing dragged out of a menu arrives in the C++ game, with where it was let go") {
    Project p;
    p.file("scripts/palette.ts", R"js(
export default script({
  ui() {
    return ui.box({ modal: false, style: { flexDirection: "row", width: "100%" } },
      ui.list({ name: "palette", style: { width: 300, flexDirection: "column", backgroundColor: "#222222" } },
        ui.box({ name: "knight", drag: true, style: { height: 100 } }, ui.text("knight"))))
  },
})
)js");
    p.file("game/state.h", "#pragma once\n#include <string>\nstruct Dropped { std::string heard; };\n");
    p.file("game/game.cpp", R"cpp(
#include <aether/game.h>
#include "state.h"
AETHER_GAME(game) {
    auto& dropped = game.keep<Dropped>("dropped");
    game.on_ui([&game, &dropped](const aether::UiEvent& e) {
        if (e.kind != "drag") return;
        const std::string_view phase = e.all["phase"].string();
        dropped.heard += std::string(e.name) + ":" + std::string(phase) + ";";
        if (phase != "end" || e.all["over_ui"].boolean() || e.all["cancelled"].boolean()) return;
        const aether::Pointer pointer = game.pointer();
        if (!pointer.has_ray || pointer.direction.y >= 0) return;
        const float t = -pointer.origin.y / pointer.direction.y;
        aether::Entity piece = game.find("/piece");
        aether::Transform at;
        piece.get(at);
        at.position = {pointer.origin.x + t * pointer.direction.x, 0, pointer.origin.z + t * pointer.direction.z};
        piece.set(at);
    });
    game.fn("heard", [&dropped](aether::Args) { return dropped.heard; });
}
)cpp");
    p.create(R"({"path":"/cam","set":{"Camera":{},"Transform":{"position":[0,10,10],"rotation":[-0.3826834,0,0,0.9238795]}}})");
    p.create(R"({"path":"/piece","set":{"Transform":{"position":[5,0,5]}}})");
    p.create(R"({"path":"/menu","set":{"Script":{"file":"scripts/palette.ts"}}})");
    const Json built = p.built();
    CHECK_MESSAGE(at(built, "errors").as_array()->empty(), write_json(built));
    p.step(2);
    REQUIRE_OK(p.call("ui.drag", R"({"name":"knight","to":[960,540]})"));
    p.step(5);
    CHECK_MESSAGE(p.game("heard") == Json("knight:start;knight:end;"), write_json(p.game("heard")));
    const Json found = p.call("scene.query", R"({"ids":["/piece"],"fields":["Transform.position"],"world":"running"})");
    REQUIRE_OK(found);
    CHECK_MESSAGE(std::abs(num(found, "result.entities.0.components.Transform.position.0")) < 0.05, write_json(found));
    CHECK_MESSAGE(std::abs(num(found, "result.entities.0.components.Transform.position.2")) < 0.05, write_json(found));
}

TEST_CASE("the list of allowed projects is for its user alone, also where others could read an earlier one") {
    test::TempDir user, one, two;
    const std::filesystem::path list = user.path / "trusted-projects";
    REQUIRE(gamecode::trust(user.path, one.path).has_value());
    CHECK(test::is_private(list));
#ifndef _WIN32
    std::filesystem::permissions(list, std::filesystem::perms::group_read | std::filesystem::perms::others_read, std::filesystem::perm_options::add);
    CHECK_FALSE(test::is_private(list));
#endif
    REQUIRE(gamecode::trust(user.path, two.path).has_value());
    CHECK(test::is_private(list));
    CHECK(gamecode::trusted(user.path, one.path));
    CHECK(gamecode::trusted(user.path, two.path));
    CHECK(std::distance(std::filesystem::directory_iterator(user.path), std::filesystem::directory_iterator()) == 1);  // nothing beside it
}

TEST_CASE("without a compiler the answer says what to install and where it was looked for") {
    Project p;
    p.file("game/game.cpp", "#include <aether/game.h>\nAETHER_GAME(game) { game.fn(\"one\", [](aether::Args) { return 1; }); }\n");
    std::vector<std::pair<const char*, std::optional<std::string>>> before;
    for (const char* name : {"PATH", "ProgramFiles", "ProgramFiles(x86)"}) {
        const char* value = std::getenv(name);
        before.emplace_back(name, value ? std::optional<std::string>(value) : std::nullopt);
        if (value) test::set_environment(name, p.user.path.string().c_str());
    }
    const Json out = p.call("game.build");
    for (const auto& [name, value] : before)
        if (value) test::set_environment(name, value->c_str());
    const std::string said = write_json(out);
    INFO(said);
    CHECK(said.contains("there is no C++ compiler: install "));
    CHECK(said.contains("is not in PATH"));
    // With one it goes on, in the same engine.
    CHECK(at(p.built(), "loaded").as_bool() == true);
    p.step(1);
    CHECK(p.game("one").as_number() == 1);
}

TEST_CASE("a game's library asks for nothing of the graphics, and what earlier runs have built goes with the next") {
    Project p;
    p.file("game/game.cpp", "#include <aether/game.h>\nAETHER_GAME(game) { game.fn(\"one\", [](aether::Args) { return 1; }); }\n");
    const std::filesystem::path into = p.dir.path / ".aether" / "game";
    const std::string gone = platform::library_file("game-2147483645-1"), ours = platform::library_file(std::format("game-{}-9", platform::process_id()));
    for (const std::string& name : {gone, ours, std::string("game-of-somebody.txt")}) write(into / name, "x");
    CHECK(at(p.built(), "loaded").as_bool() == true);
    CHECK_FALSE(std::filesystem::exists(into / gone));
    CHECK(std::filesystem::exists(into / ours));
    CHECK(std::filesystem::exists(into / "game-of-somebody.txt"));
    std::string all;
    for (const auto& entry : std::filesystem::directory_iterator(into)) {
        if (entry.path().extension() != std::filesystem::path(ours).extension() || entry.file_size() < 100) continue;
        std::stringstream bytes;
        bytes << std::ifstream(entry.path(), std::ios::binary).rdbuf();
        all += bytes.str();
    }
    std::ranges::transform(all, all.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    REQUIRE(all.contains("aether_game_load"));
    for (const char* name : {"d3d12", "dxgi", "d3dcompiler", "dxcompiler", "vulkan", "metal.framework", "quartzcore.framework"}) CHECK_MESSAGE(!all.contains(name), name);
}

TEST_CASE("the list of allowed projects: lines of folders that are gone drop out, and one for a temporary folder is not written") {
    test::TempDir user, one, two, three;
    REQUIRE(gamecode::trust(user.path, one.path).has_value());
    REQUIRE(gamecode::trust(user.path, two.path).has_value());
    const std::string away = "/Volumes/aether-no-such-disk/project";  // of a disk that is not there now
    std::ofstream(user.path / "trusted-projects", std::ios::app) << away << '\n';
    std::filesystem::remove_all(two.path);
    REQUIRE(gamecode::trust(user.path, three.path).has_value());
    std::stringstream list;
    list << std::ifstream(user.path / "trusted-projects").rdbuf();
    std::string kept = one.path.string() + "\n";
#ifndef _WIN32
    kept += away + "\n";
#endif
    CHECK(list.str() == kept + three.path.string() + "\n");

    // The person's own list: what is allowed for a temporary folder is held, and not written there.
    const char* given = std::getenv("AETHER_USER_FOLDER");
    REQUIRE(given);
    const std::string own = given;
    test::TempDir project;
    test::set_environment("AETHER_USER_FOLDER", nullptr);
    CHECK_FALSE(gamecode::trusted({}, project.path));
    const bool allowed = gamecode::trust({}, project.path).has_value();
    const bool holds = gamecode::trusted({}, project.path);
    test::set_environment("AETHER_USER_FOLDER", own.c_str());
    CHECK(allowed);
    CHECK(holds);
    CHECK(test::persons_allowed_list().find(project.path.string()) == std::string::npos);
    CHECK_FALSE(gamecode::trusted({}, project.path));  // nor is it in this program's list
}

TEST_CASE("the C++ game takes in a script by somebody else, hears it, and switches it off") {
    Project p;
    p.file("game/state.h", "#pragma once\n#include <string>\nstruct Heard { std::string all, why; };\n");
    p.file("game/game.cpp", R"cpp(
#include <aether/game.h>
#include "state.h"
AETHER_GAME(game) {
    auto& heard = game.keep<Heard>("heard");
    game.on_author([&](const aether::AuthorMessage& m) {
        if (m.name != "roll" || m.data["d"].number() != 20) return;  // checked as what a player sends is
        heard.all += std::string(m.author) + ":" + std::to_string(static_cast<int>(m.data["n"].number())) + (m.from == game.find("/box") ? ";" : "?");
    });
    game.fn("load", [&](aether::Args a) {
        aether::Author ann = game.author("ann", "Ann of the Hill");
        ann.area(0, 0, 0.5f, 0.5f);
        const aether::Text done = ann.load(game.find("/box"), a["source"].string());
        if (!done.ok()) heard.why = std::string(done.view());
        return done.ok();
    });
    game.fn("tell", [&](aether::Args) { return game.author("ann").send(game.find("/box"), "roll", [](aether::Out out) { out.object().number("n", 7); }); });
    game.fn("off", [&](aether::Args a) { game.author("ann").off(a["off"].boolean()); });
    game.fn("unload", [&](aether::Args) { return game.author("ann").unload(game.find("/box")); });
    game.fn("status", [&](aether::Args, aether::Out out) {
        const aether::AuthorStatus s = game.author("ann").status();
        out.object().boolean("off", s.off).number("errors", s.errors).boolean("memory", s.memory_mb > 0);
    });
    game.fn("heard", [&](aether::Args) { return heard.all; });
    game.fn("why", [&](aether::Args) { return heard.why; });
}
)cpp");
    p.create(R"({"path":"/box","set":{"Transform":{}}})");
    const Json built = p.built();
    CHECK_MESSAGE(at(built, "errors").as_array()->empty(), write_json(built));
    p.step(1);
    CHECK(p.game("load", R"j({"source":"export default script({ on_message(name, data) { game.send('roll', { d: 20, n: data.n }); game.send('roll', { d: 6 }) } })"})j") == Json(true));
    CHECK(p.game("tell") == Json(true));
    p.step(2);
    CHECK_MESSAGE(p.game("heard") == Json("ann:7;"), write_json(p.game("heard")));
    CHECK(p.game("load", R"j({"source":"export default script({ start(): void {} })"})j") == Json(false));
    CHECK(str(p.game("why"), "").contains("JavaScript, without TypeScript"));
    CHECK(num(p.game("status"), "errors") == 1);
    CHECK(at(p.game("status"), "memory") == Json(true));
    CHECK(str(p.call("author.status"), "result.authors.0.name") == "Ann of the Hill");
    p.game("off", R"({"off":true})");
    CHECK(p.game("tell") == Json(false));
    CHECK(at(p.game("status"), "off") == Json(true));
    p.game("off", R"({"off":false})");
    p.step(1);
    CHECK(p.game("tell") == Json(true));
    CHECK(p.game("unload") == Json(true));
    CHECK(p.game("unload") == Json(false));
}

TEST_CASE("a swap of the C++ is written into the record, which is then not replayed; a file an export would miss is named") {
    Project p;
    const auto game = [](int by) {
        return "#include <aether/game.h>\n#include <string>\nAETHER_GAME(game) {\n    static int ticks = 0;\n    game.on_tick([&](float) {\n"
               "        if (ticks++ == 0) aether::log(std::string(game.text(\"words.txt\").view()));\n        ticks += " +
               std::to_string(by) + ";\n    });\n}\n";
    };
    p.file("words.txt", "hello");
    p.file("game/game.cpp", game(0));
    p.built();
    std::vector<std::string> said;
    p.engine.log().set_sink([&](const LogRecord& r) { said.push_back(r.message); });
    REQUIRE_OK(p.call("sim.play"));
    REQUIRE_OK(p.call("sim.pause"));
    p.step(3);
    CHECK(std::ranges::count_if(said, [](const std::string& s) { return s.contains("\"words.txt\", which an export would not take along"); }) == 1);
    Json recording = at(p.call("sim.recording"), "result");
    CHECK(recording.find("code_swapped") == nullptr);

    std::this_thread::sleep_for(std::chrono::milliseconds(1100));  // a file is changed when its time differs
    p.file("game/game.cpp", game(1));
    p.built();
    p.step(3);
    recording = at(p.call("sim.recording"), "result");
    REQUIRE(recording.find("code_swapped") != nullptr);
    CHECK(recording.find("code_swapped")->as_array()->size() == 1);
    // Nobody has pressed anything here, and an empty list of runs is refused for itself.
    const Json refused = p.call("sim.input", R"({"runs":[{"ticks":6}],"code_swapped":)" + write_json(*recording.find("code_swapped")) + "}");
    CHECK_FALSE(ok(refused));
    CHECK(write_json(refused).contains("would not be the same run"));
    p.engine.log().set_sink({});
}

TEST_CASE("a registration is released: functions and callbacks do not pile up over changes of level and swaps") {
    Project p;
    // Every closure holds a token: how many live is told in the environment, which outlasts a library.
    const std::string code = R"cpp(
#include <aether/game.h>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
static void count(const char* name, int by) {
    const char* v = std::getenv(name);
    ::setenv(name, std::to_string((v ? std::atoi(v) : 0) + by).c_str(), 1);
}
struct Token {
    bool alive = true;
    Token() { count("AETHER_TEST_LIVE", 1); }
    Token(const Token&) { count("AETHER_TEST_LIVE", 1); }
    ~Token() { alive = false, count("AETHER_TEST_LIVE", -1); }
    void use() const {
        if (!alive) count("AETHER_TEST_DEAD", 1);
    }
};
AETHER_GAME(game) {
    count("AETHER_TEST_REGISTRATIONS", 1);
    for (int i = 0; i < 30; ++i) game.fn("f" + std::to_string(i), [t = Token{}, i](aether::Args) { return t.use(), i; });
    game.on_tick([t = Token{}](float) { t.use(); });  // put aside by the next one, and freed all the same
    game.on_tick([t = Token{}, &game](float) {
        t.use();
        // A build that ends while this tick runs: a command of its own must not swap the code it runs in.
        if (std::getenv("AETHER_TEST_SLEEP")) {
            const char* before = std::getenv("AETHER_TEST_REGISTRATIONS");
            const std::string registered = before ? before : "";
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            game.call("game.call", R"({"name":"f1"})");
            if (const char* after = std::getenv("AETHER_TEST_REGISTRATIONS"); after && registered != after) count("AETHER_TEST_UNDER", 1);
        }
        // Work that takes a while and is not due for long: under way when the level changes, or the code.
        if (const char* work = std::getenv("AETHER_TEST_WORK"); work && !std::getenv("AETHER_TEST_WORKING")) {
            ::setenv("AETHER_TEST_WORKING", "1", 1);
            game.later(
                1000,
                [t = Token{}] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(300));
                    return t.use(), 1;
                },
                [t = Token{}](int) { t.use(), count("AETHER_TEST_DONE", 1); });
        }
        if (!std::getenv("AETHER_TEST_TRAVEL")) return;
        game.call("game.load_level", game.tick() % 2 ? R"({"path":"one.scene"})" : R"({"path":"two.scene"})");
    });
    game.on_ui([t = Token{}](const aether::UiEvent&) { t.use(); });
    game.on_net([t = Token{}](const aether::NetEvent&) { t.use(); });
    game.on_restore([t = Token{}] { t.use(); });
    game.on_author([t = Token{}](const aether::AuthorMessage&) { t.use(); });
    game.view([t = Token{}](aether::Out out) { t.use(), out.number(1); });
}
)cpp";
    p.file("game/game.cpp", code);
    for (const char* name : {"AETHER_TEST_LIVE", "AETHER_TEST_DEAD", "AETHER_TEST_REGISTRATIONS", "AETHER_TEST_TRAVEL", "AETHER_TEST_WORK", "AETHER_TEST_SLEEP", "AETHER_TEST_UNDER"}) test::set_environment(name, nullptr);
    const auto told = [](const char* name) {
        const char* v = std::getenv(name);
        return v ? std::atoi(v) : 0;
    };
    constexpr int kClosures = 37;  // 30 functions, on_tick twice, and five more
    p.create(R"({"path":"/thing","set":{"Transform":{}}})");
    for (const char* name : {"one.scene", "two.scene"}) REQUIRE_OK(p.call("scene.save", std::string(R"({"path":")") + name + R"("})"));
    p.built();
    p.step(1);
    CHECK(p.game("f7").as_number() == 7);
    CHECK(told("AETHER_TEST_LIVE") == kClosures);
    const int before = told("AETHER_TEST_REGISTRATIONS");

    test::set_environment("AETHER_TEST_TRAVEL", "1");
    p.step(1100);
    test::set_environment("AETHER_TEST_TRAVEL", nullptr);
    p.step(2);
    CHECK(told("AETHER_TEST_REGISTRATIONS") - before >= 1000);
    CHECK(told("AETHER_TEST_LIVE") == kClosures);
    CHECK(p.game("f29").as_number() == 29);

    const int travelled = told("AETHER_TEST_REGISTRATIONS");
    for (int i = 0; i < 100; ++i) {
        p.built();  // the same library again: a swap all the same
        p.step(1);
        CHECK(p.game("f1").as_number() == 1);
    }
    CHECK(told("AETHER_TEST_REGISTRATIONS") - travelled >= 100);
    CHECK(told("AETHER_TEST_LIVE") == kClosures);
    // Work under way: finished and dropped before its closures are freed at a change of level, finished and heard of
    // before a swap.
    for (const bool swap : {false, true}) {
        for (const char* name : {"AETHER_TEST_WORKING", "AETHER_TEST_DONE"}) test::set_environment(name, nullptr);
        test::set_environment("AETHER_TEST_WORK", "1");
        if (!swap) test::set_environment("AETHER_TEST_TRAVEL", "1");
        p.step(1);
        test::set_environment("AETHER_TEST_WORK", nullptr);
        test::set_environment("AETHER_TEST_TRAVEL", nullptr);
        if (swap) p.built();
        p.step(2);
        CHECK(told("AETHER_TEST_WORKING") == 1);
        CHECK(told("AETHER_TEST_DONE") == (swap ? 1 : 0));
        CHECK(told("AETHER_TEST_LIVE") == kClosures);
    }

    // A change of the code that is built while the game runs, and asks for a command of its own meanwhile.
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));  // a file is changed when its time differs
    p.file("game/game.cpp", code + "// changed\n");
    test::set_environment("AETHER_TEST_SLEEP", "1");
    const int swapped_from = told("AETHER_TEST_REGISTRATIONS");
    for (int i = 0; i < 600 && told("AETHER_TEST_REGISTRATIONS") == swapped_from; ++i) p.step(1);
    test::set_environment("AETHER_TEST_SLEEP", nullptr);
    p.step(1);
    CHECK(told("AETHER_TEST_REGISTRATIONS") > swapped_from);
    CHECK(told("AETHER_TEST_UNDER") == 0);
    CHECK(told("AETHER_TEST_LIVE") == kClosures);

    REQUIRE_OK(p.call("sim.reset"));
    CHECK(told("AETHER_TEST_LIVE") == 0);  // nothing runs: nothing is held
    CHECK(told("AETHER_TEST_DEAD") == 0);
}

TEST_CASE("the run is not replaced under the game's code: restart, quit and the two loads wait for it") {
    Project p{.snapshots = true};
    // What ask() keeps must still be there when the command that it calls has answered.
    p.file("game/game.cpp", R"cpp(
#include <aether/game.h>
#include <cstdlib>
#include <string>
static int told(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::atoi(v) : 0;
}
static void count(const char* name, int by) { ::setenv(name, std::to_string(told(name) + by).c_str(), 1); }
struct Token {
    Token() { count("AETHER_TEST_LIVE", 1); }
    Token(const Token&) { count("AETHER_TEST_LIVE", 1); }
    ~Token() { count("AETHER_TEST_LIVE", -1); }
};
static bool ask(aether::Game& game, const char* from) {
    const char* command = std::getenv(from);
    if (!command) return false;
    const std::string what = command;
    const int before = told("AETHER_TEST_LIVE");
    const std::string args = what == "game.load" ? R"({"slot":"one"})" : what == "game.load_level" ? R"({"path":"one.scene"})" : "";
    if (!game.call(what, args).ok()) count("AETHER_TEST_REFUSED", 1);
    if (told("AETHER_TEST_LIVE") == before) count("AETHER_TEST_HELD", 1);
    return true;
}
AETHER_GAME(game) {
    count("AETHER_TEST_REGISTRATIONS", 1);
    game.fn("ask", [t = Token{}, &game](aether::Args) { return ask(game, "AETHER_TEST_CALL"); });
    game.fn("mark", [t = Token{}, &game](aether::Args) { game.checkpoint(); });
    game.fn("work", [t = Token{}, &game](aether::Args) {
        game.later(1000, [] { return 1; }, [t = Token{}, &game](int) { ask(game, "AETHER_TEST_DONE"); });
    });
    game.on_restore([t = Token{}, &game] { ask(game, "AETHER_TEST_RESTORED"); });
}
)cpp");
    const char* names[] = {"AETHER_TEST_LIVE", "AETHER_TEST_REGISTRATIONS", "AETHER_TEST_HELD",     "AETHER_TEST_REFUSED",
                           "AETHER_TEST_CALL", "AETHER_TEST_DONE",          "AETHER_TEST_RESTORED"};
    for (const char* name : names) test::set_environment(name, nullptr);
    const auto told = [](const char* name) {
        const char* v = std::getenv(name);
        return v ? std::atoi(v) : 0;
    };
    p.create(R"({"path":"/thing","set":{"Transform":{}}})");
    REQUIRE_OK(p.call("scene.save", R"({"path":"one.scene"})"));
    p.built();
    p.step(1);
    REQUIRE_OK(p.call("game.save", R"({"slot":"one"})"));
    int held = 0;
    // The run was replaced, and only after the code had returned: it registers anew.
    const auto replaced = [&](const char* command, int registered) {
        INFO(command);
        CHECK(told("AETHER_TEST_HELD") == ++held);
        CHECK(told("AETHER_TEST_REFUSED") == 0);
        if (std::string_view(command) == "game.quit") {
            CHECK_FALSE(test::ok(p.call("sim.pause")));  // nothing runs to hold still
        }
        p.step(1);
        CHECK(told("AETHER_TEST_REGISTRATIONS") > registered);
    };
    for (const char* command : {"game.restart", "game.load", "game.load_level", "game.quit"}) {
        const int registered = told("AETHER_TEST_REGISTRATIONS");
        test::set_environment("AETHER_TEST_CALL", command);
        CHECK(p.game("ask").as_bool());
        test::set_environment("AETHER_TEST_CALL", nullptr);
        replaced(command, registered);
    }
    {  // from on_restore
        p.game("mark");
        p.step(2);
        const int registered = told("AETHER_TEST_REGISTRATIONS");
        test::set_environment("AETHER_TEST_RESTORED", "game.restart");
        REQUIRE_OK(p.call("game.recover"));
        test::set_environment("AETHER_TEST_RESTORED", nullptr);
        replaced("game.restart", registered);
    }
    {  // from done() of work that a change of the code finishes
        p.game("work");
        const int registered = told("AETHER_TEST_REGISTRATIONS");
        test::set_environment("AETHER_TEST_DONE", "game.restart");
        p.built();
        test::set_environment("AETHER_TEST_DONE", nullptr);
        replaced("game.restart", registered);
    }
}

TEST_CASE("a load or a restart that on_restore asks for has its own ground, and nothing of the snapshot's") {
    Project p{.snapshots = true};
    p.file("game/table.h", R"cpp(#pragma once
struct Table {
    int made = 0;
    float level = 0;
};
)cpp");
    // The ground is made when a run begins; a shelf, and a lower ground, only when somebody asks.
    p.file("game/game.cpp", R"cpp(
#include <aether/game.h>
#include <cstdlib>
#include <string>
#include "table.h"
AETHER_FIELDS(Table, made, level)
AETHER_GAME(game) {
    auto& table = game.keep<Table>("table");
    static std::string kept;
    const auto square = [&game](const char* name, float x, float y) {
        const float p[] = {x - 5, y, -5, x - 5, y, 5, x + 5, y, 5, x + 5, y, -5};
        const std::uint32_t at[] = {0, 1, 2, 0, 2, 3};
        game.mesh("{\"name\":\"" + std::string(name) + "\"}", p, at);
    };
    game.on_tick([&table, square](float) {
        if (table.made) return;
        table.made = 1;
        square("ground", 0, table.level);
    });
    game.fn("lower", [&table, square, &game](aether::Args) {
        table.level = -2;
        square("ground", 0, table.level);
        square("shelf", 20, 3);
        game.checkpoint();
    });
    game.on_restore([&game] {
        kept = std::string(game.call("sim.raycast", "{\"origin\":[3,9,3],\"direction\":[0,-1,0]}").view()) +
               std::string(game.call("sim.raycast", "{\"origin\":[23,9,3],\"direction\":[0,-1,0]}").view());
        if (const char* what = std::getenv("AETHER_TEST_RESTORED"); what && *what)
            game.call(what, std::string(what) == "game.load" ? "{\"slot\":\"one\"}" : "{}");
        kept += std::string(game.call("sim.raycast", "{\"origin\":[23,9,3],\"direction\":[0,-1,0]}").view());  // still there under its feet
    });
    game.fn("kept", [](aether::Args) { return kept; });
}
)cpp");
    p.create(R"({"path":"/ground","set":{"Transform":{},"Collider":{"shape":"mesh","mesh":"runtime:ground"}}})");
    p.create(R"({"path":"/shelf","set":{"Transform":{},"Collider":{"shape":"mesh","mesh":"runtime:shelf"}}})");
    p.create(R"({"path":"/crate","set":{"Transform":{"position":[0,1,0]},"Collider":{},"RigidBody":{}}})");
    REQUIRE_OK(p.call("scene.save", R"({"path":"one.scene"})"));
    p.built();
    // How far down it is solid at x, or -1 where nothing is; in the air above the crate it is asked beside it.
    const auto below = [&](int x) {
        const Json out = p.call("sim.raycast", R"({"origin":[)" + std::to_string(x) + R"(,9,3],"direction":[0,-1,0]})");
        REQUIRE_OK(out);
        return at(out, "result.hit").as_bool() == true ? num(out, "result.distance") : -1.0;
    };
    const auto crate = [&] {
        return num(p.call("scene.query", R"({"ids":["/crate"],"fields":["Transform.position"],"world":"running"})"), "result.entities.0.components.Transform.position.1");
    };
    const auto meshes = [&] { return at(p.call("mesh.list"), "result.meshes").as_array()->size(); };
    // Made meshes whose triangles a save of the run holds.
    const auto held = [&] {
        REQUIRE_OK(p.call("game.save", R"({"slot":"after"})"));
        std::ifstream in(p.dir.path / "saves/after.save", std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        const std::string all = text.str();
        const Json saved = J(all.substr(all.find('\n') + 1));
        const Json* shapes = saved.find("shapes");
        return shapes ? write_json(*shapes) : std::string("none");
    };
    p.step(90);
    REQUIRE(crate() == doctest::Approx(0.5).epsilon(0.05));
    REQUIRE_OK(p.call("game.save", R"({"slot":"one"})"));
    for (const std::string what : {"", "game.load", "game.restart"}) {
        CAPTURE(what);
        // A snapshot with the lower ground, the crate on it, and the shelf.
        p.game("lower");
        p.step(90);
        REQUIRE(crate() == doctest::Approx(-1.5).epsilon(0.05));
        const auto newest = [&] {
            const auto all = aether::nexus::snapshots(p.dir.path);
            return all.empty() ? std::filesystem::path() : all.front().path;
        };
        const std::filesystem::path before = newest();
        p.game("lower");
        REQUIRE_OK(p.call("sim.play"));  // they are taken only while it plays, half a second apart
        for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30); std::chrono::steady_clock::now() < end && newest() == before;)
            std::this_thread::sleep_for(std::chrono::milliseconds(2)), p.engine.advance(std::chrono::steady_clock::now());
        REQUIRE(newest() != before);
        test::set_environment("AETHER_TEST_RESTORED", what.c_str());
        const Json back = p.call("game.recover");
        test::set_environment("AETHER_TEST_RESTORED", nullptr);
        REQUIRE_OK(back);
        REQUIRE_OK(p.call("sim.pause"));
        CHECK(meshes() == 0);  // nobody has made any yet
        if (what.empty()) {
            CHECK(below(3) == doctest::Approx(11));
            CHECK(below(23) == doctest::Approx(6));
        } else {
            CHECK(below(3) == doctest::Approx(what == "game.load" ? 9 : -1));
            CHECK(below(23) == -1);
            const std::string holds = held();
            CHECK(holds.contains("runtime:ground") == (what == "game.load"));
            CHECK_FALSE(holds.contains("runtime:shelf"));
        }
        p.step(120);
        // While on_restore ran, before and after it had asked, all of the snapshot was still there.
        const std::string kept = write_json(p.game("kept"));
        std::size_t hits = 0;
        for (std::size_t i = kept.find("hit\\\":true"); i != std::string::npos; i = kept.find("hit\\\":true", i + 1)) ++hits;
        CHECK_MESSAGE(hits == 3, kept);
        if (what.empty()) continue;
        CHECK(meshes() == 1);  // the ground: this run began anew and made its own
        CHECK(below(3) == doctest::Approx(9));
        CHECK(below(23) == -1);
        CHECK(crate() == doctest::Approx(0.5).epsilon(0.05));
    }
}

TEST_CASE("a registration that fails leaves the code before with its own objects, and nothing of its own behind") {
    Project p;
    const auto header = [&](const char* more) {
        p.file("game/state.h", std::string("#pragma once\n#include <aether/game.h>\nstruct State {\n    int gold = 0;\n") + more +
                                   "};\nAETHER_FIELDS(State, gold)\n");
    };
    header("");
    p.file("game/game.cpp", R"cpp(
#include "state.h"
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <thread>
AETHER_GAME(game) {
    State& state = game.keep<State>("state");
    if (std::getenv("AETHER_TEST_THROW")) {
        state.gold = -1;
        game.later(
            1,
            [] {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                return 1;
            },
            [&game](int) {
                ::setenv("AETHER_TEST_DONE", "1", 1);
                game.fn("late", [](aether::Args) {});
            });
        throw std::runtime_error("no");
    }
    game.fn("set", [&state](aether::Args) { state.gold = 5; });
    game.fn("gold", [&state](aether::Args) { return state.gold; });
}
)cpp");
    for (const char* name : {"AETHER_TEST_THROW", "AETHER_TEST_DONE"}) test::set_environment(name, nullptr);
    p.create(R"({"path":"/thing","set":{"Transform":{}}})");
    p.built();
    p.step(1);
    p.game("set");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));  // a file is changed when its time differs
    header("    int silver = 0;\n");
    test::set_environment("AETHER_TEST_THROW", "1");
    p.built();
    test::set_environment("AETHER_TEST_THROW", nullptr);
    p.step(3);
    CHECK(p.game("gold").as_number() == 5);
    CHECK(std::getenv("AETHER_TEST_DONE") == nullptr);
    // And a good one after it carries the fields over from the object that stayed.
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    header("    int copper = 0;\n    int tin = 0;\n");
    p.built();
    p.step(1);
    CHECK(p.game("gold").as_number() == 5);
}

TEST_CASE("work of game.later may not call into the engine, and is told why") {
    Project p;
    p.file("game/game.cpp", R"cpp(
#include <aether/game.h>
#include <string>
AETHER_GAME(game) {
    game.fn("beside", [&game](aether::Args) {
        game.later(
            1,
            [&game] {
                const aether::Text answer = game.call("scene.query", "{}");
                return std::string(answer.ok() ? "it ran" : answer.view());
            },
            [](std::string said) { aether::log("work was told: " + said); });
    });
}
)cpp");
    std::vector<std::string> said;
    p.create(R"({"path":"/thing","set":{"Transform":{}}})");
    p.built();
    p.engine.log().set_sink([&](const LogRecord& r) { said.push_back(r.message); });
    p.step(1);
    p.game("beside");
    p.step(2);
    const auto told = [&](const char* what) { return std::ranges::count_if(said, [&](const std::string& s) { return s.contains(what); }); };
    CHECK(told("work was told: scene.query is not for work of game.later") == 1);
    CHECK(told("call is not for work of game.later, which runs beside the game") == 1);
    p.engine.log().set_sink({});
}
