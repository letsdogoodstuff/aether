// The recovery file: what survives an engine that is killed, and what clients are told.

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <optional>
#include <random>

#include "harness.h"
#include "process.h"

using namespace test;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

// Sanitized writes are many times slower, so there the scene is smaller and the slack wider.
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kSanitized = true;
#else
constexpr bool kSanitized = false;
#endif

namespace {

std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void spit(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}
fs::path recovery_file(const TempDir& dir) { return dir.path / ".aether" / "recovery.scene"; }

// An in-process engine with recovery on. Destroyed without shutdown(), it is a crashed engine.
struct Local {
    Engine engine;
    Caller call{engine};
    Clock::time_point now = Clock::now();
    explicit Local(const TempDir& dir, bool discard = false) : engine({.project = dir.path}) {
        engine.enable_recovery(discard);
    }
    // Lets the debounce pass and waits for the write.
    void settle() {
        engine.advance(now += 10s);
        engine.advance(now += 10s);
        for (int i = 0; i < 2000; ++i) {
            const Json r = call("status");
            if (!at(r, "result.recovery.unsaved_changes_pending").as_bool().value_or(false)) return;
            std::this_thread::sleep_for(5ms);
        }
        FAIL("the recovery file was not written");
    }
};

bool warned(const Json& response, std::string_view code) {
    const Json warnings = at(response, "warnings");
    if (!warnings.as_array()) return false;
    for (const Json& w : *warnings.as_array()) {
        if (str(w, "code") == code) return true;
    }
    return false;
}

double entities(const Json& status) { return num(status, "result.scene.entities"); }

}  // namespace

TEST_CASE("unsaved work comes back marked unsaved, and each session is told once") {
    TempDir dir;
    {
        Local first(dir);
        const Json hello = first.call("status");
        CHECK(at(hello, "warnings").as_array()->empty());  // a normal first connection
        CHECK(at(hello, "result.recovery.enabled").as_bool() == true);
        REQUIRE_OK(first.call("scene.apply", R"({"ops":[{"op":"create","path":"/room/lamp","set":{"PointLight":{"lumens":750}}}]})"));
        first.settle();
        CHECK(fs::exists(recovery_file(dir)));
        CHECK(num(first.call("status"), "result.recovery.last_written.entities") == 2);
        // As a saved scene, it holds no defaults: what comes back has to follow those of the engine that reads it.
        CHECK(slurp(recovery_file(dir)).contains(R"("PointLight":{"lumens":750.0})"));
    }
    {
        Local second(dir);
        const Json status = second.call("status");
        CHECK(entities(status) == 2);
        CHECK(at(status, "result.scene.dirty").as_bool() == true);
        CHECK(num(status, "result.recovery.restored_at_start.entities") == 2);
        REQUIRE(warned(status, "engine_restarted"));
        CHECK(num(status, "warnings.0.recovered.entities") == 2);
        CHECK(num(status, "warnings.0.recovered.age_seconds") >= 0);
        CHECK(str(status, "warnings.0.lost.0") == "undo_history");
        CHECK_FALSE(warned(second.call("status"), "engine_restarted"));
        CHECK(warned(second.call("status", "{}", R"({"session":"other"})"), "engine_restarted"));
        CHECK(num(second.call("scene.query", R"({"with":["PointLight"],"fields":["PointLight.lumens"]})"),
                  "result.entities.0.components.PointLight.lumens") == 750);
        // Unsaved: replacing it needs saying so. Saving removes the file.
        CHECK_FALSE(ok(second.call("scene.new")));
        REQUIRE_OK(second.call("scene.save", R"({"path":"a.scene"})"));
        CHECK_FALSE(fs::exists(recovery_file(dir)));
        second.engine.shutdown();
    }
    Local third(dir);
    const Json status = third.call("status");
    CHECK(entities(status) == 0);
    CHECK(at(status, "warnings").as_array()->empty());  // it left cleanly
}

TEST_CASE("a clean exit keeps unsaved work and only that") {
    TempDir dir;
    {
        Local engine(dir);
        REQUIRE_OK(engine.call("entity.create", R"({"path":"/a"})"));
        engine.engine.shutdown();  // before the debounce ran out
    }
    {
        Local engine(dir);
        CHECK(entities(engine.call("status")) == 1);
        REQUIRE_OK(engine.call("scene.new", R"({"discard":true})"));
        CHECK_FALSE(fs::exists(recovery_file(dir)));
        engine.engine.shutdown();
    }
    Local engine(dir);
    CHECK(entities(engine.call("status")) == 0);
    CHECK_FALSE(fs::exists(recovery_file(dir)));
}

