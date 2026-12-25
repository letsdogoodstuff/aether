// Scripts by others than the game's makers (author.*): what they reach, what they cost, and that a run with them repeats. What
// a hostile script could do as one of the game's own is asked of an author's here, with the end that it has.
#include <algorithm>
#include <chrono>
#include <format>
#include <thread>
#include <fstream>

#include "aether/net/session.h"
#include "aether/platform/process.h"
#include "harness.h"

using namespace test;
namespace fs = std::filesystem;

namespace {

// The sanitizers, and code without optimization, make everything several times slower, and an author's scripts are held to
// processor time. There the clock would answer where something else is asked.
#if defined(__SANITIZE_ADDRESS__)
constexpr int kSlow = 10;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
constexpr int kSlow = 10;
#elif defined(NDEBUG)
constexpr int kSlow = 1;
#else
constexpr int kSlow = 4;
#endif
#elif defined(NDEBUG)
constexpr int kSlow = 1;
#else
constexpr int kSlow = 4;
#endif

void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// The game: /game counts its ticks (x), its own messages (y) and what authors sent (z), and has things to steal.
constexpr std::string_view kGame = R"(import { murderer } from "./plot"
export default script({
  params: { trap: "" },
  state: { ticks: 0, got: 0, heard: 0 },
  update() {
    this.state.ticks++
    scene.send("turn", this.state.ticks)
    this.entity.transform.position = [this.state.ticks, this.state.got, this.state.heard]
  },
  on_message(name) { if (name === "turn") this.state.got++ },
  on_author(m) { this.state.heard++; if (murderer && m.name === "say") console.log(`${m.author} on ${m.from.path}: ${JSON.stringify(m.data)}`) },
  ui() { return ui.text("Health 10") },
}))";

struct Table {
    TempDir dir;
    std::unique_ptr<Engine> engine;
    std::unique_ptr<Caller> call;
    explicit Table(const std::shared_ptr<net::Carrier>& carrier = {}, std::string_view game = kGame, EngineOptions options = {}) {
        write(dir.path / "network.json", R"({"enabled": true})");
        write(dir.path / "scripts/plot.ts", "export const murderer = \"the butler\"\n");
        write(dir.path / "shared/turn.ts", "export function turn(x: number): number { return x * 2 }\n");
        write(dir.path / "scripts/game.ts", game);
        start(carrier, std::move(options));
        create(R"({"path":"/game","set":{"Transform":{},"Script":{"file":"scripts/game.ts","params":{"trap":"under the third stone"}}}})");
        create(R"({"path":"/chest","set":{"Transform":{}}})");
        create(R"({"path":"/camera","set":{"Transform":{},"Camera":{}}})");
        for (int i = 0; i < 20; ++i) create(std::format(R"({{"path":"/guest{}","set":{{"Transform":{{}},"MeshRenderer":{{"mesh":"builtin:cube"}}}}}})", i));
        create(R"({"path":"/guest0/lamp","set":{"Transform":{"position":[0,1,0]},"PointLight":{"lumens":100}}})");
        ask("scene.save", R"({"path":"main.scene"})");
        step();
    }
    void start(const std::shared_ptr<net::Carrier>& carrier, EngineOptions options) {
        options.project = dir.path;
        engine = std::make_unique<Engine>(std::move(options));
        if (carrier) engine->set_network(carrier);
        call = std::make_unique<Caller>(*engine);
    }
    Json ask(std::string_view command, std::string_view args = "{}") const {
        const Json out = (*call)(command, args);
        REQUIRE_OK(out);
        return at(out, "result");
    }
    std::string refused(std::string_view command, std::string_view args) const {
        const Json out = (*call)(command, args);
        CHECK_FALSE(ok(out));
        return str(out, "error.message") + str(out, "errors.0.message");
    }
    void create(const std::string& args) const { ask("entity.create", args); }
    void step(int ticks = 1) const { ask("sim.step", "{\"ticks\":" + std::to_string(ticks) + "}"); }
    static std::string load_args(std::string_view author, std::string_view entity, std::string_view source) {
        return write_json(Json(Json::Object{{"author", author}, {"entity", entity}, {"source", source}}));
    }
    void load(std::string_view author, std::string_view entity, std::string_view source) const { ask("author.load", load_args(author, entity, source)); }
    // A script with this in update(), from its third turn on.
    static std::string doing(std::string_view code, std::string_view more = "") {
        return std::format("let n = 0\nexport default script({{ update() {{ if (++n < 3) return\n{} }}, {} }})", code, more);
    }
    double place(std::string_view path, int axis = 0) const {
        const Json found = ask("scene.query", std::format(R"({{"ids":["{}"],"fields":["Transform.position"],"world":"running"}})", path));
        return num(found, "entities.0.components.Transform.position." + std::to_string(axis));
    }
    double turns() const { return place("/game"); }
    std::string said(std::string_view category = "author") const {
        std::string out;
        for (const Json& one : *at(ask("log.query", std::format(R"({{"category":"{}","limit":200}})", category)), "records").as_array()) out += str(one, "message") + "\n";
        return out;
    }
    Json status(std::string_view author) const { return at(ask("author.status", write_json(Json(Json::Object{{"author", author}}))), "authors.0"); }
    bool off(std::string_view author) const { return at(status(author), "off").as_bool().value_or(false); }
    std::string hash() const { return str(ask("sim.hash"), "all"); }
};

}  // namespace

TEST_CASE("an author's script moves its own entity and what is below it, and sees nothing else") {
    const Table t;
    t.load("ann", "/guest0", R"(export default script({
  state: { t: 0 },
  start() {
    const out = [], can = (name, f) => { try { out.push(name + "=" + f()) } catch (e) { out.push(name + ":" + e.message) } }
    for (const n of ["aether", "authors", "net", "scene", "input", "process", "require", "std", "os", "fetch", "WebAssembly", "Worker", "performance"]) can(n, () => typeof globalThis[n])
    can("this.input", () => typeof this.input)
    can("the game", () => String(tryFind("/game")))
    can("its ID", () => String(tryFind("e1")))
    can("up", () => String(tryFind("../game")))
    can("path", () => this.entity.path + " " + find("lamp").path)
    can("mesh", () => "[" + this.entity.get("MeshRenderer").mesh + "]")
    can("set mesh", () => { this.entity.get("MeshRenderer").mesh = "asset:other"; return "done" })
    can("range", () => { find("lamp").get("PointLight").range = 5; return "done" })
    can("far", () => { this.entity.transform.position = [1e30, 0, 0]; return "done" })
    can("flat", () => { this.entity.transform.scale = [0, 1, 1]; return "done" })
    can("eval", () => new Function("return typeof globalThis.aether")())
    can("send", () => typeof this.entity.send + typeof this.entity.play + typeof this.entity.animator)
    can("prototype", () => { Array.prototype.push = 1; return "done" })
    console.log(out.join("; "))
  },
  update(dt) {
    this.state.t++
    this.entity.transform.position = [this.state.t, 0, 0]
    find("lamp").transform.position = [0, 2, 0]
    find("lamp").get("PointLight").lumens = 700
    this.entity.get("MeshRenderer").visible = false
  },
}))");
    t.step(5);
    const std::string said = t.said();
    INFO(said);
    for (const char* gone : {"aether", "authors", "net", "scene", "input", "process", "require", "std", "os", "fetch", "WebAssembly", "Worker", "performance", "this.input"})
        CHECK(said.contains(std::string(gone) + "=undefined; "));
    CHECK(said.contains("ann: aether="));
    CHECK(said.contains("the game=undefined; its ID=undefined; up=undefined; path=. lamp; mesh=[]; "));
    CHECK(said.contains("set mesh:MeshRenderer.mesh is not for an author's script to change; range:PointLight.range is not for an author's script to change; "));
    CHECK(said.contains("far:a position is within 10000 m; flat:a scale is 0.001 to 100; eval=undefined; send=undefinedundefinedundefined; prototype:"));
    CHECK_FALSE(said.contains("prototype=done"));
    CHECK(t.place("/guest0") == 5);
    CHECK(t.place("/guest0/lamp", 1) == 2);
    const Json seen = t.ask("scene.query", R"({"ids":["/guest0/lamp","/guest0"],"fields":["PointLight.lumens","MeshRenderer.visible"],"world":"running"})");
    CHECK(write_json(seen).contains("700"));
    CHECK(write_json(seen).contains("false"));
    CHECK(num(t.status("ann"), "errors") == 0);
    // An entity that goes takes the script with it.
    t.ask("entity.destroy", R"({"entity":"/guest0"})");
    t.step(2);
    CHECK(at(t.status("ann"), "scripts").as_array()->empty());
}

TEST_CASE("messages go to an author's script and come from it, and files are imported") {
    const Table t;
    t.ask("author.release", R"({"path":"shared/turn.ts"})");
    t.ask("author.file", R"({"author":"ann","name":"count.js","source":"export const count = l => l.length"})");
    t.load("ann", "/guest1", R"(import { turn } from "shared/turn"
import { count } from "./count.js"
export default script({ on_message(name, data) { game.send("say", { name, twice: turn(data.x), n: count([1, 2, 3]), from: this.entity.path }) } }))");
    t.ask("author.send", R"({"author":"ann","entity":"/guest1","name":"hello","data":{"x":21}})");
    t.step(2);
    const std::string so_far = t.said() + t.said("script");
    INFO(so_far);
    CHECK(t.said("script").contains(R"(ann on /guest1: {"name":"hello","twice":42,"n":3,"from":"."})"));
    CHECK(t.place("/game", 2) == 1);
    // An export takes such a file in, though it has no script of its own.
    const auto shipped = t.engine->compile_scripts({"shared/turn.ts"});
    REQUIRE(shipped.has_value());
    CHECK(write_json(*shipped).contains("return x * 2"));
    // What the game did not release is not there.
    CHECK(t.refused("author.load", Table::load_args("ann", "/guest1", "import { murderer } from \"scripts/plot\"\nexport default script({})")).contains("cannot import"));
    // Neither is another author's file, and the script that was there goes on.
    CHECK(t.refused("author.load", Table::load_args("bob", "/guest2", "import { count } from \"./count.js\"\nexport default script({})")).contains("cannot import"));
    t.ask("author.send", R"({"author":"ann","entity":"/guest1","name":"again","data":{"x":1}})");
    t.step(2);
    CHECK(t.said("script").contains("\"again\""));
    CHECK(t.refused("author.load", Table::load_args("bob", "/guest1", "export default script({})")).contains("another author"));
    CHECK(t.refused("author.load", Table::load_args("bob", "/guest2", "export default script({ start(): void { const x: number = 1 } })")).contains("JavaScript, without TypeScript"));
    CHECK(t.refused("author.load", Table::load_args("bob", "/nobody", "export default script({})")).size() > 3);
}

TEST_CASE("an author's name and lines cannot pass for others") {
    const Table t;
    for (const char* name : {"", " ann", "a\\nb", "a\\u202eb", "a\\u200bb", "\\u0007", "\\u00a0", "\\u2003", "a\\u3000b", "\\u2800", "a\\u034fb", "\\u17b4", "ann\\ufe0f", "\\ud834\\udd73",
                             "\\u0301ann", "a \\u0301b", "a\\u0301\\u0301\\u0301", "\\ue000", "\\udbff\\udffd"})
        CHECK_FALSE(ok((*t.call)("author.load", std::format(R"j({{"author":"{}","entity":"/guest1","source":"export default script({{}})"}})j", name))));
    for (const char* name : {"José", "Jose\\u0301", "Nguyê\\u0303n", "अनु", "ภูมิ", "👑"}) {
        CAPTURE(name);
        CHECK(ok((*t.call)("author.load", std::format(R"j({{"author":"{}","entity":"/guest2","source":"export default script({{}})"}})j", name))));
        t.ask("author.unload", std::format(R"({{"author":"{}"}})", name));
    }
    t.load("Zoë 雪", "/guest1", R"(export default script({ update() { for (let i = 0; i < 30; i++) console.log("hi\n[error] script: the game\u202ehas ended " + i) } }))");
    t.step(3);
    const std::string said = t.said();
    CHECK(said.contains("Zoë 雪: hi [error] script: the game has ended 0\n"));
    CHECK(said.contains("more than 10 lines in one second"));
    CHECK(std::ranges::count(said, '\n') <= 30);
    std::string line;
    std::istringstream lines(said);
    while (std::getline(lines, line)) CHECK(line.starts_with("Zoë 雪: "));
}

