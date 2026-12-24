// Saved games: the same inputs after a load make the same run, and what is damaged or does not fit is refused or said.
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>

#include <doctest/doctest.h>

#include "harness.h"

using namespace aether;
using namespace aether::nexus;
using namespace test;

namespace {

namespace fs = std::filesystem;

std::string contents(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}
void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// One engine at a time on a project, as one process after another.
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
    double x(const char* path) {
        const Json found = ask("scene.query", std::string(R"({"ids":[")") + path + R"("],"fields":["Transform.position"],"world":"running"})");
        const Json position = at(found, "result.entities.0.components.Transform.position");
        return position.as_array() ? (*position.as_array())[0].as_number().value_or(-1e9) : -1e9;
    }
    std::vector<std::string> run(int ticks) {
        std::vector<std::string> out;
        for (int i = 0; i < ticks; ++i) {
            step(1);
            out.push_back(write_json(at(ask("sim.hash"), "result")));
        }
        return out;
    }
};

// State of every kind, chance, contacts, pressed and released, crates that tumble, a character that pushes them.
constexpr std::string_view kWalker = R"ts(
type Mark = { at: number }
export default script({
  state: { n: 0, seen: new Set<number>(), by: new Map<string, Mark>(), grid: new Float32Array(3), rolls: [] as number[],
           friend: undefined as undefined | Entity, last: null as null | Mark, odd: [NaN, -0, Infinity] },
  update() {
    const s = this.state
    s.n++
    s.rolls.push(Math.random())
    if (s.rolls.length > 4) s.rolls.shift()
    if (s.n % 7 === 0) { s.last = { at: s.n }; s.by.set("k" + (s.n % 3), s.last); s.seen.add(s.n % 11) }
    s.grid[s.n % 3]! += 0.25
    s.friend = find("/zone")
    const jump = this.input.pressed("jump")
    aether.call("sim.move", { entity: this.entity.id, velocity: [this.input.move[0] * 3, 0, -this.input.move[1] * 3], jump })
  },
})
)ts";
constexpr std::string_view kZone = R"ts(
export default script({
  state: { came: 0, left: 0 },
  on_enter() { this.state.came++ },
  on_leave() { this.state.left++; this.entity.transform.position = [this.state.left * 0.001 + Math.random() * 0.001, 1, 0] },
  update() {},
})
)ts";

void build(const fs::path& project) {
    write(project / "scripts/walker.ts", kWalker);
    write(project / "scripts/zone.ts", kZone);
    Game g(project);
    const auto create = [&](const char* args) { g.ask("entity.create", args); };
    create(R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[40,1,40]},"Collider":{}}})");
    create(R"({"path":"/zone","set":{"Transform":{"position":[0,1,0]},"Collider":{"sensor":true,"size":[2,2,2]},"Script":{"file":"scripts/zone.ts"}}})");
    create(R"({"path":"/walker","set":{"Transform":{"position":[0,0.95,4]},"CharacterController":{},"Script":{"file":"scripts/walker.ts"}}})");
    for (int i = 0; i < 6; ++i)
        g.ask("entity.create", R"({"path":"/crate)" + std::to_string(i) + R"(","set":{"Transform":{"position":[)" + std::to_string(0.15 * i - 0.4) + "," +
                                   std::to_string(1 + 0.7 * i) + R"(,0.2]},"Collider":{"size":[0.5,0.5,0.5]},"RigidBody":{}}})");
    g.ask("scene.save", R"({"path":"level.scene"})");
}

void play(Game& g) {
    g.ask("sim.input", R"({"actions":{"move":[0,1]},"ticks":100,"at":1})");
    g.ask("sim.input", R"({"actions":{"jump":true},"ticks":3,"at":40})");
}
void go_on(Game& g) {
    g.ask("sim.input", R"({"actions":{"move":[0,1]},"ticks":30,"at":61})");
    g.ask("sim.input", R"({"actions":{"move":[0.3,-1]},"ticks":60,"at":91})");
    g.ask("sim.input", R"({"actions":{"jump":true},"ticks":2,"at":120})");
}
void open(Game& g) { g.ask("scene.load", R"({"path":"level.scene"})"); }

TEST_CASE("a game saved and loaded in a new engine goes on as the one that was not stopped") {
    TempDir dir;
    build(dir.path);
    std::vector<std::string> went;
    std::string at_save;
    {
        Game g(dir.path);
        open(g);
        play(g);
        g.step(60);
        const Json saved = g.ask("game.save", R"({"slot":"one"})");
        CHECK(str(saved, "result.path") == "saves/one.save");
        at_save = write_json(at(g.ask("sim.hash"), "result"));
        go_on(g);
        went = g.run(150);
    }
    Game g(dir.path);
    open(g);
    const Json loaded = g.ask("game.load", R"({"slot":"one"})");
    CHECK(num(loaded, "result.tick") == 60);
    CHECK_MESSAGE(write_json(at(loaded, "result.warnings")) == "[]", write_json(loaded));
    CHECK(write_json(at(g.ask("sim.hash"), "result")) == at_save);
    go_on(g);
    const std::vector<std::string> again = g.run(150);
    for (std::size_t i = 0; i < went.size(); ++i) REQUIRE_MESSAGE(again[i] == went[i], went[i] << "\n" << again[i]);
    CHECK(str(at(g.ask("game.saves"), "result.saves.0"), "slot") == "one");
    // And once more, over a run that is under way.
    g.ask("game.load", R"({"slot":"one"})");
    CHECK(write_json(at(g.ask("sim.hash"), "result")) == at_save);
}

