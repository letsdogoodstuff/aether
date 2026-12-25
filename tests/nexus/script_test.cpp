#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <ctime>
#include <format>
#include <fstream>
#include <future>
#include <sstream>
#include <stop_token>
#include <thread>
#include <tuple>

#include "harness.h"
#include "../audio/wav.h"
#include "aether/platform/files.h"
#include "aether/script/runtime.h"
#include "aether/script/toolchain.h"

using namespace test;

namespace {

// The bounds on time only tell stopped from running on; the sanitizers make everything several times slower.
#if defined(__SANITIZE_ADDRESS__)
constexpr double kSlow = 10;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
constexpr double kSlow = 10;
#else
constexpr double kSlow = 1;
#endif
#else
constexpr double kSlow = 1;
#endif

// Without optimization all takes longer, the compiler too. Three times the bound still shows that nobody waited for it.
#ifdef NDEBUG
constexpr double kUnoptimized = 1;
#else
constexpr double kUnoptimized = kSlow > 1 ? 1 : 3;
#endif

std::string contents(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}
void write(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    // A reload is noticed by the file's time, which has to differ.
    std::error_code error;
    const auto before = std::filesystem::last_write_time(path, error);
    std::ofstream(path, std::ios::binary) << text;
    if (!error) std::filesystem::last_write_time(path, before + std::chrono::seconds(1));
}

struct Project {
    TempDir dir;
    Engine engine{{.project = dir.path}};
    Caller call{engine};
    void script(std::string_view name, std::string_view text) const { write(dir.path / "scripts" / name, text); }
    void create(const std::string& args) const { REQUIRE_OK(call("entity.create", args)); }
    double x(const char* path, const char* world = "running") const {
        const Json found = call("scene.query", std::string(R"({"ids":[")") + path + R"("],"fields":["Transform.position"],"world":")" + world + "\"}");
        REQUIRE_OK(found);
        const Json position_value = at(found, "result.entities.0.components.Transform.position");
        const Json* position = position_value.as_array() ? &position_value : nullptr;
        REQUIRE_MESSAGE(position, write_json(found));
        return (*position->as_array())[0].as_number().value_or(-1e9);
    }
    void step(int ticks) const { REQUIRE_OK(call("sim.step", "{\"ticks\":" + std::to_string(ticks) + "}")); }
    Json status() const {
        Json out = call("script.status");
        REQUIRE_OK(out);
        return out;
    }
    Json check(const char* file) const {
        Json out = call("script.check", std::string(R"({"file":")") + file + "\"}");
        REQUIRE_OK(out);
        return out;
    }
};

void house(const Project& p) {
    p.create(R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[40,1,40]},"Collider":{}}})");
    p.create(R"({"path":"/house/door","set":{"Transform":{"position":[0,1,0]},"Collider":{"size":[1,2,0.2]},"RigidBody":{"kinematic":true}}})");
    p.create(R"({"path":"/house/zone","set":{"Transform":{"position":[0,1,0]},"Collider":{"sensor":true,"size":[3,2,4]},"Script":{"file":"scripts/door.ts","params":{"width":1.5}}}})");
    p.create(R"({"path":"/person","set":{"Transform":{"position":[0,0.95,6]},"CharacterController":{}}})");
}

TEST_CASE("the door of docs/scripting/door.ts opens for a character and closes behind it") {
    Project p;
    p.script("door.ts", contents(std::filesystem::path(AETHER_DOCS) / "scripting/door.ts"));
    house(p);
    const Json checked = p.check("scripts/door.ts");
    CHECK_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));

    p.step(30);
    CHECK_MESSAGE(at(p.status(), "result.scripts.0.running").as_bool() == true, write_json(p.status()));
    CHECK(p.x("/house/door") == doctest::Approx(0));
    REQUIRE_OK(p.call("sim.move", R"({"entity":"/person","velocity":[0,0,-3]})"));
    p.step(100);  // into the zone
    REQUIRE_OK(p.call("sim.move", R"({"entity":"/person"})"));
    p.step(90);
    CHECK_MESSAGE(p.x("/house/door") == doctest::Approx(1.5).epsilon(0.02), write_json(p.status()));
    REQUIRE_OK(p.call("sim.move", R"({"entity":"/person","velocity":[0,0,3]})"));
    p.step(240);
    CHECK(p.x("/house/door") == doctest::Approx(0));
    CHECK(p.x("/house/door", "authored") == doctest::Approx(0));
}

TEST_CASE("a script makes and edits the ground it asks about") {
    Project p;
    p.script("ground.ts", R"(
export default script({
  state: { y: 0, found: 0 },
  update() {
    this.state.y += 0.5
    const y = this.state.y
    aether.call("mesh.set", { name: "ground", positions: [-5, y, -5, -5, y, 5, 5, y, 5, 5, y, -5], indices: [0, 1, 2, 0, 2, 3] })
    const hit = aether.call("sim.raycast", { origin: [1, 9, 2], direction: [0, -1, 0] })
    this.entity.transform.position = [9 - (hit.distance ?? 100), 0, 0]
  },
})
)");
    p.create(R"({"path":"/ground","set":{"Transform":{},"MeshRenderer":{"mesh":"runtime:ground"},"Collider":{"shape":"mesh"}}})");
    p.create(R"({"path":"/marker","set":{"Transform":{},"Script":{"file":"scripts/ground.ts"}}})");
    const Json checked = p.check("scripts/ground.ts");
    CHECK_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    p.step(1);
    CHECK_MESSAGE(p.x("/marker") == doctest::Approx(0.5), write_json(p.status()));
    p.step(3);
    CHECK_MESSAGE(p.x("/marker") == doctest::Approx(2), write_json(p.status()));
}

TEST_CASE("a script gives mesh.set typed arrays, which no other command takes") {
    Project p;
    p.script("typed.ts", R"(
export default script({
  state: { y: 0, said: "" },
  update() {
    const y = ++this.state.y
    // A view into a larger buffer, as a script cuts its pieces.
    const all = new Float32Array([9, 9, 9, -5, y, -5, -5, y, 5, 5, y, 5, 5, y, -5])
    aether.call("mesh.set", { name: "ground", positions: all.subarray(3), indices: new Uint16Array([0, 1, 2, 0, 2, 3]),
      uvs: new Float64Array([0, 0, 0, 1, 1, 1, 1, 0]), normals: [0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0] })
    const hit = aether.call("sim.raycast", { origin: [1, 9, 2], direction: [0, -1, 0] })
    const wrong: string[] = []
    const tri = new Float32Array([0, 0, 0, 1, 0, 0, 0, 1, 0])
    try { aether.call("mesh.set", { name: "a", positions: tri, indices: new Float32Array([0, 1, 1.5]) }) } catch (e) { wrong.push(String(e)) }
    try { aether.call("mesh.set", { name: "a", positions: new Float32Array([NaN, 0, 0, 1, 0, 0, 0, 1, 0]), indices: [0, 1, 2] }) } catch (e) { wrong.push(String(e)) }
    try { aether.call("sim.raycast", { origin: new Float32Array(3) as any, direction: [0, -1, 0] }) } catch (e) { wrong.push(String(e)) }
    // One buffer under four names: each is within what one may hold, all of them together are not.
    const bytes = new Uint8Array(2_000_000)
    try { aether.call("mesh.set", { name: "a", positions: bytes, indices: bytes, uvs: bytes, colors: bytes }) } catch (e) { if (String(e).includes("together")) wrong.push(String(e)) }
    this.state.said = wrong.join(" | ")
    console.log(this.state.said)
    this.entity.transform.position = [9 - (hit.distance ?? 100), wrong.length, 0]
  },
})
)");
    p.create(R"({"path":"/ground","set":{"Transform":{},"MeshRenderer":{"mesh":"runtime:ground"},"Collider":{"shape":"mesh"}}})");
    p.create(R"({"path":"/marker","set":{"Transform":{},"Script":{"file":"scripts/typed.ts"}}})");
    const Json checked = p.check("scripts/typed.ts");
    CHECK_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    p.step(2);
    CHECK_MESSAGE(p.x("/marker") == doctest::Approx(2), write_json(p.status()));
    const Json found = p.call("scene.query", R"({"ids":["/marker"],"fields":["Transform.position"],"world":"running"})");
    CHECK_MESSAGE(write_json(found).find(",4.0,0.0]") != std::string::npos, write_json(found));
}

TEST_CASE("a script file asks for more memory in its own words") {
    // 40 MB, kept: more than a file has unless it asks.
    const auto big = [](std::string_view head, std::string_view top = "") {
        return std::string(top) + "export default script({\n" + std::string(head) +
               "  start() { (this as any).keep = new Float64Array(5_000_000) },\n  update() { this.entity.transform.position = [1, 0, 0] },\n})\n";
    };
    Project p;
    const auto one = [&](const char* name, const std::string& text) {
        p.script(std::string(name) + ".ts", text);
        p.create(std::string(R"({"path":"/)") + name + R"(","set":{"Transform":{},"Script":{"file":"scripts/)" + name + R"(.ts"}}})");
    };
    one("plain", big(""));
    one("asked", big("  memory_mb: 64,\n"));
    one("top", big("  memory_mb: 64,\n", "const early = new Float64Array(5_000_000)\n"));
    one("greedy", big("  memory_mb: 300,\n"));
    p.step(2);
    const std::string status = write_json(p.status());
    CHECK(p.x("/asked") == 1);
    CHECK(p.x("/plain") == 0);
    CHECK_MESSAGE(status.find("16 MB of memory that this script file has; it can ask for more with script({ memory_mb: 64") != std::string::npos, status);
    CHECK_MESSAGE(status.find("make it in start()") != std::string::npos, status);
    CHECK_MESSAGE(status.find("a number from 1 to 256") != std::string::npos, status);
    bool seen = false;
    const Json files = at(p.status(), "result.files");
    for (const Json& file : *files.as_array()) {
        if (*file.find("file")->as_string() != "scripts/asked.ts") continue;
        seen = true;
        const Json* memory = file.find("memory");
        REQUIRE(memory);
        CHECK(*memory->find("allowed_mb")->as_number() == 64);
        CHECK(*memory->find("used_mb")->as_number() > 38);
    }
    CHECK(seen);
}

TEST_CASE("a call that the clock cuts is in sim.recording") {
    Project p;
    p.script("slow.ts", R"(export default script({
  update() {
    const big = "[" + "1,".repeat(20000) + "1]"
    for (let i = 0; i < 100000; i++) JSON.parse(big)
  },
}))");
    p.create(R"({"path":"/slow","set":{"Script":{"file":"scripts/slow.ts"}}})");
    p.step(1);
    const Json record = p.call("sim.recording");
    REQUIRE_OK(record);
    CHECK(num(record, "result.cut.0.at") == 1);
    CHECK(str(record, "result.cut.0.file") == "scripts/slow.ts");
    CHECK(write_json(at(record, "warnings")).find("cut 1 call") != std::string::npos);
    REQUIRE_OK(p.call("sim.reset"));
    CHECK(write_json(p.call("sim.recording")).find("\"cut\"") == std::string::npos);
}

TEST_CASE("only the files that ask for more memory count towards what they share") {
    Project p;
    const auto one = [&](const std::string& name, std::string_view head) {
        p.script(name + ".ts", "export default script({\n" + std::string(head) + "  update() { this.entity.transform.position = [1, 0, 0] },\n})\n");
        p.create(R"({"path":"/)" + name + R"(","set":{"Transform":{},"Script":{"file":"scripts/)" + name + R"(.ts"}}})");
    };
    // 50 at 16 MB are more than the 768 MB, and load as ever.
    for (int i = 0; i < 50; ++i) one("small" + std::to_string(i), "");
    for (int i = 0; i < 4; ++i) one("large" + std::to_string(i), "  memory_mb: 256,\n");
    p.step(2);
    int small = 0, large = 0;
    for (int i = 0; i < 50; ++i) small += p.x(("/small" + std::to_string(i)).c_str()) == 1;
    for (int i = 0; i < 4; ++i) large += p.x(("/large" + std::to_string(i)).c_str()) == 1;
    CHECK(small == 50);
    CHECK(large == 3);
    const std::string status = write_json(p.status());
    CHECK_MESSAGE(status.find("asks for 256 MB of memory, and other scripts have been given 768 of the 768 MB") != std::string::npos, status);
}