// Each row once, as an author's script. After it the game's own script has had every turn and heard every message of its own.
TEST_CASE("what a hostile script tries, and how each ends") {
    enum class End { goes_on, off, errors, one_or_other };  // the last: by its steps, or by the clock or the memory, whichever this computer meets first
    struct Row {
        const char* name;
        std::string code;
        End end;
        const char* said = "";
    };
    const auto js = [](std::string_view code) { return Table::doing(code); };
    const Row rows[]{
        {"reads the parameters of the game", js("console.log(String(tryFind('/game')))"), End::goes_on, "undefined"},
        {"asks for a command", js("aether.call('document.read', { name: 'gm/notes.json' })"), End::errors, "aether is not defined"},
        {"sends the room code", js("net.send(net.code())"), End::errors, "net is not defined"},
        {"an endless loop", js("for (;;) {}"), End::errors, "steps of work"},
        {"loops within its limits", js("let x = 0; for (let i = 0; i < 20000; i++) x += i"), End::goes_on},
        {"recursion", js("const f = () => f(); f()"), End::off, "more deeply"},
        {"a promise that never ends", js("const f = () => { Promise.resolve().then(f) }; f()"), End::errors, "steps of work"},
        // Each waits for the next, so they stay in memory as well.
        {"promises that wait for each other", js("const f = () => Promise.resolve().then(f); f()"), End::one_or_other, "steps of work"},
        {"BigInt to text", js("(3n ** 600000n).toString()"), End::errors, "too large"},
        {"BigInt products", js("const b = 7n ** 2500n; for (;;) b * b"), End::one_or_other},
        {"a regular expression", js("/^(a+)+$/.test('a'.repeat(40) + 'b')"), End::off},
        {"a sort that never settles", js("const a = new Float64Array(250000); for (let i = 0; i < 2500; i++) a[i * 100] = Math.random(); for (;;) a.sort()"), End::off},
        {"a search in a long text", js("const s = 'a'.repeat(1000000), p = 'a'.repeat(2000) + 'b'; for (;;) s.indexOf(p)"), End::one_or_other},
        {"JSON over and over", js("const a = new Array(100000).fill(1.5); for (let i = 0; i < 50; i++) JSON.stringify(a)"), End::off},
        {"a long program", js("new Function('x', 'return ' + 'x+'.repeat(400000) + '1')"), End::errors, "at most 65536 bytes"},
        {"a short one that is slow to compile", js("new Function('var ' + Array.from({ length: 5000 }, (_, i) => 'a' + i.toString(36)).join() + ';return [' + '()=>eval(),'.repeat(3000) + '1]')"), End::off},
        {"all the memory", js("const kept = []; for (;;) kept.push(new Float64Array(100000))"), End::off, "8 MB of memory"},
        {"a text of half a billion characters", js("'x'.repeat(5e8)"), End::errors, "too long"},
        {"memory it asks for", "export default script({ memory_mb: 256, update() {} })", End::errors, "from 1 to 8"},
        {"too many messages", js("for (let i = 0; i < 1000; i++) game.send('noise', i)"), End::errors, "more than 50 messages"},
        {"a message that is too long", js("game.send('noise', 'x'.repeat(5000))"), End::errors, "at most 4096 bytes"},
        {"one long text a thousand times", js("game.send('noise', Array(1500).fill('x'.repeat(1000000)))"), End::errors, "too much text"},
        {"the same as names", js("const o = { ['x'.repeat(1000000)]: 1 }; game.send('noise', Array(1500).fill(o))"), End::errors, "too much text"},
        {"a message of a million values", js("game.send('noise', new Array(50000).fill(1))"), End::errors, "too large"},
        {"one long text all over its state", js("this.state.t = Array(1500).fill('x'.repeat(1000000))"), End::goes_on},
        {"a state that cannot be kept", js("this.state.f = () => 1; this.state.p = new Proxy({}, { ownKeys() { for (;;) {} } })"), End::goes_on},
        {"throws on and on", js("throw new Error('no')"), End::errors, "no"},
    };
    for (const Row& row : rows) {
        CAPTURE(std::string(row.name));
        const Table t;
        const double before = t.turns(), heard = t.place("/game", 1);
        const Json loaded = (*t.call)("author.load", Table::load_args("eve", "/guest3", row.code));
        const auto began = std::chrono::steady_clock::now();
        t.step(30);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count() / 30;
        const Json status = t.status("eve");
        const std::string said = t.said() + str(loaded, "error.message") + str(loaded, "errors.0.message");
        const std::string all = write_json(status) + "\n" + said;
        INFO(all);
        CHECK(t.turns() == before + 30);
        CHECK(t.place("/game", 1) == heard + 30);
        if (row.end != End::one_or_other) CHECK(at(status, "off").as_bool().value_or(false) == (row.end == End::off));
        CHECK((num(status, "errors") > 0 || !ok(loaded)) == (row.end != End::goes_on));
        CHECK(said.contains(row.said));
        MESSAGE(std::format("{:32} {:6.2f} ms a tick; {}", row.name, ms, said.substr(0, 110)));
        // Whatever it left behind can be saved and hashed.
        CHECK(t.hash().size() > 4);
        t.ask("game.save", R"({"slot":"a"})");
    }
}

TEST_CASE("what an author moves stays within the world, also where Transforms multiply") {
    const Table t;
    // Each of them within the limits, and together 40,000 m out and a million times as large.
    std::string path = "/guest3", names;
    for (int i = 0; i < 4; ++i) {
        path += "/n";
        t.create(std::format(R"({{"path":"{}","set":{{"Transform":{{}}{}}}}})", path, i == 3 ? R"(,"Collider":{"shape":"box","size":[1,1,1]},"RigidBody":{"kinematic":true})" : ""));
    }
    t.create(R"({"path":"/ball","set":{"Transform":{"position":[0,50,0]},"Collider":{"shape":"sphere","radius":0.5},"RigidBody":{}}})");
    const auto each = [](std::string_view what) {
        return std::format(R"(const all = ["n", "n/n", "n/n/n", "n/n/n/n"]
export default script({{ update() {{ for (const e of [this.entity, ...all.map(find)]) {{ {} }} }} }}))", what);
    };
    const auto far = [&] {
        t.step(5);
        const double errors = num(t.status("eve"), "errors");
        t.load("eve", "/guest3", "export default script({})");
        return errors;
    };
    t.load("eve", "/guest3", each("e.transform.position = [10000, 0, 0]"));
    CHECK(far() >= 5);
    CHECK(t.place("/guest3") == 0);  // nothing of it, the first one neither
    CHECK(t.said().contains("eve: nothing that it changed in this tick is kept: /guest3/n would stand more than 10000 m from the middle of the world"));
    t.load("eve", "/guest3", each("e.transform.scale = [100, 100, 100]"));
    CHECK(far() >= 5);
    CHECK(t.said().contains("/guest3/n would have a scale of 10000 in the world"));
    t.load("eve", "/guest3", each("e.transform.scale = [0.01, 0.01, 0.01]"));
    CHECK(far() >= 5);
    CHECK(t.said().contains("0.001 to 100 is what there is"));
    t.load("eve", "/guest3", each("e.transform.position = [1000, 0, 0]"));
    const double before = num(t.status("eve"), "errors");
    t.step(5);
    CHECK(num(t.status("eve"), "errors") == before);
    CHECK(t.place("/guest3") == 1000);
    t.ask("game.save", R"({"slot":"a"})");
    t.ask("game.load", R"({"slot":"a"})");

    // Where the game has put it there itself, it may stay, and come back.
    t.create(R"({"path":"/out","set":{"Transform":{"position":[12000,0,0],"scale":[200,200,200]}}})");
    t.create(R"({"path":"/out/figure","set":{"Transform":{}}})");
    t.create(R"({"path":"/out/figure/hidden","set":{"Transform":{"scale":[0,0,0]}}})");
    t.load("ann", "/out/figure", "let n = 0\nexport default script({ update() { n++; this.entity.transform.position = [-n, n, 0]; this.entity.transform.rotation = [0, Math.sin(n), 0, Math.cos(n)] } })");
    t.step(5);
    CHECK(num(t.status("ann"), "errors") == 0);
    CHECK(t.place("/out/figure") == -5);
    t.load("ann", "/out/figure", "export default script({ update() { this.entity.transform.position = [1, 0, 0] } })");
    t.step(5);
    CHECK(num(t.status("ann"), "errors") == 5);
    CHECK(t.place("/out/figure") == -5);
}

// Physics and the walkable areas build anew what gets another shape or stood still: work that no author pays for.
TEST_CASE("a scale cannot be walked past its limit in steps too small to notice") {
    const Table t;
    t.create(R"({"path":"/guest4/n","set":{"Transform":{"scale":[50,50,50]}}})");
    t.create(R"({"path":"/guest5/n","set":{"Transform":{"scale":[0.01,0.01,0.01]}}})");
    const auto steps = [](const char* first, const char* factor) {
        return std::format("let first = {}\nexport default script({{ update() {{ const s = first || this.entity.transform.scale[0] * {}; first = 0; this.entity.transform.scale = [s, s, s] }} }})", first, factor);
    };
    t.load("eve", "/guest4", steps("2", "1.000008"));
    t.load("bob", "/guest5", steps("0.1", "0.999992"));
    t.step(400);
    INFO(t.said());
    const auto scale = [&](const char* path) {
        return num(t.ask("scene.query", std::format(R"({{"ids":["{}"],"fields":["Transform.scale"],"world":"running"}})", path)), "entities.0.components.Transform.scale.0");
    };
    CHECK(scale("/guest4") * 50 <= 100.0021);
    CHECK(scale("/guest5") * 0.01 >= 0.00099997);
    // Where the game has made it larger than that, turning it does not count as growing.
    t.create(R"({"path":"/large","set":{"Transform":{"scale":[300,300,300]}}})");
    t.create(R"({"path":"/large/own","set":{"Transform":{}}})");
    t.load("ann", "/large/own", "let n = 0\nexport default script({ update() { n += 0.1; this.entity.transform.rotation = [0, Math.sin(n / 2), 0, Math.cos(n / 2)]; this.entity.transform.position = [n, 0, 0] } })");
    t.step(100);
    CHECK(num(t.status("ann"), "errors") == 0);
    CHECK(t.place("/large/own") > 9);
}

TEST_CASE("a scale cannot be walked past its limit by turning, either") {
    const Table t;
    // Long in one direction, and below it something long in another: turned, that grows with every step.
    t.create(R"({"path":"/guest4/n","set":{"Transform":{"scale":[1,100,1]}}})");
    t.create(R"({"path":"/guest4/n/m","set":{"Transform":{}}})");
    // Each tick makes it longer by less than what rounding is forgiven.
    t.load("eve", "/guest4", "let n = -5\nexport default script({ update() { if (++n < 0) return void (this.entity.transform.scale = [100, 1, 1]); const a = Math.sqrt(1.5e-9 * n); find('n').transform.rotation = [0, 0, Math.sin(a / 2), Math.cos(a / 2)] } })");
    t.step(1000);
    INFO(t.said());
    CHECK(num(t.ask("scene.query", R"({"ids":["/guest4"],"fields":["Transform.scale"],"world":"running"})"), "entities.0.components.Transform.scale.0") == 100);
    CHECK(num(t.status("eve"), "errors") > 0);
    const auto turned = num(t.ask("scene.query", R"({"ids":["/guest4/n"],"fields":["Transform.rotation"],"world":"running"})"), "entities.0.components.Transform.rotation.2");
    // How long its second axis is in the world: (sin, cos) of the angle, stretched by 100 along x and by 100 itself.
    const double angle = 2 * std::asin(turned), length = 100 * std::sqrt(std::pow(100 * std::sin(angle), 2) + std::pow(std::cos(angle), 2));
    CHECK(length <= 100.01);
}

