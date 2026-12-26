// A game in C++ that brings the engine down: what comes back, and what does not. The engine runs as its own process.
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <thread>

#include "aether/nexus/guard.h"
#include "aether/net/noise.h"
#include "aether/net/session.h"
#include "aether/nexus/protocol.h"
#include "aether/platform/process.h"
#include "harness.h"
#include "support.h"

using namespace test;
namespace fs = std::filesystem;

namespace {

void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

constexpr std::string_view kState = R"cpp(#pragma once
#include <aether/game.h>
#include <csignal>
#include <cstring>
#ifdef _WIN32
#include <intrin.h>
#endif
struct Board {
    int moves = 0, fuse = 0, poisoned = 0;
    void save(aether::Bytes& into) const { into.write(this, sizeof *this); }
    bool load(std::span<const std::uint8_t> from) {
        if (from.size() != sizeof *this) return false;
        std::memcpy(this, from.data(), from.size());
        return true;
    }
};
struct Counter {
    int ticks = 0;
};
AETHER_FIELDS(Counter, ticks)
)cpp";

constexpr std::string_view kGame = R"cpp(#include <filesystem>
#include "state.hpp"
volatile int* nowhere = nullptr;
void write_to_a_bad_address() {
    *nowhere = 1;
}
namespace table { namespace { __attribute__((noinline)) void crash_probe(int value) { *nowhere = value; } } }
AETHER_GAME(game) {
    auto& board = game.keep<Board>("board");
    auto& counter = game.keep<Counter>("counter");
    static int poisoned_for = 0;  // ticks of this process
    static int presses = 0;       // of the left button, as the game sees them
    game.fn("presses", [&](aether::Args) { return presses; });
    game.on_tick([&](float) {
        if (const auto p = game.pointer(); p.present && (p.held & 1) && !(p.before & 1)) ++presses;
        ++counter.ticks;
        if (board.poisoned && ++poisoned_for > 150) write_to_a_bad_address();
        if (board.fuse && !--board.fuse) write_to_a_bad_address();
        if (std::filesystem::exists(std::filesystem::path(__FILE__).parent_path() / "always")) write_to_a_bad_address();
    });
    game.fn("move", [&](aether::Args) {
        game.checkpoint();
        return ++board.moves;
    });
    game.fn("moves", [&](aether::Args) { return board.moves; });
    game.fn("arm", [&](aether::Args) {
        board.fuse = 40;
        game.checkpoint();
    });
    // What is kept is wrong itself: it brings every run down that has it, a few seconds in.
    game.fn("poison", [&](aether::Args) {
        board.poisoned = 1;
        game.checkpoint();
    });
    game.fn("boom", [&](aether::Args) { write_to_a_bad_address(); });
    game.fn("probe", [&](aether::Args a) { table::crash_probe(a.kind()); });
    // A fault that no record is made of, as a handler that could not run leaves it: the process ends by the signal,
    // and on Windows with the fault as its exit code.
    game.fn("vanish", [&](aether::Args) {
#ifdef _WIN32
        __fastfail(7);
#else
        std::signal(SIGSEGV, SIG_DFL);
        write_to_a_bad_address();
#endif
    });
}
)cpp";

void pause(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

struct Run {
    TempDir dir, user, sockets;
    fs::path socket = sockets.path / "s";
    std::optional<Family> engine;  // nothing of a test that has failed on the way goes on running
    Run() {
        write(dir.path / "game" / "state.hpp", kState);
        write(dir.path / "game" / "game.cpp", kGame);
        set_environment("AETHER_USER_FOLDER", user.path.string().c_str());
        set_environment("AETHER_SNAPSHOT_SECONDS", "1");
        set_environment("AETHER_TEST_DIE_WRITING_SNAPSHOT", nullptr);
    }
    void start(std::vector<std::string> more) {
        std::vector<std::string> words{AETHER_EXE, "run", "--headless", "--trust-code", "--project", dir.path.string(), "--socket", socket.string()};
        words.insert(words.end(), more.begin(), more.end());
        engine.emplace(words, sockets.path / "engine.log", socket.string());
    }
    // Nothing while no engine answers.
    std::optional<Json> ask(const std::string& command, const std::string& args = "{}") const {
        auto client = aether::nexus::Client::connect(socket);
        if (!client) return std::nullopt;
        if (!client->send(R"({"id":1,"cmd":")" + command + R"(","args":)" + args + "}")) return std::nullopt;
        auto reply = client->receive();
        if (!reply) return std::nullopt;
        return J(*reply);
    }
    Json call(const std::string& command, const std::string& args = "{}") const {
        for (int i = 0; i < 600; ++i) {
            if (auto reply = ask(command, args)) return *reply;
            pause(50);
        }
        FAIL("no engine answers " << command);
        return {};
    }
    Json function(const std::string& name) const { return call("game.call", R"({"name":")" + name + R"("})"); }
    std::int64_t moves() const {
        const Json reply = function("moves");
        INFO(write_json(reply));
        REQUIRE(ok(reply));
        return static_cast<std::int64_t>(*reply.find("result")->find("value")->as_number());
    }
    // For the line that the engine says when it has gone back.
    std::string log() const {
        std::ifstream in(sockets.path / "engine.log");
        return {std::istreambuf_iterator<char>(in), {}};
    }
    int said(std::string_view words) const {
        const std::string all = log();
        int n = 0;
        for (std::size_t at = all.find(words); at != std::string::npos; at = all.find(words, at + 1)) ++n;
        return n;
    }
    void wait_for(std::string_view words, int times = 1) const {
        for (int i = 0; i < 1200 && said(words) < times; ++i) pause(50);
        INFO(log());
        REQUIRE(said(words) >= times);
    }
    void two_moves() const {
        REQUIRE(ok(function("move")));
        pause(1500);
        REQUIRE(ok(function("move")));
        pause(1500);
    }
    double place(const std::string& path) const {
        const Json reply = call("scene.query", R"({"ids":[")" + path + R"("],"fields":["Transform.position"],"world":"running"})");
        INFO(write_json(reply));
        REQUIRE(ok(reply));
        return num(reply, "result.entities.0.components.Transform.position.0");
    }
    // A game that takes in scripts of others, and stumbles over one message.
    void take_in_others() {
        std::string game(kGame);
        game.replace(game.find("    game.on_tick("), 0, R"cpp(    game.on_author([&](const aether::AuthorMessage& m) {
        if (m.name == "now") write_to_a_bad_address();
    });
)cpp");
        write(dir.path / "game" / "game.cpp", game);
        start({"--empty"});
        for (const char* path : {"/ann", "/eve"}) REQUIRE(ok(call("entity.create", std::string(R"({"path":")") + path + R"(","set":{"Transform":{}}})")));
        REQUIRE(ok(call("scene.save", R"({"path":"main.scene"})")));
        stop();
    }
    void load(const std::string& author, const std::string& update) const {
        const Json args(Json::Object{{"author", author}, {"entity", "/" + author},
                                     {"source", "export default script({ state: { n: 0 }, update() { this.entity.transform.position = [++this.state.n, 0, 0]\n" + update + " } })"}});
        const Json reply = call("author.load", write_json(args));
        INFO(write_json(reply));
        REQUIRE(ok(reply));
    }
    void stop() {
        // Asked to stop as from a terminal: the one above passes it on.
        engine->ask_to_end();
        CHECK(engine->wait() == 0);
    }
};

}  // namespace