TEST_CASE("recovered work can be discarded") {
    TempDir dir;
    {
        Local engine(dir);
        REQUIRE_OK(engine.call("entity.create", R"({"path":"/kept"})"));
        REQUIRE_OK(engine.call("scene.save", R"({"path":"a.scene"})"));
        REQUIRE_OK(engine.call("entity.create", R"({"path":"/lost"})"));
        engine.settle();
    }
    const std::string saved = slurp(dir.path / "a.scene");
    {
        Local engine(dir);
        CHECK(entities(engine.call("status")) == 2);
        CHECK(slurp(dir.path / "a.scene") == saved);  // recovery never writes the user's file
        CHECK_FALSE(ok(engine.call("recovery.discard")));
        const Json done = engine.call("recovery.discard", R"({"discard":true})");
        REQUIRE_OK(done);
        CHECK(str(done, "result.scene") == "a.scene");
        CHECK(entities(engine.call("status")) == 1);
        CHECK_FALSE(fs::exists(recovery_file(dir)));
    }
    {
        Local engine(dir);
        REQUIRE_OK(engine.call("entity.create", R"({"path":"/again"})"));
        engine.settle();
    }
    Local engine(dir, /*discard=*/true);
    CHECK(entities(engine.call("status")) == 0);
    CHECK_FALSE(fs::exists(recovery_file(dir)));
}