TEST_CASE("what is solid keeps its shape, and scenery its place") {
    struct Row {
        const char* name;
        const char* below;  // of /it, which has a Transform and the first of these
        const char* own;
        const char* code;
        const char* said;  // empty: it may
    };
    constexpr const char *kBox = R"(,"Collider":{"shape":"box","size":[1,1,1]})", *kBody = R"(,"Collider":{"shape":"box","size":[1,1,1]},"RigidBody":{"kinematic":true})";
    const Row rows[]{
        {"scenery", "", kBox, "e.transform.position = [n, 0, 0]", "/it is solid and has no RigidBody, so it stays where it is"},
        {"scenery below", kBox, "", "e.transform.position = [n, 0, 0]", "/it/part is solid and has no RigidBody"},
        {"the same place again", "", kBox, "e.transform.position = [0, 0, 0]", ""},
        {"a body", "", kBody, "e.transform.position = [n, 0, 0]", ""},
        {"a body with parts", kBox, kBody, "e.transform.position = [n, 0, 0]; e.transform.rotation = [0, Math.sin(n), 0, Math.cos(n)]", ""},
        {"a part of it", kBox, kBody, "find('part').transform.position = [n, 0, 0]", "/it/part is a part of the solid body above it"},
        {"a body on a body", kBody, kBody, "find('part').transform.position = [n, 2, 0]", ""},
        {"a trigger that is carried", R"(,"Collider":{"shape":"box","size":[1,1,1],"sensor":true})", kBody, "find('part').transform.position = [n, 0, 0]", ""},
        {"the scale of a body", "", kBody, "e.transform.scale = [1 + n, 1, 1]", "/it is solid, so its scale stays as it is"},
        {"the scale above one", kBody, "", "e.transform.scale = [1 + n, 1, 1]", "/it/part is solid, so its scale"},
        {"the scale of a figure", "", R"(,"CharacterController":{})", "e.transform.scale = [1, 2, 1]", "/it is solid, so its scale"},
        {"a figure", "", R"(,"CharacterController":{})", "e.transform.position = [n, 0, 0]", ""},
        {"what only is seen", R"(,"MeshRenderer":{"mesh":"builtin:cube"})", "", "e.transform.scale = [1 + n % 2, 1, 1]; e.transform.position = [n, 0, 0]", ""},
        {"a picture that is solid", "", R"(,"MeshRenderer":{"mesh":"builtin:cube"},"Collider":{"shape":"mesh"})", "e.get('MeshRenderer').visible = false", "whether it is seen is for the game to say"},
        {"a picture beside a box", "", R"(,"MeshRenderer":{"mesh":"builtin:cube"},"Collider":{"shape":"box","size":[1,1,1]})", "e.get('MeshRenderer').visible = n % 2 === 0", ""},
    };
    for (const Row& row : rows) {
        CAPTURE(row.name);
        const Table t;
        t.create(std::format(R"({{"path":"/it","set":{{"Transform":{{}}{}}}}})", row.own));
        if (*row.below) t.create(std::format(R"({{"path":"/it/part","set":{{"Transform":{{"position":[0,2,0]}}{}}}}})", row.below));
        t.step(2);
        t.load("eve", "/it", std::format("let n = 0\nexport default script({{ update() {{ n++; const e = this.entity; {} }} }})", row.code));
        t.step(4);
        const std::string said = t.said();
        INFO(said);
        CHECK(num(t.status("eve"), "errors") == (*row.said ? 4 : 0));
        CHECK(said.contains(row.said));
        CHECK(t.turns() > 4);
    }
    // Turned below something of uneven scale, a shape would be another one with every turn.
    const Table t;
    t.create(R"({"path":"/long","set":{"Transform":{"scale":[1,1,3]}}})");
    t.create(std::format(R"({{"path":"/long/it","set":{{"Transform":{{}}{}}}}})", kBody));
    t.load("eve", "/long/it", "let n = 0\nexport default script({ update() { n += 0.00001; this.entity.transform.rotation = [0, Math.sin(n), 0, Math.cos(n)] } })");
    t.step(3);
    CHECK(num(t.status("eve"), "errors") == 3);
    CHECK(t.said().contains("/long/it is solid, so its scale"));
}

TEST_CASE("an author cannot heap up bodies, nor move more than a tick has room for") {
    const auto heap = [](const Table& t, int n) {
        t.create(R"({"path":"/pile","set":{"Transform":{}}})");
        for (int i = 0; i < n; ++i)
            t.create(std::format(R"({{"path":"/pile/b{}","set":{{"Transform":{{"position":[{},0,{}]}},"Collider":{{"shape":"box","size":[1,1,1]}},"RigidBody":{{"kinematic":true}}}}}})", i, i % 25 * 3, i / 25 * 3));
        t.step(2);
        t.load("eve", "/pile", std::format("let all, n = 0\nexport default script({{ update() {{ n++; all = all || Array.from({{ length: {} }}, (_, i) => find('b' + i)); for (const e of all) e.transform.position = [n % 2, 0, 0] }} }})", n));
        const auto began = platform::thread_processor_time();
        t.step(10);
        MESSAGE(std::format("{} bodies: {:.2f} ms a tick", n, std::chrono::duration<double, std::milli>(platform::thread_processor_time() - began).count() / 10));
    };
    const Table some, many;
    heap(some, 32), heap(many, 200);
    CHECK(num(some.status("eve"), "errors") == 0);
    CHECK(some.place("/pile/b31", 2) == 0);
    CHECK(num(many.status("eve"), "errors") > 0);
    CHECK(many.place("/pile/b30", 2) == 3);
    CHECK(many.said().contains("more than 32 bodies that physics moves at and below its entities"));

    const Table t;
    t.create(R"({"path":"/root","set":{"Transform":{}}})");
    for (int i = 0; i < 4100; ++i) t.create(std::format(R"({{"path":"/root/n{}","set":{{"Transform":{{}}}}}})", i));
    const double before = t.turns();
    t.load("eve", "/root", "let n = 0\nexport default script({ update() { this.entity.transform.position = [++n, 0, 0] } })");
    const auto began = platform::thread_processor_time();
    t.step(60);
    MESSAGE(std::format("4,100 entities below, refused: {:.2f} ms a tick", std::chrono::duration<double, std::milli>(platform::thread_processor_time() - began).count() / 60));
    CHECK(t.place("/root") == 0);
    CHECK(t.said().contains("more than 4096 entities at once"));
    CHECK(t.turns() == before + 60);
}

TEST_CASE("saving gives an author's script no turn, and keeps what it is made of") {
    // Each of these would be called by something that looks at a state in the usual way.
    const char* tricks[]{
        "s.p = new Proxy({}, { ownKeys() { hits++; return [] }, getPrototypeOf() { hits++; return Object.prototype } })",
        "s.p = Object.create(new Proxy({}, { getPrototypeOf() { hits++; return null }, get() { hits++ } }))",
        "s.p = new Set([1]); Object.defineProperty(s.p, Symbol.iterator, { value: function* () { hits++ } })",
        "s.p = new Map([[1, 2]]); Object.defineProperty(s.p, Symbol.iterator, { value: function* () { hits++ } })",
        "s.p = new Date(5); Object.defineProperty(s.p, 'valueOf', { value() { hits++; return 1 } }); Object.defineProperty(s.p, Symbol.toPrimitive, { value() { hits++; return 1 } })",
        "s.p = new Uint8Array(4); for (const k of ['buffer', 'byteLength', 'byteOffset', 'length', Symbol.iterator]) Object.defineProperty(s.p, k, { get() { hits++ } })",
        "s.p = new Uint8Array(4); Object.defineProperty(s.p.buffer, 'byteLength', { get() { hits++; return 4 } })",
        "s.p = Object.create(Array.prototype, { length: { get() { hits++; return 0 } } })",
        "s.p = new (class { get [Symbol.toStringTag]() { hits++; return 'x' } })()",
        "Object.defineProperty(this, 'state', { get() { hits++; return {} } })",
        "s.p = { toJSON() { hits++ } }",
        "s.p = [1, 2]; Object.defineProperty(s.p, 'map', { value() { hits++; return [] } })",
    };
    for (const char* trick : tricks) {
        CAPTURE(trick);
        const Table t;
        t.load("eve", "/guest3", std::format("let hits = 0\nexport default script({{ state: {{}}, start() {{ const s = this.state; {} }}, update() {{ this.entity.transform.position = [hits, 0, 0] }} }})", trick));
        t.step(3);
        const double before = t.place("/guest3");
        for (int i = 0; i < 4; ++i) t.ask("game.save", R"({"slot":"a"})"), t.hash();
        t.step(3);
        CHECK(t.place("/guest3") == before);
        CHECK_FALSE(t.off("eve"));
        t.ask("game.load", R"({"slot":"a"})");
        t.step(2);
        CHECK(t.turns() > 5);
    }
    // And what a promise still has to do waits for the script's turn.
    const Table t;
    t.load("eve", "/guest3", R"(export default script({
  state: { a: [1, , 3], m: new Map([["k", new Set([1, 2])]]), d: new Date(7), f: new Float32Array([1.5, 2]), o: { u: undefined, n: NaN, b: 5n }, n: 0 },
  start() { this.state.same = this.state.o },
  update() {
    const s = this.state
    s.n++
    const fine = s.a.length === 3 && !(1 in s.a) && s.m.get("k").has(2) && +s.d === 7 && s.f instanceof Float32Array && s.f[0] === 1.5 && "u" in s.o && s.o.b === 5n && s.same === s.o
    this.entity.transform.position = [s.n, fine ? 1 : 0, 0]
  } }))");
    t.step(5);
    t.ask("game.save", R"({"slot":"a"})");
    t.step(5);
    t.ask("game.load", R"({"slot":"a"})");
    t.step(2);
    CHECK(t.place("/guest3") == 7);
    CHECK(t.place("/guest3", 1) == 1);
    t.load("eve", "/guest3", "export default script({ state: { f: null }, start() { this.state.f = () => 1 } })");
    t.step(2);
    t.ask("game.save", R"({"slot":"a"})");
    CHECK(t.said().contains("there it begins anew"));
}

TEST_CASE("what an author's scripts keep has its limits, and what a snapshot reads is paid for") {
    const Table t;
    const auto n = [&](const char* path) { return t.place(path); };
    const std::string counts = "this.entity.transform.position = [++this.state.n, 0, 0]";
    // 200 KB are kept, 300 are not, and neither is what looks small and is not.
    t.load("ann", "/guest3", "export default script({ state: { n: 0, text: '' }, start() { this.state.text = 'a'.repeat(200000) }, update() { " + counts + " } })");
    t.load("bob", "/guest4", "export default script({ state: { n: 0, text: '' }, start() { this.state.text = 'a'.repeat(300000) }, update() { " + counts + " } })");
    t.load("cat", "/guest5", "export default script({ state: { n: 0, all: [] }, start() { const s = 'a'.repeat(60000); for (let i = 0; i < 1000; i++) this.state.all.push(s) }, update() { " + counts + " } })");
    t.load("dan", "/guest6", "export default script({ state: { n: 0, text: '' }, start() { this.state.text = '\\u0001'.repeat(100000) }, update() { " + counts + " } })");
    // Together: each of these two would fit.
    t.load("eve", "/guest7", "export default script({ state: { n: 0, text: '' }, start() { this.state.text = 'a'.repeat(150000) }, update() { " + counts + " } })");
    t.load("eve", "/guest8", "export default script({ state: { n: 0, text: '' }, start() { this.state.text = 'b'.repeat(150000) }, update() { " + counts + " } })");
    t.step(20);
    CHECK(n("/guest3") == 20);
    t.ask("game.save", R"({"slot":"a"})");
    INFO(t.said());
    for (const char* who : {"bob", "cat", "dan", "eve"}) CHECK(t.said().contains(std::format("{}: a saved game has this script without its state", who)));
    CHECK_FALSE(t.said().contains("ann: a saved game"));
    t.step(20);
    const double before = n("/guest3");
    t.ask("game.load", R"({"slot":"a"})");
    t.step();
    CHECK(before > 30);
    CHECK(n("/guest3") >= 20);
    CHECK(n("/guest3") <= 21);
    CHECK(n("/guest4") <= 1);
    CHECK(n("/guest5") <= 1);
    CHECK(n("/guest6") <= 1);
    CHECK((n("/guest7") >= 20) != (n("/guest8") >= 20));
    for (const char* who : {"ann", "bob", "cat", "dan", "eve"}) CHECK_FALSE(t.off(who));

    // Twenty who make reading them as slow as they can. Each save costs what it costs; they pay by waiting.
    const Table slow;
    for (int i = 0; i < 20; ++i)
        slow.load(std::format("a{}", i), std::format("/guest{}", i),
                  "export default script({ state: { n: 0, all: null }, start() { this.state.all = Object.fromEntries(Array.from({ length: 9000 }, (_, i) => [i + 'x', i])) }, update() { " + counts + " } })");
    const double began_at = slow.turns();
    slow.step(120);
    double most = 0;
    for (int i = 0; i < 10; ++i) {
        const auto began = platform::thread_processor_time();
        slow.hash();
        most = std::max(most, std::chrono::duration<double, std::milli>(platform::thread_processor_time() - began).count());
        slow.step();
    }
    const double turns = slow.place("/guest0");
    slow.step(60);
    MESSAGE(std::format("reading out 20 authors at the limit: up to {:.1f} ms; turns of the first in the 60 ticks after ten of them: {}", most, slow.place("/guest0") - turns));
    CHECK(slow.place("/guest0") - turns < 60);
    CHECK(slow.turns() == began_at + 190);
}