TEST_CASE("script.check finds type errors and wrong params without running anything") {
    Project p;
    p.script("bad.ts", "export default script({\n  state: { n: 0 },\n  update(dt) {\n    this.state.n = \"one\"\n    console.log(dt)\n  },\n})\n");
    const Json bad = p.check("scripts/bad.ts");
    CHECK(at(bad, "result.ok").as_bool() == false);
    CHECK_MESSAGE(num(bad, "result.errors.0.line") == 4, write_json(bad));
    CHECK(num(bad, "result.errors.0.column") == 5);
    CHECK(str(bad, "result.errors.0.expected") == "number");
    CHECK(str(bad, "result.errors.0.found") == "string");

    p.script("door.ts", contents(std::filesystem::path(AETHER_DOCS) / "scripting/door.ts"));
    p.create(R"({"path":"/a","set":{"Script":{"file":"scripts/door.ts","params":{"width":9,"hight":1}}}})");
    const Json wrong = p.check("scripts/door.ts");
    const std::string text = write_json(wrong);
    CHECK_MESSAGE(text.find("params.width: expected a number from 0 to 5") != std::string::npos, text);
    CHECK(text.find("params.hight: the script declares no such parameter") != std::string::npos);
    CHECK(text.find("there is no entity at /house/door") != std::string::npos);

    p.script("enum.ts", "enum Colour { red }\nexport default script({ update() { console.log(Colour.red) } })\n");
    CHECK(at(p.check("scripts/enum.ts"), "result.ok").as_bool() == false);
    p.script("outside.ts", "import x from \"../../outside.ts\"\nexport default script({ update() { x() } })\n");
    CHECK(at(p.check("scripts/outside.ts"), "result.ok").as_bool() == false);
}

TEST_CASE("an error or an endless loop switches off one script, and a saved file brings it back with its state") {
    Project p;
    p.script("count.ts", "export default script({\n  state: { n: 0 },\n  update() {\n    this.state.n++\n    this.entity.transform.position = [this.state.n, 0, 0]\n  },\n})\n");
    p.script("loop.ts", "export default script({\n  update() {\n    for (;;) {}\n  },\n})\n");
    p.script("throws.ts", "import { fail } from \"./lib\"\nexport default script({\n  update() {\n    fail()\n  },\n})\n");
    p.script("lib.ts", "export function fail(): void {\n  throw new Error(\"no\")\n}\n");
    for (const char* name : {"count", "loop", "throws"})
        p.create(std::string(R"({"path":"/)") + name + R"(","set":{"Script":{"file":"scripts/)" + name + R"(.ts"}}})");
    p.step(10);
    CHECK(p.x("/count") == 10);
    const std::string status = write_json(p.status());
    CHECK_MESSAGE(status.find("an endless loop?") != std::string::npos, status);
    CHECK_MESSAGE(status.find("scripts/lib.ts:2:") != std::string::npos, status);

    // A file that does not check leaves the running one be.
    p.script("count.ts", "export default script({\n  update() {\n    this.entity.transform.position = 3\n  },\n})\n");
    p.step(5);
    CHECK(p.x("/count") == 15);
    CHECK(write_json(p.status()).find("scripts/count.ts:3:") != std::string::npos);

    p.script("count.ts", "export default script({\n  state: { n: 0, by: 100 },\n  update() {\n    this.state.n += this.state.by\n    this.entity.transform.position = [this.state.n, 0, 0]\n  },\n})\n");
    p.step(1);
    CHECK(p.x("/count") == 115);
    p.script("lib.ts", "export function fail(): void {}\n");
    p.step(1);
    CHECK(write_json(p.status()).find("scripts/lib.ts:2:") == std::string::npos);
}

TEST_CASE("scripts reach the scene through commands and handles, and nothing else") {
    Project p;
    p.script("probe.ts", R"ts(export default script({
  state: { done: false },
  update() {
    if (this.state.done) return
    this.state.done = true
    const made = aether.call("entity.create", { path: "/made", set: { PointLight: { lumens: 500 } } })
    const light = find(made.created[0]!).get("PointLight")!
    light.lumens += 100
    console.log("same id", find(made.created[0]!).id === made.created[0])
    let refused = ""
    try { aether.call("scene.save" as "scene.query", {}) } catch (e) { refused = String(e) }
    let range = ""
    try { light.lumens = -1 } catch (e) { range = String(e) }
    const g = globalThis as Record<string, unknown>
    this.entity.transform.position = [light.lumens, refused.includes("may not") ? 1 : 0, range ? 1 : 0]
    console.log(typeof g.process, typeof g.require, typeof g.std, typeof g.os, typeof g.fetch)
  },
})
)ts");
    p.create(R"({"path":"/probe","set":{"Script":{"file":"scripts/probe.ts"}}})");
    p.step(2);
    CHECK_MESSAGE(p.x("/probe") == 600, write_json(p.status()));
    const Json found = p.call("scene.query", R"({"ids":["/probe"],"fields":["Transform.position"],"world":"running"})");
    CHECK(write_json(found).find("[600.0,1.0,1.0]") != std::string::npos);
    CHECK(write_json(p.call("log.query", "{}")).find("undefined undefined undefined undefined undefined") != std::string::npos);
    CHECK(write_json(p.call("log.query", "{}")).find("same id true") != std::string::npos);
    CHECK_FALSE(ok(p.call("scene.query", R"({"ids":["/made"],"count_only":true,"world":"authored"})")));
}

TEST_CASE("docs/scripting/aether.d.ts is what the schemas say") {
    Project p;
    const Json types = p.call("script.types");
    REQUIRE_OK(types);
    const auto path = std::filesystem::path(AETHER_DOCS) / "scripting/aether.d.ts";
    if (std::getenv("AETHER_UPDATE_TYPES")) write(path, str(types, "result.text"));
    CHECK_MESSAGE(contents(path) == str(types, "result.text"), "run this test with AETHER_UPDATE_TYPES=1 and commit the file");
}

// An entity with a script of its own, whose body is given.
void scripted(const Project& p, const std::string& name, const std::string& body, const std::string& params = "{}", const std::string& more = "") {
    p.script(name + ".ts", "export default script({\n" + body + "\n})\n");
    p.create(R"({"path":"/)" + name + R"(","set":{"Transform":{},"Script":{"file":"scripts/)" + name + R"(.ts","params":)" + params + "}" + more + "}}");
}
std::string logged(const Project& p) { return write_json(p.call("log.query", R"({"limit":200,"category":"script"})")); }
int times(const std::string& text, std::string_view what) {
    int n = 0;
    for (std::size_t at = 0; (at = text.find(what, at)) != std::string::npos; ++at) ++n;
    return n;
}
// Back to no scene and no run, in the same engine: what is loaded once, the compiler above all, is not loaded again.
void cleared(const Project& p) {
    REQUIRE_OK(p.call("sim.reset"));
    REQUIRE_OK(p.call("scene.new", R"({"discard":true})"));
}
// Counts its ticks into x.
const char* const kCounter = "  state: { n: 0 },\n  update() { this.state.n++; this.entity.transform.position = [this.state.n, 0, 0] },";

TEST_CASE("a script cannot get at the native functions through a stack trace") {
    Project p;
    scripted(p, "a", R"ts(  update() {
    const got: any = {}
    ;(Error as any).prepareStackTrace = (_: any, sites: any[]) => { for (const s of sites) { const f = s.getFunction(); if (f) got[f.name] = f } return "" }
    try { this.entity.transform.position = "x" as any } catch (e) { (e as any).stack }
    got.write(1, 200, 0, 1)
  },)ts");
    scripted(p, "good", kCounter);
    p.step(5);
    CHECK(p.x("/good") == 5);
    CHECK_MESSAGE(write_json(p.status()).find("read-only") != std::string::npos, write_json(p.status()));
}

TEST_CASE("one script cannot change what another sees") {
    const char* const changes[]{"(globalThis as any).find = () => null", "Array.prototype.indexOf = () => 77", "(find(\"/b\") as any).__n = 1", "Object.getPrototypeOf(find(\"/b\")).has = () => 1"};
    const auto tried = [](const Project& p, const char* change, const std::string& round) {
        const std::string says = " sees\", [1, 2].indexOf(2), find(\"/b\").path, find(\"/b\").has(\"Transform\")) },";
        scripted(p, "b", "  start() { console.log(\"b" + round + says);
        scripted(p, "a", std::string("  start() { ") + change + " },");
        p.step(1);
        scripted(p, "c", "  start() { console.log(\"c" + round + says);
        p.step(1);
        CHECK_MESSAGE(logged(p).find("b" + round + " sees 1 /b true") != std::string::npos, change);
        CHECK_MESSAGE(logged(p).find("c" + round + " sees 1 /b true") != std::string::npos, change);
    };
    // The first three in one engine, one after the other; the log goes on, so each has lines of its own.
    Project shared;
    for (int i = 0; i < 3; ++i) {
        tried(shared, changes[i], std::to_string(i));
        cleared(shared);
    }
    // The last in an engine that no other has used.
    const Project fresh;
    tried(fresh, changes[3], "3");
}

TEST_CASE("the same start gives the same run: chance and time come from the simulation") {
    std::string said[2];
    for (std::string& out : said) {
        Project p;
        scripted(p, "a", "  update() { console.log(\"is\", Math.random(), Date.now(), new Date().getTime(), typeof (globalThis as any).performance) },");
        p.step(3);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const Json records = at(p.call("log.query", R"({"category":"script"})"), "result.records");
        for (const Json& one : *records.as_array()) out += str(one, "message") + "\n";
    }
    CHECK(said[0] == said[1]);
    CHECK(said[0].find("undefined") != std::string::npos);
}

TEST_CASE("work beyond the limits switches a script off, soon, and the others go on") {
    const std::pair<std::string, const char*> cases[]{
        {"loop", "for (;;) {}"},
        {"join", "new Array(3e8).join(\"\")"},
        {"indexOf on a length", "Array.prototype.indexOf.call({ length: 2 ** 53 - 1 } as any, 1)"},
        {"indexOf in a loop", "const a = new Array(200000).fill(0); for (;;) a.indexOf(1)"},
        {"commands", "for (;;) aether.call(\"scene.query\", { count_only: true })"},
        {"JSON.parse", "const s = \"[\" + \"1,\".repeat(2e6) + \"1]\"; for (;;) JSON.parse(s)"},
        {"a large number as text", "for (;;) (3n ** 400000n).toString()"},
        {"a promise that queues itself", "const f = (): any => Promise.resolve().then(f); f()"},
    };
    const Project p;
    for (const auto& [what, body] : cases) {
        cleared(p);
        scripted(p, "bad", std::string("  update() { ") + body + " },");
        scripted(p, "good", kCounter);
        // Work, not time: this runs next to other tests, where a second of work can take two.
        const auto from = std::chrono::steady_clock::now();
        const std::clock_t work = std::clock();
        p.step(3);
        const double worked = static_cast<double>(std::clock() - work) / CLOCKS_PER_SEC, took = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
        MESSAGE(what, ": ", worked, " s of work in ", took, " s");
        CHECK_MESSAGE(worked < 5.0 * kSlow, what);
        CHECK_MESSAGE(took < 20.0 * kSlow, what);
        CHECK_MESSAGE(p.x("/good") == 3, what);
        const Json status = p.status();
        CHECK_MESSAGE(at(status, "result.scripts.0.running").as_bool() == false, what << " " << write_json(status));
    }
}

TEST_CASE("a script that fills its memory fills its own") {
    Project p;
    scripted(p, "greedy", "  state: { keep: [] as unknown[] },\n  update() { try { for (;;) this.state.keep.push(new Uint8Array(65536)) } catch {} },");
    scripted(p, "victim", "  state: { n: 0 },\n  update() { this.state.n++; const a: unknown[] = []; for (let i = 0; i < 20000; i++) a.push({ i }); this.entity.transform.position = [this.state.n, 0, 0] },");
    p.step(20);
    CHECK_MESSAGE(p.x("/victim") == 20, write_json(p.status()));
}

TEST_CASE("a full tick keeps what came and went for those who had no turn") {
    Project p;
    // Four that take a tick's whole work, for a while.
    for (int i = 0; i < 4; ++i)
        scripted(p, "busy" + std::to_string(i), "  state: { t: 0 },\n  update() { if (++this.state.t <= 30) for (let i = 0; i < 400000; i++) {} },");
    scripted(p, "zone", "  state: { near: 0 },\n  on_enter() { console.log(\"near\", ++this.state.near) },\n  on_leave() { console.log(\"near\", --this.state.near) },", "{}",
             R"(,"Collider":{"sensor":true,"size":[3,3,3]})");
    p.create(R"({"path":"/crate","set":{"Transform":{"position":[0,9,0]},"Collider":{},"RigidBody":{"gravity_scale":0}}})");
    p.step(1);
    // In and out again within three ticks.
    REQUIRE_OK(p.call("sim.place", R"({"entity":"/crate","position":[0,0,0]})"));
    p.step(1);
    REQUIRE_OK(p.call("sim.place", R"({"entity":"/crate","position":[0,9,0]})"));
    p.step(8);
    const std::string said = logged(p);
    CHECK_MESSAGE(said.find("did more than") != std::string::npos, "the tick was never full");
    REQUIRE_MESSAGE(times(said, "\"near ") == 2, said);
    CHECK(said.find("\"near 1\"") < said.find("\"near 0\""));
}