TEST_CASE("a corrupt or truncated recovery file is kept, reported and not loaded") {
    TempDir dir;
    {
        Local engine(dir);
        REQUIRE_OK(engine.call("scene.apply", R"({"ops":[{"op":"create","path":"/a"},{"op":"create","path":"/b"}]})"));
        engine.settle();
    }
    const std::string good = slurp(recovery_file(dir));
    std::string flipped = good;
    flipped[flipped.size() - 20] ^= 1;
    std::size_t kept = 0;
    for (const std::string& bad : {flipped, good.substr(0, good.size() / 2), good.substr(0, 10), std::string(),
                                   std::string("garbage\nmore"), std::string("{}\n"), std::string(100'000, '{')}) {
        CAPTURE(kept);
        spit(recovery_file(dir), bad);
        Local engine(dir);
        const Json status = engine.call("status");
        CHECK(entities(status) == 0);
        CHECK(warned(status, "recovery_problem"));
        CHECK(str(status, "result.recovery.problem").find("could not be read") != std::string::npos);
        const Json files = at(status, "result.recovery.unreadable_files");
        REQUIRE(files.as_array()->size() == ++kept);
        CHECK(slurp(*files.as_array()->back().as_string()) == bad);
        // New work gets a new file and leaves the old one alone.
        REQUIRE_OK(engine.call("entity.create"));
        engine.settle();
        CHECK(slurp(*files.as_array()->back().as_string()) == bad);
        CHECK(fs::exists(recovery_file(dir)));
        REQUIRE_OK(engine.call("scene.new", R"({"discard":true})"));
        engine.engine.shutdown();
    }
    Local engine(dir);
    REQUIRE_OK(engine.call("recovery.discard"));
    CHECK(at(engine.call("status"), "result.recovery.unreadable_files").as_array()->empty());
}

TEST_CASE("a project that cannot be written leaves the engine working, with a warning") {
    TempDir dir;
    SUBCASE("from the start") {
        let_write(dir.path, false);
        Local engine(dir);
        const Json created = engine.call("entity.create");
        REQUIRE_OK(created);
        CHECK(warned(created, "recovery_problem"));
        CHECK(at(engine.call("status"), "result.recovery.enabled").as_bool() == false);
        engine.engine.shutdown();
        let_write(dir.path, true);
    }
    SUBCASE("while running") {
        Local engine(dir);
        REQUIRE_OK(engine.call("entity.create"));
        engine.settle();
        const std::string before = slurp(recovery_file(dir));
        let_write(dir.path / ".aether", false);
        REQUIRE_OK(engine.call("entity.create"));
        engine.engine.advance(engine.now += 10s);
        engine.engine.advance(engine.now += 10s);
        Json status;
        for (int i = 0; i < 1000; ++i) {
            status = engine.call("status");
            if (!str(status, "result.recovery.problem").empty()) break;
            std::this_thread::sleep_for(5ms);
        }
        CHECK(str(status, "result.recovery.problem").find("cannot write") != std::string::npos);
        CHECK(slurp(recovery_file(dir)) == before);  // the older file is intact
        REQUIRE_OK(engine.call("entity.create"));
        let_write(dir.path / ".aether", true);
        engine.settle();  // and it is retried
        CHECK(num(engine.call("status"), "result.recovery.last_written.entities") == 3);
    }
}

TEST_CASE("one engine per project keeps the recovery file") {
    TempDir dir;
    Local first(dir);
    REQUIRE_OK(first.call("entity.create"));
    first.settle();
    const std::string before = slurp(recovery_file(dir));
    Local second(dir);
    const Json status = second.call("status");
    CHECK(entities(status) == 0);
    CHECK(warned(status, "recovery_problem"));
    REQUIRE_OK(second.call("entity.create"));
    REQUIRE_OK(second.call("entity.create"));
    second.engine.advance(second.now += 10s);
    second.engine.shutdown();
    CHECK(slurp(recovery_file(dir)) == before);
}

// ---- real processes ----

namespace {

struct Running {
    fs::path socket;
    Process process;
    Running(const TempDir& dir, const std::string& name = "s", const std::vector<std::string>& options = {"--empty"})
        : socket(dir.path / name), process(words(dir, options)) {
        for (int i = 0; i < 6000 && !Client::connect(socket); ++i) std::this_thread::sleep_for(10ms);
    }
    std::vector<std::string> words(const TempDir& dir, const std::vector<std::string>& options) const {
        std::vector<std::string> out{AETHER_EXE, "run", "--headless", "--project", dir.path.string(), "--socket", socket.string()};
        out.insert(out.end(), options.begin(), options.end());
        return out;
    }
    void stop(void (*how)(long)) {
        how(process.pid);
        process.wait();
    }
};

}  // namespace

TEST_CASE("engines in different projects keep separate recovery files") {
    TempDir a, b;
    {
        Running one(a), two(b);
        Rpc first(one.socket), second(two.socket);
        REQUIRE_OK(first("entity.create", R"({"path":"/in_a"})"));
        REQUIRE_OK(second("scene.apply", R"({"ops":[{"op":"create","path":"/in_b"},{"op":"create","path":"/more"}]})"));
        one.stop(test::ask_to_end);
        two.stop(test::ask_to_end);
    }
    Running one(a), two(b);
    Rpc first(one.socket), second(two.socket);
    CHECK(entities(first("status")) == 1);
    CHECK(entities(second("status")) == 2);
    CHECK(ok(first("scene.query", R"({"path_prefix":"/in_a"})")));
}

// Entities are created one by one, each acknowledged, and the engine is killed at a random moment.
// What comes back must be an unbroken run from the start that holds
//  - everything in the last write the engine reported complete, and
//  - every edit older than the bound, max(1 s, write) + write + slack, `write` being the longest
//    write recorded so far. Slack is for scheduling and for an unrecorded write that ran longer.
void kill_during_edits(unsigned seed) {
    TempDir dir;
    std::mt19937 random(seed);
    std::vector<Clock::time_point> acked;  // acked[i]: when entity i was confirmed
    // A large scene makes a write take long enough to be killed in the middle of one.
    const std::size_t bulk = kSanitized ? 2'000 : 100'000;
    const double slack = kSanitized ? 4000 : 750;
    double write = 0;  // ms, the longest recorded
    std::size_t must_total = 0;

    std::optional<Running> engine;
    engine.emplace(dir);
    {
        Rpc rpc(engine->socket);
        std::string ops;
        for (std::size_t i = 0; i < bulk; ++i) ops += std::string(i ? "," : "") + R"({"op":"create"})";
        REQUIRE_OK(rpc("scene.apply", R"({"ops":[)" + ops + "]}"));
        for (int i = 0;; ++i) {
            const Json status = rpc("status");
            if (num(status, "result.recovery.last_written.entities") == static_cast<double>(bulk)) {
                write = num(status, "result.recovery.last_written.write_ms");
                break;
            }
            REQUIRE(i < 3000);
            std::this_thread::sleep_for(10ms);
        }
    }

    for (int round = 0; round < 2; ++round) {
        CAPTURE(round);
        std::size_t published = bulk + acked.size();  // entities in the last write known complete
        Clock::time_point kill_time;
        double run = 0;
        {
            Rpc rpc(engine->socket);
            const double bound = std::max(1000.0, write) + write + slack;
            run = 100 + static_cast<double>(random() % static_cast<unsigned>(bound + 2500));
            // The first round is always long enough for the time bound to demand something.
            if (round == 0) run = bound + 1000;
            const auto until = Clock::now() + std::chrono::duration<double, std::milli>(run);
            auto next_poll = Clock::now();
            while (Clock::now() < until) {
                REQUIRE_OK(rpc("entity.create", R"({"path":"/n)" + std::to_string(acked.size()) + R"("})"));
                acked.push_back(Clock::now());
                if (Clock::now() >= next_poll) {
                    const Json status = rpc("status");
                    CHECK(at(status, "result.recovery.problem").is_null());
                    if (!at(status, "result.recovery.last_written").is_null()) {
                        write = std::max(write, num(status, "result.recovery.last_written.write_ms"));
                        published = static_cast<std::size_t>(num(status, "result.recovery.last_written.entities"));
                    }
                    next_poll = Clock::now() + 50ms;
                }
                std::this_thread::sleep_for(2ms);
            }
            kill_time = Clock::now();
        }
        engine->stop(test::kill);

        engine.emplace(dir);
        Rpc check(engine->socket);
        const Json after = check("status");
        CHECK(at(after, "result.recovery.problem").is_null());  // never a damaged file
        CHECK(warned(after, "engine_restarted"));
        const auto total = static_cast<std::size_t>(entities(after));
        REQUIRE(total >= bulk);
        const std::size_t found = total - bulk;
        const double bound = std::max(1000.0, write) + write + slack;
        std::size_t must = 0;
        while (must < acked.size() &&
               acked[must] + std::chrono::duration<double, std::milli>(bound) < kill_time) {
            ++must;
        }
        must_total += must;
        MESSAGE("seed ", seed, " round ", round, ": ran ", run, " ms, ", acked.size(), " edits, ", found,
                " recovered, ", must, " required, write ", write, " ms, bound ", bound, " ms");
        CHECK(total >= published);
        CHECK(found >= must);
        CHECK(found <= acked.size() + 1);  // one may have been applied and not yet confirmed
        if (found > 0) REQUIRE_OK(check("scene.query", R"({"name":"n)" + std::to_string(found - 1) + R"("})"));
        acked.resize(found, kill_time);

        // Killed again before any change: the file it restored from must still be there.
        if (round == 0) {
            engine->stop(test::kill);
            engine.emplace(dir);
            CHECK(static_cast<std::size_t>(entities(Rpc(engine->socket)("status"))) == total);
        }
    }
    CHECK(must_total > 0);  // the time bound was actually exercised
    engine->stop(test::kill);
}

TEST_CASE("kill -9 during continuous edits, seed 1") { kill_during_edits(1); }
TEST_CASE("kill -9 during continuous edits, seed 2") { kill_during_edits(2); }
TEST_CASE("kill -9 during continuous edits, seed 3") { kill_during_edits(3); }
TEST_CASE("kill -9 during continuous edits, seed 4") { kill_during_edits(4); }

TEST_CASE("aether run opens the default scene in a new project, unless told to start empty") {
    TempDir fresh, bare;
    Running furnished(fresh, "s", {}), empty(bare);
    CHECK(entities(Rpc(furnished.socket)("status")) == 3);
    CHECK(entities(Rpc(empty.socket)("status")) == 0);
}

// A killed engine leaves the next one far higher entity IDs to give out, and one that made entities somewhat higher ones: nobody's state.
TEST_CASE("starts of the engine on one scene are in the same state, part for part, however the one before ended") {
    TempDir dir;
    fs::create_directories(dir.path / "scripts");
    spit(dir.path / "scripts/hop.ts", R"ts(export default script({
  state: { rolls: [] as number[] },
  update() {
    this.state.rolls.push(Math.random())
    if (this.state.rolls.length % 20 === 0) aether.call("sim.impulse", { entity: this.entity.id, impulse: [Math.random(), 3, 0] })
  },
})
)ts");
    {
        Running engine(dir);
        Rpc rpc(engine.socket);
        REQUIRE_OK(rpc("entity.create", R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[20,1,20]},"MeshRenderer":{"mesh":"builtin:cube"},"Collider":{}}})"));
        for (int i = 0; i < 5; ++i)
            REQUIRE_OK(rpc("entity.create", R"({"path":"/crate)" + std::to_string(i) + R"(","set":{"Transform":{"position":[)" + std::to_string(0.2 * i) + "," + std::to_string(1 + 1.1 * i) +
                                                R"(,0]},"MeshRenderer":{"mesh":"builtin:cube"},"Collider":{},"RigidBody":{}}})"));
        REQUIRE_OK(rpc("entity.set", R"({"entity":"/crate0","set":{"Script":{"file":"scripts/hop.ts"}}})"));
        REQUIRE_OK(rpc("scene.save", R"({"path":"level.scene"})"));
        engine.stop(test::ask_to_end);
    }
    std::vector<Json> first;
    for (const auto how : {test::ask_to_end, test::kill, test::kill, test::ask_to_end}) {
        Running engine(dir, "s", {"--scene", "level.scene"});
        Rpc rpc(engine.socket);
        std::vector<Json> now;
        for (const int ticks : {1, 9, 50}) {
            REQUIRE_OK(rpc("sim.step", "{\"ticks\":" + std::to_string(ticks) + "}"));
            now.push_back(at(rpc("sim.hash"), "result.parts"));
        }
        if (first.empty()) {
            first = now;
            REQUIRE(first[0].as_object());
            CHECK(first[0].as_object()->size() >= 7);
            CHECK(write_json(first[1]) != write_json(first[2]));
            REQUIRE_OK(rpc("game.save", R"({"slot":"one"})"));
        } else {
            for (std::size_t i = 0; i < first.size(); ++i)
                for (const auto& [part, hash] : *first[i].as_object()) CHECK_MESSAGE(write_json(at(now[i], part)) == write_json(hash), part << ", look " << i);
            const Json loaded = rpc("game.load", R"({"slot":"one"})");
            CHECK_MESSAGE(write_json(at(loaded, "result.warnings")) == "[]", write_json(loaded));
            CHECK(write_json(at(rpc("sim.hash"), "result.parts")) == write_json(first.back()));
        }
        engine.stop(how);
    }
}

