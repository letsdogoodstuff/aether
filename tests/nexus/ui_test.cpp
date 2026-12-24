// ui() of scripts, seen through ui.tree: it follows the state, an equal tree is not read again, it only reads the game.

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>

#include <doctest/doctest.h>

#include "aether/core/json.h"
#include "aether/nexus/registry.h"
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

TEST_CASE("the screen of docs/scripting/hud.ts shows score and health, and a box in the middle when won") {
    test::TempDir dir;
    write(dir.path / "scripts/hud.ts", contents(fs::path(AETHER_DOCS) / "scripting/hud.ts"));
    write(dir.path / "scripts/play.ts", R"ts(
export default script({
  state: { ticks: 0 },
  update() {
    const t = ++this.state.ticks
    if (t === 2) scene.send("hurt", 25)
    if (t >= 3 && t < 6) scene.send("scored")
  },
})
)ts");
    Game game(dir.path);
    const Json checked = game.ask("script.check", R"({"file":"scripts/hud.ts"})");
    CHECK_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    game.ask("entity.create", R"({"path":"/hud","set":{"Script":{"file":"scripts/hud.ts"}}})");
    game.ask("entity.create", R"({"path":"/play","set":{"Script":{"file":"scripts/play.ts"}}})");
    const auto find = [&](std::string_view name) -> std::optional<Json> {
        const Json screens = game.screens();
        for (const Json& screen : *screens.as_array())
            for (const Json& element : *screen.find("elements")->as_array())
                if (const Json* n = element.find("name"); n && *n->as_string() == name) return element;
        return std::nullopt;
    };
    const auto box = [](const Json& element, std::size_t i) { return *(*element.find("box")->as_array())[i].as_number(); };
    game.step(1);
    REQUIRE(find("health"));
    CHECK(box(*find("health"), 2) == doctest::Approx(320));
    CHECK_FALSE(find("won"));
    game.step(10);
    CHECK(box(*find("health"), 2) == doctest::Approx(240));
    const auto won = find("won");
    REQUIRE(won);
    CHECK(box(*won, 0) + box(*won, 2) / 2 == doctest::Approx(960).epsilon(0.001));
    CHECK(box(*won, 1) + box(*won, 3) / 2 == doctest::Approx(540).epsilon(0.001));
    // A capture of the running game has it, unless asked not to.
    if (!builtin_registry().find("capture")) return;
    const auto picture = [&](const std::string& more, bool expected) {
        const Json taken = game.ask("capture", R"({"world":"running","width":320,"height":180,"frames":1,"view":{"position":[0,1,4],"look_at":[0,1,0]})" + more + "}");
        for (const char* part : {"result.seconds.assets", "result.seconds.queued", "result.seconds.setup", "result.seconds.drawing"}) CHECK_MESSAGE(at(taken, part).as_number().has_value(), part);
        CHECK(at(taken, "result.ui").as_bool() == expected);
        return contents(*at(taken, "result.images.0.path").as_string());
    };
    CHECK(picture("", true) != picture(R"(,"ui":false,"name":"bare")", false));
}