TEST_CASE("guard: without a window a crash is a result, and only game.recover goes back") {
    Run run;
    run.start({"--empty", "--play"});
    run.two_moves();
    CHECK_FALSE(run.ask("game.call", R"({"name":"boom"})").has_value());
    CHECK(run.engine->wait() == 86);
    const auto report = aether::nexus::crash_report(run.dir.path);
    REQUIRE(report.has_value());
    INFO(write_json(*report));
    CHECK(*report->find("in")->as_string() == "game");
    CHECK(*report->find("what")->as_string() == "bad memory access");
    CHECK(*report->find("where")->find("function")->as_string() == "write_to_a_bad_address()");
    CHECK(*report->find("where")->find("file")->as_string() == "game/game.cpp");
    CHECK(*report->find("where")->find("line")->as_uint() == 5);
    CHECK(report->find("snapshot")->as_string() != nullptr);

    run.start({"--empty"});
    const Json status = run.call("game.status");
    CHECK(status.find("result")->find("crash") != nullptr);
    CHECK(run.moves() == 0);  // nothing was done by itself
    const Json back = run.call("game.recover");
    INFO(write_json(back));
    REQUIRE(ok(back));
    CHECK(run.moves() == 2);
    CHECK(run.call("game.status").find("result")->find("crash") == nullptr);
    run.stop();
}

TEST_CASE("guard: the line about a crash names the function, also one in a namespace without a name, or else the place") {
    const auto line = [](const char* function, const char* file) {
        return aether::nexus::crash_line(Json(Json::Object{{"in", "game"}, {"what", "abort"}, {"where", Json(Json::Object{{"function", function}, {"file", file}, {"line", 7}})}}));
    };
    constexpr const char* kFile = "game/table/game.cpp";
    CHECK(line("roll(int, float)", kFile) == "The game crashed in roll (game/table/game.cpp:7) (abort)");
    CHECK(line("(anonymous namespace)::crash_probe()", kFile) == "The game crashed in crash_probe (game/table/game.cpp:7) (abort)");
    CHECK(line("table::(anonymous namespace)::Dice::(anonymous namespace)::roll(int)", kFile) == "The game crashed in table::Dice::roll (game/table/game.cpp:7) (abort)");
    CHECK(line("void (anonymous namespace)::each<(anonymous namespace)::Die>((anonymous namespace)::Die&)", kFile) == "The game crashed in void each<Die> (game/table/game.cpp:7) (abort)");
    CHECK(line("`anonymous namespace'::crash_probe(...)", kFile) == "The game crashed in crash_probe (game/table/game.cpp:7) (abort)");
    CHECK(line("table::`anonymous-namespace'::crash_probe", kFile) == "The game crashed in table::crash_probe (game/table/game.cpp:7) (abort)");
    CHECK(line("(anonymous namespace)::crash_probe()", "") == "The game crashed in crash_probe (abort)");
    // A lambda, and what has no name left.
    CHECK(line("aether_register(aether::Game&)::$_1::operator()(float) const", kFile) == "The game crashed at game/table/game.cpp:7 (abort)");
    CHECK(line("(anonymous namespace)::start()::$_0::operator()() const", kFile) == "The game crashed at game/table/game.cpp:7 (abort)");
    CHECK(line("", kFile) == "The game crashed at game/table/game.cpp:7 (abort)");
    CHECK(line("(anonymous namespace)::", kFile) == "The game crashed at game/table/game.cpp:7 (abort)");
    CHECK(line("", "") == "The game crashed (abort)");

    // As the system names it.
    Run run;
    run.start({"--empty", "--play"});
    CHECK(run.moves() == 0);  // it is there
    CHECK_FALSE(run.ask("game.call", R"({"name":"probe"})").has_value());
    CHECK(run.engine->wait() == 86);
    const auto report = aether::nexus::crash_report(run.dir.path);
    REQUIRE(report.has_value());
    INFO(write_json(*report));
    CHECK(aether::nexus::crash_line(*report) == "The game crashed in table::crash_probe (game/game.cpp:7) (bad memory access)");
}

TEST_CASE("guard: the newest snapshot, the one before, and then it goes on") {
    Run run;
    run.start({"--empty", "--play", "--guard"});
    run.two_moves();
    // The checkpoint that arming takes holds the fuse: the first step back crashes again.
    REQUIRE(ok(run.function("arm")));
    run.wait_for("It goes on", 2);
    pause(1500);
    CHECK(run.said("It goes on") == 2);
    CHECK(run.moves() == 2);
    run.stop();
}