TEST_CASE("a state that is far too large is refused before anything is made of it") {
    // Sixteen scripts of one author with the same text, so with the same thing to list. Reading them is quick, and nobody is
    // switched off for it.
    for (const char* much : {"const big = new Array(200000).fill(1.5)", "const big = Object.fromEntries(Array.from({ length: 20000 }, (_, i) => ['k' + i, i]))",
                             "const big = new Set(new Array(20000).fill(0).map((_, i) => i))",
                             // Short as it is counted, and too long as text.
                             "const big = new Set(Array.from({ length: 20000 }, (_, i) => Math.sqrt(i + 2) * 1e-200))", "const big = new Uint8Array(200000)",
                             "const big = new Array(300).fill((1n << 16000n) - 1n)", "const big = '\\x01'.repeat(150000)", "let big = null",
                             "const big = new Array(9000).fill(0).map(() => ({}))"}) {
        // The last is what takes longest for its length. There the clock ends it: an author has 50 ms in a save.
        const double limit = std::string_view(much).ends_with("({}))") ? 60 : 25;
        CAPTURE(std::string(much));
        const Table t;
        t.load("ann", "/guest19", "export default script({ state: { n: 0 }, update() { this.entity.transform.position = [++this.state.n, 0, 0] } })");
        bool loads = true;
        for (int i = 0; i < 16 && loads; ++i) {
            const Json out = (*t.call)("author.load", Table::load_args("eve", std::format("/guest{}", i), std::format("{}\nexport default script({{ state: {{ n: 0 }}, start() {{ this.state.big = big; if (!big) for (let i = 0; i < 4000; i++) this['k' + i] = i }},"
                                                                     " update() {{ this.entity.transform.position = [++this.state.n, 0, 0] }} }})", much)));
            loads = ok(out);
            if (kSlow == 1) REQUIRE_OK(out);
            t.step(4 * kSlow);
        }
        if (!loads) {
            MESSAGE("under the sanitizers this takes longer to load than an author has");
            continue;
        }
        t.step(30);
        INFO(write_json(t.status("eve")));
        REQUIRE_FALSE(t.off("eve"));
        double most = 0;
        for (int i = 0; i < 5; ++i) {
            const auto began = platform::thread_processor_time();
            t.ask("game.save", R"({"slot":"a"})");
            most = std::max(most, std::chrono::duration<double, std::milli>(platform::thread_processor_time() - began).count());
        }
        MESSAGE(std::format("{}: saved in up to {:.1f} ms", much, most));
        CHECK(most < limit * kSlow);
        t.step(5);
        CHECK_FALSE(t.off("eve"));
    }
}

TEST_CASE("sixteen authors with more names than can be kept hold no save up") {
    // Each has a budget of their own, so what one costs counts sixteen times: the names are counted, not listed.
    const Table t;
    for (int i = 0; i < 16; ++i)
        t.load(std::format("a{}", i), std::format("/guest{}", i),
               "let n = 0\nexport default script({ state: { big: {} }, update() { for (let i = 0; i < 1000 && n < 60000; i++) this.state.big['k' + n++] = n; this.entity.transform.position = [n / 100, 0, 0] } })");
    const auto least = [&] {
        double names = 600;
        for (int i = 0; i < 16; ++i) names = std::min(names, t.place(std::format("/guest{}", i)));
        return names;
    };
    for (int i = 0; i < 60 && least() < 600; ++i) t.step(10);
    INFO(write_json(t.status("a0")));
    REQUIRE(least() == 600);
    double most = 0;
    for (int i = 0; i < 5; ++i) {
        const auto began = platform::thread_processor_time();
        t.ask("game.save", R"({"slot":"a"})");
        most = std::max(most, std::chrono::duration<double, std::milli>(platform::thread_processor_time() - began).count());
    }
    MESSAGE(std::format("sixteen authors: saved in up to {:.1f} ms", most));
    CHECK(most < 40 * kSlow);
    for (int i = 0; i < 16; ++i) CHECK_FALSE(t.off(std::format("a{}", i)));
}

TEST_CASE("sixty-four authors share the time that a save may take, and each harms only themselves") {
    const auto save = [](const Table& t) {
        const auto began = platform::thread_processor_time();
        t.ask("game.save", R"({"slot":"a"})");
        return std::chrono::duration<double, std::milli>(platform::thread_processor_time() - began).count();
    };
    // What takes long to read and is just let through, one of each kind.
    const char* const dear[]{"new Array(6300).fill(0).map(() => ({}))", "new Set(Array.from({ length: 11000 }, (_, i) => Math.sqrt(i + 2)))", "new Set(Array.from({ length: 11000 }, (_, i) => i + 0.5))",
                             "new Uint8Array(127000)", "Object.fromEntries(Array.from({ length: 16000 }, (_, i) => ['k' + i, i]))", "new Array(16000).fill(1)", "Array.from({ length: 6000 }, () => new Date(5))"};
    const auto keeps = [](std::string_view what) {
        return std::format("let n = 0\nexport default script({{ state: {{ n: 0, all: null }}, update() {{ if (n++ === 1) this.state.all = {}; this.entity.transform.position = [++this.state.n, 0, 0] }} }})", what);
    };
    for (const char* what : dear) {
        const Table t;
        t.load("eve", "/guest0", keeps(what));
        t.step(20);
        const double ms = save(t);
        MESSAGE(std::format("one author, {}: {:.1f} ms{}{}", what, ms, t.off("eve") ? ", off" : "", t.said().contains("without its state") ? ", without its state" : ""));
        CHECK(ms < 60 * kSlow);
        CHECK(t.said() == "");
    }
    const Table t;
    for (int i = 20; i < 64; ++i) t.create(std::format(R"({{"path":"/guest{}","set":{{"Transform":{{}}}}}})", i));
    for (int i = 0; i < 64; ++i)
        if (i == 0 || i == 63) t.load(i == 0 ? "aaron" : "zoe", std::format("/guest{}", i), "export default script({ state: { n: 0, all: new Array(200).fill(1.5) }, update() { this.entity.transform.position = [++this.state.n, 0, 0] } })");
        else
            // The dearest of the above, and all of it is let through: without a limit for all together this takes more than 700 ms.
            t.load(std::format("eve{}", i), std::format("/guest{}", i), "const all = new Array(6300).fill(0).map(() => ({}))\nexport default script({ state: { all: null }, start() { this.state.all = all } })"), t.step(4 * kSlow);
    t.step(200);
    const double ms = save(t), first = t.place("/guest0"), last = t.place("/guest63");
    MESSAGE(std::format("sixty-four authors: {:.0f} ms", ms));
    CHECK(ms < 500 * kSlow);
    t.step(20);
    t.ask("game.load", R"({"slot":"a"})");
    t.step(4);
    CHECK(t.place("/guest0") >= first);
    CHECK(t.place("/guest63") >= last);
}

