// Saved games: the same inputs after a load make the same run, and what is damaged or does not fit is refused or said.
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <thread>

#include <doctest/doctest.h>

#include "aether/core/json.h"
#include "aether/scene/serialize.h"
#include "aether/script/runtime.h"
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

std::string tone();

void build(const fs::path& project, bool scripted = true) {
    write(project / "scripts/walker.ts", kWalker);
    write(project / "scripts/zone.ts", kZone);
    Game g(project);
    const auto create = [&](const char* args) { g.ask("entity.create", args); };
    create(R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[40,1,40]},"Collider":{}}})");
    // Without the scripts where nothing runs them: putting one on starts the compiler, to check it.
    const auto with = [&](const char* file) { return scripted ? std::string(R"(,"Script":{"file":")") + file + R"("})" : std::string(); };
    create((R"({"path":"/zone","set":{"Transform":{"position":[0,1,0]},"Collider":{"sensor":true,"size":[2,2,2]})" + with("scripts/zone.ts") + "}}").c_str());
    create((R"({"path":"/walker","set":{"Transform":{"position":[0,0.95,4]},"CharacterController":{})" + with("scripts/walker.ts") + "}}").c_str());
    for (int i = 0; i < 6; ++i)
        g.ask("entity.create", R"({"path":"/crate)" + std::to_string(i) + R"(","set":{"Transform":{"position":[)" + std::to_string(0.15 * i - 0.4) + "," +
                                   std::to_string(1 + 0.7 * i) + R"(,0.2]},"Collider":{"size":[0.5,0.5,0.5]},"RigidBody":{}}})");
    create(R"({"path":"/runner","set":{"Transform":{"position":[-6,0.95,-6]},"CharacterController":{}}})");
    write(project / "tone.wav", tone());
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

TEST_CASE("a game that made entities before it was saved goes on exactly in a later start") {
    TempDir dir;
    write(dir.path / "scripts/maker.ts", R"ts(export default script({
  state: { n: 0, made: [] as string[] },
  update() {
    if (++this.state.n % 7 !== 0) return
    const path = "/made" + this.state.n
    aether.call("entity.create", { path, set: { Transform: { position: [this.state.n % 3, 4, 0] }, Collider: {}, RigidBody: {} } })
    this.state.made.push(find(path)!.id)
  },
})
)ts");
    std::vector<std::string> went;
    {
        Game g(dir.path);
        g.ask("entity.create", R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[20,1,20]},"Collider":{}}})");
        g.ask("entity.create", R"({"path":"/maker","set":{"Script":{"file":"scripts/maker.ts"}}})");
        g.ask("scene.save", R"({"path":"level.scene"})");
        g.step(60);
        g.ask("game.save", R"({"slot":"one"})");
        went = g.run(40);
    }
    CHECK(went.front() != went.back());
    Game g(dir.path);
    open(g);
    const Json loaded = g.ask("game.load", R"({"slot":"one"})");
    CHECK_MESSAGE(write_json(at(loaded, "result.warnings")) == "[]", write_json(loaded));
    const std::vector<std::string> again = g.run(40);
    for (std::size_t i = 0; i < went.size(); ++i) REQUIRE_MESSAGE(again[i] == went[i], went[i] << "\n" << again[i]);
}

// A second of a tone, as small as a sound file gets.
std::string tone() {
    constexpr std::uint32_t kRate = 8000;
    std::string out = "RIFF";
    const auto number = [&](std::uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) out += static_cast<char>(v >> (8 * i));
    };
    number(36 + 2 * kRate, 4);
    out += "WAVEfmt ";
    number(16, 4), number(1, 2), number(1, 2), number(kRate, 4), number(2 * kRate, 4), number(2, 2), number(16, 2);
    out += "data";
    number(2 * kRate, 4);
    for (std::uint32_t i = 0; i < kRate; ++i) number((i / 20 % 2) ? 3000u : 0u, 2);
    return out;
}

// Two that want past each other in a passage, one that follows, a crate that falls into their way and becomes part of the
// ground they walk round (which takes the mesh a few ticks to build), a sound that loops and one that ends.
void build_hunt(const fs::path& project) {
    write(project / "tone.wav", tone());
    Game g(project);
    const auto create = [&](const char* args) { g.ask("entity.create", args); };
    create(R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[30,1,20]},"Collider":{}}})");
    create(R"({"path":"/left","set":{"Transform":{"position":[0,1,-1.6]},"Collider":{"size":[8,2,0.4]}}})");
    create(R"({"path":"/right","set":{"Transform":{"position":[0,1,1.6]},"Collider":{"size":[8,2,0.4]}}})");
    create(R"({"path":"/east","set":{"Transform":{"position":[-6,0.95,0]},"CharacterController":{"speed":2}}})");
    create(R"({"path":"/west","set":{"Transform":{"position":[6,0.95,0.1]},"CharacterController":{"speed":2}}})");
    create(R"({"path":"/dog","set":{"Transform":{"position":[-8,0.95,3]},"CharacterController":{"speed":3}}})");
    create(R"({"path":"/crate","set":{"Transform":{"position":[0.5,3,0.7]},"Collider":{"size":[0.8,0.8,0.8]},"RigidBody":{}}})");
    g.ask("scene.save", R"({"path":"level.scene"})");
}
void hunt(Game& g) {
    g.ask("sim.step", R"({"ticks":1})");
    g.ask("nav.go", R"({"entity":"/east","to":[6,0,0]})");
    g.ask("nav.go", R"({"entity":"/west","to":[-6,0,0]})");
    g.ask("nav.go", R"({"entity":"/dog","follow":"/west"})");
    g.ask("audio.play", R"({"clip":"tone.wav","loop":true,"entity":"/dog"})");
    g.ask("audio.play", R"({"clip":"tone.wav","position":[1,1,1],"pitch":0.7})");
}

TEST_CASE("a game saved while characters are under way and sounds play goes on the same, whenever it was saved") {
    TempDir dir;
    build_hunt(dir.path);
    constexpr int kTicks = 330, kAfter = 45;
    // Every tick around the crate's coming to rest, when the ground is built anew, and some before and after.
    std::vector<int> saves{2, 3, 30, 120, 180, 250};
    for (int t = 60; t < 110; ++t) saves.push_back(t);
    std::ranges::sort(saves);
    std::vector<std::string> went(kTicks + 1);
    std::string under_way;
    {
        Game g(dir.path);
        open(g);
        hunt(g);
        for (int t = 2; t <= kTicks; ++t) {
            g.step(1);
            went[static_cast<std::size_t>(t)] = write_json(at(g.ask("sim.hash"), "result"));
            if (std::ranges::binary_search(saves, t)) g.ask("game.save", R"({"slot":"t)" + std::to_string(t) + "\"}");
            if (t == 90) under_way = write_json(at(g.ask("nav.state"), "result"));
        }
    }
    CHECK_MESSAGE(under_way.find("on_way") != std::string::npos, under_way);
    // The saves did meet what is hard to hold: ground still being built, and one stepping aside for another.
    int building = 0, aside = 0;
    for (const int t : saves) {
        const std::string text = contents(dir.path / ("saves/t" + std::to_string(t) + ".save"));
        building += text.find("\"launched\":[") != std::string::npos ? 1 : 0;
        for (std::size_t at = text.find("\"yields\":"); at != std::string::npos; at = text.find("\"yields\":", at + 1)) aside += text[at + 9] != '0' ? 1 : 0;
    }
    CHECK_MESSAGE(building > 0, "no save while the ground was being built");
    CHECK_MESSAGE(aside > 0, "no save while one gave way");
    Game g(dir.path);
    open(g);
    for (const int from : saves) {
        const Json loaded = g.ask("game.load", R"({"slot":"t)" + std::to_string(from) + "\"}");
        CHECK_MESSAGE(write_json(at(loaded, "result.warnings")) == "[]", write_json(loaded));
        for (int t = from; t < std::min(from + kAfter, kTicks + 1); ++t) {
            if (t > from) g.step(1);
            const std::string now = write_json(at(g.ask("sim.hash"), "result"));
            REQUIRE_MESSAGE(now == went[static_cast<std::size_t>(t)], "saved at " << from << ", tick " << t << "\n" << went[static_cast<std::size_t>(t)] << "\n" << now);
        }
    }
}

TEST_CASE("loading over walkers under way, and twice in a row, gives the saved run each time") {
    TempDir dir;
    build_hunt(dir.path);
    Game g(dir.path);
    open(g);
    hunt(g);
    std::map<int, std::string> went;
    for (int t = 2; t <= 120; ++t) {
        g.step(1);
        if (t == 30 || t == 90) g.ask("game.save", R"({"slot":"t)" + std::to_string(t) + "\"}");
        if (t >= 30) went[t] = write_json(at(g.ask("sim.hash"), "result"));
    }
    const auto load = [&](int t) {
        g.ask("game.load", R"({"slot":"t)" + std::to_string(t) + "\"}");
        CHECK(write_json(at(g.ask("sim.hash"), "result")) == went[t]);
    };
    const auto go_on = [&](int from) {
        for (int t = from + 1; t <= from + 20; ++t) {
            g.step(1);
            REQUIRE_MESSAGE(write_json(at(g.ask("sim.hash"), "result")) == went[t], "from " << from << ", tick " << t);
        }
    };
    CHECK(write_json(at(g.ask("nav.state"), "result")).find("on_way") != std::string::npos);
    load(30);  // into a running game with walkers under way
    load(30);  // and again at once
    go_on(30);
    load(90);
    load(90);
    go_on(90);
    load(30);
    go_on(30);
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