TEST_CASE("the menu of docs/scripting/menu.ts pauses the game, is worked by events, and the run repeats") {
    test::TempDir dir;
    write(dir.path / "scripts/menu.ts", contents(fs::path(AETHER_DOCS) / "scripting/menu.ts"));
    write(dir.path / "scripts/walk.ts", R"ts(
export default script({
  state: { steps: 0 },
  update() { this.entity.transform.position = [++this.state.steps, 0, 0] },
})
)ts");
    Game game(dir.path);
    const Json checked = game.ask("script.check", R"({"file":"scripts/menu.ts"})");
    CHECK_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    game.ask("entity.create", R"({"path":"/menu","set":{"Script":{"file":"scripts/menu.ts"}}})");
    game.ask("entity.create", R"({"path":"/walker","set":{"Transform":{},"Script":{"file":"scripts/walk.ts"}}})");

    const auto steps = [&] {
        const Json found = game.ask("scene.query", R"({"ids":["/walker"],"fields":["Transform.position"],"world":"running"})");
        const Json position = at(found, "result.entities.0.components.Transform.position");
        REQUIRE_MESSAGE(position.as_array(), write_json(found));
        return (*position.as_array())[0].as_number().value_or(-1);
    };
    const auto has = [&](std::string_view name) { return write_json(game.screens()).find("\"text\":\"" + std::string(name) + "\"") != std::string::npos; };
    const auto run = [&](const std::string& input, int ticks) {
        game.ask("sim.input", input);
        game.step(ticks);
    };
    game.step(5);
    CHECK(steps() == 5);
    CHECK_FALSE(has("Continue"));

    run(R"({"actions":{"menu":true}})", 1);
    CHECK(has("Continue"));
    game.step(10);
    CHECK(steps() == 6);  // the tick that asked for the pause was still played
    run(R"({"ui":[{"change":"volume","value":0.5}]})", 1);
    CHECK(*at(game.ask("audio.state"), "result.master_volume").as_number() == doctest::Approx(0.5));
    run(R"({"ui":[{"click":"Save"}]})", 1);
    CHECK(fs::exists(dir.path / "saves/menu.save"));
    run(R"({"ui":[{"click":"Continue"}]})", 1);
    CHECK_FALSE(has("Continue"));
    game.step(3);
    CHECK(steps() == 9);

    // The same inputs, the same run.
    const std::string hash = write_json(at(game.ask("sim.hash"), "result.parts"));
    const Json record = at(game.ask("sim.recording"), "result.runs");
    const auto ticks = static_cast<int>(*at(game.ask("sim.hash"), "result.tick").as_number());
    game.ask("sim.reset");
    run("{\"runs\":" + write_json(record) + "}", ticks);
    CHECK(write_json(at(game.ask("sim.hash"), "result.parts")) == hash);
    CHECK(steps() == 9);

    // Back closes it too; Load puts the saved game back, with its menu open; Quit to start begins again.
    run(R"({"actions":{"menu":true}})", 1);
    run(R"({"ui":[{"back":true}]})", 1);
    CHECK_FALSE(has("Continue"));
    run(R"({"actions":{"menu":true}})", 1);
    run(R"({"ui":[{"click":"Load"}]})", 1);
    CHECK(has("Continue"));
    CHECK(steps() == 6);
    run(R"({"ui":[{"click":"Quit to start"}]})", 1);
    CHECK_FALSE(has("Continue"));
    game.step(2);
    CHECK(steps() == 2);
    run(R"({"actions":{"menu":true}})", 1);
    game.ask("sim.input", R"({"ui":[{"click":"Quit"}]})");
    const Json quit = game.ask("sim.step");
    CHECK_MESSAGE(write_json(at(quit, "result.state")) == R"("stopped")", write_json(quit));
}

namespace {

// A tenth of a second of a tone, 48 kHz mono.
std::string tone() {
    std::string out = "RIFF";
    const auto put = [&](std::uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) out += static_cast<char>(v >> (8 * i) & 0xff);
    };
    put(36 + 9600, 4);
    out += "WAVEfmt ";
    put(16, 4), put(1, 2), put(1, 2), put(48000, 4), put(96000, 4), put(2, 2), put(16, 2);
    out += "data";
    put(9600, 4);
    for (int i = 0; i < 4800; ++i) put(i % 100 < 50 ? 8000u : 0xe0c0u, 2);
    return out;
}

}  // namespace