TEST_CASE("promises go on within the call, and one that fails is an error of its script") {
    Project p;
    scripted(p, "a", "  state: { waited: false },\n  async start() { await Promise.resolve(); this.state.waited = true },\n  update() { if (this.state.waited) this.entity.transform.position = [1, 0, 0] },");
    scripted(p, "b", "  async update() { throw new Error(\"lost\") },");
    p.step(3);
    CHECK(p.x("/a") == 1);
    CHECK_MESSAGE(times(logged(p), "lost") == 1, logged(p));
}

TEST_CASE("state is each entity's own, and takes new fields when the file is saved") {
    Project p;
    p.script("s.ts", "export default script({\n  state: { seen: new Set<string>(), pos: { x: 1 } },\n  update() { this.state.seen.add(this.entity.path); this.entity.transform.position = [this.state.seen.size, 0, 0] },\n})\n");
    for (const char* name : {"/one", "/two"}) p.create(std::string(R"({"path":")") + name + R"(","set":{"Transform":{},"Script":{"file":"scripts/s.ts"}}})");
    p.step(2);
    CHECK(p.x("/one") == 1);
    CHECK(p.x("/two") == 1);
    p.script("s.ts", "export default script({\n  state: { seen: new Set<string>(), pos: { x: 0, y: 7 } },\n  update() { this.entity.transform.position = [this.state.pos.x * 100 + this.state.pos.y, 0, 0] },\n})\n");
    p.step(1);
    CHECK_MESSAGE(p.x("/one") == 107, write_json(p.status()));
}

TEST_CASE("an import saved while the compiler works is not missed") {
    Project p;
    p.script("lib.ts", "export const by = 1\n");
    scripted(p, "c", "  update() { this.entity.transform.position = [1, 0, 0] },");
    p.step(1);
    REQUIRE_OK(p.call("sim.play"));
    p.script("c.ts", "import { by } from \"./lib\"\nexport default script({ update() { this.entity.transform.position = [by, 0, 0] } })\n");
    const auto spin = [&](int milliseconds) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
        while (std::chrono::steady_clock::now() < until) {
            p.engine.advance(std::chrono::steady_clock::now());
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    spin(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    p.script("lib.ts", "export const by = 5\n");
    // Until it has arrived, however long the compiler takes on a busy computer; the guard is only for never.
    const auto guard = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (p.x("/c") != 5 && std::chrono::steady_clock::now() < guard) spin(50);
    CHECK_MESSAGE(p.x("/c") == 5, write_json(p.status()));
}

TEST_CASE("logs are bounded, what is wrong is told once, and the first compile does not hold a running game") {
    Project p;
    scripted(p, "a", "  update() { for (let i = 0; i < 500; i++) console.log(\"x\".repeat(100000)) },");
    scripted(p, "c", "  start() { console.log(\"has\", this.entity.has(\"constructor\" as any)) },");
    p.step(30);
    const std::string said = logged(p);
    CHECK(said.size() < 2'000'000);
    CHECK(said.find("has true") == std::string::npos);

    Project r;
    scripted(r, "b", "  params: { speed: 1 },\n  update() {},", R"({"speed":"fast"})");
    r.step(30);
    CHECK_MESSAGE(times(logged(r), "params.speed") == 1, logged(r));

    Project q;
    scripted(q, "late", "  update() { this.entity.transform.position = [1, 0, 0] },");
    REQUIRE_OK(q.call("sim.play"));
    const auto from = std::chrono::steady_clock::now();
    q.engine.advance(from);
    q.engine.advance(from + std::chrono::milliseconds(20));
    CHECK(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count() < 150 * kSlow);
}

TEST_CASE("a script plays a clip on the running scene only") {
    Project p;
    scripted(p, "knight", "  start() { this.entity.animator.play(\"models/knight.glb#animation/Attack\", { blend: 0.1, loop: false }) },", "{}", R"(,"Animator":{})");
    p.step(2);
    const auto clip = [&](const char* world) {
        const Json found = p.call("scene.query", std::string(R"({"ids":["/knight"],"fields":["Animator.clip"],"world":")") + world + "\"}");
        return write_json(found);
    };
    CHECK_MESSAGE(clip("running").find("animation/Attack") != std::string::npos, write_json(p.status()));
    CHECK(clip("authored").find("animation/Attack") == std::string::npos);
}

TEST_CASE("a check that does not end is stopped and said so") {
    Project p;
    const Json types = p.call("script.types");
    p.script("t.ts", "type D = 0|1|2|3|4|5|6|7|8|9\ntype A = `${D}${D}${D}${D}a`\ntype B = `${D}${D}${D}${D}${\"a\"|\"b\"}`\nlet x: A[] = []\nlet y: B[] = x\n"
                     "const f = <T extends A>(v: T): B => v\nexport default script({ update() { y = x; void f } })\n");
    // Thirty unions of 10,000 names each: more than the memory allowed below.
    std::string many = "type D = 0|1|2|3|4|5|6|7|8|9\n";
    for (int i = 0; i < 30; ++i) many += std::format("let v{}: `${{D}}${{D}}${{D}}${{D}}x{}`[] = []\nv{} = v{}\n", i, i, i, i);
    p.script("m.ts", many + "export default script({})\n");
    using Case = std::tuple<script::CheckLimits, const char*, const char*>;
    for (const auto& [limits, file, expected] : {Case{{.seconds = 0.01}, "scripts/t.ts", "took more than"}, Case{{.seconds = 300, .memory = std::size_t{128} << 20}, "scripts/m.ts", "needed more than"}}) {
        script::Toolchain tools(limits);
        std::promise<script::Compiled> answer;
        tools.compile(p.dir.path, file, str(types, "result.text"), [&](script::Compiled c) { answer.set_value(std::move(c)); });
        const script::Compiled compiled = answer.get_future().get();
        REQUIRE_MESSAGE(!compiled.errors.empty(), file);
        CHECK_MESSAGE(compiled.errors[0].message.find(expected) != std::string::npos, compiled.errors[0].message);
    }
}

TEST_CASE("a list of a chat scrolls by command, stays at the newest, and the tree says where it is") {
    Project p;
    p.script("log.ts", R"js(
export default script({
  state: { lines: 20 },
  update() { if (this.input.pressed("jump")) this.state.lines += 1 },
  ui() {
    return ui.box({ modal: false, style: { flexDirection: "column" } },
      ui.list({ name: "log", stick: "end", style: { overflow: "scroll", flexDirection: "column", height: 300 } },
        Array.from({ length: this.state.lines }, (_, i) => ui.text("line " + i, { style: { height: 50 } }))))
  },
})
)js");
    p.create(R"({"path":"/log","set":{"Script":{"file":"scripts/log.ts"}}})");
    p.step(1);
    const auto tree = [&] { return write_json(p.call("ui.tree")); };
    CHECK_MESSAGE(tree().find(R"("scroll":700.0,"content":1000.0)") != std::string::npos, tree());
    CHECK(str(p.call("ui.scroll", R"({"name":"nothing","by":1})"), "error.message").find("there are \"log\"") != std::string::npos);
    CHECK(str(p.call("ui.scroll", R"({"name":"log"})"), "error.message").find("give by") != std::string::npos);
    CHECK(str(p.call("ui.scroll", R"({"name":"log","to":"middle"})"), "error.message").find("start") != std::string::npos);
    REQUIRE_OK(p.call("ui.scroll", R"({"name":"log","by":-200})"));
    p.step(1);
    CHECK_MESSAGE(tree().find(R"("scroll":500.0,)") != std::string::npos, tree());
    REQUIRE_OK(p.call("sim.input", R"({"actions":{"jump":true},"ticks":1})"));
    p.step(2);
    CHECK_MESSAGE(tree().find(R"("scroll":500.0,"content":1050.0)") != std::string::npos, tree());
    REQUIRE_OK(p.call("ui.scroll", R"({"name":"log","to":"end"})"));
    p.step(1);
    REQUIRE_OK(p.call("sim.input", R"({"actions":{"jump":true},"ticks":1})"));
    p.step(2);
    CHECK_MESSAGE(tree().find(R"("scroll":800.0,"content":1100.0)") != std::string::npos, tree());
    CHECK(write_json(p.call("sim.recording")).find("\"scroll\"") == std::string::npos);
    CHECK_MESSAGE(write_json(p.status()).find("last_error") == std::string::npos, write_json(p.status()));
}

TEST_CASE("an item is dragged from a list to a point on the floor: the script hears where, and has the pointer's ray meanwhile") {
    Project p;
    p.script("bag.ts", R"js(
export default script({
  state: { heard: [] as string[], rays: 0, at: null as number[] | null, clicks: 0, gone: false },
  update() {
    if (this.input.pressed("jump")) this.state.gone = true
    const ray = this.input.pointer && this.input.pointer.ray
    if (!ray) return
    this.state.rays += 1
    const t = -ray.origin[1] / ray.direction[1]
    this.state.at = [ray.origin[0] + t * ray.direction[0], ray.origin[2] + t * ray.direction[2]]
  },
  on_ui(e) {
    if (e.kind === "click") this.state.clicks += 1
    else if (e.kind === "drag") this.state.heard.push([e.kind, e.phase, e.name, e.over || "", e.over_ui, e.cancelled || false].join(":"))
  },
  ui() {
    return ui.box({ modal: false, style: { flexDirection: "row", width: "100%" } },
      ui.list({ name: "bag", style: { width: 300, flexDirection: "column", backgroundColor: "#222222" } },
        this.state.gone ? [] : [ui.box({ name: "torch", drag: true, style: { height: 100 } }, ui.text("torch"))]),
      ui.box({ name: "chest", drop: true, style: { width: 200, height: 200, backgroundColor: "#444444" } }),
      ui.text([...this.state.heard, "rays=" + this.state.rays, "clicks=" + this.state.clicks, "at=" + (this.state.at ? Math.round(this.state.at[0]) : "?")].join(" "), { style: { width: 400 } }))
  },
})
)js");
    p.create(R"({"path":"/cam","set":{"Camera":{},"Transform":{"position":[0,10,10],"rotation":[-0.3826834,0,0,0.9238795]}}})");
    p.create(R"({"path":"/bag","set":{"Script":{"file":"scripts/bag.ts"}}})");
    p.step(2);
    const auto state = [&] { return write_json(p.call("ui.tree")); };
    CHECK(str(p.call("ui.drag", R"({"name":"rope","by":[1,1]})"), "error.message").find("there are \"torch\"") != std::string::npos);
    CHECK(str(p.call("ui.drag", R"({"name":"torch"})"), "error.message").find("give one of") != std::string::npos);
    CHECK(str(p.call("ui.drag", R"({"name":"torch","onto":"bin"})"), "error.message").find("there are \"chest\"") != std::string::npos);

    REQUIRE_OK(p.call("ui.drag", R"({"name":"torch","to":[1600,700]})"));
    p.step(5);
    CHECK_MESSAGE(state().find("drag:start:torch::false:false drag:end:torch::false:false") != std::string::npos, state());
    CHECK_MESSAGE(state().find("rays=3 ") != std::string::npos, state());  // while it is carried and as it is let go
    CHECK_MESSAGE(state().find("at=?") == std::string::npos, state());

    REQUIRE_OK(p.call("ui.drag", R"({"name":"torch","onto":"chest"})"));
    p.step(5);
    CHECK_MESSAGE(state().find("drag:end:torch:chest:true:false") != std::string::npos, state());
    REQUIRE_OK(p.call("ui.drag", R"({"name":"torch","by":[4,0]})"));  // no further than a click
    p.step(5);
    CHECK_MESSAGE(state().find("clicks=1 ") != std::string::npos, state());
    REQUIRE_OK(p.call("ui.press", R"({"name":"torch"})"));
    p.step(2);
    CHECK_MESSAGE(state().find("clicks=2 ") != std::string::npos, state());

    // It goes while it is carried: the end says so.
    REQUIRE_OK(p.call("ui.drag", R"({"name":"torch","to":[1600,700]})"));
    p.step(1);
    REQUIRE_OK(p.call("sim.input", R"({"actions":{"jump":true},"ticks":1})"));
    p.step(4);
    CHECK_MESSAGE(state().find("drag:end:torch::false:true") != std::string::npos, state());

    // What the script heard is recorded, the pointer's steps are not.
    const std::string recording = write_json(p.call("sim.recording"));
    CHECK(recording.find("\"drag\"") != std::string::npos);
    CHECK(recording.find("\"carry\"") == std::string::npos);
    CHECK_MESSAGE(write_json(p.status()).find("last_error") == std::string::npos, write_json(p.status()));
}

TEST_CASE("a chat types, submits and keeps its text in state, and the game sees no keys while a field has them") {
    Project p;
    p.script("chat.ts", R"js(
export default script({
  state: { draft: "", code: "", lines: [] as string[], jumps: 0 },
  update() { if (this.input.pressed("jump")) this.state.jumps += 1 },
  ui() {
    return ui.box({ modal: false, style: { flexDirection: "column" } },
      ui.box({ style: { flexDirection: "column" } }, this.state.lines.map(l => ui.text(l))),
      ui.field({ name: "draft", value: this.state.draft, placeholder: "Message", max_length: 20 }),
      ui.field({ name: "code", value: this.state.code, secret: true }),
      ui.text(`jumps ${this.state.jumps}`))
  },
  on_ui(e) {
    if (e.kind === "change") { if (e.name === "draft") this.state.draft = e.value; else this.state.code = e.value }
    if (e.kind === "submit") { this.state.lines.push(this.state.draft); this.state.draft = "" }
  },
})
)js");
    p.create(R"({"path":"/chat","set":{"Script":{"file":"scripts/chat.ts"}}})");
    p.step(1);
    const auto tree = [&] { return write_json(p.call("ui.tree")); };
    CHECK_MESSAGE(tree().find(R"("placeholder":"Message")") != std::string::npos, tree());
    CHECK(str(p.call("ui.type", R"({"name":"nothing","text":"a"})"), "error.message").find("there are \"draft\", \"code\"") != std::string::npos);
    CHECK(str(p.call("ui.type", R"({"text":"a"})"), "error.message").find("give `name`") != std::string::npos);
    CHECK(str(p.call("ui.press", R"({"name":"draft"})"), "error.message").find("ui.type") != std::string::npos);
    CHECK(str(p.call("ui.type", R"({"name":"draft","keys":["hyper+x"]})"), "error.message").find("no key") != std::string::npos);
    // Two calls before one tick are one typing.
    REQUIRE_OK(p.call("ui.type", R"({"name":"draft","text":"Helo"})"));
    REQUIRE_OK(p.call("ui.type", R"({"name":"draft","keys":["left"],"text":""})"));
    p.step(1);
    REQUIRE_OK(p.call("ui.type", R"({"text":"l"})"));
    p.step(1);
    CHECK_MESSAGE(tree().find(R"("value":"Hello","placeholder":"Message","typing":true,"cursor":4)") != std::string::npos, tree());
    // While it has the keyboard, the game gets no action.
    REQUIRE_OK(p.call("sim.input", R"({"actions":{"jump":true},"ticks":3})"));
    p.step(3);
    CHECK_MESSAGE(tree().find("jumps 0") != std::string::npos, tree());
    REQUIRE_OK(p.call("ui.type", R"({"submit":true})"));
    p.step(2);
    CHECK_MESSAGE(tree().find(R"("text":"Hello")") != std::string::npos, tree());
    CHECK_MESSAGE(tree().find(R"("value":"")") != std::string::npos, tree());
    // Escape leaves the field.
    REQUIRE_OK(p.call("ui.type", R"({"keys":["escape"]})"));
    p.step(2);
    CHECK(tree().find(R"("typing":true)") == std::string::npos);
    REQUIRE_OK(p.call("sim.input", R"({"actions":{"jump":true},"ticks":1})"));
    p.step(2);
    CHECK_MESSAGE(tree().find("jumps 1") != std::string::npos, tree());
    // A secret is in neither the tree nor the record; the script has it.
    REQUIRE_OK(p.call("ui.type", R"({"name":"code","text":"swordfish","submit":false})"));
    p.step(2);
    CHECK(tree().find("swordfish") == std::string::npos);
    const std::string record = write_json(p.call("sim.recording"));
    CHECK_MESSAGE(record.find("swordfish") == std::string::npos, record);
    CHECK_MESSAGE(record.find("\"submit\":\"draft\"") != std::string::npos, record);
    CHECK_MESSAGE(record.find("\"value\":\"Hello\"") != std::string::npos, record);
    CHECK_MESSAGE(write_json(p.status()).find("last_error") == std::string::npos, write_json(p.status()));
}

TEST_CASE("what is typed into a secret field reaches the script and no record, save, status, log or query; a replay runs") {
    Project p;
    p.script("join.ts", R"js(
export default script({
  state: { heard: "", note: "" },
  ui() {
    return ui.box({ modal: false, style: { flexDirection: "column" } },
      ui.field({ name: "note", value: this.state.note }),
      ui.field({ name: "code", value: "", secret: true }),
      ui.text(this.state.heard))
  },
  on_ui(e) {
    if (e.kind === "change" && e.name === "note") this.state.note = e.value
    // Its length and a sum of its letters: enough to tell that the word arrived.
    if (e.kind === "submit" && e.name === "code") this.state.heard = `${e.value.length} ${[...e.value].reduce((a, c) => a + c.charCodeAt(0), 0)}`
  },
})
)js");
    p.create(R"({"path":"/join","set":{"Script":{"file":"scripts/join.ts"}}})");
    p.step(1);
    // Typed, and pasted in: the second half comes from the other field by the clipboard.
    REQUIRE_OK(p.call("ui.type", R"({"name":"note","text":"fish","keys":["all","copy","all","backspace"]})"));
    p.step(1);
    REQUIRE_OK(p.call("ui.type", R"({"name":"code","text":"sword","keys":["paste"]})"));
    p.step(1);
    const auto clean = [&](const std::string& what, const std::string& text) {
        CHECK_MESSAGE(text.find("swordfish") == std::string::npos, what << ": " << text);
        CHECK_MESSAGE(text.find("sword") == std::string::npos, what << ": " << text);
    };
    clean("tree", write_json(p.call("ui.tree")));
    REQUIRE_OK(p.call("game.save", R"({"slot":"secret"})"));
    // Copying out of it gives nothing: the clipboard still has what it had.
    REQUIRE_OK(p.call("ui.type", R"({"name":"code","keys":["all","copy","cut"]})"));
    p.step(1);
    REQUIRE_OK(p.call("ui.type", R"({"name":"note","keys":["paste"]})"));
    p.step(1);
    CHECK_MESSAGE(write_json(p.call("ui.tree")).find(R"("value":"fish")") != std::string::npos, write_json(p.call("ui.tree")));
    REQUIRE_OK(p.call("ui.type", R"({"name":"code","submit":true})"));
    p.step(2);
    const std::string heard = "9 " + std::to_string([] { int sum = 0; for (const char c : std::string_view("swordfish")) sum += c; return sum; }());
    CHECK_MESSAGE(write_json(p.call("ui.tree")).find(heard) != std::string::npos, write_json(p.call("ui.tree")));
    clean("tree after", write_json(p.call("ui.tree")));
    clean("status", write_json(p.status()));
    clean("log", write_json(p.call("log.query")));
    const Json recording = p.call("sim.recording");
    clean("recording", write_json(recording));
    std::size_t files = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(p.dir.path))
        if (entry.is_regular_file() && entry.path().extension() != ".ts") ++files, clean(entry.path().string(), contents(entry.path()));
    MESSAGE(files << " files looked through");
    // The record plays back: dots arrive where the word was.
    REQUIRE_OK(p.call("sim.reset"));
    REQUIRE_OK(p.call("sim.input", write_json(Json(Json::Object{{"runs", at(recording, "result.runs")}}))));
    p.step(static_cast<int>(at(recording, "result.tick").as_number().value_or(0)));
    CHECK_MESSAGE(write_json(p.call("ui.tree")).find("9 " + std::to_string(9 * 0x2022)) != std::string::npos, write_json(p.call("ui.tree")));
    CHECK_MESSAGE(write_json(p.status()).find("last_error") == std::string::npos, write_json(p.status()));
}

namespace {
// A host whose calls take long without any computing, as on a computer that stalls.
struct Sleeping final : script::Host {
    std::optional<script::Action> action(std::string_view) override { return script::Action{}; }
    Result<Json> call(std::string_view, const Json&) override {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        return Json::make_object();
    }
    std::optional<EntityId> find(std::string_view) override { return std::nullopt; }
    bool alive(EntityId) override { return true; }
    std::string describe(EntityId) override { return "/a"; }
    bool has(EntityId, scene::ComponentType) override { return false; }
    std::optional<scene::FieldValue> read(EntityId, scene::ComponentType, std::size_t) override { return std::nullopt; }
    Result<void> write(EntityId, scene::ComponentType, std::size_t, const scene::FieldValue&) override { return {}; }
    void log(LogLevel, std::string_view) override {}
};
}  // namespace

TEST_CASE("a script is switched off for what it computes, not for how long it waits") {
    Sleeping host;
    script::Limits limits;
    limits.call_steps = 1'000'000'000;  // so that only the time can stop the endless one
    script::Runtime runtime(host, limits);
    const auto put = [&](const char* file, const std::string& update, EntityId entity) {
        REQUIRE_FALSE(runtime.load(file, {{file, "export default script({ update() { " + update + " } })"}}));
        runtime.attach(entity, file, Json::make_object());
        runtime.begin_tick(1.0);
        runtime.tick(entity, {}, 1.0 / 60);
    };
    // Loop turns after the wait, so that the limits are looked at.
    put("waits.js", "aether.call('x', {}); let n = 0; for (let i = 0; i < 100000; ++i) n += i", EntityId{1});
    CHECK_MESSAGE(runtime.stopped(EntityId{1}).empty(), runtime.stopped(EntityId{1}));
    put("endless.js", "for (;;) {}", EntityId{2});
    CHECK_MESSAGE(std::string(runtime.stopped(EntityId{2})).find("ms of processor time") != std::string::npos, runtime.stopped(EntityId{2}));
}

namespace {
struct Answering final : script::Host {
    std::optional<script::Action> action(std::string_view) override { return script::Action{}; }
    Result<Json> call(std::string_view, const Json&) override { return Json::make_object(); }
    Result<Json> call_numbers(std::string_view command, const Json& args, const std::vector<script::Numbers>&,
                              std::vector<TypedResult>& returned) override {
        if (command == "say") {
            said = write_json(args);
            return Json::make_object();
        }
        returned.push_back({"floats", std::vector<float>{1.5f, -2, std::numeric_limits<float>::quiet_NaN()}});
        returned.push_back({"ints", std::vector<std::int32_t>{-7, 8}});
        returned.push_back({"bytes", std::vector<std::uint8_t>{}});
        return Json(Json::Object{{"count", 3}});
    }
    std::string said;
    std::optional<EntityId> find(std::string_view) override { return std::nullopt; }
    bool alive(EntityId) override { return true; }
    std::string describe(EntityId) override { return "/a"; }
    bool has(EntityId, scene::ComponentType) override { return false; }
    std::optional<scene::FieldValue> read(EntityId, scene::ComponentType, std::size_t) override { return std::nullopt; }
    Result<void> write(EntityId, scene::ComponentType, std::size_t, const scene::FieldValue&) override { return {}; }
    void log(LogLevel, std::string_view) override {}
};
}  // namespace

TEST_CASE("a command answers a script with typed arrays") {
    Answering host;
    script::Runtime runtime(host, {});
    REQUIRE_FALSE(runtime.load("a.js", {{"a.js", "export default script({ update() { const r = aether.call('ask', {}); aether.call('say', { "
                                                 "kinds: [r.floats.constructor.name, r.ints.constructor.name, r.bytes.constructor.name], "
                                                 "values: [r.floats[0], r.floats[1], String(r.floats[2]), r.ints[0], r.ints[1], r.bytes.length, r.count] }) } })"}}));
    runtime.attach(EntityId{1}, "a.js", Json::make_object());
    runtime.begin_tick(1.0);
    runtime.tick(EntityId{1}, {}, 1.0 / 60);
    CHECK_MESSAGE(runtime.stopped(EntityId{1}).empty(), runtime.stopped(EntityId{1}));
    CHECK(host.said == R"({"kinds":["Float32Array","Int32Array","Uint8Array"],"values":[1.5,-2,"NaN",-7,8,0,3]})");
}

TEST_CASE("searching, splitting and dropping through long texts and lengths is stopped as a loop is") {
    const std::pair<const char*, const char*> cases[]{
        {"indexOf", "\"a\".repeat(2e5).indexOf(\"a\".repeat(1e5) + \"b\")"},
        {"lastIndexOf", "\"a\".repeat(2e5).lastIndexOf(\"b\" + \"a\".repeat(1e5))"},
        {"includes", "\"a\".repeat(2e5).includes(\"a\".repeat(1e5) + \"b\")"},
        {"split", "\"a\".repeat(4e5).split(\"a\".repeat(2e5) + \"b\")"},
        {"replaceAll", "\"a\".repeat(4e5).replaceAll(\"a\".repeat(2e5) + \"b\", \"\")"},
        {"String.raw", "String.raw({ raw: { length: 2 ** 52 } } as any)"},
        {"drop", "(new Array(4e9).values() as any).drop(4e9).next()"},
    };
    const Project p;
    for (const auto& [what, body] : cases) {
        cleared(p);
        scripted(p, "bad", std::string("  state: { n: 0 },\n  update() { if (++this.state.n > 1) ") + body + " },");
        scripted(p, "good", kCounter);
        p.step(1);  // both compiled and running
        const auto from = std::chrono::steady_clock::now();
        p.step(1);
        // Stopped by its work or by the clock. The bound is wide: it only tells stopped from running on.
        CHECK_MESSAGE(std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count() < 5.0 * kSlow, what);
        CHECK_MESSAGE(p.x("/good") == 2, what);
        const Json status = p.status();
        CHECK_MESSAGE(write_json(status).find("in one call") != std::string::npos, what << " " << write_json(status));
    }
}

TEST_CASE("work is counted: the same loop is stopped on every computer, and a shorter one never") {
    Project p;
    // 5,000 steps a call, a step being 100 polls, of which a turn of this loop is one or two. Far below the clock's limit.
    // With QuickJS as it is fetched, which looks every 10,000 polls, the longer one is not stopped.
    scripted(p, "under", "  update() { for (let i = 0; i < 200000; i++) {} this.entity.transform.position = [1, 0, 0] },");
    scripted(p, "over", "  update() { for (let i = 0; i < 600000; i++) {} this.entity.transform.position = [1, 0, 0] },");
    p.step(1);
    const std::string status = write_json(p.status());
    CHECK_MESSAGE(p.x("/under") == 1, status);
    CHECK_MESSAGE(p.x("/over") == 0, status);
    CHECK_MESSAGE(status.find("steps of work") != std::string::npos, status);
}

TEST_CASE("a loop of slow built-ins is stopped by the first that returns too late") {
    Project p;
    // Each takes some milliseconds and counts as next to no work: a hundred of them would be seconds.
    scripted(p, "bad", "  state: { n: 0 },\n  update() { if (++this.state.n > 1) { const s = \"[1\" + \" \".repeat(6e6) + \"]\"; for (;;) try { JSON.parse(s) } catch {} } },");
    p.step(1);
    const auto from = std::chrono::steady_clock::now();
    p.step(1);
    CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count() < 5.0 * kSlow);
    CHECK_MESSAGE(write_json(p.status()).find("in one call") != std::string::npos, write_json(p.status()));
}

TEST_CASE("a script that has filled its memory comes back when a mended file is saved") {
    Project p;
    scripted(p, "a", "  state: { keep: [] as object[] },\n  update() { for (let i = 0; i < 500; i++) this.state.keep.push({ i, t: \"x\" + i }) },");
    p.step(400);
    const std::string full = write_json(p.status());
    CHECK_MESSAGE(full.find("16 MB") != std::string::npos, full);
    for (int save = 0; save < 2; ++save) {
        p.script("a.ts", "export default script({\n  state: { keep: [] as object[] },\n  update() { this.state.keep.length = 0; this.entity.transform.position = [7 + " + std::to_string(save) +
                             ", 0, 0] },\n})\n");
        p.step(2);
        CHECK_MESSAGE(p.x("/a") == 7 + save, write_json(p.status()));
    }
}

TEST_CASE("start() runs at the first tick, with the clock running as after a reset") {
    Project p;
    scripted(p, "a", "  start() { console.log(\"starts at\", Date.now()) },");
    const auto play = [&](int runs) {
        REQUIRE_OK(p.call("sim.play"));
        const auto guard = std::chrono::steady_clock::now() + std::chrono::seconds(120);
        while (times(logged(p), "starts at") < runs && std::chrono::steady_clock::now() < guard) {
            p.engine.advance(std::chrono::steady_clock::now());
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        REQUIRE_OK(p.call("sim.reset"));
    };
    play(1);
    play(2);
    p.step(1);
    const std::string said = logged(p);
    CHECK_MESSAGE(times(said, "starts at 16\"") == 3, said);
}

TEST_CASE("a script's own error class can name itself, and the built-ins stay locked") {
    Project p;
    scripted(p, "a", R"ts(  update() {
    class Broken extends Error { constructor(m: string) { super(m); this.name = "Broken" } }
    try { throw new Broken("the lamp") } catch (e) { console.log("caught", String(e)) }
    const thing = { x: 1 }
    ;(thing as any).toString = () => "a thing"
    console.log("says", String(thing))
    for (const built of [Error.prototype, Array.prototype, Object.prototype] as any[])
      try { built.name = "mine"; console.log("changed") } catch { console.log("locked") }
    try { (Array.prototype as any).push = null; console.log("changed") } catch { console.log("locked") }
  },)ts");
    p.step(1);
    const std::string said = logged(p);
    CHECK_MESSAGE(said.find("caught Broken: the lamp") != std::string::npos, said << write_json(p.status()));
    CHECK(said.find("says a thing") != std::string::npos);
    CHECK_MESSAGE(times(said, "\"locked\"") == 4, said);
    CHECK(said.find("\"changed\"") == std::string::npos);
}

TEST_CASE("each entity has typed arrays of its own, and a field that changes its kind starts anew") {
    Project p;
    p.script("s.ts", "export default script({\n  state: { grid: new Float32Array(4), seen: new Set<number>(), by: {} as Record<string, number> },\n  update() { this.state.grid[0]!++; this.state.seen.add(1); this.entity.transform.position = [this.state.grid[0]!, 0, 0] },\n})\n");
    for (const char* name : {"/one", "/two"}) p.create(std::string(R"({"path":")") + name + R"(","set":{"Transform":{},"Script":{"file":"scripts/s.ts"}}})");
    p.step(3);
    CHECK(p.x("/one") == 3);
    CHECK(p.x("/two") == 3);
    p.script("s.ts", "export default script({\n  state: { grid: new Float32Array(4), seen: new Map<number, number>(), by: new Map<string, number>() },\n  update() { this.state.by.set(\"a\", 2); this.state.seen.set(1, 5); this.entity.transform.position = [this.state.seen.get(1)! + this.state.by.get(\"a\")!, 0, 0] },\n})\n");
    p.step(1);
    CHECK_MESSAGE(p.x("/one") == 7, write_json(p.status()));
}

TEST_CASE("a script that takes over a zone is not told that what it never saw has left") {
    Project p;
    const auto body = [](const std::string& who) {
        return "  state: { near: 0 },\n  on_enter() { console.log(\"" + who + "\", ++this.state.near) },\n  on_leave() { console.log(\"" + who + "\", --this.state.near) },";
    };
    p.create(R"({"path":"/crate","set":{"Transform":{"position":[0,0,0]},"Collider":{},"RigidBody":{"gravity_scale":0}}})");
    p.script("other.ts", "export default script({\n" + body("other") + "\n})\n");
    scripted(p, "zone", body("zone"), "{}", R"(,"Collider":{"sensor":true,"size":[3,3,3]})");
    p.step(3);
    REQUIRE_OK(p.call("entity.set", R"({"entity":"/zone","set":{"Script":{"file":"scripts/other.ts"}}})"));
    p.step(3);
    REQUIRE_OK(p.call("sim.place", R"({"entity":"/crate","position":[0,9,0]})"));
    p.step(3);
    const std::string said = logged(p);
    CHECK_MESSAGE(said.find("zone 1") != std::string::npos, said);
    CHECK_MESSAGE(said.find("other -1") == std::string::npos, said);
}

TEST_CASE("a script's Date is in UTC on every computer") {
    set_time_zone("Asia/Kolkata");
    Project p;
    scripted(p, "a", "  update() { const d = new Date(0); this.entity.transform.position = [100 + d.getHours() + d.getTimezoneOffset() + new Date(2000, 0, 1).getTime() - Date.UTC(2000, 0, 1), 0, 0] },");
    p.step(1);
    CHECK_MESSAGE(p.x("/a") == 100, write_json(p.status()));
    set_time_zone(nullptr);
}

TEST_CASE("messages arrive in the same tick, after the updates, in the order of sending, as copies") {
    Project p;
    // /a and /z are older than the sender: a broadcast goes to all in the order of their IDs, the sender's own last here.
    for (const char* name : {"a", "z"})
        scripted(p, name, R"ts(
  on_message(name, data, from) {
    console.log(this.entity.path, "got", name, JSON.stringify(data), "from", from.path)
    if (data && data.list) data.list.push(99)
  },)ts");
    scripted(p, "m", R"ts(
  state: { sent: false },
  update() {
    if (this.state.sent) return
    this.state.sent = true
    const data = { list: [1], who: this.entity }
    console.log("sent", find("/z").send("one", data))
    data.list.push(2)
    find("/a").send("two")
    scene.send("all", data)
    console.log("updates done")
  },
  on_message(name) { console.log("own", name) },)ts");
    p.step(1);
    const std::string log = logged(p);
    const std::string id = str(p.call("scene.query", R"({"ids":["/m"],"world":"running"})"), "result.entities.0.id");
    std::size_t last = 0;
    for (const std::string& line : {std::string("sent true"), std::string("updates done"),
                                    "/z got one {\\\"list\\\":[1],\\\"who\\\":\\\"" + id + "\\\"} from /m", std::string("/a got two null from /m"),
                                    std::string("/a got all {\\\"list\\\":[1,2]"), std::string("/z got all {\\\"list\\\":[1,2]"), std::string("own all")}) {
        const std::size_t found = log.find(line, last);
        REQUIRE_MESSAGE(found != std::string::npos, line << " in " << log);
        last = found;
    }
}

TEST_CASE("what a receiver sends goes into the next round of the same tick, at most 8 rounds") {
    Project p;
    scripted(p, "echo", R"ts(
  state: { begun: false },
  update() {
    if (this.state.begun) return
    this.state.begun = true
    this.entity.send("count", { n: 1, to: this.params.to })
  },
  on_message(name, data) {
    console.log("round", data.n)
    if (data.n < data.to) this.entity.send(name, { n: data.n + 1, to: data.to })
  },
  params: { to: 8 },)ts");
    p.step(1);
    CHECK(times(logged(p), "round ") == 8);
    CHECK(logged(p).find("is dropped") == std::string::npos);

    Project q;
    scripted(q, "ping", R"ts(
  state: { begun: false },
  update() {
    if (this.state.begun) return
    this.state.begun = true
    this.entity.send("ping")
  },
  on_message(name, data, from) {
    console.log("heard")
    this.entity.send(name)
  },)ts");
    q.step(1);
    CHECK(times(logged(q), "heard") == 8);
    CHECK_MESSAGE(logged(q).find("8 rounds: /ping still sends") != std::string::npos, logged(q));
    q.step(3);
    CHECK(times(logged(q), "heard") == 8);  // nothing is left for a later tick
    CHECK(at(q.status(), "result.scripts.0.running").as_bool() == true);
}

TEST_CASE("sending to an entity that has gone returns false, and too much data is an error of the sender") {
    Project p;
    p.create(R"({"path":"/prop","set":{"Transform":{}}})");
    scripted(p, "s", R"ts(
  state: { n: 0, prop: null as null | Entity },
  update() {
    this.state.n++
    if (this.state.n === 1) {
      this.state.prop = find("/prop")
      console.log("there", this.state.prop.send("x"))
      aether.call("entity.destroy", { entity: "/prop" })
    }
    if (this.state.n === 2) console.log("gone", this.state.prop!.send("x"))
    if (this.state.n === 3) this.entity.send("big", "x".repeat(5000))
  },)ts");
    p.step(3);
    CHECK(logged(p).find("there true") != std::string::npos);
    CHECK_MESSAGE(logged(p).find("gone false") != std::string::npos, logged(p));
    CHECK_MESSAGE(write_json(p.status()).find("more than the 4096") != std::string::npos, write_json(p.status()));
}

TEST_CASE("messages while their receivers or sender go, at the 4 KB limit, and after the file has changed") {
    Project p;
    // /a destroys /b while the round that holds a message for /b is being delivered; /c destroys itself right after sending.
    scripted(p, "a", R"ts(
  on_message(name) {
    console.log("a heard", name)
    if (name === "go") aether.call("entity.destroy", { entity: "/b" })
  },)ts");
    scripted(p, "b", R"ts(
  on_message(name) { console.log("b heard", name) },)ts");
    scripted(p, "c", R"ts(
  state: { sent: false },
  update() {
    if (this.state.sent) return
    this.state.sent = true
    find("/a").send("go")
    find("/b").send("late")
    scene.send("all")
    this.entity.send("self")
    find("/a").send("last words")
    aether.call("entity.destroy", { entity: this.entity.id })
  },
  on_message(name) { console.log("c heard", name) },)ts");
    scripted(p, "d", R"ts(
  on_message(name, data, from) { console.log("d heard", name, from.exists, from.id.startsWith("e_")) },)ts");
    p.step(2);
    const std::string log = logged(p);
    CHECK_MESSAGE(log.find("a heard last words") != std::string::npos, log);
    CHECK(log.find("b heard") == std::string::npos);
    CHECK(log.find("c heard") == std::string::npos);
    CHECK_MESSAGE(log.find("d heard all false true") != std::string::npos, log);

    Project q;
    scripted(q, "big", R"ts(
  state: { n: 0 },
  update() {
    this.state.n++
    if (this.state.n === 1) this.entity.send("fits", "x".repeat(4094))
    if (this.state.n === 2) this.entity.send("deep", Array.from({ length: 200 }, (_, i) => ({ i, t: "abc" })).slice(0, 190))
  },
  on_message(name, data) { console.log("got", name, JSON.stringify(data).length) },)ts");
    q.step(1);
    CHECK_MESSAGE(logged(q).find("got fits 4096") != std::string::npos, logged(q));
    q.step(1);
    CHECK_MESSAGE(logged(q).find("got deep 3") != std::string::npos, logged(q) << write_json(q.status()));
    q.script("big.ts", "export default script({\n  state: { n: 0 },\n  update() { if (++this.state.n === 3) this.entity.send(\"over\", \"x\".repeat(4095)); if (this.state.n === 4) this.entity.send(\"new\") },\n  on_message(name) { console.log(\"reloaded\", name) },\n})\n");
    q.step(1);
    CHECK_MESSAGE(write_json(q.status()).find("data is 4097 bytes") != std::string::npos, write_json(q.status()));
    q.script("big.ts", "export default script({\n  state: { n: 3 },\n  update() { if (++this.state.n === 4) this.entity.send(\"new\") },\n  on_message(name) { console.log(\"reloaded\", name) },\n})\n");
    q.step(1);
    CHECK_MESSAGE(logged(q).find("reloaded new") != std::string::npos, logged(q) << write_json(q.status()));
}

TEST_CASE("game.quit stops the run when the tick is over, a game.save of that tick is written, and the engine goes on") {
    Project p;
    p.script("leave.ts", "export default script({\n  state: { n: 0 },\n  update() {\n    if (++this.state.n === 3) {\n"
                         "      aether.call(\"game.save\", { slot: \"last\" })\n      console.log(\"leaving\", aether.call(\"game.quit\").state)\n"
                         "      this.entity.transform.position = [1, 0, 0]\n    }\n  },\n})\n");
    p.create(R"({"path":"/leave","set":{"Transform":{},"Script":{"file":"scripts/leave.ts"}}})");
    const Json stepped = p.call("sim.step", R"({"ticks":10})");
    REQUIRE_OK(stepped);
    CHECK(num(stepped, "result.stepped") == 3);
    CHECK(str(stepped, "result.state") == "stopped");
    CHECK(logged(p).find("leaving paused") != std::string::npos);
    CHECK(std::filesystem::exists(p.dir.path / "saves/last.save"));
    // Asked from outside: the answer says what happened, and the engine takes the next command.
    REQUIRE_OK(p.call("sim.play"));
    const Json asked = p.call("game.quit");
    REQUIRE_OK(asked);
    CHECK(str(asked, "result.state") == "stopped");
    CHECK(str(asked, "result.note").find("engine goes on") != std::string::npos);
    REQUIRE_OK(p.call("scene.query"));
}

TEST_CASE("a script loads a saved game when the tick is over; a failed load leaves the run; quit, then the last asked, wins") {
    Project p;
    p.script("menu.ts", "export default script({\n  state: { n: 0 },\n  update() {\n    this.entity.transform.position = [++this.state.n, 0, 0]\n"
                        "    const call = (name: \"game.save\" | \"game.load\", slot: string) => aether.call(name, { slot })\n"
                        "    if (this.input.pressed(\"jump\")) call(\"game.save\", \"one\")\n"
                        "    if (this.input.pressed(\"attack\")) { call(\"game.load\", \"one\"); console.log(\"slots\", aether.call(\"game.saves\").saves.length) }\n"
                        "    if (this.input.pressed(\"interact\")) { call(\"game.load\", \"none\"); console.log(\"asked\") }\n"
                        "    if (this.input.pressed(\"run\")) { call(\"game.load\", \"one\"); aether.call(\"game.restart\") }\n  },\n})\n");
    p.create(R"({"path":"/menu","set":{"Transform":{},"Script":{"file":"scripts/menu.ts"}}})");
    const auto press = [&](const char* action) {
        REQUIRE_OK(p.call("sim.input", std::string(R"({"actions":{")") + action + R"(":true}})"));
        p.step(1);
    };
    const auto tick = [&] { return num(p.call("sim.hash"), "result.tick"); };
    const auto hash = [&] { return str(p.call("sim.hash"), "result.all"); };
    p.step(2);
    press("jump");  // tick 3
    const std::string saved = hash();
    p.step(4);
    CHECK(p.x("/menu") == 7);
    press("attack");  // tick 8, and back at 3
    CHECK(tick() == 3);
    CHECK(hash() == saved);
    CHECK(logged(p).find("slots 1") != std::string::npos);
    p.step(1);
    CHECK(p.x("/menu") == 4);
    press("interact");  // there is no such save: the run goes on
    CHECK(tick() == 5);
    CHECK(logged(p).find("asked") != std::string::npos);
    CHECK(write_json(p.call("log.query", R"({"category":"sim"})")).find("game.load none:") != std::string::npos);
    p.step(1);
    CHECK(p.x("/menu") == 6);
    press("run");  // load, then restart: the restart was asked last
    CHECK(tick() == 0);
}

TEST_CASE("game.restart goes back to the first tick, from a script when the tick is over, and the run repeats") {
    Project p;
    p.script("die.ts", "export default script({\n  state: { n: 0 },\n  update() {\n    this.state.n++\n"
                       "    this.entity.transform.position = [this.state.n + Math.random(), 0, 0]\n"
                       "    aether.call(\"sim.move\", { entity: \"/walker\", velocity: [Math.random() - 0.5, 0, -2] })\n"
                       "    if (this.state.n === 30) { console.log(\"again\", aether.call(\"game.restart\").tick); this.entity.transform.position = [-1, 0, 0] }\n  },\n})\n");
    p.create(R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[40,1,40]},"Collider":{}}})");
    p.create(R"({"path":"/crate","set":{"Transform":{"position":[0,2,-2]},"Collider":{},"RigidBody":{}}})");
    p.create(R"({"path":"/walker","set":{"Transform":{"position":[0,0.95,0]},"CharacterController":{}}})");
    p.create(R"({"path":"/die","set":{"Transform":{},"Script":{"file":"scripts/die.ts"}}})");
    CHECK_FALSE(ok(p.call("game.restart")));
    const auto run = [&](int ticks) {
        std::vector<std::string> out;
        for (int i = 0; i < ticks; ++i) {
            p.step(1);
            out.push_back(write_json(at(p.call("sim.hash"), "result")));
        }
        return out;
    };
    const std::vector<std::string> first = run(29);
    p.step(1);  // asks, goes on to the end of the tick, and is back
    CHECK(logged(p).find("again 30") != std::string::npos);
    CHECK(num(p.call("sim.pause"), "result.tick") == 0);
    CHECK(p.x("/die") == 0);
    const std::vector<std::string> second = run(29);
    for (std::size_t i = 0; i < first.size(); ++i) REQUIRE_MESSAGE(second[i] == first[i], i << "\n" << first[i] << "\n" << second[i]);
    REQUIRE_OK(p.call("game.restart"));  // from outside: at once
    CHECK(p.x("/die") == 0);
    CHECK(run(29) == first);
}