TEST_CASE("a game that could not be loaded again is not saved, and what was saved before stays") {
    TempDir dir;
    build(dir.path);
    Game g(dir.path);
    open(g);
    g.step(3);
    g.ask("game.save", R"({"slot":"one"})");
    const std::string good = contents(dir.path / "saves/one.save");
    // Each Transform is one that a scene may have, and the last body is 1e12 m out.
    g.ask("entity.create", R"({"path":"/far","set":{"Transform":{"scale":[1000000,1000000,1000000]}}})");
    g.ask("entity.create", R"({"path":"/far/away","set":{"Transform":{"position":[1000000,0,0]},"Collider":{"shape":"box","size":[1,1,1]},"RigidBody":{"kinematic":true}}})");
    g.step(2);
    const Json refused = g.call("game.save", R"({"slot":"one"})");
    CHECK_FALSE(ok(refused));
    const std::string why = write_json(refused);
    INFO(why);
    CHECK(why.contains("too far out or too fast for a saved game"));
    CHECK(why.contains("1e+12 m"));
    CHECK(contents(dir.path / "saves/one.save") == good);
    CHECK(ok(g.call("sim.hash", "{}")));
    g.ask("entity.destroy", R"({"entity":"/far"})");
    g.step(2);
    g.ask("game.save", R"({"slot":"one"})");
    g.ask("game.load", R"({"slot":"one"})");
}

TEST_CASE("a saved game holds whole entities, and knows its scene again when that is saved without its defaults") {
    TempDir dir;
    build(dir.path);
    const fs::path level = dir.path / "level.scene";
    // The file as engines wrote it that put down every field.
    write(level, scene::save_scene(scene::load_scene(contents(level)).value(), scene::kSceneLimits, scene::Fields::all).value());
    const auto whole = fs::file_size(level);
    std::string state;
    {
        Game g(dir.path);
        open(g);
        g.step(30);
        g.ask("game.save", R"({"slot":"one"})");
        state = write_json(at(g.ask("sim.hash"), "result.parts.scene"));
        const std::string saved = contents(dir.path / "saves" / "one.save");
        const Json body = parse_json(std::string_view(saved).substr(saved.find('\n') + 1)).value();
        std::size_t bodies = 0;
        for (const Json& one : *body.find("changed")->as_array())
            if (const Json* rigid = one.find("is")->find("components")->find("RigidBody")) {
                ++bodies;
                CHECK(rigid->as_object()->size() == scene::find_component("RigidBody")->fields.size());
            }
        CHECK(bodies > 0);
    }
    {
        Game g(dir.path);
        open(g);
        g.ask("scene.save");
        CHECK(fs::file_size(level) < whole / 2);
    }
    Game g(dir.path);
    open(g);
    const std::string warnings = write_json(at(g.ask("game.load", R"({"slot":"one"})"), "result.warnings"));
    CHECK_MESSAGE(warnings.find("the scene has changed") == std::string::npos, warnings);
    CHECK(write_json(at(g.ask("sim.hash"), "result.parts.scene")) == state);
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

// ---- crafted saves: players hand them to each other, so the hash is made right again after every change

std::string sealed(std::string_view body) {
    std::uint64_t digest = 14695981039346656037ull;
    for (const char c : body) digest = (digest ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return std::format("aether.save 1 {:016x} {}\n", digest, body.size()) + std::string(body);
}
constexpr std::string_view kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::string bytes_of(std::string_view text) {
    std::string out;
    std::uint32_t v = 0;
    int bits = 0;
    for (const char c : text) {
        if (c == '=') break;
        v = v << 6 | static_cast<std::uint32_t>(kDigits.find(c));
        if ((bits += 6) >= 8) out += static_cast<char>((v >> (bits -= 8)) & 255);
    }
    return out;
}
std::string base64_of(std::string_view bytes) {
    std::string out;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 3; ++k) v = v << 8 | (k < n ? static_cast<unsigned char>(bytes[i + k]) : 0u);
        for (std::size_t k = 0; k < 4; ++k) out += k <= n ? kDigits[(v >> (18 - 6 * k)) & 63] : '=';
    }
    return out;
}

// The value at a path of keys and indices, replaced by what `change` makes of it.
using Change = std::function<Json(const Json&)>;
Json changed_at(const Json& value, std::span<const std::string> path, const Change& change) {
    if (path.empty()) return change(value);
    if (const Json::Object* o = value.as_object()) {
        Json::Object out = *o;
        for (auto& [key, one] : out)
            if (key == path.front()) one = changed_at(one, path.subspan(1), change);
        return Json(std::move(out));
    }
    Json::Array out = value.as_array() ? *value.as_array() : Json::Array{};
    const std::size_t i = std::stoul(path.front());
    if (i < out.size()) out[i] = changed_at(out[i], path.subspan(1), change);
    return Json(std::move(out));
}
Json with(const Json& body, std::initializer_list<std::string> path, const Json& value) {
    return changed_at(body, std::vector<std::string>(path), [&](const Json&) { return value; });
}

struct Crafter {
    std::mt19937_64 random;
    std::uint64_t below(std::uint64_t n) { return n ? random() % n : 0; }

    Json odd() {
        static const std::uint64_t kWhole[] = {0, 1, 2, 3, 4, 5, 7, 255, 256, 65535, 65536, 0x7fffffffull, 0xffffffffull, 0x100000000ull,
                                               0x7fffffffffffffffull, 0xffffffffffffffffull};
        static const double kNumber[] = {-1, -0.0, 0.5, 1e9, -1e9, 3.4e38, 1e39, 1e308, 1e-45};
        static const char* kText[] = {"", "e_0", "e_1", "e_ffffffffffffffff", "e_10000000000000000", "x", "[]", "[0,[[\"A\",[]]]]", "scripts/walker.ts",
                                      "scripts/none.ts", "../x", "__proto__", "constructor"};
        switch (below(9)) {
            case 0: return Json(kWhole[below(std::size(kWhole))]);
            case 1: return Json(kNumber[below(std::size(kNumber))]);
            case 2: return Json();
            case 3: return Json(below(2) == 0);
            case 4: return Json(kText[below(std::size(kText))]);
            case 5: return Json::make_array();
            case 6: return Json::make_object();
            case 7: return Json(std::string(1 + below(5000), 'a'));
            default: {
                Json deep = Json::make_array();
                for (std::uint64_t i = below(40); i > 0; --i) deep = Json(Json::Array{std::move(deep)});
                return deep;
            }
        }
    }
    // One change somewhere below: walked down at random, so that the few big lists do not take all the tries.
    Json somewhere(const Json& value) {
        const Json::Object* object = value.as_object();
        const Json::Array* array = value.as_array();
        const std::size_t n = object ? object->size() : array ? array->size() : 0;
        if (n && below(8) != 0) {
            const std::size_t i = below(n);
            if (object) {
                Json::Object out = *object;
                if (below(30) == 0) out.erase(out.begin() + static_cast<std::ptrdiff_t>(i));
                else out[i].second = somewhere(out[i].second);
                return Json(std::move(out));
            }
            Json::Array out = *array;
            const auto at = out.begin() + static_cast<std::ptrdiff_t>(i);
            switch (below(20)) {
                case 0: out.erase(at); break;
                case 1: out.insert(at, Json(out[i])); break;
                case 2: out[i] = out[below(n)]; break;
                case 3: out.resize(below(n)); break;
                default: out[i] = somewhere(out[i]);
            }
            return Json(std::move(out));
        }
        if (const std::string* text = value.as_string(); text && !text->empty() && below(3) != 0) {
            std::string out = *text;
            if (below(4) == 0) out.resize(below(out.size()));
            else out[below(out.size())] = "0123456789abcdefe_[]{}\",.-ASMDTOnube"[below(36)];
            return Json(std::move(out));
        }
        if (const auto number = value.as_number(); number && below(2) == 0) return Json(value.as_uint() ? Json(*value.as_uint() ^ (1ull << below(34))) : Json(*number * -3 + 1));
        return odd();
    }
    void damage(std::string& bytes) {
        static const std::uint32_t kWord[] = {0, 1, 2, 3, 4, 5, 255, 256, 65535, 65536, 0x7fffffffu, 0x80000000u, 0xffffffffu, 0x7f800000u, 0x7fc00000u,
                                              0x7f7fffffu, 0x00800001u, 0x008fffffu};
        for (std::uint64_t n = 1 + below(6); n > 0 && !bytes.empty(); --n) {
            const std::size_t at = below(bytes.size());
            switch (below(6)) {
                case 0: bytes[at] = static_cast<char>(random()); break;
                case 1: bytes[at] = static_cast<char>(bytes[at] ^ (1 << below(8))); break;
                case 2:
                case 3: {
                    const std::uint32_t word = kWord[below(std::size(kWord))];
                    std::memcpy(bytes.data() + at, &word, std::min<std::size_t>(4, bytes.size() - at));
                    break;
                }
                case 4: bytes.resize(at); break;
                default: bytes.insert(at, bytes.substr(below(bytes.size()), 1 + below(64)));
            }
        }
    }
    std::string crafted(const Json& body) {
        const std::uint64_t kind = below(10);
        if (kind < 4) {  // Jolt's record
            std::string exact = bytes_of(*body.find("physics")->find("exact")->as_string());
            damage(exact);
            return sealed(write_json(with(body, {"physics", "exact"}, base64_of(exact))));
        }
        if (kind == 4) {
            std::string text = write_json(body);
            damage(text);
            return sealed(text);
        }
        Json out = below(6) == 0 ? with(body, {"physics", "build"}, "another") : body;  // the other way bodies are taken in
        for (std::uint64_t n = 1 + below(below(4) == 0 ? 4 : 1); n > 0; --n) out = somewhere(out);
        return sealed(write_json(out));
    }
};