// Ground in eight pieces and a die, all made by the code: colliders whose triangles are in no file.
constexpr std::string_view kMadeGround = R"cpp(#include <string>
#include "state.hpp"
volatile int* nowhere = nullptr;
struct Table {
    int made = 0;
    float level = 0;  // of the piece under the die
};
AETHER_FIELDS(Table, made, level)
AETHER_GAME(game) {
    auto& table = game.keep<Table>("table");
    static std::string under, motion;  // what on_restore found
    const auto make = [&game, &table] {
        for (int i = 0; i < 8; ++i) {
            const float x = 10.0f * i, y = i == 1 ? table.level : 0;
            const float p[] = {x - 5, y, -5, x - 5, y, 5, x + 5, y, 5, x + 5, y, -5};
            const std::uint32_t at[] = {0, 1, 2, 0, 2, 3};
            game.mesh("{\"name\":\"ground/" + std::to_string(i) + "\"}", p, at);
        }
        const float p[] = {0.5f, 0, 0, -0.5f, 0, 0, 0, 0.5f, 0, 0, -0.5f, 0, 0, 0, 0.5f, 0, 0, -0.5f};
        const std::uint32_t at[] = {0, 2, 4, 2, 1, 4, 1, 3, 4, 3, 0, 4, 2, 0, 5, 1, 2, 5, 3, 1, 5, 0, 3, 5};
        game.mesh("{\"name\":\"die\"}", p, at);
    };
    game.on_tick([&game, &table, make](float) {
        if (table.made) return;
        table.made = 1;
        make();
        for (int i = 0; i < 8; ++i) {
            const std::string n = std::to_string(i);
            game.call("entity.create", "{\"path\":\"/ground" + n + "\",\"set\":{\"Transform\":{},\"Collider\":{\"shape\":\"mesh\",\"mesh\":\"runtime:ground/" + n + "\"}}}");
        }
        game.call("entity.create", "{\"path\":\"/die\",\"set\":{\"Transform\":{\"position\":[10,1,0]},\"RigidBody\":{},\"Collider\":{\"shape\":\"mesh\",\"mesh\":\"runtime:die\"}}}");
    });
    game.on_restore([&game, make] {
        under = std::string(game.call("sim.raycast", "{\"origin\":[12,9,3],\"direction\":[0,-1,0]}").view());
        motion = std::string(game.call("sim.motion", "{\"entity\":\"/die\"}").view());
        make();
    });
    game.fn("lower", [&table, make](aether::Args) {
        table.level = -2;
        make();
    });
    game.fn("throw", [&game](aether::Args) {
        game.call("sim.impulse", "{\"entity\":\"/die\",\"impulse\":[0,140,0]}");
        game.checkpoint();
    });
    game.fn("boom", [](aether::Args) { *nowhere = 1; });
    game.fn("under", [](aether::Args) { return under; });
    game.fn("motion", [](aether::Args) { return motion; });
}
)cpp";

TEST_CASE("guard: a game whose ground and dice are made by its code comes back with them, a die in the air too") {
    Run run;
    write(run.dir.path / "game" / "game.cpp", kMadeGround);
    run.start({"--empty", "--play", "--guard"});
    const auto y = [&] { return num(run.call("scene.query", R"({"ids":["/die"],"fields":["Transform.position"],"world":"running"})"), "result.entities.0.components.Transform.position.1"); };
    // Until it lies still there: on a slow processor the game's time goes slower than ours.
    const auto lies_at = [&](double low, double high) {
        double at = 0;
        for (int i = 0; i < 1200; ++i, pause(50)) {
            at = y();
            if (at > low && at < high && std::abs(num(run.call("sim.motion", R"({"entity":"/die"})"), "result.velocity.1")) < 0.1) break;
        }
        CHECK(at > low);
        CHECK(at < high);
        return at;
    };
    for (int i = 0; i < 200 && !(y() < 0.6); ++i) pause(50);
    REQUIRE(y() > 0.2);
    pause(1200);  // a snapshot with the first ground
    REQUIRE(ok(run.function("lower")));
    const double lies = lies_at(-1.8, -1.4);
    pause(1200);  // and one with the lower ground
    REQUIRE(ok(run.function("throw")));
    pause(700);  // a checkpoint is half a second after the one before at the latest; the die flies for almost three
    CHECK_FALSE(run.ask("game.call", R"({"name":"boom"})").has_value());
    run.wait_for("It goes on");
    INFO(run.log());
    CHECK(run.said("do not fit") == 0);
    CHECK(run.said("not_exact") == 0);
    // Before the game made anything again: the lowered ground, and the die on its way up.
    const auto found = [&](const char* name) { return J(str(run.function(name), "result.value")); };
    const Json under = found("under"), motion = found("motion");
    INFO(write_json(under), write_json(motion));
    CHECK(num(under, "distance") == doctest::Approx(11));
    CHECK(num(motion, "velocity.1") > 2);
    CHECK(lies_at(-1.8, -1.4) == doctest::Approx(lies).epsilon(0.1));
    CHECK(run.said("It goes on") == 1);
    run.stop();
}

TEST_CASE("guard: what crashes from every step back is not started again") {
    Run run;
    run.start({"--empty", "--play", "--guard"});
    run.two_moves();
    write(run.dir.path / "game" / "always", "");
    CHECK(run.engine->wait() == 86);
    INFO(run.log());
    // All one trouble: every step back has its turn.
    CHECK(run.said("It goes on") == 3);
    CHECK(run.said("without what its C++ kept") == 1);
    CHECK(run.said("so it is not started again") == 1);
    CHECK(aether::nexus::snapshots(run.dir.path).size() >= 2);
}