TEST_CASE("an answer of the compiler is kept for as long as every file it asked for reads the same") {
    Project p;
    p.script("lib.ts", "export const by = 1\n");
    p.script("a.ts", "import { by } from \"./lib\"\nexport default script({ update() { console.log(by) } })\n");
    const std::string types = str(p.call("script.types"), "result.text");
    script::Toolchain toolchain;
    double seconds = 0;
    const auto compile = [&] {
        std::promise<script::Compiled> answer;
        const auto from = std::chrono::steady_clock::now();
        toolchain.compile(p.dir.path, "scripts/a.ts", types, [&](script::Compiled c) { answer.set_value(std::move(c)); });
        script::Compiled out = answer.get_future().get();
        seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
        return out;
    };
    const auto code = [](const script::Compiled& c) {
        std::string all;
        for (const auto& file : c.files) all += file.code;
        return all;
    };
    const script::Compiled first = compile();
    const double cold = seconds;
    REQUIRE(first.errors.empty());
    const script::Compiled second = compile();
    CHECK(code(second) == code(first));
    CHECK_MESSAGE(seconds < cold / 10, seconds << " s after " << cold << " s");
    // What is imported counts, by what it says and not by its time.
    const auto lib = p.dir.path / "scripts/lib.ts";
    const auto time = std::filesystem::last_write_time(lib);
    std::ofstream(lib) << "export const by = 2\n";
    std::filesystem::last_write_time(lib, time);
    CHECK(code(compile()).find("by = 2") != std::string::npos);
    // An error is an answer like another; a file that was not there is asked for again.
    p.script("a.ts", "import { by } from \"./other\"\nexport default script({ update() { console.log(by) } })\n");
    CHECK_FALSE(compile().errors.empty());
    p.script("other.ts", "export const by = 3\n");
    CHECK(compile().errors.empty());
}