// A good save with a bit of everything, and the engine that made it. Without `walking` nobody walks on the walkable
// areas, which then are not saved and not built again at each load.
Json good_save(Game& g, const fs::path& project, bool walking = true) {
    open(g);
    play(g);
    g.step(1);
    if (walking) g.ask("nav.go", R"({"entity":"/runner","to":[6,0,-6]})");
    g.ask("audio.play", R"({"clip":"tone.wav","loop":true,"entity":"/runner"})");
    if (walking) {
        g.ask("author.area", R"({"author":"ann","area":[0,0,0.5,0.5]})");
        g.ask("author.load", R"j({"author":"ann","entity":"/runner","source":"export default script({ state: { n: 0 }, update() { game.send('n', ++this.state.n) }, on_message() {}, ui() { return ui.text('n') } })"})j");
    }
    g.step(59);
    if (walking) g.ask("author.send", R"({"author":"ann","entity":"/runner","name":"hello","data":[1,2]})");
    g.ask("game.save", R"({"slot":"good"})");
    const std::string text = contents(project / "saves/good.save");
    auto parsed = parse_json(std::string_view(text).substr(text.find('\n') + 1));
    REQUIRE(parsed);
    // Nothing here has a skeleton, so the animation is written by hand.
    const std::string walker = "e_" + std::string("0000000000000003");
    auto poses = parse_json(R"([{"seen":{"id":")" + walker + R"(","components":{"Animator":{}}},"layers":[["idle",0.5,1,true,0.2,0]]}])");
    REQUIRE(poses);
    return with(*parsed, {"animation"}, *poses);
}