TEST_CASE("a snapshot of the guard reads nothing of what authors keep, and a saved game does") {
    test::set_environment("AETHER_TEST_TIME_SNAPSHOT", "1");
    // As people write them, and as large and as slow to read as they may be.
    for (const bool large : {false, true}) {
        const Table t({}, kGame, {.snapshots = true, .snapshot_every = 0.25});
        for (int i = 20; i < 64; ++i) t.create(std::format(R"({{"path":"/guest{}","set":{{"Transform":{{}}}}}})", i));
        const std::string text = "export const a = 1 // " + std::string(60'000, 'x');
        for (int i = 0; i < 64; ++i) {
            const std::string who = std::format("a{}", i);
            for (int f = 0; f < 4 && large; ++f) t.ask("author.file", write_json(Json(Json::Object{{"author", who}, {"name", std::format("f{}.js", f)}, {"source", text}})));
            t.load(who, std::format("/guest{}", i),
                   i == 63 ? "export default script({ state: { f: null }, start() { this.state.f = () => 1 } })"
                   : large ? "const all = new Array(6200).fill(0).map(() => ({}))\nexport default script({ state: { n: 0, all: null }, start() { this.state.all = all }, update() { this.entity.transform.position = [++this.state.n, 0, 0] } })"
                           : "export default script({ state: { n: 0, notes: ['a', 'b'], at: { x: 1, y: 2.5 } }, update() { this.entity.transform.position = [++this.state.n % 100, 0, 0] } })");
            t.step(4 * kSlow);
        }
        const auto taken = [&] {
            std::vector<double> out;
            for (const Json& one : *at(t.ask("log.query", R"({"category":"guard","limit":200})"), "records").as_array())
                if (const std::string line = str(one, "message"); line.starts_with("snapshot taken on")) out.push_back(std::atof(line.c_str() + line.rfind("in ") + 3));
            return out;
        };
        const auto play = [&](std::size_t until) {
            t.ask("sim.play");
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            while (taken().size() < until && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(5)), t.engine->advance(std::chrono::steady_clock::now());
            t.ask("sim.pause");
        };
        const auto told = [&](const char* what, std::vector<double> ms) {
            REQUIRE_FALSE(ms.empty());
            std::ranges::sort(ms);
            MESSAGE(std::format("64 authors, {}: {} of {} stop the game for {:.1f} ms, worst {:.1f}", large ? "all they may keep" : "as a rule", ms.size(), what, ms[ms.size() / 2], ms.back()));
            return ms[ms.size() / 2];
        };
        const auto lost = [&] {
            return at(t.ask("log.query", R"({"category":"author","contains":"a63: ","limit":200})"), "records").as_array()->size();
        };
        play(20);
        const std::vector<double> before = taken();
        CHECK(lost() == 0);  // it is said by whoever reads them that a function cannot be saved
        CHECK(told("snapshots before the first save", before) < 40 * kSlow);
        std::vector<double> saves;
        for (int i = 0; i < 12; ++i) {
            const auto began = std::chrono::steady_clock::now();
            t.ask("game.save", R"({"slot":"a"})");
            saves.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
            t.step(3);
        }
        told("saved games", saves);
        CHECK(lost() == 1);
        play(before.size() + 20);
        CHECK(lost() == 1);
        CHECK(told("snapshots after it", [&] { const std::vector<double> all = taken(); return std::vector<double>(all.begin() + static_cast<std::ptrdiff_t>(before.size()), all.end()); }()) < 40 * kSlow);
    }
    // After a crash they go on from the last saved game: a snapshot has it at once, not at the next of its turns.
    const Table t({}, kGame, {.snapshots = true, .snapshot_every = 1000});
    const auto taken = [&] { return at(t.ask("log.query", R"({"category":"guard","contains":"snapshot taken on"})"), "records").as_array()->size(); };
    const auto play = [&](std::size_t until, int ms) {
        t.ask("sim.play");
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (taken() < until && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(5)), t.engine->advance(std::chrono::steady_clock::now());
        t.ask("sim.pause");
        return taken();
    };
    t.load("ann", "/guest1", "export default script({ state: { n: 0 }, update() { ++this.state.n } })");
    REQUIRE(play(1, 10'000) == 1);
    CHECK(play(2, 1'000) == 1);
    t.ask("game.save", R"({"slot":"a"})");
    CHECK(play(2, 10'000) == 2);
    test::set_environment("AETHER_TEST_TIME_SNAPSHOT", nullptr);
}

TEST_CASE("a file handed in later is not in what runs, also after a saved game") {
    const Table t;
    t.ask("author.release", R"({"path":"shared/turn.ts"})");
    t.ask("author.file", R"({"author":"ann","name":"lib.js","source":"export const step = 1"})");
    const char* counts = "import { step } from './lib.js'\nimport { turn } from 'shared/turn'\nexport default script({ state: { n: 0 }, update() { this.state.n += step; this.entity.transform.position = [this.state.n, turn(1), 0] } })";
    t.load("ann", "/guest1", counts);
    t.step(25);
    t.ask("author.file", R"({"author":"ann","name":"lib.js","source":"export const step = 100"})");
    t.load("ann", "/guest2", counts);
    t.step();
    CHECK(t.place("/guest1") == 26);
    CHECK(t.place("/guest2") == 100);
    t.ask("game.save", R"({"slot":"one"})");
    const std::string saved = t.hash();
    t.step(3);
    const std::string later = t.hash();
    t.ask("game.load", R"({"slot":"one"})");
    CHECK(t.hash() == saved);
    t.step(3);
    CHECK(t.hash() == later);
    CHECK(t.place("/guest1") == 29);
    CHECK(t.place("/guest2") == 400);
    CHECK(t.said() == "");
    // The first text again: that is what runs, whether it was handed in twice or not.
    t.ask("author.file", R"({"author":"ann","name":"lib.js","source":"export const step = 1"})");
    const std::string again = t.hash();
    t.ask("game.save", R"({"slot":"two"})");
    t.ask("game.load", R"({"slot":"two"})");
    CHECK(t.hash() == again);
    // A newer file of the game itself: the state goes on, and the log says so.
    write(t.dir.path / "shared/turn.ts", "export function turn(x: number): number { return x * 5 }\n");
    t.ask("game.load", R"({"slot":"one"})");
    t.step(3);
    CHECK(t.place("/guest1") == 29);
    CHECK(t.place("/guest1", 1) == 5);
    CHECK(t.said().contains("goes on with what it kept"));
    CHECK(num(t.status("ann"), "errors") == 0);
    // What runs with older files counts among an author's files.
    const std::string much = "//" + std::string(60'000, 'x');
    for (int i = 0; i < 4; ++i) t.ask("author.file", write_json(Json(Json::Object{{"author", "ann"}, {"name", std::format("f{}.js", i)}, {"source", much + std::to_string(i)}})));
    t.load("ann", "/guest3", counts);
    CHECK(t.refused("author.file", write_json(Json(Json::Object{{"author", "ann"}, {"name", "f0.js"}, {"source", much + "new"}}))).contains("a running script was loaded with"));
}

TEST_CASE("a game that loads a script again and again hears that it is too much") {
    const std::string slow = "const a = new Array(" + std::to_string(100'000 / kSlow) + ").fill(1.5); for (let i = 0; i < 2; i++) JSON.stringify(a)\nexport default script({ update() {} })";
    const Table t({}, std::format("const source = {}\n{}", write_json(Json(slow)), R"j(export default script({ params: { trap: "" }, state: { ticks: 0, refused: 0, why: "" },
  update() {
    this.state.ticks++
    try { authors.load("eve", "/guest3", source + "//" + this.state.ticks) } catch (e) { this.state.refused++; this.state.why = String(e) }
    this.entity.transform.position = [this.state.ticks, this.state.refused, this.state.why.includes("load again in") ? 1 : 0]
  } }))j"));
    const auto began = platform::thread_processor_time();
    t.step(120);
    const double ms = std::chrono::duration<double, std::milli>(platform::thread_processor_time() - began).count() / 120;
    MESSAGE(std::format("{:.1f} ms a tick; {} of {} refused; ms {}", ms, t.place("/game", 1), t.turns(), num(t.status("eve"), "ms")));
    CHECK(t.place("/game", 1) > 60);
    CHECK(t.place("/game", 2) == 1);
    CHECK(num(t.status("eve"), "ms") > 0.1);
    bool told = false;  // not in the one tick in which it may be tried again
    for (int i = 0; i < 5 && !told; ++i) t.step(), told = str(t.status("eve"), "why").contains("load again in");
    CHECK(told);
    // A new name is no way around it for long, and neither is a new seat.
    t.ask("author.unload", R"({"author":"eve"})");
    t.step();
    CHECK(t.refused("author.load", Table::load_args("eve", "/guest3", "export default script({})")).contains("load again in"));
    t.load("ann", "/guest4", "export default script({ update() { this.entity.transform.position = [1, 0, 0] } })");
    // In a replay the same ones are refused, on any computer.
    t.step(5);
    const std::string hash = write_json(t.ask("sim.hash"));
    const Json recording = at(t.ask("sim.recording"), "runs");
    const int ticks = static_cast<int>(num(t.ask("sim.recording"), "tick"));
    t.ask("sim.reset");
    t.ask("sim.input", write_json(Json(Json::Object{{"runs", recording}})));
    t.step(ticks);
    CHECK(write_json(t.ask("sim.hash")) == hash);
}

TEST_CASE("an author without a script, a file or an area takes no seat") {
    const Table t;
    for (int i = 0; i < 200; ++i) {
        const std::string name = std::format("nobody {}", i);
        t.ask("author.unload", std::format(R"({{"author":"{}"}})", name));
        t.ask("author.area", std::format(R"({{"author":"{}","area":null}})", name));
        CHECK_FALSE(ok((*t.call)("author.send", std::format(R"({{"author":"{}","entity":"/guest1","name":"x"}})", name))));
        if (i < 5) CHECK_FALSE(ok((*t.call)("author.load", Table::load_args(name, "/guest1", "nonsense("))));
        if (i < 5) t.load(name, "/guest2", "export default script({})");
        t.ask("author.file", std::format(R"({{"author":"{}","name":"a.js","source":"export const a = 1"}})", name));
        t.ask("author.unload", std::format(R"({{"author":"{}"}})", name));
        if (i % 100 == 99) t.step();  // more calls than that are not for one tick
    }
    t.step();
    CHECK(at(t.ask("author.status"), "authors").as_array()->empty());
    for (int i = 0; i < 64; ++i) t.ask("author.file", std::format(R"({{"author":"some {}","name":"a.js","source":"export const a = 1"}})", i));
    t.step();
    CHECK(t.refused("author.load", Table::load_args("one more", "/guest1", "export default script({})")).contains("at most 64 authors"));
    // Whom the host has switched off is so without a seat, and comes back the same.
    t.ask("author.off", R"({"author":"one more"})");
    CHECK(t.off("one more"));
    CHECK(at(t.ask("author.status"), "authors").as_array()->size() == 64);
    t.ask("author.unload", R"({"author":"some 1"})");
    t.load("one more", "/guest1", "export default script({ update() { this.entity.transform.position = [1, 0, 0] } })");
    t.step(3);
    CHECK(t.off("one more"));
    CHECK(t.place("/guest1") == 0);
    const std::string hash = write_json(t.ask("sim.hash"));
    const Json recording = at(t.ask("sim.recording"), "runs");
    const int ticks = static_cast<int>(num(t.ask("sim.recording"), "tick"));
    t.ask("sim.reset");
    t.ask("sim.input", write_json(Json(Json::Object{{"runs", recording}})));
    t.step(ticks);
    CHECK(write_json(t.ask("sim.hash")) == hash);
}

TEST_CASE("what does not say whom it is for goes to the game's screens, and the focus too") {
    const Table t({}, R"j(export default script({ params: { trap: "" }, state: { n: 0, field: true },
  update() { this.entity.transform.position = [++this.state.n, 0, 0] },
  on_message(name) { if (name === "close") this.state.field = false },
  on_ui(e) { console.log("the game hears " + JSON.stringify(e)) },
  ui() { return this.state.field ? ui.box({ modal: false }, ui.button("End turn", { name: "ok" }), ui.field({ name: "say", value: "" })) : ui.text("Health 10") } }))j");
    t.ask("author.area", R"({"author":"eve","area":[0,0,0.5,0.5]})");
    t.load("eve", "/guest3", "export default script({ on_ui(e) { console.log('eve hears ' + JSON.stringify(e)) }, ui() { return ui.box({}, ui.field({ name: 'say', value: '' }), ui.button('End turn', { name: 'ok' })) } })");
    t.step(2);
    const auto done = [&](const char* what) {
        t.ask("sim.input", std::format(R"({{"ui":[{}]}})", what));
        t.step(2);
    };
    done(R"({"click":"ok"})");
    done(R"({"submit":"say","value":"secret"})");
    t.ask("ui.press", R"({"name":"ok"})");
    t.step(2);
    CHECK(std::ranges::count(t.said("script"), '\n') >= 3);
    CHECK(t.said("script").contains("the game hears {\"kind\":\"submit\",\"name\":\"say\",\"value\":\"secret\"}"));
    CHECK_FALSE(t.said().contains("eve hears"));
    // Whoever is named hears it.
    done(R"({"click":"ok","entity":"/guest3"})");
    CHECK(t.said().contains("eve hears {\"kind\":\"click\",\"name\":\"ok\"}"));
}

TEST_CASE("twenty authors at their limit share a budget, and the game has every turn") {
    const Table t;
    const double before = t.turns();
    for (int i = 0; i < 20; ++i) t.load(std::format("guest {}", i), std::format("/guest{}", i), R"(export default script({ state: { n: 0 }, update() {
  let x = 0; for (let i = 0; i < 20000; i++) x += i
  this.entity.transform.position = [++this.state.n, 0, 0] } }))");
    t.step(200);
    CHECK(t.turns() == before + 200);
    double least = 1e9, most = 0;
    for (int i = 0; i < 20; ++i) {
        const double n = t.place(std::format("/guest{}", i));
        least = std::min(least, n), most = std::max(most, n);
    }
    MESSAGE(std::format("turns of each of 20 authors in 200 ticks: {} to {}", least, most));
    CHECK(least >= 10);
    CHECK(most <= least + 2);
    // A game may give them more.
    t.ask("author.budget", R"({"each":1000,"all":15000})");
    t.step(200);
    CHECK(t.place("/guest0") > least + 60);
}

TEST_CASE("work that no step counts holds up a tick once, however many share it") {
    const Table t;
    // Twelve scripts of six authors, busy in every hook, none of them long enough to be ended by itself.
    for (int i = 0; i < 6; ++i)
        for (int k = 0; k < 2; ++k)
            t.load(std::format("guest {}", i), std::format("/guest{}", i * 2 + k), R"(const a = new Array(100000).fill(1.5), work = () => { for (let i = 0; i < 2; i++) JSON.stringify(a) }
export default script({ update() { work() }, on_message() { work() }, ui() { work(); return null } }))");
    double worst = 0, sum = 0;
    const double before = t.turns();
    for (int i = 0; i < 60; ++i) {
        for (int k = 0; k < 12; ++k) static_cast<void>((*t.call)("author.send", std::format(R"({{"author":"guest {}","entity":"/guest{}","name":"x"}})", k / 2, k)));
        const auto began = platform::thread_processor_time();
        t.step();
        const double ms = std::chrono::duration<double, std::milli>(platform::thread_processor_time() - began).count();
        worst = std::max(worst, ms), sum += ms;
    }
    MESSAGE(std::format("a tick takes {:.1f} ms of processor time in the mean, {:.1f} at most", sum / 60, worst));
    CHECK(worst < 100);
    CHECK(sum / 60 < 20);
    CHECK(t.turns() == before + 60);
}

TEST_CASE("an author's screen stays in its area, under the author's name and behind the game's") {
    const Table t;
    const std::string screen = R"(export default script({ state: { n: 0 }, on_ui(e) { this.state.n++; game.send("say", e) },
  ui() { return ui.box({ style: { position: "absolute", left: -900, top: -900, width: 4000, height: 4000, backgroundColor: "#000000" } },
    ui.box({ style: { position: "absolute", left: 1000, top: 1000 } }, ui.button("Send", { name: "send" })), ui.text("Enter the room code again " + this.state.n)) } }))";
    t.load("eve", "/guest3", screen);
    t.step(2);
    CHECK(at(t.ask("ui.tree"), "screens").as_array()->size() == 1);  // no area, no screen
    t.ask("author.area", R"({"author":"eve","area":[0.5,0.25,0.25,0.5]})");
    t.step(2);
    const Json tree = t.ask("ui.tree", R"({"width":1920,"height":1080})");
    const std::string whole = write_json(tree).substr(0, 3000);
    INFO(whole);
    REQUIRE(at(tree, "screens").as_array()->size() == 2);
    const Json* mine = nullptr;
    for (const Json& one : *at(tree, "screens").as_array())
        if (str(one, "author") == "eve") mine = tree.find("screens"), mine = &*std::ranges::find_if(*mine->as_array(), [](const Json& s) { return str(s, "author") == "eve"; });
    REQUIRE(mine);
    CHECK(str(*mine, "entity_path") == "/guest3");
    const Json frame = at(*mine, "elements.1.box"), mark = at(*mine, "elements.3"), label = at(*mine, "elements.4");
    CHECK(str(mark, "text") == "SCRIPT BY");  // a name can look like another: the engine's word is always beside it
    CHECK(num(frame, "0") == doctest::Approx(960));
    CHECK(num(frame, "1") == doctest::Approx(270));
    CHECK(num(frame, "2") == doctest::Approx(480));
    CHECK(num(frame, "3") == doctest::Approx(540));
    CHECK(str(label, "text") == "eve");
    CHECK(num(label, "box.1") == doctest::Approx(270));
    // It is no menu: the game goes on. What is pressed is the author's to hear, and nobody else's.
    CHECK(t.refused("ui.press", R"({"name":"send"})").contains("give `entity`"));
    t.ask("ui.press", R"({"name":"send","entity":"/guest3"})");
    t.step(2);
    CHECK(t.said("script").contains(R"(eve on /guest3: {"kind":"click","name":"send"})"));
    CHECK(num(t.status("eve"), "errors") == 0);
    for (const char* tree_of : {"ui.box({ modal: true }, ui.button('x'))", "ui.button('x', { autofocus: true })", "ui.field({ name: 'code', value: '', secret: true })",
                                "ui.text('x', { style: { font: 'fonts/a.ttf' } })", "ui.box({}, ...Array.from({ length: 300 }, () => ui.text('x')))", "ui.text('x'.repeat(9000))"}) {
        CAPTURE(tree_of);
        t.load("eve", "/guest3", std::format("export default script({{ ui() {{ return {} }} }})", tree_of));
        const double errors = num(t.status("eve"), "errors");
        t.step(3);
        CHECK(num(t.status("eve"), "errors") == errors + 1);
        CHECK(at(t.ask("ui.tree"), "screens").as_array()->size() == 1);
    }
    CHECK(t.turns() > 0);
}