TEST_CASE("guard: a damaged newest snapshot is passed over, and what does not fit comes back fresh") {
    Run run;
    run.start({"--empty", "--play"});
    run.two_moves();
    REQUIRE(ok(run.call("sim.pause")));
    pause(300);
    auto all = aether::nexus::snapshots(run.dir.path);
    REQUIRE(all.size() >= 2);
    std::ofstream(all[0].path, std::ios::binary | std::ios::app) << "x";
    CHECK(aether::nexus::snapshots(run.dir.path).front().path == all[1].path);
    static_cast<void>(run.ask("game.call", R"({"name":"boom"})"));
    CHECK(run.engine->wait() == 86);
    CHECK(*aether::nexus::crash_report(run.dir.path)->find("snapshot")->as_string() == all[1].path.filename().string());

    // A later build whose Counter has a field more and whose Board reads another form.
    std::string state(kState);
    state.replace(state.find("int ticks = 0;"), 14, "int ticks = 0, more = 7;");
    state.replace(state.find("AETHER_FIELDS(Counter, ticks)"), 29, "AETHER_FIELDS(Counter, ticks, more)");
    state.replace(state.find("from.size() != sizeof *this"), 27, "from.size() != 3");
    std::string game(kGame);
    game.replace(game.find("    game.on_tick("), 0, "    game.on_restore([&] { aether::log(\"restored with more \" + std::to_string(counter.more)); });\n");
    write(run.dir.path / "game" / "state.hpp", state);
    write(run.dir.path / "game" / "game.cpp", game);
    run.start({"--empty"});
    REQUIRE(ok(run.call("game.recover")));
    CHECK(run.moves() == 0);
    INFO(run.log());
    CHECK(run.said("\"board\" (Board) does not fit") == 1);
    CHECK(run.said("1 of its 2 fields are in the snapshot") == 1);
    CHECK(run.said("restored with more 7") == 1);
    run.stop();
}

TEST_CASE("guard: a process that dies while it writes a snapshot goes on from the one before") {
    Run run;
    set_environment("AETHER_TEST_DIE_WRITING_SNAPSHOT", "3");
    run.start({"--empty", "--play", "--guard"});
    REQUIRE(ok(run.function("move")));
    run.wait_for("It goes on");
    CHECK(run.moves() == 1);
    CHECK(run.said("The engine crashed") >= 1);
    run.stop();
    set_environment("AETHER_TEST_DIE_WRITING_SNAPSHOT", nullptr);
}

TEST_CASE("guard: a process that a fault ends without a word is started again, one that is killed is not") {
    Run run;
    run.start({"--empty", "--play", "--guard"});
    run.two_moves();
    static_cast<void>(run.ask("game.call", R"({"name":"vanish"})"));
    run.wait_for("Restored from");
    CHECK(run.moves() == 2);
    // Told to stop with a kill: it stays stopped.
    run.engine->kill_newest();
    CHECK(run.engine->wait() != 0);
    CHECK(run.said("Restored from") == 1);
}

TEST_CASE("guard: what is wrong in what the C++ kept is cured by going back without it") {
    Run run;
    run.start({"--empty", "--play", "--guard"});
    run.two_moves();
    REQUIRE(ok(run.function("poison")));
    // The newest snapshot and the one before hold it too.
    run.wait_for("It goes on", 3);
    pause(4000);
    CHECK(run.said("without what its C++ kept") == 1);
    CHECK(run.said("It goes on") == 3);
    CHECK(run.moves() == 0);
    run.stop();
}

TEST_CASE("guard: the third separate time at one place ends it, however long it played in between") {
    Run run;
    set_environment("AETHER_GUARD_SECONDS", "1");
    run.start({"--empty", "--play", "--guard"});
    run.two_moves();
    for (int i = 1; i <= 2; ++i) {
        static_cast<void>(run.ask("game.call", R"({"name":"boom"})"));
        run.wait_for("It goes on", i);
        pause(2000);
    }
    CHECK(run.moves() == 2);
    static_cast<void>(run.ask("game.call", R"({"name":"boom"})"));
    CHECK(run.engine->wait() == 86);
    CHECK(run.said("It goes on") == 2);
    CHECK(run.said("for the third time") == 1);
    set_environment("AETHER_GUARD_SECONDS", nullptr);
}

namespace {

// What a guest hears of a table within a few seconds, until it is one of the two asked about.
aether::net::Event heard(aether::net::Session& guest, aether::net::Event::Type one, aether::net::Event::Type other) {
    for (int i = 0; i < 200; ++i) {
        for (const aether::net::Event& e : guest.poll(8, std::size_t{1} << 20))
            if (e.type == one || e.type == other) return e;
        pause(50);
    }
    return {.reason = "nothing was heard"};
}

}  // namespace

TEST_CASE("guard: a table is opened again as it was: its code, its seats, its limits, and open only with --lan") {
    using Type = aether::net::Event::Type;
    for (const bool lan : {false, true}) {
        CAPTURE(lan);
        Run run;
        write(run.dir.path / "network.json", R"({"enabled": true, "lan": true, "port": )" + std::string(lan ? "47931" : "47932") + "}");
        std::vector<std::string> words{"--empty", "--play", "--guard"};
        if (lan) words.push_back("--lan");
        run.start(words);
        REQUIRE(ok(run.call("net.host", R"({"players":1,"max_message_kb":1})")));
        pause(1500);
        const std::string code = *run.call("net.code").find("result")->find("code")->as_string();
        const std::size_t before = run.call("net.addresses").find("result")->find("addresses")->as_array()->size();
        if (!lan) CHECK(before == 0);
        static_cast<void>(run.ask("game.call", R"({"name":"boom"})"));
        run.wait_for("It goes on");
        pause(1000);
        CHECK(run.call("net.addresses").find("result")->find("addresses")->as_array()->size() == before);
        CHECK(*run.call("net.code").find("result")->find("code")->as_string() == code);

        const auto carrier = aether::net::tcp_carrier();
        const aether::net::Joining joining{.address = lan ? "127.0.0.1:47931" : "127.0.0.1:47932", .name = "ann", .code = code};
        const auto ann = carrier->join(joining);
        const auto let_in = heard(*ann, Type::joined, Type::failed);
        CHECK_MESSAGE(let_in.type == Type::joined, let_in.reason);
        // One seat, as before.
        const auto ben = carrier->join(joining);
        const auto turned_away = heard(*ben, Type::joined, Type::failed);
        CHECK_MESSAGE(turned_away.type == Type::failed, turned_away.reason);
        // And a message of at most 1 KiB, as before: a longer one puts the player out.
        ann->send(aether::net::kHost, std::string(4096, 'x'), false);
        const auto out = heard(*ann, Type::lost, Type::failed);
        CHECK_MESSAGE(out.type == Type::lost, out.reason);
        run.stop();
    }
}