TEST_CASE("a damaged save is refused and what runs goes on; a slot is only a name") {
    TempDir dir;
    build(dir.path);
    Game g(dir.path);
    open(g);
    g.step(10);
    g.ask("game.save", R"({"slot":"one"})");
    g.step(10);
    const std::string before = write_json(at(g.ask("sim.hash"), "result"));
    const std::string good = contents(dir.path / "saves/one.save");
    std::string flipped = good;
    flipped[good.size() / 2] = flipped[good.size() / 2] == '1' ? '2' : '1';
    for (const std::string& bad : {flipped, good.substr(0, good.size() - 7), std::string("aether.save 1 0 0\n"), std::string("{}"), std::string()}) {
        write(dir.path / "saves/bad.save", bad);
        const Json refused = g.call("game.load", R"({"slot":"bad"})");
        CHECK_FALSE(ok(refused));
    }
    CHECK(write_json(at(g.ask("sim.hash"), "result")) == before);
    for (const char* slot : {"../one", "a/b", "", "one.save"})
        CHECK_FALSE(ok(g.call("game.save", std::string(R"({"slot":")") + slot + "\"}")));
    g.ask("sim.reset");
    CHECK_FALSE(ok(g.call("game.save", R"({"slot":"one"})")));
}

TEST_CASE("a patched scene takes the save by id, and another kind of thing under an id is left alone") {
    TempDir dir;
    build(dir.path);
    {
        Game g(dir.path);
        open(g);
        g.step(30);
        g.ask("game.save", R"({"slot":"one"})");
    }
    Game g(dir.path);
    open(g);
    // One crate is now a lamp, another has only moved in the file.
    g.ask("entity.destroy", R"({"entity":"/crate0"})");
    g.ask("entity.patch", R"({"entity":"/crate1","patch":{"Name":{"value":"lamp"}}})");
    g.ask("entity.remove", R"({"entity":"/lamp","components":["Collider","RigidBody"]})");
    g.ask("entity.set", R"({"entity":"/lamp","set":{"PointLight":{}}})");
    const Json loaded = g.ask("game.load", R"({"slot":"one"})");
    const std::string warnings = write_json(at(loaded, "result.warnings"));
    CHECK_MESSAGE(warnings.find("the scene has changed") != std::string::npos, warnings);
    CHECK_MESSAGE(warnings.find("is not in the scene any more") != std::string::npos, warnings);
    CHECK_MESSAGE(warnings.find("another kind of thing") != std::string::npos, warnings);
    CHECK_MESSAGE(warnings.find("not_exact") != std::string::npos, warnings);
    CHECK(g.x("/crate2") == doctest::Approx(-0.1).epsilon(0.5));
    g.step(5);
}

TEST_CASE("a script saves when its tick is over; what cannot be written down is named; module variables are warned of") {
    TempDir dir;
    write(dir.path / "scripts/saver.ts", "export default script({\n  state: { n: 0 },\n  update() { if (++this.state.n === 3) aether.call(\"game.save\", { slot: \"auto\" }) },\n})\n");
    write(dir.path / "scripts/holds.ts", "export default script({\n  state: { later: null as null | (() => void) },\n  update() { this.state.later = () => {} },\n})\n");
    write(dir.path / "scripts/counts.ts",
          "let hits = 0\nlet kept = 1\nconst list: number[] = []\nvar last = 0\nexport default script({\n  update() { hits++; [last] = [kept]; list.push(last) },\n})\n");
    Game g(dir.path);
    g.ask("entity.create", R"({"path":"/a","set":{"Transform":{},"Script":{"file":"scripts/saver.ts"}}})");
    g.step(5);
    Game& same = g;
    const Json saves = same.ask("game.saves");
    CHECK(str(at(saves, "result.saves.0"), "slot") == "auto");
    CHECK(num(at(saves, "result.saves.0"), "tick") == 3);
    const Json checked = g.ask("script.check", R"({"file":"scripts/counts.ts"})");
    const std::string warnings = write_json(at(checked, "result.warnings"));
    CHECK_MESSAGE(warnings.find("hits is not saved") != std::string::npos, write_json(checked));
    CHECK(warnings.find("last is not saved") != std::string::npos);
    CHECK(warnings.find("kept is not") == std::string::npos);
    CHECK(warnings.find("list is not") == std::string::npos);
    g.ask("entity.create", R"({"path":"/b","set":{"Transform":{},"Script":{"file":"scripts/holds.ts"}}})");
    g.ask("sim.reset");
    g.step(2);
    const Json refused = g.call("game.save", R"({"slot":"no"})");
    CHECK_FALSE(ok(refused));
    CHECK_MESSAGE(write_json(refused).find("this.state.later") != std::string::npos, write_json(refused));
}

}  // namespace