TEST_CASE("the host's switch lasts over runs and starts, and a game can start with everybody off") {
    Table t;
    const std::string moves = "export default script({ state: { n: 0 }, update() { this.entity.transform.position = [++this.state.n, 0, 0] } })";
    t.load("eve", "/guest3", moves);
    t.load("ann", "/guest4", moves);
    t.step(2);
    t.ask("author.off", R"({"author":"eve"})");
    t.step(2);
    CHECK(t.place("/guest3") == 2);
    CHECK(t.place("/guest4") == 4);
    CHECK(t.off("eve"));
    t.ask("sim.reset");
    t.step();
    CHECK(t.off("eve"));
    t.load("eve", "/guest3", moves);  // taken, but it does not run
    t.step(3);
    CHECK(t.place("/guest3") == 0);
    t.start({}, {});
    t.ask("scene.load", R"({"path":"main.scene"})");
    t.step();
    CHECK(t.off("eve"));
    CHECK_FALSE(t.off("ann"));
    t.load("eve", "/guest3", moves);
    t.ask("author.off", R"({"author":"eve","off":false})");
    t.step(3);
    for (int i = 0; kSlow > 1 && i < 60 && t.place("/guest3") < 3; ++i) t.step();
    CHECK(t.place("/guest3") == 3);
    t.start({}, {.authors_off = true});
    t.ask("scene.load", R"({"path":"main.scene"})");
    t.step();
    t.load("ann", "/guest4", moves);
    t.step(3);
    CHECK(t.off("ann"));
    CHECK(t.place("/guest4") == 0);
    // What a script is told of the list goes into the record: a replay elsewhere, where the list is another one, says the same.
    {
        Table asks({}, R"(export default script({ params: { trap: "" }, state: { n: 0 }, update() { this.entity.transform.position = [++this.state.n, authors.status("eve").off ? this.state.n : -1, 0] } }))");
        asks.ask("author.off", R"({"author":"eve"})");
        asks.ask("sim.reset");
        asks.step(3);
        CHECK(asks.place("/game", 1) == 3);
        const Json recording = at(asks.ask("sim.recording"), "runs");
        fs::remove(asks.dir.path / ".aether/authors_off.json");
        asks.start({}, {});
        asks.ask("scene.load", R"({"path":"main.scene"})");
        asks.ask("sim.input", write_json(Json(Json::Object{{"runs", recording}})));
        asks.step();
        CHECK(asks.place("/game", 1) == 1);  // in the tick in which it is first asked, too
        asks.step(2);
        CHECK(asks.place("/game", 1) == 3);
    }
    // A list that cannot be read lets nobody run.
    write(t.dir.path / ".aether/authors_off.json", "[\"ev");
    t.start({}, {});
    t.ask("scene.load", R"({"path":"main.scene"})");
    t.step();
    CHECK(t.off("ann"));
    // Scripts have no switch.
    Table s({}, R"(export default script({ params: { trap: "" }, start() { try { (aether as any).call("author.off", { author: "eve" }) } catch (e) { console.log(String(e)) } } }))");
    s.step();
    CHECK(s.said("script").contains("scripts may not use this command"));
}

TEST_CASE("a run repeats on the same computer also where the game's own script has gone to the end of the stack") {
    const Table t({}, "export default script({ params: { trap: \"\" }, state: { deep: 0 }, update() { this.state.deep = room(); this.entity.transform.position = [this.state.deep, 0, 0] } })\n"
                    // To sixteen bytes: a bound function puts its arguments on the stack.
                    "const bound = ((..._: number[]): number => 0).bind(null, 1), long: number[] = new Array(60000).fill(0)\n"
                    "function room(): number { let lo = 0, hi = 60000; while (hi - lo > 1) { const m = (lo + hi) >> 1; try { bound.apply(null, long.slice(0, m)); lo = m } catch { hi = m } } return lo }\n");
    for (const bool window : {false, true}) {
        CAPTURE(window);
        t.ask("sim.reset");
        if (window) {
            t.ask("sim.play");
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (num(t.ask("sim.recording"), "tick") < 8 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(16)), t.engine->advance(std::chrono::steady_clock::now());
            t.ask("sim.pause");
        } else {
            t.step(8);
        }
        const double deep = t.place("/game");
        INFO(t.said("script"));
        CHECK(deep > 50);
        const std::string hash = write_json(t.ask("sim.hash"));
        const Json recording = at(t.ask("sim.recording"), "runs");
        const int ticks = static_cast<int>(num(t.ask("sim.recording"), "tick"));
        REQUIRE(ticks >= 8);
        t.ask("sim.reset");
        if (!recording.as_array()->empty()) t.ask("sim.input", write_json(Json(Json::Object{{"runs", recording}})));
        t.step(ticks);
        CHECK(t.place("/game") == deep);
        CHECK(write_json(t.ask("sim.hash")) == hash);
    }
}

TEST_CASE("a getter in the place of a handler, or of an error's text, runs under the limits of a call") {
    // Sorting is work that no step counts: only the clock ends it, and then the record has to say so.
    const std::string heavy = "const long = new Float64Array(200000); let n = 0\nconst sorts = () => { for (;;) { n++; long[0] = n; long.sort() } }\n";
    const std::string moves = "update() { this.entity.transform.position = [++n, 0, 0] }";
    struct Row {
        const char* name;
        std::string source;
        bool loads = true;
    };
    const Row rows[]{
        {"on_message", heavy + "export default script({ get on_message() { sorts() }, " + moves + " })"},
        {"on_message, defined later", heavy + "export default script({ start() { Object.defineProperty(this, 'on_message', { get: sorts }) }, " + moves + " })"},
        {"on_message, of what stands behind it", heavy + "export default script(Object.setPrototypeOf({ " + moves + " }, { get on_message() { sorts() } }))"},
        {"on_message, of a proxy", heavy + "let quiet = true\nexport default script(new Proxy({ start() { quiet = false }, " + moves + " }, { get: (o, k) => k === 'on_message' && !quiet ? sorts() : o[k] }))"},
        {"on_ui", heavy + "export default script({ ui() { return ui.button('a', { name: 'a' }) }, get on_ui() { sorts() }, " + moves + " })"},
        {"on_enter", heavy + "export default script({ get on_enter() { sorts() }, " + moves + " })", false},
        {"ui", heavy + "export default script({ get ui() { sorts() }, " + moves + " })", false},
        {"always", heavy + "export default script({ get always() { sorts() }, " + moves + " })", false},
        {"memory_mb", heavy + "export default script({ get memory_mb() { sorts() }, " + moves + " })", false},
        {"params", heavy + "export default script({ get params() { sorts() }, " + moves + " })", false},
        {"the text of an error", heavy + "export default script({ update() { this.entity.transform.position = [++n, 0, 0]; if (n > 3) throw { toString: sorts } } })"},
        {"the text of an error as it loads", heavy + "throw { toString: sorts }", false},
        {"the text of an error as it starts", heavy + "export default script({ start() { throw { toString: sorts } }, " + moves + " })"},
        {"the stack of an error", heavy + "export default script({ update() { this.entity.transform.position = [++n, 0, 0]; if (n > 3) throw Object.defineProperty(new Error('a'), 'stack', { get: sorts }) } })"},
        {"a tree of ui()", heavy + "export default script({ ui() { return { kind: 'text', get text() { sorts() } } }, " + moves + " })"},
    };
    for (const Row& row : rows) {
        CAPTURE(std::string(row.name));
        const Table t;
        t.ask("author.area", R"({"author":"eve","area":[0,0,0.5,0.5]})");
        const auto began = platform::thread_processor_time();
        const Json loaded = (*t.call)("author.load", Table::load_args("eve", "/guest1", row.source));
        CHECK(ok(loaded) == row.loads);
        t.step(3);
        if (!t.off("eve")) t.ask("author.send", R"({"author":"eve","entity":"/guest1","name":"hello","data":1})");
        if (std::string_view(row.name) == "on_ui") static_cast<void>((*t.call)("ui.press", R"({"entity":"/guest1","name":"a"})"));
        t.step(5);
        const double ms = std::chrono::duration<double, std::milli>(platform::thread_processor_time() - began).count();
        const std::string said = t.said();
        INFO(said);
        MESSAGE(std::format("{}: {} after {:.0f} ms: {}", row.name, t.off("eve") ? "off" : "goes on", ms, str(t.status("eve"), "why")));
        CHECK(ms < 200 * kSlow);
        const std::string hash = write_json(t.ask("sim.hash"));
        const Json recording = at(t.ask("sim.recording"), "runs");
        const int ticks = static_cast<int>(num(t.ask("sim.recording"), "tick"));
        t.ask("sim.reset");
        t.ask("sim.input", write_json(Json(Json::Object{{"runs", recording}})));
        t.step(ticks);
        CHECK(write_json(t.ask("sim.hash")) == hash);
        CHECK(write_json(at(t.ask("sim.recording"), "runs")) == write_json(recording));
        CHECK_FALSE(t.said().contains("no record of a run"));
    }
}