namespace {

// Keeps the seat under who the player is, and says which table it hosts.
constexpr std::string_view kTableGame = R"cpp(#include <aether/game.h>
#include <cstring>
#include <string>
struct Seats {
    char ann[33] = {};
    void save(aether::Bytes& into) const { into.write(this, sizeof *this); }
    bool load(std::span<const std::uint8_t> from) {
        if (from.size() != sizeof *this) return false;
        std::memcpy(this, from.data(), from.size());
        return true;
    }
};
volatile int* nowhere = nullptr;
AETHER_GAME(game) {
    auto& seats = game.keep<Seats>("seats");
    static std::string table, came = "nobody";
    game.on_net([&](const aether::NetEvent& e) {
        using Type = aether::NetEvent::Type;
        if (e.type == Type::hosting) table = e.table;
        if (e.type != Type::join) return;
        if (!seats.ann[0]) std::memcpy(seats.ann, e.who.data(), std::min<std::size_t>(e.who.size(), 32)), came = "new";
        else came = e.who == seats.ann ? "ann again" : "somebody else";
        game.checkpoint();
    });
    game.fn("table", [](aether::Args) { return table; });
    game.fn("came", [](aether::Args) { return came; });
    game.fn("boom", [](aether::Args) { *nowhere = 1; return 0; });
}
)cpp";

}  // namespace

TEST_CASE("guard: after a crash the C++ hears the same table's id and knows who comes back") {
    using Type = aether::net::Event::Type;
    Run run;
    write(run.dir.path / "game" / "game.cpp", kTableGame);
    write(run.dir.path / "network.json", R"({"enabled": true, "port": 47933})");
    run.start({"--empty", "--play", "--guard"});
    REQUIRE(ok(run.call("net.host")));
    pause(1500);
    const auto said = [&](const std::string& name) { return *run.function(name).find("result")->find("value")->as_string(); };
    const std::string table = said("table"), code = *run.call("net.code").find("result")->find("code")->as_string();
    CHECK(table.size() == 32);
    const auto carrier = aether::net::tcp_carrier();
    const aether::net::Joining joining{.address = "127.0.0.1:47933", .name = "ann", .code = code, .identity = aether::net::make_identity()};
    {
        const auto ann = carrier->join(joining);
        REQUIRE(heard(*ann, Type::joined, Type::failed).type == Type::joined);
        pause(1500);
        CHECK(said("came") == "new");
        static_cast<void>(run.ask("game.call", R"({"name":"boom"})"));
    }
    run.wait_for("It goes on");
    pause(1000);
    CHECK(said("table") == table);
    const auto ann = carrier->join(joining);
    REQUIRE(heard(*ann, Type::joined, Type::failed).type == Type::joined);
    pause(1500);
    CHECK(said("came") == "ann again");
    run.stop();
}