TEST_CASE("a paused game is silent but for what says while_paused, and its picture stands still") {
    test::TempDir dir;
    write(dir.path / "tone.wav", tone());
    Game game(dir.path);
    game.ask("entity.create", R"({"path":"/embers","set":{"Transform":{},"Particles":{"emissive_nits":5000,"rate":200}}})");
    game.step(1);
    game.ask("audio.play", R"({"clip":"tone.wav","loop":true})");
    game.ask("audio.play", R"({"clip":"tone.wav","loop":true,"while_paused":true,"volume":0.5})");
    game.step(10);
    const auto place = [&](double volume) {
        const Json state = game.ask("audio.state");
        const Json voices = at(state, "result.voices");
        for (const Json& voice : *voices.as_array())
            if (std::abs(*voice.find("left")->as_number() - volume * *voices.as_array()->front().find("left")->as_number()) < 1e-4)
                return *voice.find("at_s")->as_number();
        return -1.0;
    };
    const double world = place(1), menu = place(0.5);
    game.ask("game.pause", R"({"paused":true})");
    game.step(1);  // the tick that takes the request is still played
    game.step(1);  // at_s is where the last block began: that tick shows in the first that stands
    const double held = place(1), going = place(0.5);
    CHECK(held > world);
    CHECK(going > menu);
    game.step(4);
    CHECK(place(1) == doctest::Approx(held));
    CHECK(place(0.5) != doctest::Approx(going));
    if (!builtin_registry().find("capture")) return;
    const auto picture = [&](const char* name) {
        const Json taken = game.ask("capture", std::string(R"({"world":"running","width":320,"height":180,"frames":1,"ui":false,)"
                                                           R"("view":{"position":[0,1,4],"look_at":[0,1,0]},"name":")") + name + "\"}");
        return contents(*at(taken, "result.images.0.path").as_string());
    };
    const std::string first = picture("first");
    game.step(30);
    CHECK(picture("second") == first);
    game.ask("game.pause", R"({"paused":false})");
    game.step(30);
    CHECK(picture("third") != first);
}

TEST_CASE("a menu takes the input, ui.press presses by name, game time stands, and the run with its pause repeats") {
    test::TempDir dir;
    write(dir.path / "scripts/pause.ts", R"ts(
export default script({
  always: true,
  state: { open: false, updates: 0, time: 0 },
  update() {
    this.state.updates++
    this.state.time = Date.now()
    if (!this.state.open && this.input.pressed("menu")) { this.state.open = true; aether.call("game.pause", { paused: true }) }
  },
  on_ui(e) {
    if (e.kind === "click" && e.name === "Continue") { this.state.open = false; aether.call("game.pause", { paused: false }) }
  },
  ui() { return this.state.open ? ui.button("Continue") : null },
})
)ts");
    // Goes on only with the game, and counts what it sees of the attack button.
    write(dir.path / "scripts/sword.ts", R"ts(
export default script({
  state: { swings: 0, held: 0 },
  update() {
    if (this.input.pressed("attack")) this.state.swings++
    if (this.input.held("attack")) this.state.held++
    this.entity.transform.position = [this.state.swings, this.state.held, Date.now() / 1000]
  },
})
)ts");
    write(dir.path / "scripts/bag.ts", R"ts(
export default script({
  update() {},
  ui() { return ui.box({ modal: false }, ui.button("Bag"), ui.button("Bag")) },
})
)ts");
    Game game(dir.path);
    game.ask("entity.create", R"({"path":"/pause","set":{"Script":{"file":"scripts/pause.ts"}}})");
    game.ask("entity.create", R"({"path":"/sword","set":{"Transform":{},"Script":{"file":"scripts/sword.ts"}}})");
    const auto sword = [&] {
        const Json found = game.ask("scene.query", R"({"ids":["/sword"],"fields":["Transform.position"],"world":"running"})");
        return write_json(at(found, "result.entities.0.components.Transform.position"));
    };
    game.step(3);
    game.ask("sim.input", R"({"actions":{"menu":true}})");
    game.step(1);  // asks for the pause
    game.step(1);  // and stands
    const std::string stood = sword();
    const Json tree = game.ask("ui.tree");
    CHECK(write_json(tree).find(R"("pressable":"Continue")") != std::string::npos);
    CHECK(write_json(tree).find(R"("focused":true)") != std::string::npos);
    game.ask("sim.input", R"({"actions":{"attack":true},"ticks":4})");
    game.step(4);
    CHECK(sword() == stood);  // not run at all while paused
    // Held while the menu closes, and after: not seen until it is let go.
    game.ask("sim.input", R"({"actions":{"attack":true},"ticks":6})");
    const Json pressed = game.ask("ui.press", R"({"name":"Continue"})");
    CHECK_MESSAGE(pressed.find("error") == nullptr, write_json(pressed));
    game.step(6);
    CHECK(sword().starts_with("[0.0,0.0,"));
    game.step(1);
    game.ask("sim.input", R"({"actions":{"attack":true},"ticks":2})");
    game.step(2);
    CHECK(sword().starts_with("[1.0,2.0,"));

    // The clock of the game stood: 4 ticks of the first pause and the rest are not in it.
    const auto tick = *at(game.ask("sim.hash"), "result.tick").as_number();
    const Json position = *parse_json(sword());
    CHECK((*position.as_array())[2].as_number().value_or(0) < tick / 60.0 - 4.5 / 60.0);

    // Recorded with its pause and its presses, the run repeats.
    const std::string hash = write_json(at(game.ask("sim.hash"), "result.parts"));
    const Json record = at(game.ask("sim.recording"), "result.runs");
    CHECK(write_json(record).find(R"("click":"Continue")") != std::string::npos);
    game.ask("sim.reset");
    game.ask("sim.input", "{\"runs\":" + write_json(record) + "}");
    game.step(static_cast<int>(tick));
    CHECK(write_json(at(game.ask("sim.hash"), "result.parts")) == hash);

    // Two of one name: both are told, and neither is pressed.
    game.ask("sim.reset");
    game.ask("entity.create", R"({"path":"/bag","set":{"Script":{"file":"scripts/bag.ts"}}})");
    game.step(2);
    CHECK(write_json(game.ask("ui.tree")).find("are called") != std::string::npos);
    const Json both = game.call("ui.press", R"({"name":"Bag"})");
    CHECK_MESSAGE(write_json(both).find("a button of /bag and a button of /bag") != std::string::npos, write_json(both));
    const Json none = game.call("ui.press", R"({"name":"Sack"})");
    CHECK_MESSAGE(write_json(none).find("there are \\\"Bag\\\"") != std::string::npos, write_json(none));
}