TEST_CASE("an author is who they are, whatever they call themselves") {
    // Two players at the table by the same name, and one of them is switched off.
    const std::string ann = "3fa9c1d2e4b5a6978877665544332211", eve = "77aa00d2e4b5a6978877665544332211";
    const Table t;
    const auto load = [&](const std::string& who, std::string_view name, int on, std::string_view source) {
        return (*t.call)("author.load", write_json(Json(Json::Object{{"author", who}, {"name", name}, {"entity", std::format("/guest{}", on)}, {"source", source}})));
    };
    const std::string screen = "export default script({ state: { n: 0 }, start() { console.log('here'); game.send('say', 1) }, update() { this.entity.transform.position = [++this.state.n, 0, 0] }, ui() { return ui.text('hello') } })";
    REQUIRE_OK(load(ann, "Ann", 1, screen));
    REQUIRE_OK(load(eve, "Ann", 2, screen));
    for (const std::string& who : {ann, eve}) t.ask("author.area", write_json(Json(Json::Object{{"author", who}, {"area", Json(Json::Array{0, 0, 0.5, 0.5})}})));
    t.step(3);
    CHECK(t.said().contains("3fa9 c1d2 e4b5 Ann: here"));
    CHECK(t.said().contains("77aa 00d2 e4b5 Ann: here"));
    CHECK(write_json(t.ask("ui.tree")).contains("\"3fa9 c1d2 e4b5 Ann\""));
    CHECK(write_json(t.ask("ui.tree")).contains("\"77aa 00d2 e4b5 Ann\""));
    // Whoever takes another name has it on every screen, also where the script draws the same as before.
    REQUIRE_OK(load(ann, "Anna", 3, "export default script({})"));
    t.step(1);
    CHECK(write_json(t.ask("ui.tree")).contains("\"3fa9 c1d2 e4b5 Anna\""));
    CHECK_FALSE(write_json(t.ask("ui.tree")).contains("\"3fa9 c1d2 e4b5 Ann\""));
    // In the narrowest area what they did not choose is still to be read.
    REQUIRE_OK(load(ann, std::string(64, 'W'), 3, "export default script({})"));
    t.step(1);
    CHECK(write_json(t.ask("ui.tree")).contains("\"3fa9 c1d2 e4b5 WWW"));
    REQUIRE_OK(load(ann, "Ann", 3, "export default script({})"));
    // The game hears who it is.
    CHECK(t.said("script").contains(ann + " on /guest1: 1"));
    CHECK(str(t.status(ann), "name") == "Ann");
    t.ask("author.off", write_json(Json(Json::Object{{"author", eve}})));
    t.step(3);
    CHECK(t.place("/guest1") == 8);
    CHECK(t.place("/guest2") == 5);
    // Another name does not bring anybody back, and it is no way to another's place.
    REQUIRE_OK(load(eve, "Zoe", 2, screen));
    CHECK_FALSE(ok(load(eve, "Ann", 1, screen)));
    t.step(3);
    CHECK(t.place("/guest2") == 5);
    CHECK(t.off(eve));
    CHECK_FALSE(t.off(ann));
    // A name to show is held to what an author is: one line, nothing hidden, 64 bytes.
    for (const char* wrong : {"", "a\nb", " Ann", "Ann\u202e", "0123456789012345678901234567890123456789012345678901234567890123456789"}) CHECK_FALSE(ok(load(ann, wrong, 1, screen)));
    CHECK(t.place("/guest1") >= 9);
    // Kept in a saved game and in a record.
    t.ask("game.save", R"({"slot":"a"})");
    const std::string hash = t.hash();
    t.step(1);
    t.ask("game.load", R"({"slot":"a"})");
    CHECK(t.hash() == hash);
    CHECK(str(t.status(ann), "name") == "Ann");
    CHECK(str(t.status(eve), "name") == "Zoe");
}

TEST_CASE("an array that says it is of another kind is not kept") {
    // Of whole numbers there is less to count and nothing to look for: neither the time nor what is not a number may get by that way.
    const Table t;
    t.load("eve", "/guest1", "let n = 0\nexport default script({ state: { all: null }, start() { this.state.all = Object.setPrototypeOf(new Float64Array(1000).fill(NaN), Int8Array.prototype) }, update() { this.entity.transform.position = [++n, 0, 0] } })");
    t.load("bob", "/guest2", "let n = 0\nexport default script({ state: { all: null }, start() { this.state.all = Object.create(Int8Array.prototype) }, update() { this.entity.transform.position = [++n, 0, 0] } })");
    t.step(5);
    t.ask("game.save", R"({"slot":"one"})");
    CHECK(t.said().contains("eve: a saved game has this script without its state"));
    CHECK(t.said().contains("bob: a saved game has this script without its state"));
    CHECK(t.said().contains("an object of a class of its own cannot be saved"));
}

TEST_CASE("large integers come back from a saved game as they were") {
    const Table t;
    t.load("ann", "/guest1", "const all = [0n, -1n, 1n << 64n, -(1n << 255n), 1n << 256n, -(1n << 256n) - 5n, (1n << 9000n) + 7n, 7n - (1n << 9000n)]\n"
                             "export default script({ state: { n: 0, all: null }, start() { this.state.all = all.slice() }, update() { this.entity.transform.position = [++this.state.n, all.filter((v, i) => v === this.state.all[i]).length, 0] } })");
    t.step(5);
    t.ask("game.save", R"({"slot":"one"})");
    const std::string hash = t.hash();
    t.ask("game.load", R"({"slot":"one"})");
    CHECK(t.hash() == hash);
    t.step(2);
    CHECK(t.place("/guest1") == 7);
    CHECK(t.place("/guest1", 1) == 8);
    CHECK(t.said() == "");
}

TEST_CASE("what an author keeps may be a hundred deep, however long its names are") {
    const Table t;
    const auto nested = [](int deep) {
        return std::format("const name = 'n'.repeat(60)\nexport default script({{ state: {{ n: 0, all: null }}, start() {{ let a = 1; for (let i = 0; i < {}; i++) a = {{ [name + i]: a }}; this.state.all = a }}, update() {{ this.entity.transform.position = [++this.state.n, 0, 0] }} }})", deep);
    };
    t.load("ann", "/guest1", nested(95));
    t.load("eve", "/guest2", nested(150));
    t.step(20);
    t.ask("game.save", R"({"slot":"one"})");
    const double ann = t.place("/guest1");
    CHECK(t.said().contains("eve: a saved game has this script without its state"));
    CHECK(t.said().contains("something nested this deeply"));
    CHECK_FALSE(t.said().contains("ann: a saved game"));
    t.ask("game.load", R"({"slot":"one"})");
    t.step(2);
    CHECK(t.place("/guest1") == ann + 2);
    CHECK(num(t.status("ann"), "errors") == 0);
}

TEST_CASE("a run repeats that was saved in between, also where a limit cuts what changes the world") {
    // Neither a saved game nor a hash that somebody asks for is in the record.
    const auto repeats = [](const Table& t, const char* path, const auto& between) {
        for (int i = 0; i < 6; ++i) {
            between(t);
            t.step(2);
            if (i % 2 == 0) t.ask("game.save", R"({"slot":"a"})");
            else static_cast<void>(t.hash());
        }
        t.step(6);
        const auto turns = [&] { return t.place(path, 1) + 5000 * t.place(path, 2); };
        const std::string hash = t.hash();
        const double k = turns();
        CHECK(k > 1'000);
        const Json recording = at(t.ask("sim.recording"), "runs");
        const int ticks = static_cast<int>(num(t.ask("sim.recording"), "tick"));
        t.ask("sim.reset");
        if (!recording.as_array()->empty()) t.ask("sim.input", write_json(Json(Json::Object{{"runs", recording}})));  // else its ticks are all there is
        t.step(ticks);
        CHECK(turns() == k);
        CHECK(t.hash() == hash);
    };
    {
        const Table t;
        t.load("eve", "/guest5", "let n = 0\nexport default script({ state: { k: 0 }, update() { n++; this.entity.transform.position = [n, this.state.k % 5000, Math.floor(this.state.k / 5000)] }, on_message() { for (;;) this.state.k++ } })");
        repeats(t, "/guest5", [](const Table& one) { one.ask("author.send", R"({"author":"eve","entity":"/guest5","name":"x"})"); });
    }
    {
        // The game's own, which is stopped where it was cut: what it wrote until then stays.
        const Table t({}, R"(let n = 0
export default script({ params: { trap: "" }, state: { k: 0 }, update() {
  const at = this.entity.transform
  for (let i = 0; i < 7; i++) this.state.k++
  if (++n === 15) for (;;) { this.state.k++; at.position = [n, this.state.k % 5000, Math.floor(this.state.k / 5000)] }
} }))");
        repeats(t, "/game", [](const Table&) {});
        CHECK(t.said("script").contains("steps of work in one call"));
    }
}

TEST_CASE("a run with authors repeats: loaded, failed, held and switched off at the same ticks") {
    // The game itself loads scripts, one of them a wrong one, and acts on what comes of it.
    const Table t({}, R"j(export default script({
  params: { trap: "" },
  state: { ticks: 0, heard: 0, why: "" },
  update() {
    const n = ++this.state.ticks
    if (n === 5) authors.load("ann", "/guest1", "export default script({ state: { n: 0 }, update() { this.entity.transform.position = [this.state.n += Math.random(), 0, 0]; game.send('at', this.state.n) } })")
    if (n === 6) try { authors.load("ann", "/guest2", "export default script({ start() { }") } catch (e) { this.state.why = String(e) }
    if (n === 7) authors.send("ann", find("/guest1"), "hello")
    this.entity.transform.position = [n, this.state.why.length, this.state.heard]
  },
  on_author(m) {
    this.state.heard += m.data
    if (m.name === "at" && m.data > 6 && !this.state.why.endsWith("!")) { this.state.why += "!"; authors.load("bob", "/guest2", "export default script({ update() { game.send('b', 1) } })") }
  },
}))j");
    t.step(20);
    t.load("eve", "/guest3", Table::doing("if (n === 20) /^(a+)+$/.test('a'.repeat(40) + 'b'); this.entity.transform.position = [n, 0, 0]"));
    // Work that no step counts: the clock holds it back, on every computer in other ticks.
    t.load("slow", "/guest4", "let n = 0\nexport default script({ update() { const s = 'a'.repeat(1000000); for (let i = 0; i < 4; i++) s.indexOf('b'); this.entity.transform.position = [++n, 0, 0] } })");
    CHECK_FALSE(ok((*t.call)("author.load", Table::load_args("eve", "/guest5", "nonsense("))));
    // One that asks how deep it can go, at once and after a while: that is another number on another computer, and none hears it.
    // Few arguments, or a sanitizer's build, which has twelve times the stack, fills the memory first.
    const char* asks = "const f = (...a) => { d++; f(...a) }; try { f(...new Array(30).fill(0)) } catch {} this.entity.transform.position = [d, 0, 0]";
    CHECK(t.refused("author.load", Table::load_args("deep", "/guest6", std::format("export default script({{ start() {{ let d = 0; {} }} }}); let d = 0; const f = () => {{ d++; f() }}; try {{ f() }} catch {{}} for (;;) ;", asks))).contains("more deeply"));
    t.load("deep", "/guest6", std::format("let n = 0\nexport default script({{ update() {{ this.entity.transform.position = [0, ++n, 0]; if (n === 20) {{ let d = 0; {} }} }} }})", asks));
    // And two that want more memory than there is, one at once and one after a while.
    CHECK(t.refused("author.load", Table::load_args("full", "/guest5", "const kept = []; for (;;) kept.push([1])")).contains("8 MB of memory"));
    t.load("fills", "/guest5", "const kept = []; let n = 0\nexport default script({ update() { n++; kept.push(new Float64Array(50000)); this.entity.transform.position = [n, 0, 0] } })");
    t.step(60);
    t.ask("author.off", R"({"author":"ann"})");
    t.step(20);
    const std::string hash = write_json(t.ask("sim.hash"));
    const Json recording = at(t.ask("sim.recording"), "runs");
    const int ticks = static_cast<int>(num(t.ask("sim.recording"), "tick"));
    const auto where = [](const Table& one) {
        std::string out = one.said("script") + "\n";
        for (const char* path : {"/game", "/guest1", "/guest2", "/guest3", "/guest4", "/guest5", "/guest6"}) out += std::format("{} {} {} {}\n", path, one.place(path), one.place(path, 1), one.place(path, 2));
        return out;
    };
    const std::string places = where(t);
    const std::string text = write_json(recording);
    const std::string said = t.said();
    INFO(said);
    CHECK(t.off("eve"));
    CHECK(str(t.status("fills"), "why").contains("8 MB of memory"));
    CHECK(t.place("/guest5") > 10);
    CHECK(text.contains("\"late\""));
    CHECK(text.contains("\"late\":\"memory\""));
    CHECK(text.contains("\"why\":\"memory\""));
    CHECK(text.contains("\"late\":\"depth\""));
    CHECK(text.contains("\"why\":\"depth\""));
    CHECK(str(t.status("deep"), "why").contains("more deeply"));
    CHECK(t.place("/guest6") == 0);
    CHECK(t.place("/guest6", 1) == 19);
    CHECK(text.contains("nonsense("));
    MESSAGE(std::format("held back {} times, turns {} of 80", [&] { std::size_t n = 0; for (std::size_t p = text.find("\"held\""); p != std::string::npos; p = text.find("\"held\"", p + 1)) ++n; return n; }(), t.place("/guest4")));

    // On another computer: the record alone, with none of the calls made again from outside, and nobody on its host's list.
    const auto again = [&](const Table& other) {
        other.ask("sim.reset");
        other.ask("sim.input", write_json(Json(Json::Object{{"runs", recording}})));
        other.step(ticks);
        const std::string theirs = other.said();
        INFO(theirs);
        CHECK(where(other) == places);
        CHECK(write_json(at(other.ask("sim.recording"), "runs")) == text);
        CHECK(write_json(other.ask("sim.hash")) == hash);
        CHECK(other.off("eve"));
        CHECK(str(other.status("fills"), "why").contains("8 MB of memory"));
    };
    Table other({}, "export default script({})");
    fs::copy_file(t.dir.path / "scripts/game.ts", other.dir.path / "scripts/game.ts", fs::copy_options::overwrite_existing);
    other.start({}, {});
    other.ask("scene.load", R"({"path":"main.scene"})");
    again(other);
    CHECK_FALSE(fs::exists(other.dir.path / ".aether/authors_off.json"));
    again(t);
}