TEST_CASE("a crafted save gives the authors of scripts no more than they may have") {
    TempDir dir;
    build(dir.path);
    Game g(dir.path);
    const Json body = good_save(g, dir.path);
    const auto loads = [&](const Json& saved) {
        write(dir.path / "saves/bad.save", sealed(write_json(saved)));
        return test::ok(g.call("game.load", R"({"slot":"bad"})"));
    };
    CHECK(loads(body));
    const Json ann = at(body, "authors.authors.0");
    REQUIRE(str(ann, "author") == "ann");
    REQUIRE(at(ann, "mail").as_array()->size() == 1);
    const Json runner = at(ann, "scripts.0.0");
    const auto only = [&](std::initializer_list<Json> authors) { return with(body, {"authors", "authors"}, Json(Json::Array(authors))); };
    const auto changed = [&](const char* key, const Json& value) { return only({with(ann, {key}, value)}); };
    const auto many = [](std::size_t n, const Json& one) { return Json(Json::Array(n, one)); };
    CHECK(loads(only({ann})));
    CHECK_FALSE(loads(only({ann, with(ann, {"author"}, "bob")})));  // both on one entity
    CHECK_FALSE(loads(changed("author", "a\nb")));
    CHECK_FALSE(loads(changed("scripts", Json(Json::Array{Json(Json::Array{runner, std::string(70'000, ' ')})}))));
    const Json fits(Json::Array{runner, "x", std::string(4000, 'x')}), too_long(Json::Array{runner, "x", std::string(5000, 'x')});
    for (const char* key : {"mail", "sent"}) {
        CHECK(loads(changed(key, many(100, fits))));
        CHECK_FALSE(loads(changed(key, many(1, too_long))));
        CHECK_FALSE(loads(changed(key, many(201, fits))));
        CHECK_FALSE(loads(changed(key, many(1, Json(Json::Array{runner, std::string(65, 'x'), 1})))));
    }
    const Json press = *parse_json(R"({"kind":"click","name":"x"})");
    CHECK(loads(changed("events", many(50, Json(Json::Array{runner, press})))));
    CHECK_FALSE(loads(changed("events", many(51, Json(Json::Array{runner, press})))));
    // For an entity that is gone: left out.
    CHECK(loads(changed("mail", many(1, Json(Json::Array{std::uint64_t{999}, "x", 1})))));
    g.step(5);
}

// Eight squares of 10 m that the game makes, in a row along x. One crate falls onto the first, one lies on the second.
constexpr int kPieces = 8;
std::string square(int i, double y) {
    const auto corner = [&](double x, double z) { return std::format("{},{},{}", 10 * i + x, y, z); };
    return std::format(R"({{"name":"ground/{}","positions":[{},{},{},{}],"indices":[0,1,2,0,2,3]}})", i, corner(-5, -5), corner(-5, 5), corner(5, 5), corner(5, -5));
}
void build_ground(const fs::path& project, const char* scene = "level.scene") {
    Game g(project);
    for (int i = 0; i < kPieces; ++i)
        g.ask("entity.create", std::format(R"({{"path":"/ground{0}","set":{{"Transform":{{}},"MeshRenderer":{{"mesh":"runtime:ground/{0}"}},"Collider":{{"shape":"mesh"}}}}}})", i));
    g.ask("entity.create", R"({"path":"/falls","set":{"Transform":{"position":[0.3,6,0],"rotation":[0.2,0.1,0,0.97]},"Collider":{},"RigidBody":{}}})");
    g.ask("entity.create", R"({"path":"/lies","set":{"Transform":{"position":[10,0.5,0]},"Collider":{},"RigidBody":{}}})");
    g.ask("scene.save", std::format(R"({{"path":"{}"}})", scene));
}
void make_ground(Game& g) {
    for (int i = 0; i < kPieces; ++i) g.ask("mesh.set", square(i, 0));
}
double y_of(Game& g, const char* path) {
    const Json found = g.ask("scene.query", std::format(R"({{"ids":["{}"],"fields":["Transform.position"],"world":"running"}})", path));
    return num(found, "result.entities.0.components.Transform.position.1");
}
std::size_t meshes_of(Game& g) { return at(g.ask("mesh.list"), "result.meshes").as_array()->size(); }
Json body_of(const fs::path& file) {
    const std::string text = contents(file);
    return J(text.substr(text.find('\n') + 1));
}

TEST_CASE("a ground that the game made is there again before the bodies are") {
    TempDir dir;
    bool in_a_level = false;
    SUBCASE("in the first scene") {}
    SUBCASE("in a level") { in_a_level = true; }
    build_ground(dir.path, in_a_level ? "cascades.scene" : "level.scene");
    const auto begin = [&](Game& g) {
        if (in_a_level) {
            g.step(1);
            g.ask("game.load_level", R"({"path":"cascades.scene"})");
        } else {
            open(g);
        }
        g.step(1);
        make_ground(g);
    };
    std::vector<std::string> went;
    std::string at_save;
    {
        Game g(dir.path);
        begin(g);
        g.step(30);
        REQUIRE(y_of(g, "/falls") > 1.5);  // in the air
        g.ask("game.save", R"({"slot":"one"})");
        at_save = write_json(at(g.ask("sim.hash"), "result"));
        went = g.run(150);
        CHECK(y_of(g, "/falls") < 1);
        CHECK(y_of(g, "/lies") == doctest::Approx(0.5).epsilon(0.05));
        // Over the run that saved it.
        const Json over = g.ask("game.load", R"({"slot":"one"})");
        CHECK_MESSAGE(write_json(at(over, "result.warnings")) == "[]", write_json(over));
        CHECK(write_json(at(g.ask("sim.hash"), "result")) == at_save);
    }
    // In a later start, whether the game makes the same ground again at once, later, or never.
    for (const int again_at : {0, 40, 1000}) {
        Game g(dir.path);
        if (!in_a_level) open(g);
        const Json loaded = g.ask("game.load", R"({"slot":"one"})");
        CHECK_MESSAGE(write_json(at(loaded, "result.warnings")) == "[]", write_json(loaded));
        CHECK(write_json(at(g.ask("sim.hash"), "result")) == at_save);
        CHECK(meshes_of(g) == 0);  // nothing is drawn of it
        for (std::size_t i = 0; i < went.size(); ++i) {
            if (static_cast<int>(i) == again_at) make_ground(g);
            g.step(1);
            const std::string now = write_json(at(g.ask("sim.hash"), "result"));
            REQUIRE_MESSAGE(now == went[i], "made again at ", again_at, ", tick ", i, ": ", went[i], "\n", now);
        }
        // A save of it has the ground too, made again or not.
        g.ask("game.save", R"({"slot":"two"})");
        const Json second = g.ask("game.load", R"({"slot":"two"})");
        CHECK_MESSAGE(write_json(at(second, "result.warnings")) == "[]", write_json(second));
        // The game's own word counts: another ground, and none.
        g.ask("mesh.set", square(0, -2));
        CHECK(at(g.ask("mesh.remove", R"({"name":"ground/1"})"), "result.removed").as_bool() == true);
        CHECK(at(g.ask("mesh.remove", R"({"name":"ground/1"})"), "result.removed").as_bool() == false);
        g.step(120);
        CHECK(y_of(g, "/falls") < -1);
        CHECK(y_of(g, "/lies") < -5);
    }
}

TEST_CASE("a refused load leaves the run as it was, with the meshes that the game made") {
    TempDir dir;
    build_ground(dir.path);
    Game g(dir.path);
    open(g);
    g.step(1);
    make_ground(g);
    g.step(30);
    g.ask("game.save", R"({"slot":"one"})");
    // Read to its end before it is found wrong: by then what ran is gone and has to be made again.
    write(dir.path / "saves/bad.save", sealed(write_json(with(body_of(dir.path / "saves/one.save"), {"scripts"}, Json("none")))));
    const std::string before = write_json(at(g.ask("sim.hash"), "result"));
    CHECK_FALSE(ok(g.call("game.load", R"({"slot":"bad"})")));
    CHECK(write_json(at(g.ask("sim.hash"), "result")) == before);
    CHECK(meshes_of(g) == kPieces);
    const std::vector<std::string> after = g.run(60);
    g.ask("game.load", R"({"slot":"one"})");
    CHECK(g.run(60) == after);
}

TEST_CASE("a game saved after something was changed since the last tick goes on as the one that was not saved") {
    TempDir dir;
    build_ground(dir.path);
    {
        Game g(dir.path);
        open(g);
        // Asleep long before the save: on a box that is a wall's, on one that is moved, and on nothing but itself.
        g.ask("entity.create", R"({"path":"/shelf","set":{"Transform":{"position":[20,1,0]},"Collider":{"size":[2,2,2]}}})");
        g.ask("entity.create", R"({"path":"/on_shelf","set":{"Transform":{"position":[20,2.5,0]},"Collider":{},"RigidBody":{}}})");
        g.ask("entity.create", R"({"path":"/lift","set":{"Transform":{"position":[30,1,0]},"Collider":{"size":[2,2,2]}}})");
        g.ask("entity.create", R"({"path":"/on_lift","set":{"Transform":{"position":[30,2.5,0]},"Collider":{},"RigidBody":{}}})");
        g.ask("entity.create", R"({"path":"/shrinks","set":{"Transform":{"position":[40,0.5,0]},"Collider":{},"RigidBody":{}}})");
        g.ask("entity.create", R"({"path":"/stands","set":{"Transform":{"position":[12,1,2]},"CharacterController":{}}})");
        g.ask("scene.save", R"({"path":"level.scene"})");
    }
    std::vector<std::pair<const char*, std::string>> changes;
    const char* falls = nullptr;
    double to = 0;
    int after = 200;  // everything sleeps, but for the one that stands
    SUBCASE("nothing") {}
    SUBCASE("the ground under a sleeping crate and a character") { changes = {{"mesh.set", square(1, -3)}}, falls = "/lies", to = -2.5; }
    SUBCASE("the ground under what still rolls") { changes = {{"mesh.set", square(0, -3)}}, falls = "/falls", to = -2.5, after = 75; }
    SUBCASE("a mesh is taken away") { changes = {{"mesh.remove", R"({"name":"ground/1"})"}}, falls = "/lies", to = -1e3; }
    SUBCASE("a built-in collider") { changes = {{"entity.set", R"({"entity":"/shelf","set":{"Collider":{"size":[2,1,2]}}})"}}, falls = "/on_shelf", to = 2; }
    SUBCASE("the place of what stands still") { changes = {{"entity.set", R"({"entity":"/lift","set":{"Transform":{"position":[30,0,0]}}})"}}, falls = "/on_lift", to = 1.5; }
    // Nothing wakes the crate there, and yet the next tick tells that they touch.
    SUBCASE("what stands still is put beside a sleeping crate") { changes = {{"entity.set", R"({"entity":"/lift","set":{"Transform":{"position":[38.49,1,0]}}})"}}, falls = "/on_lift", to = 0.5; }
    SUBCASE("the collider of a sleeping crate") { changes = {{"entity.set", R"({"entity":"/shrinks","set":{"Collider":{"size":[1,0.5,1]}}})"}}, falls = "/shrinks", to = 0.25; }
    SUBCASE("something is made") { changes = {{"entity.create", R"({"path":"/late","set":{"Transform":{"position":[50,3,0]},"Collider":{},"RigidBody":{}}})"}}, falls = "/late", to = 0.5; }
    SUBCASE("something is destroyed") { changes = {{"entity.destroy", R"({"entity":"/shelf"})"}}, falls = "/on_shelf", to = 0.5; }
    SUBCASE("one is destroyed and another made") {
        changes = {{"entity.destroy", R"({"entity":"/lift"})"}, {"entity.create", R"({"path":"/late","set":{"Transform":{"position":[50,3,0]},"Collider":{},"RigidBody":{}}})"}}, falls = "/on_lift", to = 0.5;
    }
    const auto begin = [&](Game& g) {
        open(g);
        g.step(1);
        make_ground(g);
        g.step(after);
        for (const auto& [command, args] : changes) g.ask(command, args);
    };
    // Each tick's hash, and what began and ended to touch in it.
    const auto run = [](Game& g) {
        std::vector<std::string> out;
        for (int i = 0; i < 150; ++i) {
            g.step(1);
            out.push_back(write_json(at(g.ask("sim.hash"), "result")) + write_json(at(g.ask("sim.contacts"), "result")));
        }
        return out;
    };
    Game control(dir.path);
    begin(control);
    const std::vector<std::string> went = run(control);
    if (falls && to > -1e2) CHECK(y_of(control, falls) == doctest::Approx(to).epsilon(0.05));
    else if (falls) CHECK(y_of(control, falls) < -5);
    Game g(dir.path);
    begin(g);
    g.ask("game.save", R"({"slot":"one"})");
    const auto same = [&](const std::vector<std::string>& now, const char* which) {
        for (std::size_t i = 0; i < went.size(); ++i) REQUIRE_MESSAGE(now[i] == went[i], which, ", tick ", i, ":\n", went[i], "\n", now[i]);
    };
    same(run(g), "after it was saved");
    const Json over = g.ask("game.load", R"({"slot":"one"})");
    CHECK_MESSAGE(write_json(at(over, "result.warnings")) == "[]", write_json(over));
    same(run(g), "loaded over itself");
    g.ask("scene.save", R"({"path":"level.scene"})");  // the entity commands change the scene too, and a later start has to have the same
    Game later(dir.path);
    open(later);
    const Json loaded = later.ask("game.load", R"({"slot":"one"})");
    CHECK_MESSAGE(write_json(at(loaded, "result.warnings")) == "[]", write_json(loaded));
    same(run(later), "loaded in a later start");
}

TEST_CASE("whoever is under way on a ground that a save has lost sets off again when the game has made it") {
    TempDir dir;
    build_ground(dir.path);
    {
        Game g(dir.path);
        open(g);
        g.ask("entity.create", R"({"path":"/walker","set":{"Transform":{"position":[-4,1,-4]},"CharacterController":{}}})");
        g.ask("scene.save", R"({"path":"level.scene"})");
    }
    const auto set_off = [&](const Caller& call) {
        REQUIRE_OK(call("sim.step", R"({"ticks":1})"));
        for (int i = 0; i < kPieces; ++i) REQUIRE_OK(call("mesh.set", square(i, 0)));
        REQUIRE_OK(call("sim.step", R"({"ticks":60})"));
        REQUIRE_OK(call("nav.go", R"({"entity":"/walker","to":[24,0,-4]})"));
        REQUIRE_OK(call("sim.step", R"({"ticks":40})"));
    };
    const auto arrives = [&](Game& g, const Json& loaded, bool whole) {
        const std::string said = write_json(at(loaded, "result.warnings"));
        INFO(said);
        CHECK(said.contains("not_exact") != whole);
        CHECK(said.contains("runtime:ground/0: ") != whole);
        const double x = g.x("/walker");
        CHECK(x > -3.9);
        CHECK(x < 5);
        CHECK(meshes_of(g) == 0);
        make_ground(g);
        g.step(600);
        CHECK(g.x("/walker") == doctest::Approx(24).epsilon(0.05));
        CHECK(y_of(g, "/walker") > 0);
    };
    {
        Game g(dir.path);
        open(g);
        set_off(g.call);
        g.ask("game.save", R"({"slot":"one"})");
    }
    const Json body = body_of(dir.path / "saves/one.save");
    REQUIRE(write_json(*body.find("navigation")).contains("walkers"));
    Json::Object older = *body.as_object();
    std::erase_if(older, [](const auto& part) { return part.first == "shapes"; });
    Json::Array shapes = *body.find("shapes")->as_array();
    shapes[0] = with(shapes[0], {"vertices"}, Json(3));
    write(dir.path / "saves/older.save", sealed(write_json(Json(older))));
    write(dir.path / "saves/damaged.save", sealed(write_json(with(body, {"shapes"}, Json(shapes)))));
    for (const char* slot : {"one", "older", "damaged"}) {
        CAPTURE(slot);
        Game g(dir.path);
        open(g);
        arrives(g, g.ask("game.load", std::format(R"({{"slot":"{}"}})", slot)), std::string_view(slot) == "one");
    }
    // Out of a snapshot, one of whose pieces is gone.
    const fs::path folder = dir.path / ".aether/guard";
    {
        Engine engine({.project = dir.path, .snapshots = true, .snapshot_every = 0.01});
        const Caller call{engine};
        REQUIRE_OK(call("scene.load", R"({"path":"level.scene"})"));
        set_off(call);
        REQUIRE_OK(call("sim.play"));
        const auto written = [&] { return fs::exists(folder) && std::ranges::any_of(fs::directory_iterator(folder), [](const auto& f) { return f.path().extension() == ".save"; }); };
        for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60); std::chrono::steady_clock::now() < end && !written();)
            std::this_thread::sleep_for(std::chrono::milliseconds(2)), engine.advance(std::chrono::steady_clock::now());
        REQUIRE(written());
        REQUIRE_OK(call("sim.pause"));
    }
    Game g(dir.path);
    open(g);
    std::size_t gone = 0;
    for (const auto& file : fs::directory_iterator(folder))
        if (file.path().filename().string().starts_with("piece-")) gone += fs::remove(file.path()) ? 1 : 0;
    CHECK(gone == kPieces);
    const Json back = g.ask("game.recover");
    g.ask("sim.pause");
    arrives(g, back, false);
}

TEST_CASE("a save without the triangles of a made mesh, or with damaged ones, is loaded and says which") {
    TempDir dir;
    build_ground(dir.path);
    Game g(dir.path);
    open(g);
    g.step(1);
    make_ground(g);
    g.step(30);
    g.ask("game.save", R"({"slot":"one"})");
    const Json body = body_of(dir.path / "saves/one.save");
    const double y = y_of(g, "/falls");
    const auto load = [&](const Json& saved) {
        write(dir.path / "saves/bad.save", sealed(write_json(saved)));
        const Json loaded = g.ask("game.load", R"({"slot":"bad"})");
        CHECK(y_of(g, "/falls") == doctest::Approx(y));
        return write_json(at(loaded, "result.warnings"));
    };
    CHECK(load(body) == "[]");
    // As engines before this one wrote it.
    Json::Object older = *body.as_object();
    std::erase_if(older, [](const auto& part) { return part.first == "shapes"; });
    const std::string said = load(Json(older));
    INFO(said);
    CHECK(said.contains("not_exact"));
    for (int i = 0; i < kPieces; ++i) CHECK(said.contains(std::format("runtime:ground/{}: the save does not have its triangles", i)));
    make_ground(g);
    g.step(150);
    CHECK(y_of(g, "/falls") > 0.3);
    CHECK(y_of(g, "/falls") < 1);

    const Json::Array shapes = *body.find("shapes")->as_array();
    REQUIRE(shapes.size() == kPieces);
    const auto one_changed = [&](const char* key, const Json& value) {
        Json::Array changed = shapes;
        changed[3] = with(changed[3], {key}, value);
        return with(body, {"shapes"}, Json(changed));
    };
    std::string bytes = bytes_of(*shapes[3].find("data")->as_string());
    REQUIRE(bytes.size() == 4 * 12 + 2 * 12);
    const auto patched = [&](std::size_t at, std::uint32_t word) {
        std::string out = bytes;
        std::memcpy(out.data() + at, &word, 4);
        return one_changed("data", base64_of(out));
    };
    for (const Json& bad : {one_changed("data", "A"), one_changed("data", Json()), one_changed("data", base64_of(bytes.substr(4))), patched(0, 0x7fc00000u), patched(8, 0x7f800000u),
                            patched(48, 4), patched(68, 0xffffffffu), one_changed("vertices", 3), one_changed("vertices", 0xffffffffffffffffull), one_changed("triangles", 0),
                            one_changed("triangles", 0x5555555555555555ull)}) {
        const std::string words = load(bad);
        INFO(words);
        CHECK(words.contains("not_exact"));
        CHECK(words.contains("runtime:ground/3: "));
        CHECK_FALSE(words.contains("runtime:ground/2: "));
        g.step(3);
    }
    CHECK(load(one_changed("mesh", "../x")).contains("its name is not one"));
    CHECK(load(with(body, {"shapes"}, "none")).contains("not as written"));
    // A saved game holds them itself: it names no file, wherever that is.
    CHECK(load(with(one_changed("data", Json()), {"shapes"}, Json(Json::Array{Json(Json::Object{{"mesh", "runtime:ground/3"}, {"vertices", 4}, {"triangles", 2}, {"piece", "../../../../x"}})}))).contains("runtime:ground/3: "));
    for (std::uint64_t i = 0; i < 300; ++i) {
        Crafter crafter{std::mt19937_64(77'000 + i)};
        write(dir.path / "saves/bad.save", sealed(write_json(with(body, {"shapes"}, crafter.somewhere(*body.find("shapes"))))));
        if (ok(g.call("game.load", R"({"slot":"bad"})"))) g.step(2);
    }
    CHECK(load(body) == "[]");
}

TEST_CASE("a snapshot has a ground that the game made, each piece written once until it changes") {
    TempDir dir;
    build_ground(dir.path);
    const fs::path folder = dir.path / ".aether/guard";
    const auto files = [&](std::string_view first) {
        std::map<std::string, fs::file_time_type> out;
        std::error_code gone;  // the writer's thread clears old ones away while this looks
        for (const auto& entry : fs::directory_iterator(folder)) {
            const auto written = fs::last_write_time(entry.path(), gone);
            if (!gone && entry.path().filename().string().starts_with(first)) out.emplace(entry.path().filename().string(), written);
        }
        return out;
    };
    std::uint64_t changed_at = 0;
    {
        Engine engine({.project = dir.path, .snapshots = true, .snapshot_every = 0.05});
        const Caller call{engine};
        const auto ask = [&](const char* command, const std::string& args = "{}") {
            const Json out = call(command, args);
            REQUIRE_OK(out);
            return out;
        };
        const auto tick = [&] { return static_cast<std::uint64_t>(num(ask("sim.hash"), "result.tick")); };
        // Plays until so many more snapshots lie there.
        const auto play = [&](int more) {
            for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60); more > 0 && std::chrono::steady_clock::now() < end; --more) {
                const auto before = fs::exists(folder) ? files("snap-") : std::map<std::string, fs::file_time_type>{};
                ask("sim.play");
                while (std::chrono::steady_clock::now() < end && (!fs::exists(folder) || files("snap-") == before))
                    std::this_thread::sleep_for(std::chrono::milliseconds(2)), engine.advance(std::chrono::steady_clock::now());
                ask("sim.pause");
            }
            REQUIRE(more == 0);
        };
        ask("scene.load", R"({"path":"level.scene"})");
        ask("sim.step");
        for (int i = 0; i < kPieces; ++i) ask("mesh.set", square(i, 0));
        play(3);
        const auto pieces = files("piece-");
        CHECK(pieces.size() == kPieces);
        play(3);
        CHECK(files("piece-") == pieces);  // none was written again
        CHECK(files("snap-").size() <= 3);
        changed_at = tick();
        ask("mesh.set", square(1, -1));
        play(4);  // until both that are kept have it
        const auto now = files("piece-");
        CHECK(now.size() == kPieces);
        CHECK(std::ranges::count_if(now, [&](const auto& piece) { return pieces.contains(piece.first); }) == kPieces - 1);
        // While a snapshot cannot be read, nobody knows which it names: none goes.
        const fs::path unreadable = folder / "snap-00000001-1-t.save", orphan = folder / "piece-0123456789abcdef.mesh";
        write(unreadable / "x", "");
        write(orphan, "");
        play(2);
        CHECK(fs::exists(orphan));
        fs::remove_all(unreadable);
        play(2);
        CHECK_FALSE(fs::exists(orphan));
        CHECK(files("piece-").size() == kPieces);
    }
    const auto recovered = [&](Engine& engine) {
        const Json back = Caller{engine}("game.recover", "{}");
        INFO(write_json(back));
        REQUIRE(ok(back));
        return back;
    };
    {
        Game g(dir.path);
        open(g);
        const Json back = recovered(g.engine);
        CHECK_MESSAGE(write_json(at(back, "result.warnings")) == "[]", write_json(back));
        const auto from = static_cast<int>(num(back, "result.tick"));
        REQUIRE(from > static_cast<int>(changed_at));
        g.ask("sim.pause");
        // One that did the same and was never interrupted.
        TempDir other;
        fs::copy_file(dir.path / "level.scene", other.path / "level.scene");
        Game control(other.path);
        open(control);
        control.step(1);
        make_ground(control);
        control.step(static_cast<int>(changed_at) - 1);
        control.ask("mesh.set", square(1, -1));
        control.step(from - static_cast<int>(changed_at));
        CHECK(control.run(120) == g.run(120));
        CHECK(y_of(g, "/lies") == doctest::Approx(-0.5).epsilon(0.05));
    }
    // A piece that is damaged, and one that is gone.
    const auto pieces = files("piece-");
    const fs::path damaged = folder / pieces.begin()->first, gone = folder / pieces.rbegin()->first;
    std::string bytes = contents(damaged);
    bytes[5] = static_cast<char>(bytes[5] ^ 1);
    write(damaged, bytes);
    fs::remove(gone);
    Game g(dir.path);
    open(g);
    const std::string said = write_json(at(recovered(g.engine), "result.warnings"));
    INFO(said);
    CHECK(said.contains(damaged.filename().string() + " is damaged"));
    CHECK(said.contains(gone.filename().string() + " cannot be read"));
    CHECK(said.contains("runtime:ground/"));
    for (int i = 0; i < kPieces; ++i) g.ask("mesh.set", square(i, i == 1 ? -1 : 0));
    g.step(60);
    CHECK(y_of(g, "/lies") == doctest::Approx(-0.5).epsilon(0.05));
    CHECK(write_json(g.ask("log.query", R"({"category":"guard"})")).contains("is damaged. Nothing collides with it until the game makes it again"));
}

// However it is crafted, a save is loaded or refused, and what is loaded can be run. A longer turn, under the sanitizers:
// AETHER_FUZZ_SECONDS=120 AETHER_FUZZ_SEED=7 AETHER_FUZZ_BARE=1 nexus_save_tests -tc="a crafted*"
TEST_CASE("a crafted save is loaded or refused, whatever is in it") {
    TempDir dir;
    build(dir.path, !std::getenv("AETHER_FUZZ_BARE"));  // bare: no scripts to compile, many times the tries
    Game g(dir.path);
    const Json body = good_save(g, dir.path);
    write(dir.path / "saves/bad.save", sealed(write_json(body)));
    g.ask("game.load", R"({"slot":"bad"})");  // or nothing behind the animation would be tried
    const char* sweep = std::getenv("AETHER_FUZZ_SWEEP");  // instead: this word over every byte of Jolt's record in turn
    const std::string record = bytes_of(*body.find("physics")->find("exact")->as_string());
    const char* seconds = std::getenv("AETHER_FUZZ_SECONDS");
    const char* seeded = std::getenv("AETHER_FUZZ_SEED");
    const char* from = std::getenv("AETHER_FUZZ_FROM");
    const std::uint64_t seed = seeded ? std::strtoull(seeded, nullptr, 10) : 1;
    const std::uint64_t first = from ? std::strtoull(from, nullptr, 10) : 0;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds ? std::atoi(seconds) : 600);
    const std::uint64_t most = seconds || sweep ? ~0ull : 300;  // counted, so that a busy computer does the same work
    std::uint64_t tried = 0, took = 0;
    for (std::uint64_t i = first; i - first < most && std::chrono::steady_clock::now() < until; ++i, ++tried) {
        // Each one from its own number, so that one can be made again alone.
        Crafter crafter{std::mt19937_64(seed * 1'000'003 + i)};
        if (sweep) {
            if (i >= record.size()) break;
            std::string exact = record;
            const auto word = static_cast<std::uint32_t>(std::strtoul(sweep, nullptr, 16));
            std::memcpy(exact.data() + i, &word, std::min<std::size_t>(4, exact.size() - i));
            write(dir.path / "saves/bad.save", sealed(write_json(with(body, {"physics", "exact"}, base64_of(exact)))));
        } else if (const char* part = std::getenv("AETHER_FUZZ_PART")) {  // only this part of the save is changed
            Json one = *body.find(part);
            for (std::uint64_t n = 1 + crafter.below(3); n > 0; --n) one = crafter.somewhere(one);
            write(dir.path / "saves/bad.save", sealed(write_json(with(body, {part}, one))));
        } else {
            write(dir.path / "saves/bad.save", crafter.crafted(body));
        }
        if (seconds) std::cerr << "crafted " << seed << ':' << i << ' ' << (dir.path / "saves/bad.save").string() << std::endl;
        if (ok(g.call("game.load", R"({"slot":"bad"})"))) {
            ++took;
            g.call("sim.step", R"({"ticks":3})");
            g.call("sim.hash");
            g.call("game.save", R"({"slot":"again"})");
        }
        if (i % 16 == 15) g.ask("game.load", R"({"slot":"good"})");
    }
    MESSAGE("seed ", seed, ": ", tried, " crafted, ", took, " loaded; Jolt's record has ", record.size(), " bytes");
    g.ask("game.load", R"({"slot":"good"})");
    g.step(5);
}

// A good save, and the same with four bytes of Jolt's record changed.
struct Damaged {
    TempDir dir;
    std::unique_ptr<Game> game;
    Json body;
    std::string record;
    explicit Damaged(bool walking = true) {
        build(dir.path, false);
        game = std::make_unique<Game>(dir.path);
        body = good_save(*game, dir.path, walking);
        record = bytes_of(*body.find("physics")->find("exact")->as_string());
    }
    Json patched(std::size_t at, std::uint32_t word, std::size_t length) const {
        std::string out = record;
        std::memcpy(out.data() + at, &word, length);
        return with(body, {"physics", "exact"}, base64_of(out));
    }
};

// Every count and id of the record begins somewhere: all ones over each place in turn finds them all. In parts, so that
// each takes under a minute under AddressSanitizer, and in groups that ctest runs side by side. Building the walkable
// areas again is most of a load's time and nothing the record decides, so one part has them and the others do not.
constexpr std::size_t kSweepParts = 48;
void sweep(std::size_t part) {
    Damaged d(part == 0);
    CHECK((d.body.find("navigation") && !d.body.find("navigation")->is_null()) == (part == 0));
    MESSAGE("record of ", d.record.size(), " bytes");
    Game& g = *d.game;
    const std::size_t size = d.record.size(), first = size * part / kSweepParts, past = size * (part + 1) / kSweepParts;
    for (std::size_t at = first; at < past; ++at) {
        write(d.dir.path / "saves/bad.save", sealed(write_json(d.patched(at, 0xffffffffu, std::min<std::size_t>(4, size - at)))));
        if (ok(g.call("game.load", R"({"slot":"bad"})"))) g.call("sim.step", R"({"ticks":1})");
    }
    g.ask("game.load", R"({"slot":"good"})");
    g.step(5);
}
#define SWEEP(n) \
    TEST_CASE("any four bytes of the physics record all ones, part " #n " of 48") { sweep(n - 1); }
SWEEP(1) SWEEP(2) SWEEP(3) SWEEP(4) SWEEP(5) SWEEP(6) SWEEP(7) SWEEP(8)
SWEEP(9) SWEEP(10) SWEEP(11) SWEEP(12) SWEEP(13) SWEEP(14) SWEEP(15) SWEEP(16)
SWEEP(17) SWEEP(18) SWEEP(19) SWEEP(20) SWEEP(21) SWEEP(22) SWEEP(23) SWEEP(24)
SWEEP(25) SWEEP(26) SWEEP(27) SWEEP(28) SWEEP(29) SWEEP(30) SWEEP(31) SWEEP(32)
SWEEP(33) SWEEP(34) SWEEP(35) SWEEP(36) SWEEP(37) SWEEP(38) SWEEP(39) SWEEP(40)
SWEEP(41) SWEEP(42) SWEEP(43) SWEEP(44) SWEEP(45) SWEEP(46) SWEEP(47) SWEEP(48)
#undef SWEEP

// What Jolt would take on trust from its record, and the numbers and ids around it: each is refused.
TEST_CASE("a save with a count, an id, a flag or a number that cannot be is refused") {
    Damaged d;
    TempDir& dir = d.dir;
    Game& g = *d.game;
    const Json& body = d.body;
    const std::string& record = d.record;
    const auto refused = [&](const Json& crafted, const char* what) {
        write(dir.path / "saves/bad.save", sealed(write_json(crafted)));
        CHECK_MESSAGE(!ok(g.call("game.load", R"({"slot":"bad"})")), what);
    };
    const auto patched = [&](std::size_t at, std::uint32_t word, std::size_t length) { return d.patched(at, word, length); };
    // The record starts: what is in it (1 byte), the last step, gravity, how many bodies; then each: id, awake, place.
    refused(patched(0, 0, 1), "another part of Jolt's state");
    refused(patched(17, 0xffffffffu, 4), "more bodies than there are");
    refused(patched(21, 0x01000fffu, 4), "a body that is not there");
    refused(patched(25, 2, 1), "a flag that is neither");
    refused(patched(26, 0x7fc00000u, 4), "a place that is no number");
    refused(patched(26, 0x7f800000u, 4), "a place without end");
    refused(with(body, {"physics", "exact"}, base64_of(record.substr(0, record.size() - 1))), "a record cut short");
    refused(with(body, {"physics", "exact"}, base64_of(record + '\0')), "a record with more behind it");
    refused(with(body, {"tick"}, std::uint64_t{0xffffffffffffffffull}), "a tick past all runs");
    refused(with(body, {"next_id"}, std::uint64_t{0xffffffffffffffffull}), "an id past all runs");
    refused(with(body, {"input", "current"}, Json(Json::Array{Json(Json::Array{"move", 1e39, 0, true})})), "an input without end");
    refused(with(body, {"physics", "bodies", "freed"}, Json(Json::Array{Json(Json::Array{std::uint64_t{0}, std::uint64_t{1}})})),
            "a freed id that a body has");
    const Json walker = body.find("navigation")->find("walkers")->as_array()->front();  // it crashed Detour, found by fuzzing
    refused(with(body, {"navigation", "walkers"}, Json(Json::Array{walker, walker})), "one walker twice");
    g.ask("game.load", R"({"slot":"good"})");
    g.step(5);
}

// ---- hostile this.state: the script runtime alone, loaded once, restored many times

struct Nowhere final : script::Host {
    std::optional<script::Action> action(std::string_view) override { return script::Action{}; }
    Result<Json> call(std::string_view, const Json&) override { return Json::make_object(); }
    std::optional<EntityId> find(std::string_view reference) override { return reference == "/a" ? std::optional(EntityId{1}) : std::nullopt; }
    bool alive(EntityId entity) override { return entity.value == 1; }
    std::string describe(EntityId entity) override { return alive(entity) ? "/a" : "nothing"; }
    bool has(EntityId, scene::ComponentType) override { return false; }
    std::optional<scene::FieldValue> read(EntityId, scene::ComponentType, std::size_t) override { return std::nullopt; }
    Result<void> write(EntityId, scene::ComponentType, std::size_t, const scene::FieldValue&) override { return {}; }
    void log(LogLevel, std::string_view) override {}
};

// Uses each thing as what it was declared to be.
constexpr std::string_view kKeeper = R"js(
export default script({
  state: { n: 0, name: "x", list: [1, 2], seen: new Set([1]), by: new Map([["a", { v: 1 }]]), grid: new Float32Array(3),
           when: new Date(), big: 1n, friend: null, deep: { er: { est: 0 } }, constructor: 1, toString: 2 },
  update() {
    const s = this.state
    s.n += 1
    s.list.push(s.list.reduce((a, b) => a + b, 0) % 100)
    if (s.list.length > 8) s.list.shift()
    for (const v of s.seen) if (s.seen.size < 8) s.seen.add(v + 1)
    s.by.get("a").v++
    s.grid[0] += 1
    s.when.getTime()
    s.big += 1n
    s.deep.er.est += s.name.length
    s.friend = tryFind("/a")
    s.shared = s.deep
    s.deep.back = s
    if (s.friend.exists) s.friend.has("Transform")
    s.constructor += 1
  },
})
)js";

struct Keeper {
    Nowhere host;
    std::unique_ptr<script::Runtime> runtime;
    Keeper() { again(); }
    void again() {
        runtime = std::make_unique<script::Runtime>(host);
        REQUIRE_FALSE(runtime->load("s.js", {{"s.js", std::string(kKeeper)}}));
        runtime->attach(EntityId{1}, "s.js", Json::make_object());
    }
    bool turn() {
        runtime->begin_tick(1.0);
        runtime->tick(EntityId{1}, {}, 1.0 / 60);
        runtime->take_problems();
        return runtime->stopped(EntityId{1}).empty();
    }
};

// The saved scripts with another state for the one instance, as if written by this code or (keeps false) by other code,
// which takes the longer way in.
Json with_state(const Json& saved, const std::string& state, bool same_code) {
    Json out = with(saved, {"instances", "0", "state"}, state);
    if (!same_code) out = with(out, {"files", "0", "code"}, std::uint64_t{7});
    return out;
}

// Well formed, but with what no script put there: a few nodes more, and keys of the state led to them or to odd values.
std::string rewired(Crafter& crafter, const Json& tree) {
    static const char* kKeys[] = {"n", "name", "list", "seen", "by", "grid", "when", "big", "friend", "deep", "constructor", "toString",
                                  "shared", "__proto__", "prototype", "valueOf", "length", "0"};
    const Json::Array& parts = *tree.as_array();
    Json::Array nodes = *parts[1].as_array();
    const std::size_t count = nodes.size() + 4;
    const auto value = [&]() -> std::string {
        static const char* kPlain[] = {"null", "true", "0", "-1", "1e300", "\"\"", "\"x\"", "[\"u\"]", "[\"n\",\"NaN\"]", "[\"n\",\"-Infinity\"]",
                                       "[\"b\",\"-99\"]", "[\"e\",1]", "[\"e\",77]", "[\"e\",9007199254740991]"};
        if (crafter.below(2)) return "[\"o\"," + std::to_string(crafter.below(count)) + "]";
        return kPlain[crafter.below(std::size(kPlain))];
    };
    const auto entry = [&] { return "[\"" + std::string(kKeys[crafter.below(std::size(kKeys))]) + "\"," + value() + "]"; };
    const auto node = [&]() -> std::string {
        const std::string frozen = crafter.below(4) ? "false" : "true";
        switch (crafter.below(6)) {
            case 0: return "[\"O\"," + std::string(crafter.below(2) ? "false" : "true") + ",[" + entry() + "," + entry() + "]," + frozen + "]";
            case 1: return "[\"A\"," + std::to_string(crafter.below(3) * 100) + ",[[\"0\"," + value() + "]]," + frozen + "]";
            case 2: return "[\"S\",[" + value() + "," + value() + "]," + frozen + "]";
            case 3: return "[\"M\",[[" + value() + "," + value() + "]]," + frozen + "]";
            case 4: return "[\"D\"," + std::to_string(crafter.below(2)) + "," + frozen + "]";
            default: return "[\"T\",\"Int8Array\",[" + value() + ",1],false]";
        }
    };
    for (int i = 0; i < 4; ++i) nodes.push_back(*parse_json(node()));
    Json::Array state = *nodes.front().as_array();
    Json::Array entries = *state[2].as_array();
    for (std::uint64_t n = 1 + crafter.below(4); n > 0; --n) {
        const Json put = *parse_json(entry());
        const auto same = std::find_if(entries.begin(), entries.end(), [&](const Json& one) { return (*one.as_array())[0] == (*put.as_array())[0]; });
        if (same != entries.end()) *same = put;
        else entries.push_back(put);
    }
    state[2] = Json(std::move(entries));
    nodes.front() = Json(std::move(state));
    return write_json(Json(Json::Array{parts[0], Json(std::move(nodes))}));
}

TEST_CASE("a saved this.state that no script wrote is refused, or stops its script at worst") {
    Keeper keeper;
    REQUIRE_MESSAGE(keeper.turn(), keeper.runtime->stopped(EntityId{1}));
    REQUIRE_MESSAGE(keeper.turn(), keeper.runtime->stopped(EntityId{1}));
    auto saved = keeper.runtime->save();
    REQUIRE(saved);
    const std::string good = *saved->find("instances")->as_array()->front().find("state")->as_string();
    auto tree = parse_json(good);
    REQUIRE(tree);
    // What it saved goes on, taken as it is or merged into new code, keys like constructor included.
    for (const bool same_code : {true, false}) {
        keeper.again();
        REQUIRE(keeper.runtime->restore(with_state(*saved, good, same_code)));
        CHECK_MESSAGE(keeper.turn(), keeper.runtime->stopped(EntityId{1}));
        CHECK(keeper.runtime->save());
    }

    const auto tried = [&](const std::string& state) {
        keeper.again();
        for (const bool same_code : {true, false}) {
            if (keeper.runtime->restore(with_state(*saved, state, same_code))) {
                keeper.turn();
                (void)keeper.runtime->save();
            }
        }
    };
    const auto object = [](const std::string& entries) { return R"([["o",0],[["O",false,[)" + entries + R"(],false]]])"; };
    // Cycles the format can say, and keys that mean something to the language.
    tried(object(R"(["self",["o",0]],["deep",["o",0]],["list",["o",0]])"));
    tried(object(R"(["__proto__",["o",0]],["constructor",["o",0]],["prototype",null],["hasOwnProperty",1],["deep",["o",0]])"));
    tried(object(R"(["__proto__",5],["constructor","x"],["toString",null],["valueOf",["u"]])"));
    // Numbers where a script has lists, and the other way round.
    tried(object(R"(["n","many"],["list",5],["seen",null],["by",["n","NaN"]],["grid","x"],["big",1],["when",["u"]],["deep",false],["name",7])"));
    // Ids of nothing, and what is no id.
    for (const char* id : {"999999999", "-1", "1.5", "1e300", "\"x\"", "{}", "[\"o\",0]", "null"})
        tried(object(R"(["friend",["e",)" + std::string(id) + R"(]])"));
    for (const char* at : {"1", "-1", "0.5", "\"length\"", "\"__proto__\"", "\"map\"", "4294967295", "null"})
        tried(object(R"(["deep",["o",)" + std::string(at) + R"(]])"));
    // Sizes the memory of a script has no room for.
    for (const char* length : {"4294967295", "4294967296", "-1", "1e300", "\"x\"", "100000000"})
        tried(R"([["o",0],[["A",)" + std::string(length) + R"(,[],false]]])");
    for (const char* from : {R"({"length":1000000000})", R"({"length":4294967295})", "5", "\"abc\"", "null", "[[\"o\",0]]"})
        for (const char* name : {"Float64Array", "BigInt64Array", "__proto__", "Object"})
            tried(R"([["o",0],[["T",")" + std::string(name) + "\"," + from + "]]]");
    tried(object(R"(["name",")" + std::string(20'000'000, 'a') + "\"]"));
    tried(object(R"(["big",["b",")" + std::string(1'000'000, '9') + "\"]]"));
    // Nesting: of the text itself, and of the graph it describes, each node holding the next.
    tried(std::string(2'000'000, '['));
    tried(R"([["o",0],)" + std::string(100'000, '[') + std::string(100'000, ']') + "]");
    std::string chain = R"([["o",0],[)";
    for (int i = 0; i < 20'000; ++i) chain += R"(["O",false,[["deep",["o",)" + std::to_string(i + 1) + "]]],false],";
    tried(chain + R"(["O",false,[],false]]])");
    // And what is no state at all.
    for (const char* other : {"", "null", "0", "\"x\"", "{}", "[]", "[1,[]]", "[[\"o\",0],[]]", "[0,[[\"Z\"]]]", "[0,[null]]", "[0,5]",
                              "[0,[[\"D\",[\"o\",0]]]]", "[0,[[\"S\",5]]]", "[0,[[\"M\",[1]]]]", "[0,[[\"O\",false,[1]]]]"})
        tried(other);

    // Then what chance makes of the good one. AETHER_FUZZ_STATES and AETHER_FUZZ_SEED for more of it.
    const char* more = std::getenv("AETHER_FUZZ_STATES");
    const char* seeded = std::getenv("AETHER_FUZZ_SEED");
    const std::uint64_t seed = seeded ? std::strtoull(seeded, nullptr, 10) : 1;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(more ? std::atoi(more) : 600);
    const std::uint64_t most = more ? ~0ull : 400;
    std::uint64_t count = 0, took = 0, ran = 0;
    keeper.again();
    for (std::uint64_t i = 0; i < most && std::chrono::steady_clock::now() < until; ++i, ++count) {
        Crafter crafter{std::mt19937_64(seed * 1'000'003 + i)};
        std::string state;
        if (crafter.below(2)) {
            state = rewired(crafter, *tree);
        } else if (crafter.below(8) == 0) {
            state = good;
            crafter.damage(state);
        } else {
            Json out = *tree;
            for (std::uint64_t n = 1 + crafter.below(4); n > 0; --n) out = crafter.somewhere(out);
            state = write_json(out);
        }
        if (more) std::cerr << "state " << seed << ':' << i << ' ' << state.substr(0, 4000) << std::endl;
        if (keeper.runtime->restore(with_state(*saved, state, crafter.below(2) == 0))) {
            ++took;
            ran += keeper.turn() ? 1u : 0u;
            (void)keeper.runtime->save();
        }
        if (i % 8 == 7 || !keeper.runtime->stopped(EntityId{1}).empty()) keeper.again();
    }
    MESSAGE("seed ", seed, ": ", count, " states, ", took, " taken, ", ran, " ran on");
}

TEST_CASE("messages sent in the tick in which a save is asked for are delivered once: before the save, never again") {
    TempDir dir;
    // /a sends and asks for the save; /b hears it, asks too, from a later round, and answers; /a hears the answer. Each
    // counts in its state and shows the count as its place.
    write(dir.path / "scripts/a.ts", R"ts(export default script({
  state: { n: 0, acks: 0 },
  update() {
    if (++this.state.n === 3) { aether.call("game.save", { slot: "mail" }); find("/b").send("hit") }
    this.entity.transform.position = [this.state.acks, 0, 0]
  },
  on_message() { this.state.acks++; this.entity.transform.position = [this.state.acks, 0, 0] },
})
)ts");
    write(dir.path / "scripts/b.ts", R"ts(export default script({
  state: { hits: 0 },
  update() { this.entity.transform.position = [this.state.hits, 0, 0] },
  on_message(name, data, from) {
    this.state.hits++
    this.entity.transform.position = [this.state.hits, 0, 0]
    aether.call("game.save", { slot: "mail" })
    from.send("ack")
  },
})
)ts");
    {
        Game g(dir.path);
        g.ask("entity.create", R"({"path":"/a","set":{"Transform":{},"Script":{"file":"scripts/a.ts"}}})");
        g.ask("entity.create", R"({"path":"/b","set":{"Transform":{},"Script":{"file":"scripts/b.ts"}}})");
        g.ask("scene.save", R"({"path":"level.scene"})");
        g.step(6);
        CHECK(g.x("/a") == 1);
        CHECK(g.x("/b") == 1);
    }
    Game g(dir.path);
    open(g);
    g.ask("game.load", R"({"slot":"mail"})");
    CHECK(g.x("/a") == 1);  // the answer was heard before the save was made
    CHECK(g.x("/b") == 1);
    g.step(4);
    CHECK(g.x("/a") == 1);
    CHECK(g.x("/b") == 1);
}

}  // namespace