TEST_CASE("guard: a snapshot taken while scripts of others run brings them back where they were") {
    Run run;
    // A game that takes in scripts of others and hears them.
    std::string game(kGame);
    game.replace(game.find("    game.on_tick("), 0,
                 "    game.on_author([&](const aether::AuthorMessage&) { ++board.moves; });\n");
    write(run.dir.path / "game" / "game.cpp", game);
    run.start({"--empty"});
    for (const char* path : {"/ann", "/bob", "/eve"}) REQUIRE(ok(run.call("entity.create", std::string(R"({"path":")") + path + R"(","set":{"Transform":{}}})")));
    REQUIRE(ok(run.call("scene.save", R"({"path":"main.scene"})")));
    run.stop();

    run.start({"--scene", "main.scene", "--play"});
    const auto load = [&](const char* author, const std::string& source) {
        const Json args(Json::Object{{"author", author}, {"entity", std::string("/") + author}, {"source", source}});
        const Json reply = run.call("author.load", write_json(args));
        INFO(write_json(reply));
        REQUIRE(ok(reply));
    };
    // `fresh` counts in the module, which a restart reads anew; `n` is in the state, which comes back. The Map holds one object twice.
    REQUIRE(ok(run.call("author.file", R"({"author":"ann","name":"steps.js","source":"export const step = 1"})")));
    load("ann", R"js(import { step } from "./steps.js"
let fresh = 0
export default script({
  state: { n: 0, book: new Map() },
  start() { const page = { turns: 0 }; this.state.book.set("a", page).set("b", page) },
  update() {
    this.state.n += step; fresh++
    this.state.book.get("a").turns++
    const same = this.state.book.get("a") === this.state.book.get("b")
    this.entity.transform.position = [this.state.n, fresh, same ? this.state.book.get("b").turns : -1]
    if (this.state.n === 5) game.send("hello", 1)
  },
  ui() { return ui.text("turn " + this.state.n) },
}))js");
    load("bob", "export default script({ state: { n: 0 }, update() { this.entity.transform.position = [++this.state.n, 0, 0] } })");
    // What cannot be kept: a function in the state. It begins anew, and holds up nobody's snapshot.
    load("eve", "export default script({ state: { n: 0 }, start() { this.state.f = () => 1 }, update() { this.entity.transform.position = [++this.state.n, 0, 0] } })");
    REQUIRE(ok(run.call("author.area", R"({"author":"ann","area":[0.5,0,0.5,0.5]})")));
    REQUIRE(ok(run.call("author.off", R"({"author":"bob"})")));
    const auto place = [&](const std::string& path, int axis) {
        const Json reply = run.call("scene.query", R"({"ids":[")" + path + R"("],"fields":["Transform.position"],"world":"running"})");
        INFO(write_json(reply));
        REQUIRE(ok(reply));
        return num(reply, "result.entities.0.components.Transform.position." + std::to_string(axis));
    };
    for (int i = 0; i < 400 && place("/ann", 0) < 150; ++i) pause(20);
    CHECK(run.said("a function cannot be saved") == 0);  // a snapshot reads nothing of theirs
    REQUIRE(ok(run.call("game.save", R"({"slot":"evening"})")));
    CHECK(run.said("a function cannot be saved") == 1);
    pause(1500);
    CHECK(run.said("a function cannot be saved") == 1);
    const double bob = place("/bob", 0), before = place("/ann", 0);
    REQUIRE(before >= 150);
    CHECK(run.moves() == 1);
    static_cast<void>(run.ask("game.call", R"({"name":"boom"})"));
    CHECK(run.engine->wait() == 86);
    // Started by the guard it would go on without them; started by somebody, it has them again.
    run.start({"--scene", "main.scene"});
    REQUIRE(ok(run.call("game.recover")));
    for (int i = 0; i < 400 && place("/ann", 1) < 5; ++i) pause(20);
    INFO(run.log());
    // Read anew, so `fresh` is small; what it kept at the last saved game is not, and it is still one object. No message was sent twice.
    CHECK(place("/ann", 1) >= 5);
    CHECK(place("/ann", 1) < place("/ann", 0) - 50);
    CHECK(place("/ann", 2) == place("/ann", 0));
    CHECK(run.moves() == 1);
    // Who was off still is, and stands where they stood.
    CHECK(place("/bob", 0) == bob);
    const Json all = run.call("author.status");
    INFO(write_json(all));
    CHECK(write_json(at(all, "result.authors.0.off")) == "false");
    CHECK(num(all, "result.authors.0.errors") == 0);
    CHECK(write_json(at(all, "result.authors.1.off")) == "true");
    CHECK(num(all, "result.authors.2.errors") == 0);
    CHECK(place("/eve", 0) < place("/ann", 0) - 50);
    CHECK(write_json(run.call("ui.tree")).contains("SCRIPT BY"));
    run.stop();
}

TEST_CASE("guard: a game that has crashed goes on without others' scripts, and has them back when it is started anew") {
    Run run;
    run.take_in_others();
    run.start({"--scene", "main.scene", "--play", "--guard"});
    run.load("ann", "");
    run.two_moves();
    REQUIRE(ok(run.call("game.save", R"({"slot":"evening"})")));
    const double saved = run.place("/ann");
    REQUIRE(saved > 10);
    pause(2500);  // two snapshots after it: the second crash goes back to the one before the last
    // The crash is the game's own fault here, and they are left out all the same.
    static_cast<void>(run.ask("game.call", R"({"name":"boom"})"));
    run.wait_for("Scripts by other players are off until the game is started anew.");
    run.wait_for("It goes on");
    INFO(run.log());
    CHECK(run.moves() == 2);
    CHECK_FALSE(write_json(run.call("ui.tree")).contains("Scripts by other players"));  // it is the guard's, not the game's
    const double ann = run.place("/ann");
    REQUIRE(ann > 20);
    CHECK(write_json(run.call("author.status", R"({"author":"ann"})")).contains("until the game is started anew"));
    CHECK_FALSE(ok(run.call("author.off", R"({"author":"ann","off":false})")));
    run.load("eve", "game.send('now')");  // taken, and heard by nobody
    pause(2500);                          // two snapshots of this run
    CHECK(run.place("/ann") == ann);
    CHECK(run.place("/eve") == 0);
    CHECK(run.said("It goes on") == 1);
    // Another crash: still without them, and said again, as it is another run.
    static_cast<void>(run.ask("game.call", R"({"name":"boom"})"));
    run.wait_for("It goes on", 2);
    CHECK(run.said("Scripts by other players are off until the game is started anew.") == 2);
    const double stays = run.place("/ann");  // of the snapshot before that one: it was the same trouble
    CHECK(stays > 0);
    CHECK(stays <= ann);
    pause(2500);
    CHECK(run.place("/ann") == stays);
    run.stop();
    run.start({"--scene", "main.scene"});
    REQUIRE(ok(run.call("game.recover")));
    // It goes on from the last saved game, and does not begin at 0.
    double back = run.place("/ann");
    for (int i = 0; i < 100 && back == stays; ++i) pause(5), back = run.place("/ann");
    CHECK(back > saved - 5);
    pause(300);
    CHECK(run.place("/ann") > back);
    run.stop();
}

TEST_CASE("guard: a script that brings the game down from every snapshot does so once") {
    Run run;
    run.take_in_others();
    run.start({"--scene", "main.scene", "--play", "--guard"});
    run.two_moves();
    run.load("eve", "if (this.state.n > 80) game.send('now')");
    run.wait_for("Scripts by other players are off");
    pause(3000);
    INFO(run.log());
    CHECK(run.said("[guard] The game crashed in write_to_a_bad_address (game/game.cpp:5)") == 1);
    CHECK(run.said("It goes on") == 1);
    CHECK(run.said("without what its C++ kept") == 0);
    CHECK(run.moves() == 2);
    run.stop();
}

TEST_CASE("guard: where nobody else has scripts, nothing is said of them") {
    Run run;
    run.take_in_others();
    run.start({"--scene", "main.scene", "--play", "--guard"});
    run.two_moves();
    static_cast<void>(run.ask("game.call", R"({"name":"boom"})"));
    run.wait_for("It goes on");
    CHECK(run.moves() == 2);
    CHECK(run.said("Scripts by other players") == 0);
    run.stop();
}

TEST_CASE("guard: a click on the notice closes it and is no click of the game's; elsewhere the game has its clicks") {
    Run run;
    run.start({"--empty", "--play", "--guard"});
    run.two_moves();
    static_cast<void>(run.ask("game.call", R"({"name":"vanish"})"));
    run.wait_for("Restored from");
    const auto presses = [&] {
        const Json answer = run.function("presses");
        REQUIRE_MESSAGE(at(answer, "ok").as_bool(), write_json(answer));
        return static_cast<int>(at(answer, "result.value").as_number().value_or(-1));
    };
    const auto click = [&](double y) {
        for (const char* buttons : {R"(["left"])", "[]"}) {
            const Json answer = run.call("sim.input", std::format(R"({{"pointer":{{"at":[0.5,{}],"buttons":{}}},"ticks":2}})", y, buttons));
            REQUIRE_MESSAGE(at(answer, "ok").as_bool(), write_json(answer));
            pause(300);  // the run is playing: its ticks come by the clock
        }
    };
    REQUIRE(at(run.call("game.cursor", R"({"free":true})"), "ok").as_bool());
    const int before = presses();
    click(0.5);  // the middle of the picture: the game's, with the notice up
    CHECK(presses() == before + 1);
    click(0.05);  // on the notice
    CHECK(presses() == before + 1);
    click(0.05);  // it is gone
    CHECK(presses() == before + 2);
    // The record holds what the game saw: of the two clicks up there only the one that was its own.
    const Json recording = run.call("sim.recording");
    int up_there = 0;
    for (const Json& one : *at(recording, "result.runs").as_array()) {
        const std::string pointer = one.find("pointer") ? write_json(*one.find("pointer")) : std::string();
        if (pointer.contains("0.05") && pointer.contains("left")) ++up_there;
    }
    CHECK_MESSAGE(up_there == 1, write_json(recording));
    run.stop();
}

TEST_CASE("guard: the closing snapshot is taken on another thread than scripts ran on, and one that fails is tried again") {
    TempDir dir;
    write(dir.path / "scripts" / "a.ts", "export default script({ state: { n: 0 }, update() { this.state.n += Math.random() } })\n");
    set_environment("AETHER_TEST_FAIL_SNAPSHOT", nullptr);
    std::vector<std::string> said;
    std::optional<aether::nexus::Engine> engine;
    const auto told = [&](const char* what) { return std::ranges::count_if(said, [&](const std::string& s) { return s.contains(what); }); };
    const auto call = [&](const char* command, const char* args) {
        const Json reply = engine->handle(0, Json(Json::Object{{"id", 0}, {"cmd", command}, {"args", J(args)}}));
        REQUIRE_MESSAGE(ok(reply), write_json(reply));
    };
    // A window has a thread of its own for the engine, and closes it on the main one.
    auto thread = aether::platform::DeepThread::start(std::size_t{8} << 20, [&] {
        engine.emplace(aether::nexus::EngineOptions{.project = dir.path, .snapshots = true, .snapshot_every = 3600});
        engine->log().set_sink([&](const aether::LogRecord& r) { said.push_back(r.message); });
        call("entity.create", R"({"path":"/a","set":{"Transform":{},"Script":{"file":"scripts/a.ts"}}})");
        call("sim.play", "{}");
        set_environment("AETHER_TEST_FAIL_SNAPSHOT", "1");
        // Ticks as a server runs them: the first snapshot is due at once and fails, and is taken at the next tick, long before
        // the next one is due.
        for (int i = 0; i < 20; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            engine->advance(std::chrono::steady_clock::now());
        }
    });
    REQUIRE(thread);
    thread->join();
    std::string all;
    for (const std::string& line : said)
        if (line.contains("snapshot")) all += line + "\n";
    INFO(all);
    CHECK(told("it is tried once more") == 1);
    engine->shutdown();
    set_environment("AETHER_TEST_FAIL_SNAPSHOT", nullptr);
    CHECK(told("no snapshot") == 1);
    int ticked = 0, closing = 0;
    REQUIRE(std::filesystem::exists(dir.path / ".aether" / "guard"));
    for (const auto& entry : std::filesystem::directory_iterator(dir.path / ".aether" / "guard")) {
        const std::string name = entry.path().filename().string();
        ticked += name.ends_with("-t.save");
        closing += name.ends_with("-q.save");
    }
    all.clear();  // the closing one's too: a failure says why
    for (const std::string& line : said)
        if (line.contains("snapshot")) all += line + "\n";
    INFO(all);
    CHECK(ticked == 1);
    CHECK(closing == 1);
    engine->log().set_sink({});
}

#ifdef __APPLE__
TEST_CASE("a game built with the address sanitizer that used later ends as it should") {
    TempDir p;
    write(p.path / "game" / "build.json", R"({"sanitize":"address"})");
    write(p.path / "game" / "game.cpp", R"cpp(
#include <aether/game.h>
AETHER_GAME(game) {
    game.on_tick([&game, asked = false](float) mutable {
        if (!asked) game.later(2, [] { return 1; }, [](int) { aether::log("the work is done"); });
        asked = true;
    });
}
)cpp");
    // As the page on C++ games says to start it. From a shell: the sanitizer's runtime has to be there as the program starts.
    const std::string at = p.path.string(), engine = "'" + std::string(AETHER_EXE) + "'", socket = " --socket '" + at + "/s'";
    write(p.path / "go.sh", "export AETHER_USER_FOLDER='" + at + "/user'\n"
          "runtime=$(xcrun clang++ -print-resource-dir)/lib/darwin/libclang_rt.asan_osx_dynamic.dylib\n"
          "[ -f \"$runtime\" ] || exit 0\n"
          "DYLD_INSERT_LIBRARIES=$runtime " + engine + " run --headless --empty --trust-code --project '" + at + "'" + socket + " > '" + at + "/log' 2>&1 &\n"
          "started=$!\n"
          "for i in $(seq 1200); do " + engine + " call game.status" + socket + " > /dev/null 2>&1 && break; sleep 0.1; done\n"
          + engine + " call sim.play" + socket + " > /dev/null 2>&1\n"
          "for i in $(seq 600); do grep -q 'the work is done' '" + at + "/log' && break; sleep 0.1; done\n"
          "kill -TERM $started\n"
          "wait $started\n"
          "echo \"ended with $?\" >> '" + at + "/log'\n");
    REQUIRE(std::system(("/bin/sh '" + at + "/go.sh'").c_str()) == 0);
    std::ifstream in(p.path / "log");
    const std::string log{std::istreambuf_iterator<char>(in), {}};
    if (log.empty()) return test::skip("no address sanitizer runtime with this compiler");
    CHECK_MESSAGE(log.contains("the work is done"), log);
    CHECK_MESSAGE(log.contains("ended with 0"), log);
}
#endif

TEST_CASE("guard: a snapshot is a copy of its tick, and no tick waits for its writer") {
    const auto run = [](const char* slow, bool change) {
        TempDir dir;
        write(dir.path / "scripts" / "a.ts", "export default script({ state: { n: 0 }, update() { this.state.n += Math.random() } })\n");
        set_environment("AETHER_TEST_SLOW_SNAPSHOT", slow);
        std::string file;
        double longest = 0;
        std::size_t meanwhile = 0;
        {
            aether::nexus::Engine engine(aether::nexus::EngineOptions{.project = dir.path, .snapshots = true, .snapshot_every = 0.05});
            const auto call = [&](const char* command, const std::string& args) {
                const Json reply = engine.handle(0, Json(Json::Object{{"id", 0}, {"cmd", command}, {"args", J(args)}}));
                REQUIRE_MESSAGE(ok(reply), write_json(reply));
            };
            call("entity.create", R"({"path":"/a","set":{"Transform":{},"Script":{"file":"scripts/a.ts"}}})");
            for (int i = 0; i < 40; ++i)
                call("entity.create", R"({"path":"/c)" + std::to_string(i) + R"(","set":{"Transform":{"position":[)" + std::to_string(2 * i) + R"(,3,0]},"Collider":{},"RigidBody":{}}})");
            call("sim.play", "{}");
            const fs::path folder = dir.path / ".aether" / "guard";
            const auto files = [&] {
                std::vector<fs::path> out;
                std::error_code none;
                for (fs::directory_iterator it(folder, none), end; !none && it != end; it.increment(none))
                    if (it->path().extension() == ".save") out.push_back(it->path());
                std::ranges::sort(out);
                return out;
            };
            const auto tick = [&] {
                const auto before = std::chrono::steady_clock::now();
                engine.advance(before);
                longest = std::max(longest, std::chrono::duration<double>(std::chrono::steady_clock::now() - before).count());
            };
            // The first is due at once. What follows runs while its writer waits: the bodies fall, the script counts, things go.
            // Until the first tick has run, which waits for the script to be compiled: the snapshot is of that tick. A body
            // that falls tells.
            const auto fell = [&] {
                const Json reply = engine.handle(0, Json(Json::Object{{"id", 0}, {"cmd", "sim.motion"}, {"args", J(R"({"entity":"/c0"})")}}));
                const Json* result = reply.find("result");
                const Json* velocity = result ? result->find("velocity") : nullptr;
                return velocity && velocity->as_array() && (*velocity->as_array())[1].as_number().value_or(0) < 0;
            };
            for (int i = 0; i < 4000 && !fell(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(6));
                tick();
            }
            REQUIRE(fell());
            longest = 0;  // the first ticks make the bodies and the first copy: what is asked here is about those after
            if (change) {
                call("entity.destroy", R"({"entity":"/c7"})");
                call("entity.set", R"({"entity":"/c8","set":{"Transform":{"position":[0,90,0]}}})");
                for (int i = 0; i < 10; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    tick();
                }
                meanwhile = files().size();
            }
            for (int i = 0; i < 1500 && files().empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            REQUIRE_FALSE(files().empty());
            std::ifstream in(files().front(), std::ios::binary);
            file.assign(std::istreambuf_iterator<char>(in), {});
        }
        set_environment("AETHER_TEST_SLOW_SNAPSHOT", nullptr);
        return std::tuple(file, longest, meanwhile);
    };
    const auto [plain, quick, none] = run(nullptr, false);
    const auto [copied, longest, meanwhile] = run("600", true);
    CHECK(plain.size() > 4000);
    CHECK(copied == plain);
    CHECK(meanwhile == 0);  // ten ticks, each of them one at which the next was due, and not a second writer
    CHECK(longest < 0.3);
}

TEST_CASE("guard: a snapshot that fails on the thread that writes it is tried once more") {
    TempDir dir;
    set_environment("AETHER_TEST_FAIL_SNAPSHOT", "writing");
    std::vector<std::string> said;
    {
        aether::nexus::Engine engine(aether::nexus::EngineOptions{.project = dir.path, .snapshots = true, .snapshot_every = 3600});
        engine.log().set_sink([&](const aether::LogRecord& r) { said.push_back(r.message); });
        const auto call = [&](const char* command, const char* args) {
            const Json reply = engine.handle(0, Json(Json::Object{{"id", 0}, {"cmd", command}, {"args", J(args)}}));
            REQUIRE_MESSAGE(ok(reply), write_json(reply));
        };
        call("entity.create", R"({"path":"/a","set":{"Transform":{}}})");
        call("sim.play", "{}");
        const auto written = [&] {
            std::error_code none;
            int n = 0;
            for (fs::directory_iterator it(dir.path / ".aether" / "guard", none), end; !none && it != end; it.increment(none)) n += it->path().extension() == ".save";
            return n;
        };
        // Until it is there, and a few ticks more in which no second one may follow.
        for (int i = 0, after = 0; i < 500 && after < 10; ++i, after += written() > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            engine.advance(std::chrono::steady_clock::now());
        }
        CHECK(std::ranges::count_if(said, [](const std::string& s) { return s.contains("it is tried once more"); }) == 1);
        CHECK(std::ranges::count_if(said, [](const std::string& s) { return s.contains("no snapshot"); }) == 1);
        // Taken at the tick after, long before the next one is due.
        std::string everything;
        for (const std::string& line : said) everything += line + "\n";
        INFO(everything);
        CHECK(written() == 1);
    }
    set_environment("AETHER_TEST_FAIL_SNAPSHOT", nullptr);
}