TEST_CASE("an MCP client is told in words that the engine restarted") {
    TempDir dir;
    const std::string socket = (dir.path / "s").string();
    Process bridge({AETHER_EXE, "mcp", "--empty", "--socket", socket, "--project", dir.path.string()});
    const std::string meta =
        R"("_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}})";
    int id = 0;
    const auto tool = [&](const std::string& name, const std::string& arguments) {
        return bridge.exchange(R"({"jsonrpc":"2.0","id":)" + std::to_string(++id) +
                               R"(,"method":"tools/call","params":{"name":")" + name + R"(","arguments":)" + arguments +
                               "," + meta + "}}");
    };
    const auto pid = [&] { return static_cast<long>(num(Rpc(socket)("status"), "result.pid")); };
    const auto stop = [&](void (*how)(long)) {
        const long engine = pid();
        REQUIRE(engine > 1);
        how(engine);
        for (int i = 0; i < 1000 && Client::connect(socket); ++i) std::this_thread::sleep_for(10ms);
    };

    Json r = tool("aether_status", "{}");
    CHECK(str(r, "result.content.0.text").find("WARNING") == std::string::npos);
    CHECK(at(r, "result.structuredContent.warnings").is_null());
    tool("aether_apply", R"({"ops":[{"op":"create","path":"/a"}]})");
    std::this_thread::sleep_for(kSanitized ? 4s : 2s);

    stop(test::kill);
    r = tool("aether_status", "{}");
    CHECK(str(r, "result.content.0.text").find("WARNING: The engine restarted. The unsaved scene was recovered: 1 ") == 0);
    CHECK(str(r, "result.structuredContent.warnings.0.code") == "engine_restarted");
    CHECK(num(r, "result.structuredContent.result.scene.entities") == 1);
    CHECK(str(tool("aether_status", "{}"), "result.content.0.text").find("WARNING") == std::string::npos);

    // A clean restart with nothing unsaved leaves no trace in the project, but the bridge knows.
    tool("aether_command", R"({"command":"scene.save","args":{"path":"a.scene"}})");
    stop(test::ask_to_end);
    r = tool("aether_query", "{}");
    CHECK(str(r, "result.content.0.text").find("No scene was recovered") != std::string::npos);
    stop(test::kill);
}
