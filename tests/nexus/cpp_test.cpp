// A project's C++ (game/): built, loaded, swapped, what it keeps, what it may do. Needs a compiler, as a developer has.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "harness.h"

using namespace test;

namespace {

void write(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

struct Project {
    TempDir dir;
    Engine engine{{.project = dir.path}};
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
