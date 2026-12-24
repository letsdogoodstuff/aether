// ui() of scripts, seen through ui.tree: it follows the state, an equal tree is not read again, it only reads the game.

#include <filesystem>
#include <fstream>

#include <doctest/doctest.h>

#include "aether/core/json.h"
#include "harness.h"

using namespace aether;
using namespace aether::nexus;
using namespace test;
namespace fs = std::filesystem;

namespace {

std::string contents(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

struct Game {
    explicit Game(const fs::path& project) : engine{{.project = project}}, call{engine} {}
    Engine engine;
    Caller call;
    Json ask(const char* command, const std::string& args = "{}") {
        Json out = call(command, args);
        REQUIRE_OK(out);
        return out;
    }
    void step(int ticks) { ask("sim.step", "{\"ticks\":" + std::to_string(ticks) + "}"); }
    Json screens() { return at(ask("ui.tree"), "result.screens"); }
};

constexpr std::string_view kHud = R"ts(
export default script({
  state: { health: 100, ticks: 0, menu: false },
  update() {
    const s = this.state
    s.ticks += 1
    if (s.ticks === 5) s.health = 75
    if (s.ticks === 8) s.menu = true
  },
  ui() {
    Math.random()  // what ui() takes of chance is given back
    const s = this.state
    return ui.box({ name: "hud", style: { flexDirection: "column", padding: 20, width: s.menu ? 400 : undefined } },
      ui.text(`Health ${s.health}`, { name: "health", style: { fontSize: 32 } }),
      s.menu && [ui.button("Continue", { name: "continue", autofocus: true }), ui.slider({ name: "volume", value: 0.5 })])
  },
})
)ts";

constexpr std::string_view kMeddler = R"ts(
export default script({
  state: { x: 0 },
  update() {},
  ui() {
    find("/hud").transform.position = [1, 2, 3]
    return ui.box()
  },
})
)ts";

constexpr std::string_view kWrong = R"ts(
export default script({
  ui() { return ui.box({ style: { width: -3 } }) },
})
)ts";

void build(const fs::path& project) {
    write(project / "scripts/hud.ts", kHud);
    write(project / "scripts/meddler.ts", kMeddler);
    write(project / "scripts/wrong.ts", kWrong);
}

void open(Game& g) {
    g.ask("entity.create", R"({"path":"/hud","set":{"Script":{"file":"scripts/hud.ts"}}})");
}

// The element of that name in the first screen; null if there is none.
Json element(const Json& screens, const std::string& name) {
    if (!screens.as_array() || screens.as_array()->empty()) return Json();
    const Json* elements = screens.as_array()->front().find("elements");
    if (!elements || !elements->as_array()) return Json();
    for (const Json& e : *elements->as_array())
        if (const Json* n = e.find("name"); n && n->as_string() && *n->as_string() == name) return e;
    return Json();
}

std::uint64_t version(const Json& screens) { return screens.as_array()->front().find("version")->as_uint().value_or(0); }

}  // namespace

TEST_CASE("a HUD follows this.state, and a tree that is as it was keeps its version") {
    TempDir dir;
    build(dir.path);
    Game g(dir.path);
    open(g);
    g.step(1);
    Json screens = g.screens();
    REQUIRE(screens.as_array()->size() == 1);
    CHECK(write_json(element(screens, "health")).find("Health 100") != std::string::npos);
    CHECK(element(screens, "continue").is_null());
    const std::uint64_t first = version(screens);
    g.step(3);
    CHECK(version(g.screens()) == first);
    g.step(1);  // the fifth tick
    screens = g.screens();
    CHECK(write_json(element(screens, "health")).find("Health 75") != std::string::npos);
    CHECK(version(screens) == first + 1);
    g.step(3);
    screens = g.screens();
    CHECK(version(screens) == first + 2);
    CHECK_FALSE(element(screens, "continue").is_null());
    CHECK_FALSE(element(screens, "volume").is_null());
    const Json box = *element(screens, "hud").find("box");
    CHECK((*box.as_array())[2].as_number().value_or(0) == 400);
    CHECK((*box.as_array())[3].as_number().value_or(0) == 1080);
}

TEST_CASE("ui() only reads: the game is closed to it, and what is wrong is said") {
    TempDir dir;
    build(dir.path);
    Game g(dir.path);
    open(g);
    g.ask("entity.create", R"({"path":"/meddler","set":{"Script":{"file":"scripts/meddler.ts"}}})");
    g.ask("entity.create", R"({"path":"/wrong","set":{"Script":{"file":"scripts/wrong.ts"}}})");
    g.step(2);
    const std::string status = write_json(at(g.ask("script.status"), "result"));
    CHECK_MESSAGE(status.find("ui() only reads") != std::string::npos, status);
    const std::string screens = write_json(g.screens());
    CHECK_MESSAGE(screens.find("style.width") != std::string::npos, screens);
    CHECK(screens.find("Health 100") != std::string::npos);  // the HUD is still there, so was not removed
}

TEST_CASE("chance is the same with ui() or without, and a loaded game has its screens at once") {
    TempDir dir;
    build(dir.path);
    write(dir.path / "scripts/dice.ts", R"ts(
export default script({
  state: { rolls: [] as number[] },
  update() { this.state.rolls.push(Math.random()); if (this.state.rolls.length > 5) this.state.rolls.shift() },
  ui() { Math.random(); return ui.text(this.state.rolls.join(" "), { name: "rolls" }) },
})
)ts");
    write(dir.path / "scripts/quiet.ts", R"ts(
export default script({
  state: { rolls: [] as number[] },
  update() { this.state.rolls.push(Math.random()); if (this.state.rolls.length > 5) this.state.rolls.shift() },
  ui() { return ui.text(this.state.rolls.join(" "), { name: "rolls" }) },
})
)ts");
    const auto rolls = [&](const char* file) {
        TempDir own;  // a new project each time
        // The same file name, which the chance of a run goes by.
        write(own.path / "scripts/dice.ts", contents(dir.path / "scripts" / file));
        Game g(own.path);
        g.ask("entity.create", R"({"path":"/dice","set":{"Script":{"file":"scripts/dice.ts"}}})");
        g.step(20);
        return *element(g.screens(), "rolls").find("text")->as_string();
    };
    CHECK(rolls("dice.ts") == rolls("quiet.ts"));

    Game g(dir.path);
    open(g);
    g.step(10);
    g.ask("game.save", R"({"slot":"menu"})");
    const Json before = at(g.ask("ui.tree"), "result.screens.0.elements");
    g.step(1);
    g.ask("game.load", R"({"slot":"menu"})");
    CHECK(write_json(at(g.ask("ui.tree"), "result.screens.0.elements")) == write_json(before));
}