TEST_CASE("a saved game that is loaded runs its scripts as they are now, by what they say and not by their time") {
    Project p;
    p.script("lib.ts", "export const by = 1\n");
    const char* const both = "import { by } from \"./lib\"\nexport default script({ update() { this.entity.transform.position = [by, 0, 0] } })\n";
    for (const char* name : {"a", "b"}) {
        p.script(std::string(name) + ".ts", both);
        p.create(std::format(R"({{"path":"/{0}","set":{{"Transform":{{}},"Script":{{"file":"scripts/{0}.ts"}}}}}})", name));
    }
    p.step(2);
    REQUIRE_OK(p.call("game.save", R"({"slot":"one"})"));
    const auto lib = p.dir.path / "scripts/lib.ts";
    const auto time = std::filesystem::last_write_time(lib);
    for (const int by : {1, 2, 2, 3}) {
        std::ofstream(lib) << "export const by = " << by << "\n";
        std::filesystem::last_write_time(lib, time);
        REQUIRE_OK(p.call("game.load", R"({"slot":"one"})"));
        p.step(1);
        CHECK(p.x("/a") == by);
        CHECK(p.x("/b") == by);
    }
}

TEST_CASE("a file that is saved again and again while scripts are checked is read as it was at one moment") {
    Project p;
    const auto lib = p.dir.path / "scripts/lib.ts";
    const std::array<std::string, 2> texts{"export const by = 1\n", "export const by = \"one\"\n"};
    p.script("lib.ts", texts[0]);
    p.script("a.ts", "import { by } from \"./lib\"\nconst n: number = by\nexport default script({ update() { console.log(n) } })\n");
    const std::string types = str(p.call("script.types"), "result.text");
    script::Toolchain toolchain;
    std::array<int, 2> seen{};
    // Which text the answer is about. What was found wrong has to be about the text that came with it.
    const auto compile = [&]() -> std::size_t {
        std::promise<script::Compiled> answer;
        toolchain.compile(p.dir.path, "scripts/a.ts", types, [&](script::Compiled c) { answer.set_value(std::move(c)); });
        const script::Compiled c = answer.get_future().get();
        const auto found = std::ranges::find(c.files, "scripts/lib.ts", &script::Compiled::File::path);
        REQUIRE(found != c.files.end());
        const std::size_t which = found->code.find("by = 1") != std::string::npos ? 0 : 1;
        CHECK_MESSAGE(c.errors.empty() == (which == 0), found->code);
        ++seen[which];
        return which;
    };
    for (std::size_t round = 0; round < 12; ++round) {
        std::atomic<bool> written = true;
        {
            const std::jthread writer([&](const std::stop_token& stop) {
                for (std::size_t i = 0; !stop.stop_requested(); ++i) {
                    if (!platform::write_file_atomic(lib, texts[i % 2])) written = false;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1 + i % 7));
                }
            });
            // For a time, not a number of times: a kept answer that fits is there before anything has been written.
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
            while (std::chrono::steady_clock::now() < until) compile();
        }
        CHECK(written);
        // Once it is left alone, the answer is about what is there.
        for (const std::size_t which : {round % 2, 1 - round % 2}) {
            REQUIRE(platform::write_file_atomic(lib, texts[which]).has_value());
            CHECK(compile() == which);
        }
    }
    CHECK(seen[0] > 12);  // more than the quiet ones: both were met while it changed
    CHECK(seen[1] > 12);
}