TEST_CASE("a menu's button that loads a game is not the game's button in it") {
    test::TempDir dir;
    write(dir.path / "scripts/title.ts", R"ts(
export default script({
  always: true,
  state: { open: false },
  update() {
    if (this.input.pressed("menu")) { this.state.open = true; aether.call("game.pause", { paused: true }) }
  },
  on_ui(e) {
    if (e.kind === "click") { this.state.open = false; aether.call("game.load", { slot: "one" }); aether.call("game.pause", { paused: false }) }
  },
  ui() { return this.state.open ? ui.button("Continue") : null },
})
)ts");
    write(dir.path / "scripts/sword.ts", R"ts(
export default script({
  state: { swings: 0, held: 0 },
  update() {
    if (this.input.pressed("attack")) this.state.swings++
    if (this.input.held("attack")) this.state.held++
    this.entity.transform.position = [this.state.swings, this.state.held, 0]
  },
})
)ts");
    Game game(dir.path);
    game.ask("entity.create", R"({"path":"/title","set":{"Script":{"file":"scripts/title.ts"}}})");
    game.ask("entity.create", R"({"path":"/sword","set":{"Transform":{},"Script":{"file":"scripts/sword.ts"}}})");
    const auto sword = [&] {
        const Json found = game.ask("scene.query", R"({"ids":["/sword"],"fields":["Transform.position"],"world":"running"})");
        return write_json(at(found, "result.entities.0.components.Transform.position"));
    };
    game.step(3);
    game.ask("game.save", R"({"slot":"one"})");  // made in play, with no menu open
    game.ask("sim.input", R"({"actions":{"menu":true}})");
    game.step(2);
    // The button that works the menu is also the game's attack, and is still down when the game has been loaded.
    game.ask("sim.input", R"({"actions":{"attack":true},"ticks":5})");
    game.ask("ui.press", R"({"name":"Continue"})");
    game.step(5);
    CHECK(sword().starts_with("[0.0,0.0,"));
    // Let go and pressed again, it is the game's.
    game.step(1);
    game.ask("sim.input", R"({"actions":{"attack":true},"ticks":2})");
    game.step(2);
    CHECK(sword().starts_with("[1.0,2.0,"));
}