TEST_CASE("documents of a game are listed, read and written whole, the version before is kept, and names are safe everywhere") {
    test::TempDir dir;
    write(dir.path / "scripts/library.ts", R"ts(
export default script({
  state: { n: 0, seen: "" },
  start() {
    aether.call("document.write", { name: "library/monsters.json", content: JSON.stringify({ n: 1 }) })
    aether.call("document.write", { name: "library/monsters.json", content: JSON.stringify({ n: 2 }) })
  },
  update() {
    const now = JSON.parse(aether.call("document.read", { name: "library/monsters.json" }).content)
    const before = JSON.parse(aether.call("document.read", { name: "library/monsters.json", previous: true }).content)
    this.entity.transform.position = [now.n, before.n, aether.call("document.list", { folder: "library" }).documents.length]
  },
})
)ts");
    Game game(dir.path);
    const Json checked = game.ask("script.check", R"({"file":"scripts/library.ts"})");
    CHECK_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    game.ask("entity.create", R"({"path":"/library","set":{"Transform":{},"Script":{"file":"scripts/library.ts"}}})");
    game.step(2);
    const Json found = game.ask("scene.query", R"({"ids":["/library"],"fields":["Transform.position"],"world":"running"})");
    CHECK(write_json(at(found, "result.entities.0.components.Transform.position")) == "[2.0,1.0,1.0]");
    CHECK(contents(dir.path / "saves/documents/library/monsters.json") == R"({"n":2})");

    // Writing the same again keeps the version before it.
    const Json again = game.ask("document.write", R"({"name":"library/monsters.json","content":"{\"n\":2}"})");
    CHECK(at(again, "result.previous").as_bool() == true);
    const Json older = game.ask("document.read", R"({"name":"library/monsters.json","previous":true})");
    CHECK(write_json(at(older, "result.content")) == R"("{\"n\":1}")");
    // A first write has none, and an empty text is a document like any other.
    CHECK(at(game.ask("document.write", R"({"name":"empty","content":""})"), "result.previous").as_bool() == false);
    CHECK(write_json(at(game.ask("document.list"), "result.documents")).find(R"("name":"empty")") != std::string::npos);
    CHECK_FALSE(game.call("document.read", R"({"name":"empty","previous":true})").find("error") == nullptr);

    const auto refused = [&](const std::string& name) {
        const Json reply = game.call("document.write", "{\"name\":\"" + name + "\",\"content\":\"x\"}");
        return reply.find("error") != nullptr;
    };
    for (const char* name : {"", "../out", "/etc/hosts", "a/../../b", "c:/x", "a\\\\b", "Upper", "con", "nul.json", "com1.txt", "lpt9",
                             "dot.", ".hidden", "a//b", "a/", "with space", "a/b/c/d/e", "x:stream"})
        CHECK_MESSAGE(refused(name), name);
    CHECK(refused(std::string(65, 'a')));
    CHECK_FALSE(refused(std::string(64, 'a')));
    CHECK_FALSE(refused("console/com10.json"));
    // A name cannot be a document and a folder at once.
    CHECK(refused("empty/inside"));
    CHECK(refused("library"));

    // Too large, with the limit said; what was there stays.
    const Json large = game.call("document.write", "{\"name\":\"empty\",\"content\":\"" + std::string((4u << 20) + 1, 'a') + "\"}");
    CHECK_MESSAGE(write_json(large).find("4194304") != std::string::npos, write_json(large).substr(0, 500));
    CHECK(contents(dir.path / "saves/documents/empty").empty());
}

TEST_CASE("a removed document can be brought back, and what is kept of removed ones has the documents' limits") {
    test::TempDir dir;
    Game game(dir.path);
    const auto done = [&](const char* command, const std::string& args) { return game.call(command, args).find("error") == nullptr; };
    const auto listed = [&](const std::string& args = "{}") { return write_json(at(game.ask("document.list", args), "result.documents")); };
    const auto text = [&](const std::string& name) {
        return write_json(at(game.ask("document.read", R"({"name":")" + name + R"(","previous":true})"), "result.content"));
    };

    CHECK_FALSE(done("document.remove", R"({"name":"campaigns/ash"})"));  // it is not there
    game.ask("document.write", R"({"name":"campaigns/ash","content":"one"})");
    game.ask("document.write", R"({"name":"campaigns/ash","content":"two"})");
    const Json gone = game.ask("document.remove", R"({"name":"campaigns/ash"})");
    CHECK(at(gone, "result.previous").as_bool() == true);
    CHECK_FALSE(done("document.remove", R"({"name":"campaigns/ash"})"));
    CHECK_FALSE(done("document.read", R"({"name":"campaigns/ash"})"));
    CHECK(listed() == "[]");
    CHECK(listed(R"({"removed":true})").find(R"("name":"campaigns/ash")") != std::string::npos);
    CHECK(text("campaigns/ash") == R"("two")");

    // The name again: what was removed stays the version before, until the new one changes.
    CHECK(at(game.ask("document.write", R"({"name":"campaigns/ash","content":"three"})"), "result.previous").as_bool() == true);
    CHECK(text("campaigns/ash") == R"("two")");
    CHECK(listed(R"({"removed":true})") == "[]");

    // A folder that is left empty frees its name, also against what was removed from it.
    game.ask("document.remove", R"({"name":"campaigns/ash"})");
    CHECK(done("document.write", R"({"name":"campaigns","content":"now a document"})"));
    CHECK(done("document.write", R"({"name":"campaigns","content":"and changed"})"));
    game.ask("document.remove", R"({"name":"campaigns"})");

    // 1000 documents, removed ones among them: the one removed longest ago goes.
    for (const char* name : {"old", "young"}) {
        game.ask("document.write", std::string(R"({"name":")") + name + R"(","content":"x"})");
        game.ask("document.remove", std::string(R"({"name":")") + name + "\"}");
    }
    const fs::path before = dir.path / "saves/documents-before";
    fs::last_write_time(before / "campaigns", fs::file_time_type::clock::now() - std::chrono::hours(3));
    fs::last_write_time(before / "old", fs::file_time_type::clock::now() - std::chrono::hours(2));
    for (int i = 0; i < 998; ++i) write(dir.path / "saves/documents" / ("n" + std::to_string(i)), "x");
    CHECK(done("document.write", R"({"name":"one-more","content":"x"})"));  // 999, and three removed
    const std::string kept = listed(R"({"removed":true})");
    CHECK(kept.find(R"("name":"young")") != std::string::npos);
    CHECK(kept.find(R"("name":"old")") == std::string::npos);
    CHECK(kept.find(R"("name":"campaigns")") == std::string::npos);
    CHECK(done("document.write", R"({"name":"last","content":"x"})"));
    CHECK(listed(R"({"removed":true})") == "[]");
    CHECK_FALSE(done("document.write", R"({"name":"too-many","content":"x"})"));
    // What is removed makes room, and can still be read until the room is taken.
    game.ask("document.remove", R"({"name":"n0"})");
    CHECK(text("n0") == R"("x")");
    CHECK(done("document.write", R"({"name":"too-many","content":"x"})"));
    CHECK_FALSE(done("document.read", R"({"name":"n0","previous":true})"));
}

TEST_CASE("what is destroyed is no longer driven: a thousand things made and destroyed leave the saves as they were") {
    TempDir dir;
    write(dir.path / "scripts/maker.ts", R"ts(
export default script({
  update() {
    aether.call("entity.create", { path: "/made", set: { Transform: {}, PointLight: {} } })
    aether.call("entity.create", { path: "/made/part", set: { Transform: {} } })
    aether.call("entity.destroy", { entity: "/made" })
    this.entity.transform.position = [1, 0, 0]
  },
})
)ts");
    Game g(dir.path);
    g.ask("entity.create", R"({"path":"/maker","set":{"Transform":{},"Script":{"file":"scripts/maker.ts"}}})");
    const auto driven = [&](const char* slot) {
        g.ask("game.save", std::string(R"({"slot":")") + slot + "\"}");
        const std::string text = contents(dir.path / "saves" / (std::string(slot) + ".save"));
        const auto saved = parse_json(text.substr(text.find('\n') + 1), {.max_bytes = 1u << 24});
        REQUIRE(saved.has_value());
        return *saved;
    };
    g.step(2);
    const Json first = driven("first");
    g.step(1000);
    const Json later = driven("later");
    CHECK(write_json(*later.find("driven")) == write_json(*first.find("driven")));
    CHECK(later.find("driven")->as_array()->size() == 1);  // the maker's own place
    CHECK(contents(dir.path / "saves/later.save").size() < contents(dir.path / "saves/first.save").size() + 100);

    // A save of an earlier version carries the dead ones: they are not taken over.
    Json old = later;
    Json list = *old.find("driven");
    list.push(Json(Json::Array{std::uint64_t{999999}, std::uint64_t{0}}));
    old.set("driven", std::move(list));
    const std::string body = write_json(old);
    std::uint64_t digest = 14695981039346656037ull;
    for (const char c : body) digest = (digest ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    write(dir.path / "saves/old.save", std::format("aether.save 1 {:016x} {}\n", digest, body.size()) + body);
    g.ask("game.load", R"({"slot":"old"})");
    CHECK(write_json(*driven("again").find("driven")) == write_json(*first.find("driven")));
}
