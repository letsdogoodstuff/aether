// Saved games: the same inputs after a load make the same run, and what is damaged or does not fit is refused or said.
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>

#include <doctest/doctest.h>

#include "aether/core/json.h"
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

void build(const fs::path& project, bool scripted = true) {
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
    if (!scripted) {
        g.ask("entity.remove", R"({"entity":"/zone","components":["Script"]})");
        g.ask("entity.remove", R"({"entity":"/walker","components":["Script"]})");
    }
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

// A good save with a bit of everything, and the engine that made it.
Json good_save(Game& g, const fs::path& project) {
    open(g);
    play(g);
    g.step(60);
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
    for (std::uint64_t i = first; i < first + most && std::chrono::steady_clock::now() < until; ++i, ++tried) {
        // Each one from its own number, so that one can be made again alone.
        Crafter crafter{std::mt19937_64(seed * 1'000'003 + i)};
        if (sweep) {
            if (i >= record.size()) break;
            std::string exact = record;
            const auto word = static_cast<std::uint32_t>(std::strtoul(sweep, nullptr, 16));
            std::memcpy(exact.data() + i, &word, std::min<std::size_t>(4, exact.size() - i));
            write(dir.path / "saves/bad.save", sealed(write_json(with(body, {"physics", "exact"}, base64_of(exact)))));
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

// What Jolt would take on trust from its record, and the numbers and ids around it: each is refused.
TEST_CASE("a save with a count, an id, a flag or a number that cannot be is refused") {
    TempDir dir;
    build(dir.path, false);
    Game g(dir.path);
    const Json body = good_save(g, dir.path);
    const std::string record = bytes_of(*body.find("physics")->find("exact")->as_string());
    const auto refused = [&](const Json& crafted, const char* what) {
        write(dir.path / "saves/bad.save", sealed(write_json(crafted)));
        CHECK_MESSAGE(!ok(g.call("game.load", R"({"slot":"bad"})")), what);
    };
    const auto patched = [&](std::size_t at, std::uint32_t word, std::size_t length) {
        std::string out = record;
        std::memcpy(out.data() + at, &word, length);
        return with(body, {"physics", "exact"}, base64_of(out));
    };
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
    g.ask("game.load", R"({"slot":"good"})");
    // Every count and id of the record begins somewhere: all ones over each place in turn finds them all.
    for (std::size_t at = 0; at < record.size(); ++at) {
        write(dir.path / "saves/bad.save", sealed(write_json(patched(at, 0xffffffffu, std::min<std::size_t>(4, record.size() - at)))));
        if (ok(g.call("game.load", R"({"slot":"bad"})"))) g.call("sim.step", R"({"ticks":1})");
    }
    g.ask("game.load", R"({"slot":"good"})");
    g.step(5);
}

}  // namespace