TEST_CASE("an import stays inside the project, also when a link takes the place of a file that was read before") {
    namespace fs = std::filesystem;
    Project p;
    const TempDir outside;
    const char* const lib = "export const by = 1\n";
    write(outside.path / "lib.ts", lib);
    p.script("part/lib.ts", lib);
    p.script("a.ts", "import { by } from \"./part/lib\"\nexport default script({ update() { console.log(by) } })\n");
    const std::string types = str(p.call("script.types"), "result.text");
    script::Toolchain toolchain;
    const auto good = [&] {
        std::promise<script::Compiled> answer;
        toolchain.compile(p.dir.path, "scripts/a.ts", types, [&](script::Compiled c) { answer.set_value(std::move(c)); });
        return answer.get_future().get().errors.empty();
    };
    const fs::path part = p.dir.path / "scripts/part";
    CHECK(good());
    CHECK(good());  // from the kept answer
    // The same text outside, by a link in place of the file, then of its directory.
    fs::remove(part / "lib.ts");
    fs::create_symlink(outside.path / "lib.ts", part / "lib.ts");
    CHECK_FALSE(good());
    fs::remove(part / "lib.ts");
    write(part / "lib.ts", lib);
    CHECK(good());
    fs::remove_all(part);
    fs::create_directory_symlink(outside.path, part);
    CHECK_FALSE(good());
    // A link that stays inside is a file like another.
    fs::remove(part);
    p.script("other/lib.ts", lib);
    fs::create_directory_symlink("other", part);
    CHECK(good());
}