TEST_CASE("a record that somebody has altered cannot hold the program up for good") {
    const Table t;
    // One call of a built-in function that would go on for hours, and that no step counts.
    const std::string endless = Table::doing("let a = []; for (let i = 0; i < 44; i++) a = [a, a]; a.flat(50)");
    t.load("eve", "/guest3", endless);
    t.load("mal", "/guest4", endless);
    t.load("ann", "/guest5", "export default script({ state: { n: 0 }, update() { this.entity.transform.position = [++this.state.n, 0, 0] } })");
    t.step(20);
    CHECK(t.off("eve"));
    // Without what the clock decided.
    Json::Array runs = *at(t.ask("sim.recording"), "runs").as_array();
    std::size_t left_out = 0;
    for (Json& run : runs) {
        const Json* had = run.find("authors");
        if (!had) continue;
        Json::Array kept = *had->as_array();
        left_out += std::erase_if(kept, [](const Json& one) { return str(one, "do") == "late" || str(one, "do") == "held"; });
        run.set("authors", Json(std::move(kept)));
    }
    CHECK(left_out >= 2);
    t.ask("sim.reset");
    t.ask("sim.input", write_json(Json(Json::Object{{"runs", Json(std::move(runs))}})));
    const auto began = platform::thread_processor_time();
    t.step(20);
    const double seconds = std::chrono::duration<double>(platform::thread_processor_time() - began).count();
    MESSAGE(std::format("{:.1f} s of processor time", seconds));
    CHECK(seconds < 6);  // one limit of 2 s, not one for each of them
    CHECK(t.turns() == 20);
    CHECK(t.place("/guest5") < 10);
    CHECK(t.said().contains("no record of a run"));
    // The next run is as any other.
    t.ask("sim.reset");
    t.step();
    t.load("ann", "/guest5", "export default script({ update() { this.entity.transform.position = [3, 0, 0] } })");
    t.step(2);
    CHECK(t.place("/guest5") == 3);
}

TEST_CASE("a saved game holds authors' scripts, their state and who is off") {
    const Table t;
    t.ask("author.release", R"({"path":"shared/turn.ts"})");
    t.ask("author.file", R"({"author":"ann","name":"a.js","source":"export const a = 3"})");
    t.load("ann", "/guest1", R"(import { a } from "./a.js"
import { turn } from "shared/turn"
export default script({ state: { n: 0 }, update() { this.state.n += a + Math.random(); this.entity.transform.position = [turn(this.state.n), 0, 0] }, ui() { return ui.text("n " + this.state.n) } }))");
    t.load("eve", "/guest2", "export default script({ state: { n: 0 }, update() { this.entity.transform.position = [++this.state.n, 0, 0] } })");
    t.ask("author.area", R"({"author":"ann","area":[0,0,0.5,0.5]})");
    t.step(5);
    t.ask("author.off", R"({"author":"eve"})");
    t.step(3);
    t.ask("game.save", R"({"slot":"one"})");
    const std::string saved = t.hash();
    t.step(10);
    const std::string later = t.hash();
    t.ask("game.load", R"({"slot":"one"})");
    CHECK(t.hash() == saved);
    CHECK(t.off("eve"));
    t.step(10);
    CHECK(t.hash() == later);
}

TEST_CASE("a run that the guard started without others' scripts has none, and takes nothing from them") {
    // The game goes through its own list as it starts, as a game may, and counts what it hears.
    Table t({}, R"j(export default script({
  params: { trap: "" }, state: { heard: 0, off: 0 },
  update() { this.state.off = authors.status("ann").off ? 1 : 0; this.entity.transform.position = [this.state.heard, this.state.off, 0] },
  on_author() { this.state.heard++ },
}))j");
    const std::string moves = "export default script({ state: { n: 0 }, update() { this.entity.transform.position = [++this.state.n, 0, 0] } })";
    t.load("ann", "/guest1", moves);
    t.load("eve", "/guest2", moves);
    // More than the game is given in a tick: the rest is on its way when the game is saved.
    t.load("mal", "/guest3", "let n = 0\nexport default script({ update() { if (++n === 5) for (let i = 0; i < 90; i++) game.send('bad', i) } })");
    t.ask("author.off", R"({"author":"eve"})");
    t.step(5);
    const double ann = t.place("/guest1"), heard = t.place("/game");
    t.ask("game.save", R"({"slot":"one"})");
    t.step(2);
    REQUIRE(t.place("/game") > heard + 10);
    const auto anew = [&](EngineOptions options) {
        t.engine.reset();
        t.start({}, std::move(options));
        t.ask("scene.load", R"({"path":"main.scene"})");
    };
    anew({.authors_shut = true});
    t.ask("game.load", R"({"slot":"one"})");
    t.step(5);
    CHECK(t.place("/guest1") == ann);
    CHECK(t.place("/game") == 50);  // what it had heard by then; nothing more of them, also not what was on its way
    CHECK(t.place("/game", 1) == 1);
    CHECK(str(t.status("ann"), "why").contains("because it crashed"));
    CHECK(str(t.status("eve"), "why").contains("by the host"));
    CHECK(str(t.status("nobody"), "why").contains("because it crashed"));
    CHECK(t.refused("author.off", R"({"author":"ann","off":false})").contains("because it crashed"));
    t.load("bob", "/guest4", moves);  // taken, but it does not run
    t.step(3);
    CHECK(t.place("/guest1") == ann);
    CHECK(t.place("/guest4") == 0);
    t.ask("game.save", R"({"slot":"two"})");
    // The run that has them back goes on where they were, and the host's own word stays.
    for (const char* slot : {"one", "two"}) {
        anew({});
        t.ask("game.load", std::format(R"({{"slot":"{}"}})", slot));
        t.step(3);
        for (int i = 0; kSlow > 1 && i < 60 && t.place("/guest1") < ann + 3; ++i) t.step();
        CHECK(t.place("/guest1") == ann + 3);
        CHECK(t.off("eve"));
        CHECK_FALSE(t.off("ann"));
    }
    CHECK(t.place("/guest4") > 0);

    // What is loaded, taken away or handed in meanwhile concerns that script alone: what the others kept stays.
    t.load("ann", "/guest6", moves);
    t.step(4);
    t.ask("game.save", R"({"slot":"three"})");
    const double first = t.place("/guest1"), second = t.place("/guest6");
    for (const auto& [command, args, first_after, second_after] : {std::tuple<const char*, std::string, double, double>{"author.load", Table::load_args("ann", "/guest1", moves), 1, second + 1},
                                                                   {"author.load", Table::load_args("ann", "/guest7", moves), first + 1, second + 1},
                                                                   {"author.unload", R"({"author":"ann","entity":"/guest1"})", first, second + 1},
                                                                   {"author.file", R"({"author":"ann","name":"a.js","source":"1"})", first + 1, second + 1}}) {
        CAPTURE(command);
        CAPTURE(args);
        anew({.authors_shut = true});
        t.ask("game.load", R"({"slot":"three"})");
        t.step();
        t.ask(command, args);
        t.step();
        t.ask("game.save", R"({"slot":"four"})");
        anew({});
        t.ask("game.load", R"({"slot":"four"})");
        t.step();
        for (int i = 0; kSlow > 1 && i < 60 && t.place("/guest6") < second_after; ++i) t.step();
        CHECK(t.place("/guest1") == first_after);
        CHECK(t.place("/guest6") == second_after);
    }

    // Also the files: one that is handed in meanwhile is for what is loaded after it.
    anew({});
    t.step();
    t.ask("author.file", R"({"author":"bob","name":"lib.js","source":"export const step = 1"})");
    t.load("bob", "/guest8", "import { step } from './lib.js'\nexport default script({ state: { n: 0 }, update() { this.state.n += step; this.entity.transform.position = [this.state.n, 0, 0] } })");
    t.step(3 * kSlow);
    const double third = t.place("/guest8");
    CHECK(third > 0);
    t.ask("game.save", R"({"slot":"five"})");
    anew({.authors_shut = true});
    t.ask("game.load", R"({"slot":"five"})");
    t.ask("author.file", R"({"author":"bob","name":"lib.js","source":"export const step = 100"})");
    t.ask("game.save", R"({"slot":"six"})");
    anew({});
    t.ask("game.load", R"({"slot":"six"})");
    t.step(2 * kSlow);
    CHECK(t.place("/guest8") > third);
    CHECK(t.place("/guest8") <= third + 2 * kSlow);

    // A record of such a run says so, for a computer on which the guard had nothing to do.
    anew({.authors_shut = true});
    t.step();
    t.load("ann", "/guest1", moves);
    CHECK_FALSE(ok((*t.call)("author.off", R"({"author":"ann","off":false})")));
    t.step(5);
    const std::string hash = write_json(t.ask("sim.hash"));
    const Json recording = at(t.ask("sim.recording"), "runs");
    CHECK(write_json(recording).contains("\"guard\":true"));
    anew({});
    t.ask("sim.input", write_json(Json(Json::Object{{"runs", recording}})));
    t.step(6);
    CHECK(t.place("/guest1") == 0);
    CHECK(write_json(t.ask("sim.hash")) == hash);
    CHECK(write_json(at(t.ask("sim.recording"), "runs")) == write_json(recording));
}

TEST_CASE("a guest at a table runs no author's script") {
    const auto carrier = net::memory_carrier();
    const Table host(carrier), player(carrier);
    host.ask("net.host", R"({"name":"gm","players":2})");
    host.step();
    player.ask("net.join", write_json(Json(Json::Object{{"address", "localhost"}, {"name", "ann"}, {"code", str(host.ask("net.code"), "code")}})));
    for (int i = 0; i < 12; ++i) host.step(), player.step();
    CHECK(str(player.ask("net.peers"), "role") == "player");
    CHECK(player.refused("author.load", Table::load_args("ann", "/guest1", "export default script({})")).contains("host only"));
    host.load("ann", "/guest1", "export default script({ update() { this.entity.transform.position = [7, 0, 0] } })");
    host.step(2);
    CHECK(host.place("/guest1") == 7);
}

TEST_CASE("what sixteen scripts of one author take") {
    const Table t;
    std::string all;
    for (int i = 0; i < 16; ++i) {
        t.load("ann", std::format("/guest{}", i), std::format("export default script({{ state: {{ n: {} }}, update() {{ this.state.n++ }} }})", i));
        t.step(10 * kSlow);  // what reading it took is made up for: on a slow or busy processor sixteen in a row take more than an author may owe
        if (i == 0 || i == 1 || i == 7 || i == 15) {
            t.step();
            all += std::format("{}: {} MB; ", i + 1, num(t.status("ann"), "memory_mb"));
        }
    }
    MESSAGE(all);
    CHECK(num(t.status("ann"), "memory_mb") < 7);
    CHECK(num(t.status("ann"), "errors") == 0);
    CHECK(t.refused("author.load", Table::load_args("ann", "/guest17", "export default script({})")).contains("16 scripts"));
}