TEST_CASE("what a project has in node_modules does not take the place of TypeScript's own library") {
    Project p;
    write(p.dir.path / "node_modules/@typescript/lib-es5/index.d.ts", "interface Array<T> { nothing: T }\n");
    p.script("a.ts", "export default script({ update() { console.log([1, 2].map(x => x + 1).length) } })\n");
    const Json found = p.check("scripts/a.ts");
    CHECK_MESSAGE(at(found, "result.ok").as_bool() == true, write_json(found));
}

TEST_CASE("after sim.reset a run is the same, a changed file is compiled anew, and an error is logged again") {
    Project p;
    scripted(p, "a", "  update() { this.entity.transform.position = [Math.random(), 0, 0] },");
    scripted(p, "wrong", "  update() { this.entity.transform.position = 3 },");
    p.step(60);
    const std::string first = write_json(at(p.call("sim.hash"), "result"));
    REQUIRE_OK(p.call("sim.reset"));
    p.step(60);
    CHECK(write_json(at(p.call("sim.hash"), "result")) == first);
    CHECK(times(logged(p), "scripts/wrong.ts:2:") == 2);
    p.script("a.ts", "export default script({\n  update() { this.entity.transform.position = [7, 0, 0] },\n})\n");
    REQUIRE_OK(p.call("sim.reset"));
    p.step(1);
    CHECK(p.x("/a") == 7);
}

TEST_CASE("opening a scene compiles its scripts beside everything else, and the project can be closed at any time") {
    Project p;
    scripted(p, "a", kCounter);
    REQUIRE_OK(p.call("scene.save", R"({"path":"main.scene"})"));
    for (const int wait_ms : {0, 30, 300}) {
        Engine engine{{.project = p.dir.path}};
        Caller call{engine};
        const auto from = std::chrono::steady_clock::now();
        REQUIRE_OK(call("scene.load", R"({"path":"main.scene"})"));
        CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count() < 0.3 * kSlow);
        std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
    }  // closed before, while and after the compiler has started
}

TEST_CASE("closing does not wait for the compiler") {
    Project p;
    p.script("a.ts", "export default script({ update() {} })\n");
    std::string big = "export default script({ update() {\n";
    for (int i = 0; i < 4000; ++i) big += "  const v" + std::to_string(i) + ": number = [1, 2, 3].map(x => x * 2).filter(x => x > 1).length\n";
    p.script("big.ts", big + "} })\n");
    const std::string types = str(p.call("script.types"), "result.text");
    // What the closing costs, in the processor time of this process and not by the clock, which other programs on the
    // machine stretch: waiting out a check would cost the compiler's time for it, which is far more.
    const auto closing = [](std::unique_ptr<script::Toolchain>& toolchain) {
        const double from = test::cpu_seconds();
        toolchain.reset();
        return (test::cpu_seconds() - from) * 1000;
    };
    // Opened and closed at once, with a compile ahead: the compiler has not started.
    for (const int wait_ms : {0, 30, 120}) {
        auto toolchain = std::make_unique<script::Toolchain>();
        toolchain->compile_ahead(p.dir.path, "scripts/a.ts", types);
        std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
        const double took = closing(toolchain);
        CHECK_MESSAGE(took < 100 * kSlow * kUnoptimized, "ahead " << wait_ms << ": " << took);
    }
    // While it checks: ended, and its answer is not given.
    for (const int wait_ms : {0, 20, 60}) {
        auto toolchain = std::make_unique<script::Toolchain>();
        std::promise<void> first;
        toolchain->compile(p.dir.path, "scripts/a.ts", types, [&](script::Compiled) { first.set_value(); });
        first.get_future().wait();
        std::atomic<int> answered = 0;
        toolchain->compile(p.dir.path, "scripts/big.ts", types, [&](script::Compiled) { ++answered; });
        std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
        const double took = closing(toolchain);
        // Measured, release, M4 Mac mini, 2026-12-25: 22 to 33 ms here, and up to 118 ms of processor time beside builds,
        // which stretch it. A closing that waits out the check of big.ts takes 6300 to 8200 ms.
        CHECK_MESSAGE(took < 1000 * kSlow * kUnoptimized, "checking " << wait_ms << ": " << took);
        CHECK(answered == 0);
    }
    // While it starts: its library is read in one piece that nothing interrupts, but no check follows.
    for (const int wait_ms : {5, 20, 60}) {
        auto toolchain = std::make_unique<script::Toolchain>();
        std::atomic<int> answered = 0;
        toolchain->compile(p.dir.path, "scripts/big.ts", types, [&](script::Compiled) { ++answered; });
        std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
        const double took = closing(toolchain);
        CHECK_MESSAGE(took < 1000 * kSlow * kUnoptimized, "starting " << wait_ms << ": " << took);
        CHECK(answered == 0);
    }
}

TEST_CASE("a script may have methods of its own, and a hook that is misspelt is still told of") {
    Project p;
    p.script("own.ts", "export default script({\n  state: { n: 0 },\n  add(by: number) { this.state.n += by; this.place() },\n"
                       "  place() { this.entity.transform.position = [this.state.n, 0, 0] },\n  update(dt) { this.add(dt > 0 ? 2 : 0) },\n})\n");
    const Json good = p.check("scripts/own.ts");
    REQUIRE_MESSAGE(at(good, "result.ok").as_bool() == true, write_json(good));
    p.create(R"({"path":"/own","set":{"Script":{"file":"scripts/own.ts"}}})");
    p.step(3);
    CHECK_MESSAGE(p.x("/own") == 6, write_json(p.status()));
    // What a method or ui() returns may come from this: inferring the methods' types then goes in a circle.
    p.script("shown.ts", "export default script({\n  state: { open: false },\n  set(open: boolean) { this.state.open = open },\n"
                         "  label() { return this.state.open ? \"open\" : \"shut\" },\n  update(dt) { if (dt > 0) this.set(true) },\n"
                         "  ui() { return this.state.open ? ui.box({}, ui.text(this.label())) : null },\n})\n");
    const Json shown = p.check("scripts/shown.ts");
    CHECK_MESSAGE(at(shown, "result.ok").as_bool() == true, write_json(shown));
    p.script("wrong.ts", "export default script({\n  udpate() {},\n  on_arive() {},\n  on_click() {},\n  updated() {},\n  update() {},\n})\n");
    const std::string wrong = write_json(p.check("scripts/wrong.ts"));
    CHECK_MESSAGE(wrong.find("did you mean on_arrive?") != std::string::npos, wrong);
    CHECK_MESSAGE(wrong.find("there is no hook on_click") != std::string::npos, wrong);
    CHECK_MESSAGE(wrong.find("udpate") == std::string::npos, wrong);  // update() is there: a method of its own
    p.script("swapped.ts", "export default script({\n  udpate() {},\n})\n");
    CHECK(write_json(p.check("scripts/swapped.ts")).find("did you mean update?") != std::string::npos);
    p.script("untyped.ts", "export default script({\n  add(by) {},\n})\n");
    CHECK(at(p.check("scripts/untyped.ts"), "result.ok").as_bool() == false);
}

TEST_CASE("ui() may return false, as `open && ui.box()` does, and shows nothing then") {
    Project p;
    p.script("open.ts", "export default script({\n  state: { n: 0 },\n  update() { this.state.n++ },\n"
                        "  ui() { return this.state.n > 1 && ui.box({}, this.state.n > 99 && ui.text(\"late\"), ui.text(\"shown\")) },\n})\n");
    const Json checked = p.check("scripts/open.ts");
    REQUIRE_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    p.create(R"({"path":"/open","set":{"Script":{"file":"scripts/open.ts"}}})");
    p.step(1);
    CHECK(at(p.call("ui.tree"), "result.screens").as_array()->empty());
    CHECK_MESSAGE(write_json(p.status()).find("last_error") == std::string::npos, write_json(p.status()));
    p.step(1);
    const std::string tree = write_json(p.call("ui.tree"));
    CHECK_MESSAGE(tree.find("shown") != std::string::npos, tree);
    CHECK(tree.find("late") == std::string::npos);
}

TEST_CASE("input.json is read again by a running engine, and aether.d.ts is made again with it") {
    Project p;
    write(p.dir.path / "aether.d.ts", "old");
    p.script("a.ts", "export default script({ update() { if (this.input.pressed(\"restart\")) this.entity.transform.position = [1, 0, 0] } })\n");
    CHECK(at(p.check("scripts/a.ts"), "result.ok").as_bool() == false);
    CHECK(contents(p.dir.path / "aether.d.ts").find("type ActionName") != std::string::npos);
    write(p.dir.path / "input.json", R"({"actions":{"restart":{"keys":["R"]}}})");
    const Json after = p.check("scripts/a.ts");
    CHECK_MESSAGE(at(after, "result.ok").as_bool() == true, write_json(after));
    CHECK(contents(p.dir.path / "aether.d.ts").find("\"restart\"") != std::string::npos);
}

TEST_CASE("what a script did wrong without being switched off is told by script.status and script.check") {
    Project p;
    p.script("hud.ts", "export default script({ ui() { return ui.box({ style: { backgroundColor: \"crimson\" } }) } })\n");
    p.create(R"({"path":"/hud","set":{"Script":{"file":"scripts/hud.ts"}}})");
    CHECK(at(p.check("scripts/hud.ts"), "result.ok").as_bool() == true);
    p.step(2);
    CHECK_MESSAGE(write_json(p.status()).find("backgroundColor") != std::string::npos, write_json(p.status()));
    const std::string checked = write_json(p.check("scripts/hud.ts"));
    CHECK_MESSAGE(checked.find("in the last run") != std::string::npos, checked);
    REQUIRE_OK(p.call("sim.reset"));
    CHECK(write_json(p.status()).find("backgroundColor") != std::string::npos);
    p.script("hud.ts", "export default script({ ui() { return ui.box({ style: { backgroundColor: \"rgba(0, 0, 0, 0.55)\" } }) } })\n");
    p.step(2);
    CHECK_MESSAGE(write_json(p.status()).find("last_error") == std::string::npos, write_json(p.status()));
}

TEST_CASE("a script that is missing or wrong is told of by the change that puts it there, by sim.step and by script.status") {
    Project p;
    p.script("warm.ts", "export default script({})\n");  // the compiler starts now, not within the 2 s of a change
    p.check("scripts/warm.ts");
    const Json missing = p.call("entity.create", R"({"path":"/a","set":{"Script":{"file":"scripts/nope.ts"}}})");
    REQUIRE_OK(missing);
    CHECK(str(missing, "result.created.0").starts_with("e_"));  // the answer is all there
    CHECK_MESSAGE(write_json(missing).find("scripts/nope.ts: there is no such file in the project") != std::string::npos, write_json(missing));
    p.script("bad.ts", "export default script({\n  update() {\n    this.entity.transform.position = 3\n  },\n})\n");
    const Json wrong = p.call("scene.apply", R"({"ops":[{"op":"create","path":"/b","set":{"Script":{"file":"scripts/bad.ts"}}}]})");
    REQUIRE_OK(wrong);
    CHECK_MESSAGE(write_json(wrong).find("scripts/bad.ts:3:") != std::string::npos, write_json(wrong));
    CHECK(write_json(wrong).find("Root file") == std::string::npos);
    p.script("fine.ts", "export default script({\n  params: { n: 1 },\n  update() { console.log(\"tick\") },\n})\n");
    const Json given = p.call("entity.create", R"({"path":"/c","set":{"Script":{"file":"scripts/fine.ts"}}})");
    CHECK_MESSAGE(at(given, "warnings").as_array()->empty(), write_json(given));
    const Json param = p.call("entity.patch", R"({"entity":"/c","patch":{"Script":{"params":{"m":2}}}})");
    CHECK_MESSAGE(write_json(param).find("declares no such parameter") != std::string::npos, write_json(param));
    REQUIRE_OK(p.call("entity.patch", R"({"entity":"/c","patch":{"Script":{"params":{}}}})"));

    const Json before = p.status();  // no run: all are listed all the same
    CHECK_MESSAGE(write_json(before).find("scripts/bad.ts:3:") != std::string::npos, write_json(before));
    CHECK_MESSAGE(at(before, "result.scripts").as_array()->size() == 3, write_json(before));
    const Json stepped = p.call("sim.step", R"({"ticks":2})");
    REQUIRE_OK(stepped);
    const std::string said = write_json(stepped);
    CHECK_MESSAGE(said.find("scripts/nope.ts: there is no such file") != std::string::npos, said);
    CHECK_MESSAGE(said.find("scripts/bad.ts:3:") != std::string::npos, said);
    const Json after = p.status();
    CHECK(at(after, "result.scripts").as_array()->size() == 3);
    CHECK(times(write_json(after), "\"running\":true") == 1);
}

TEST_CASE("sim.step takes the input for its ticks and returns what they logged and which scripts broke, 50 lines at most") {
    Project p;
    scripted(p, "talks", R"ts(
  state: { n: 0 },
  update() {
    this.state.n++
    console.log("tick", this.state.n, this.input.held("jump"))
    if (this.state.n === 3) throw new Error("that was enough")
  },)ts");
    scripted(p, "many", "  update() { for (let i = 0; i < 30; i++) console.log(\"line\", i) },");
    const Json out = p.call("sim.step", R"({"ticks":4,"actions":{"jump":true}})");
    REQUIRE_OK(out);
    CHECK_MESSAGE(write_json(out).find("tick 1 true") != std::string::npos, write_json(out));
    CHECK(at(out, "result.log").as_array()->size() == 50);
    CHECK(num(out, "result.log_left_out") > 50);
    CHECK(str(out, "result.broke.0.entity") == "/talks");
    CHECK(str(out, "result.broke.0.message").find("that was enough") != std::string::npos);
    const Json next = p.call("sim.step", "{}");
    CHECK(at(next, "result.broke").is_null());
    CHECK(write_json(next).find("that was enough") != std::string::npos);  // still a warning
    CHECK_FALSE(ok(p.call("sim.step", R"({"actions":{"fly":true}})")));
}

}  // namespace

TEST_CASE("a script plays sounds at its entity, and the same presses give the same sounds") {
    Project p;
    test::write_wav(p.dir.path / "sounds/a.wav", test::sine(0.1, 300, 0.5));
    test::write_wav(p.dir.path / "sounds/b.wav", test::sine(0.1, 500, 0.5));
    p.script("bell.ts", R"(export default script({
  state: { last: 0 },
  update() {
    if (this.input.pressed("interact")) this.state.last = this.entity.play("sounds/a.wav", { variants: ["sounds/b.wav"], volume: 0.5 })
  },
}))");
    p.create(R"({"path":"/camera","set":{"Camera":{"active":true}}})");
    p.create(R"({"path":"/bell","set":{"Transform":{"position":[2,0,0]},"Script":{"file":"scripts/bell.ts"}}})");
    std::string runs;
    for (int i = 0; i < 16; ++i) runs += std::format(R"({}{{"at":{},"ticks":1,"actions":{{"interact":true}}}})", i ? "," : "", 3 + 12 * i);
    const auto play = [&](const char* name) {
        REQUIRE_OK(p.call("sim.reset"));
        REQUIRE_OK(p.call("sim.input", R"({"runs":[)" + runs + "]}"));
        const Json out = p.call("audio.capture", std::string(R"({"seconds":4,"name":")") + name + "\"}");
        REQUIRE_OK(out);
        std::vector<std::string> clips;
        for (const Json& one : *at(out, "result.heard").as_array()) {
            CHECK(str(one, "path") == "/bell");
            CHECK(num(one, "right") > num(one, "left"));  // placed at the entity
            clips.push_back(str(one, "clip"));
        }
        return std::pair{clips, contents(str(out, "result.path"))};
    };
    const auto [first, bytes] = play("first");
    CHECK(first.size() == 16);
    CHECK(std::ranges::count(first, std::string("sounds/a.wav")) > 0);
    CHECK(std::ranges::count(first, std::string("sounds/b.wav")) > 0);
    const auto [second, again] = play("second");
    CHECK(second == first);
    CHECK(again == bytes);
}

TEST_CASE("game.load_level goes on in another scene, and saves, hashes and replays with it") {
    Project p;
    p.script("door.ts", R"(export default script({
  update() {
    if (this.input.pressed("interact")) game.load_level("two", { coins: 3 })
    if (this.input.pressed("jump")) game.load_level("nowhere")
  },
}))");
    p.script("walker.ts", R"(export default script({
  state: { coins: -1 },
  update() {
    if (game.carried) this.state.coins = game.carried.coins
    this.entity.transform.position = [this.entity.transform.position[0] + 1, this.state.coins, 0]
  },
}))");
    p.create(R"({"path":"/walker","set":{"Transform":{"position":[0,0,0]},"Script":{"file":"scripts/walker.ts"}}})");
    REQUIRE_OK(p.call("scene.save", R"({"path":"two.scene"})"));
    REQUIRE_OK(p.call("entity.destroy", R"({"entity":"/walker"})"));
    p.create(R"({"path":"/door","set":{"Script":{"file":"scripts/door.ts"}}})");
    REQUIRE_OK(p.call("scene.save", R"({"path":"main.scene"})"));

    const auto enter = [&] {
        REQUIRE_OK(p.call("sim.reset"));
        REQUIRE_OK(p.call("sim.input", R"({"runs":[{"at":3,"ticks":1,"actions":{"interact":true}}]})"));
        p.step(8);
    };
    enter();
    CHECK(p.x("/walker") == 5);  // ticks 4 to 8, on from the clock of the first scene
    CHECK(num(p.call("game.carried"), "result.carried.coins") == 3);
    CHECK(str(p.call("game.carried"), "result.level") == "two.scene");
    CHECK(num(p.call("sim.hash"), "result.tick") == 8);
    const std::string there = str(p.call("sim.hash"), "result.hash");

    // The authored scene is as it was, and an edit of it does not reach into the level.
    CHECK_FALSE(ok(p.call("sim.keep", R"({"entities":["/walker"],"components":["Transform"]})")));
    p.create(R"({"path":"/later"})");
    CHECK(write_json(p.call("scene.query", R"({"world":"running"})")).find("later") == std::string::npos);
    REQUIRE_OK(p.call("entity.destroy", R"({"entity":"/later"})"));

    REQUIRE_OK(p.call("game.save", R"({"slot":"level"})"));
    p.step(4);
    CHECK(p.x("/walker") == 9);
    REQUIRE_OK(p.call("sim.reset"));
    CHECK(str(p.call("game.carried"), "result.level") == "");
    REQUIRE_OK(p.call("sim.step", R"({"ticks":1})"));
    REQUIRE_OK(p.call("game.load", R"({"slot":"level"})"));
    CHECK(p.x("/walker") == 5);
    CHECK(str(p.call("sim.hash"), "result.hash") == there);
    p.step(4);
    CHECK(p.x("/walker") == 9);

    // The same input gives the same level at the same tick.
    enter();
    CHECK(str(p.call("sim.hash"), "result.hash") == there);
    const Json recording = p.call("sim.recording");
    REQUIRE_OK(recording);
    CHECK(write_json(at(recording, "result")).find("interact") != std::string::npos);

    // A path that is not there is told and changes nothing.
    REQUIRE_OK(p.call("sim.reset"));
    REQUIRE_OK(p.call("sim.input", R"({"runs":[{"at":2,"ticks":1,"actions":{"jump":true}}]})"));
    p.step(4);
    CHECK(str(p.call("game.carried"), "result.level") == "");
    CHECK(write_json(p.call("log.query")).find("there is no scene nowhere.scene") != std::string::npos);
    CHECK_FALSE(ok(p.call("game.load_level", R"({"path":"nowhere"})")));
    CHECK_FALSE(ok(p.call("game.load_level", R"({"path":"two","carried":")" + std::string(70000, 'a') + "\"}")));

    // Asked from outside a tick it happens at once; game.restart goes back to the authored scene.
    REQUIRE_OK(p.call("game.load_level", R"({"path":"two.scene"})"));
    CHECK(p.x("/walker") == 0);
    REQUIRE_OK(p.call("game.restart"));
    CHECK(str(p.call("game.carried"), "result.level") == "");
}

// Recovery keeps the authored scene, never a run: what a killed engine has of a level is in the saved games.
TEST_CASE("an engine killed inside a level has its authored edits, and the level from a saved game") {
    Project p;
    p.create(R"({"path":"/there"})");
    REQUIRE_OK(p.call("scene.save", R"({"path":"two.scene"})"));
    REQUIRE_OK(p.call("scene.new", R"({"discard":true})"));
    REQUIRE_OK(p.call("scene.save", R"({"path":"main.scene","overwrite":true})"));
    const auto running_has = [](const Caller& call, const char* name) {
        return write_json(call("scene.query", R"({"world":"running"})")).find(name) != std::string::npos;
    };
    {
        Engine dies{{.project = p.dir.path}};
        const Caller call{dies};
        dies.enable_recovery();
        REQUIRE_OK(call("scene.load", R"({"path":"main.scene"})"));
        REQUIRE_OK(call("sim.step", R"({"ticks":1})"));
        REQUIRE_OK(call("game.load_level", R"({"path":"two","carried":{"coins":5}})"));
        REQUIRE_OK(call("sim.step", R"({"ticks":1})"));
        REQUIRE_OK(call("game.save", R"({"slot":"inside"})"));
        REQUIRE_OK(call("entity.create", R"({"path":"/unsaved"})"));
        auto now = std::chrono::steady_clock::now();
        for (int i = 0; i < 500 && at(call("status"), "result.recovery.unsaved_changes_pending").as_bool().value_or(true); ++i) {
            dies.advance(now += std::chrono::seconds(10));
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    Engine next{{.project = p.dir.path}};
    const Caller call{next};
    next.enable_recovery();
    CHECK(write_json(call("scene.query")).find("unsaved") != std::string::npos);
    CHECK(write_json(call("scene.query")).find("there") == std::string::npos);
    CHECK(next.running() == nullptr);
    REQUIRE_OK(call("sim.step", R"({"ticks":1})"));
    REQUIRE_OK(call("game.load", R"({"slot":"inside"})"));
    CHECK(running_has(call, "there"));
    CHECK(str(call("game.carried"), "result.level") == "two.scene");
    CHECK(num(call("game.carried"), "result.carried.coins") == 5);
}


TEST_CASE("a press on the world in the tick after one on the screen is let go is the world's") {
    Project p;
    p.script("table.ts", R"js(
export default script({
  state: { held: 0 },
  update() { const pointer = this.input.pointer; if (pointer && pointer.held("left")) this.state.held += 1 },
  ui() { return ui.box({ modal: false }, ui.button("card", { name: "card", style: { width: 200, height: 200 } }), ui.text("held=" + this.state.held)) },
})
)js");
    p.create(R"({"path":"/table","set":{"Script":{"file":"scripts/table.ts"}}})");
    p.step(2);
    REQUIRE_OK(p.call("game.cursor", R"({"free":true})"));
    const auto at_point = [&](const char* point, const char* buttons, int ticks) {
        REQUIRE_OK(p.call("sim.input", std::format(R"({{"pointer":{{"at":{},"buttons":{}}},"ticks":{}}})", point, buttons, ticks)));
        p.step(ticks);
    };
    at_point("[0.02,0.02]", R"(["left"])", 1);  // on the card
    at_point("[0.02,0.02]", "[]", 1);
    at_point("[0.5,0.5]", R"(["left"])", 3);  // on the world at once, and held
    p.step(1);
    CHECK_MESSAGE(write_json(p.call("ui.tree")).find("held=3") != std::string::npos, write_json(p.call("ui.tree")), write_json(p.call("log.query")), write_json(p.call("script.status")));
}
