// Network play without a network: two engines in one process, joined by the memory carrier.
#include <format>
#include <functional>
#include <fstream>
#include <thread>

#include "aether/net/noise.h"
#include "aether/net/session.h"
#include "harness.h"

using namespace aether;
using namespace aether::nexus;
using namespace test;

namespace {

void write(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

struct Seat {
    TempDir dir;
    std::unique_ptr<Engine> engine;
    std::unique_ptr<Caller> call;

    Seat(const std::shared_ptr<net::Carrier>& carrier, std::string_view script = {}, bool allowed = true, bool lan = false, bool run_lan = false, const std::filesystem::path& identity = {}) {
        if (allowed) write(dir.path / "network.json", lan ? R"({"enabled": true, "lan": true})" : R"({"enabled": true})");
        if (!script.empty()) write(dir.path / "scripts/table.ts", script);
        engine = std::make_unique<Engine>(EngineOptions{.project = dir.path, .open_network = run_lan, .identity = identity});
        engine->set_network(carrier);
        call = std::make_unique<Caller>(*engine);
        if (!script.empty()) REQUIRE_OK((*call)("entity.create", R"({"path":"/table","set":{"Script":{"file":"scripts/table.ts"}}})"));
    }
    std::string code() const { return str((*call)("net.code"), "result.code"); }
    Json join(const Seat& host, const std::string& name = "ann", const std::string& address = "localhost") const {
        return (*call)("net.join", write_json(Json(Json::Object{{"address", address}, {"name", name}, {"code", host.code()}})));
    }
    Json operator()(const std::string& command, const std::string& args = "{}") const { return (*call)(command, args); }
    void step(int ticks = 1) const { REQUIRE_OK((*call)("sim.step", "{\"ticks\":" + std::to_string(ticks) + "}")); }
    // Without `who`, which is another each run.
    std::string peers() const {
        std::string out = write_json(at((*call)("net.peers"), "result"));
        for (std::size_t from = out.find(R"(,"who":")"); from != std::string::npos; from = out.find(R"(,"who":")")) out.erase(from, 41);
        return out;
    }
    // The events that have arrived, as the record has them.
    std::string heard() const { return write_json(at((*call)("sim.recording"), "result.runs")); }
    std::string hash() const { return str((*call)("sim.hash"), "result.all"); }
    double x(const char* path) const {
        const Json found = (*call)("scene.query", std::string(R"({"ids":[")") + path + R"("],"fields":["Transform.position"],"world":"running"})");
        REQUIRE_OK(found);
        return num(found, "result.entities.0.components.Transform.position.0");
    }
};

// Writes down what it hears as the names of entities, which a test can ask for.
constexpr std::string_view kListener = R"(export default script({
  state: { heard: "" },
  on_net(event: NetEvent) {
    const what = typeof event.data === "string" ? event.data
      : event.data ? "bytes" + Array.from(new Uint8Array(event.data)).join(".") : (event.name ?? event.reason ?? "")
    this.state.heard += event.type + ":" + (event.peer ?? 0) + ":" + what + ";"
    if (what === "in the pause") this.entity.transform.position = [what.length, 0, 0]
    console.log(event.type + " " + what)
  },
}))";

std::string said(const Seat& seat) {
    std::string out;
    for (const Json& one : *at(seat("log.query", R"({"category":"script","limit":500})"), "result.records").as_array()) out += str(one, "message") + "\n";
    return out;
}

}  // namespace

TEST_CASE("a game that does not ask for the network gets none") {
    Seat seat(net::memory_carrier(), {}, false);
    seat.step();
    const Json refused = seat("net.host");
    CHECK_FALSE(ok(refused));
    CHECK(str(refused, "error.code") == "permission_denied");
    CHECK_FALSE(ok(seat("net.join", R"({"address":"localhost"})")));
}

TEST_CASE("a host and two players: who is there, text and bytes, in order, and who goes") {
    const auto carrier = net::memory_carrier();
    Seat host(carrier, kListener), one(carrier, kListener), two(carrier);
    CHECK_FALSE(ok(host("net.host")));  // no run yet
    host.step();
    one.step();
    two.step();
    REQUIRE_OK(host("net.host", R"({"name":"gm","players":2})"));
    CHECK_FALSE(ok(host("net.host")));  // once
    host.step();
    REQUIRE_OK(one.join(host, "ann"));
    REQUIRE_OK(two.join(host, "bo"));
    one.step();
    two.step();
    host.step();
    CHECK(host.peers() == R"({"role":"host","me":1,"peers":[{"id":2,"name":"ann"},{"id":3,"name":"bo"}]})");
    CHECK(one.peers() == R"({"role":"player","me":2,"peers":[{"id":1,"name":"gm"}]})");

    for (int i = 0; i < 100; ++i) REQUIRE_OK(one("net.send", std::format(R"({{"data":"m{}"}})", i)));
    REQUIRE_OK(one("net.send", R"({"bytes":"AAEC/w=="})"));
    host.step(12);  // ten short messages of one player a tick
    const std::string log = said(host);
    std::size_t from = 0;
    for (int i = 0; i < 100; ++i) {
        from = log.find(std::format("message m{}\n", i), from);
        REQUIRE(from != std::string::npos);
    }
    CHECK(log.find("message bytes0.1.2.255", from) != std::string::npos);

    CHECK(at(host("net.send", R"({"data":"all"})"), "result.sent").as_bool() == true);
    CHECK(at(host("net.send", R"({"data":"ann only","to":2})"), "result.sent").as_bool() == true);
    CHECK(at(host("net.send", R"({"data":"nobody","to":9})"), "result.sent").as_bool() == false);
    one.step();
    two.step();
    CHECK(said(one).find("message all\nmessage ann only\n") != std::string::npos);
    CHECK(two.heard().find("ann only") == std::string::npos);
    CHECK(two.heard().find("all") != std::string::npos);

    // A full table, then a player who goes, then the host.
    Seat three(carrier);
    three.step();
    REQUIRE_OK(three.join(host, "cy"));
    three.step();
    CHECK(three.heard().find("the table is full") != std::string::npos);
    CHECK(three.peers() == R"({"role":"","me":0,"peers":[]})");
    REQUIRE_OK(two("net.leave"));
    host.step();
    CHECK(said(host).find("leave left") != std::string::npos);
    CHECK(host.peers() == R"({"role":"host","me":1,"peers":[{"id":2,"name":"ann"}]})");
    REQUIRE_OK(host("sim.reset"));
    one.step();
    CHECK(said(one).find("lost the host left") != std::string::npos);
    CHECK(one.peers() == R"({"role":"","me":0,"peers":[]})");
    CHECK(at(one("net.send", R"({"data":"late"})"), "result.sent").as_bool() == false);
}

TEST_CASE("what cannot be had is told as an event, and a message too long is refused") {
    Seat alone(nullptr);
    alone.step();
    REQUIRE_OK(alone("net.host"));
    alone.step();
    CHECK(alone.heard().find("this engine has no network") != std::string::npos);
    Seat nowhere(nullptr);
    nowhere.step();
    REQUIRE_OK(nowhere("net.join", R"({"address":"localhost","code":"ABCD-EFGH-JKLM-NPQR"})"));
    nowhere.step();
    CHECK(nowhere.heard().find("this engine has no network") != std::string::npos);
    const auto carrier = net::memory_carrier();
    Seat host(carrier), other(carrier);
    host.step();
    other.step();
    REQUIRE_OK(other("net.join", R"({"address":"localhost","code":"ABCD-EFGH-JKLM-NPQR"})"));
    other.step();
    CHECK(other.heard().find("there is no table") != std::string::npos);
    REQUIRE_OK(host("net.host"));
    host.step();
    REQUIRE_OK(other("net.host"));
    other.step();
    CHECK(other.heard().find("the port is taken") != std::string::npos);
    CHECK_FALSE(ok(host("net.send", "{\"data\":\"" + std::string(net::kMostMessage + 1, 'a') + "\"}")));
    CHECK_FALSE(ok(host("net.send", R"({"bytes":"not base64!"})")));
}

TEST_CASE("a player who takes nothing in goes, and nothing half arrives") {
    const auto carrier = net::memory_carrier();
    Seat host(carrier), sleeper(carrier);
    host.step();
    sleeper.step();
    REQUIRE_OK(host("net.host"));
    host.step();
    REQUIRE_OK(sleeper.join(host, "z"));
    host.step();
    const std::string big = "{\"data\":\"" + std::string(net::kMostMessage, 'a') + "\"}";
    for (int i = 0; i < 6; ++i) REQUIRE_OK(host("net.send", big));
    host.step();
    CHECK(host.heard().find("too slow") != std::string::npos);
    CHECK(host.peers() == R"({"role":"host","me":1,"peers":[]})");
}

TEST_CASE("the record replays a run without a network, also what arrived while the game was paused") {
    const auto carrier = net::memory_carrier();
    Seat host(carrier, kListener), player(carrier);
    const auto begin = [&] {
        REQUIRE_OK(host("sim.reset"));
        host.step();
        REQUIRE_OK(host("net.host", R"({"name":"gm"})"));
        host.step(2);
    };
    begin();
    player.step();
    REQUIRE_OK(player.join(host));
    host.step(3);
    player.step();  // it can send once it has heard that it joined
    CHECK(at(player("net.send", R"({"data":"before"})"), "result.sent").as_bool() == true);
    host.step(2);
    REQUIRE_OK(host("game.pause", R"({"paused":true})"));
    host.step(3);
    REQUIRE_OK(player("net.send", R"({"data":"in the pause"})"));
    REQUIRE_OK(player("net.send", R"({"bytes":"AAEC/w=="})"));
    host.step(4);
    // The script is not `always: true`, and on_net ran all the same.
    CHECK(said(host).find("message in the pause") != std::string::npos);
    CHECK(host.x("/table") == 12);
    REQUIRE_OK(host("game.pause", R"({"paused":false})"));
    host.step(2);
    const std::string there = host.hash();
    const Json tick = at(host("sim.hash"), "result.tick");
    const Json recording = at(host("sim.recording"), "result.runs");

    // Again with nobody at the other end, and in an engine that has no network at all.
    REQUIRE_OK(player("net.leave"));
    host.engine->set_network(nullptr);
    REQUIRE_OK(host("sim.reset"));
    REQUIRE_OK(host("sim.input", write_json(Json(Json::Object{{"runs", recording}}))));
    host.step();
    REQUIRE_OK(host("net.host", R"({"name":"gm"})"));
    CHECK(at(host("net.send", R"({"data":"into the void"})"), "result.sent").as_bool() == false);
    // The pauses are in the record, as what arrived is.
    host.step(static_cast<int>(tick.as_number().value_or(0)) - 1);
    CHECK(at(host("sim.hash"), "result.tick") == tick);
    CHECK(write_json(at(host("sim.recording"), "result.runs")) == write_json(recording));
    CHECK(host.hash() == there);
    CHECK(host.x("/table") == 12);
}

TEST_CASE("the table outlasts a change of level and a loaded game, not a restart") {
    const auto carrier = net::memory_carrier();
    Seat host(carrier, kListener), player(carrier);
    REQUIRE_OK(host("scene.save", R"({"path":"two.scene"})"));
    REQUIRE_OK(host("scene.save", R"({"path":"main.scene"})"));
    host.step();
    player.step();
    REQUIRE_OK(host("net.host"));
    host.step();
    REQUIRE_OK(player.join(host));
    host.step();
    player.step();
    const std::string table = host.peers();
    REQUIRE_OK(host("game.load_level", R"({"path":"two"})"));
    REQUIRE_OK(player("net.send", R"({"data":"in the second level"})"));
    host.step(2);
    CHECK(host.peers() == table);
    CHECK(said(host).find("message in the second level") != std::string::npos);
    REQUIRE_OK(host("game.save", R"({"slot":"s"})"));
    REQUIRE_OK(host("game.load", R"({"slot":"s"})"));
    CHECK(host.peers() == table);
    REQUIRE_OK(player("net.send", R"({"data":"after the load"})"));
    host.step(2);
    CHECK(said(host).find("message after the load") != std::string::npos);
    REQUIRE_OK(host("game.restart"));
    CHECK(host.peers() == R"({"role":"","me":0,"peers":[]})");
    player.step();
    CHECK(player.heard().find("the host left") != std::string::npos);
}

TEST_CASE("a script hosts, another joins, and bytes go there and back") {
    const auto carrier = net::memory_carrier();
    // The host answers with what it was sent.
    Seat host(carrier, R"(export default script({
  start() { net.host({ name: "gm" }) },
  on_net(event: NetEvent) {
    if (event.type === "message") net.send(event.data!, event.peer)
  },
}))");
    host.step();
    const std::string joiner = R"(export default script({
  state: { got: "" },
  start() { net.join("localhost", { name: "ann", code: "CODE" }) },
  on_net(event: NetEvent) {
    if (event.type === "joined") {
      const bytes = new Uint8Array([9, 0, 1, 2, 255, 9])
      net.send(bytes.subarray(1, 5))
      net.send(bytes.buffer)
      net.send("grüß")
    } else if (event.type === "message") {
      this.state.got += typeof event.data === "string" ? event.data : new Uint8Array(event.data!).join(".") + " "
      if (event.data === "grüß") console.log(this.state.got)
    }
  },
  ui() { return ui.text("at the table: " + net.peers().peers.length) },
}))";
    Seat player(carrier, std::string(joiner).replace(joiner.find("CODE"), 4, host.code()));
    player.step();
    host.step();
    player.step();  // joined: it sends
    host.step();    // the host answers
    player.step();
    CHECK(said(player).find("0.1.2.255 9.0.1.2.255.9 grüß") != std::string::npos);
    CHECK(said(host).empty());
    CHECK(write_json(at(player("ui.tree"), "result")).find("at the table: 1") != std::string::npos);
}

TEST_CASE("two engines over TCP on this machine") {
    // A port that is free now.
    std::uint16_t port = net::tcp_carrier()->host({.code = net::make_room_code()})->port();
    REQUIRE(port != 0);
    Seat host(net::tcp_carrier(), kListener), player(net::tcp_carrier(), kListener);
    for (const Seat* seat : {&host, &player}) write(seat->dir.path / "network.json", std::format(R"({{"enabled": true, "port": {}}})", port));
    host.step();
    player.step();
    REQUIRE_OK(host("net.host", R"({"name":"gm"})"));
    host.step();
    const auto until = [](const Seat& seat, const std::string& what) {
        for (int i = 0; i < 1000; ++i) {
            seat.step();
            if (said(seat).find(what) != std::string::npos) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    };
    REQUIRE_OK(player.join(host));
    REQUIRE(until(player, "joined gm"));
    REQUIRE(until(host, "join ann"));
    REQUIRE_OK(player("net.send", R"({"data":"over the wire"})"));
    CHECK(until(host, "message over the wire"));
    REQUIRE_OK(host("net.send", R"({"bytes":"AAEC/w=="})"));
    CHECK(until(player, "message bytes0.1.2.255"));
    REQUIRE_OK(host("sim.reset"));
    CHECK(until(player, "lost the host left"));
}

namespace {

// Each word a player sends does one thing that can go wrong.
constexpr std::string_view kFragile = R"(export default script({
  state: { heard: "", keep: "", updates: 0 },
  on_net(event: NetEvent) {
    if (event.type === "error") { this.state.heard += "E" + event.peer + ";"; return }
    if (event.type !== "message") return
    const word = event.data as string
    if (word === "throw") JSON.parse("x")
    if (word === "memory") { const all: string[] = []; for (;;) all.push("y".repeat(1000)) }
    if (word === "steps") for (;;) {}
    if (word === "later") this.entity.send("do", "throw")
    if (word === "store") this.state.keep = "x"
    if (word === "stuck") this.state.keep = "stuck"
    if (word === "heavy") for (let k = 0; k < 60000; k++) {}
    this.state.heard += word + event.peer + ";"
  },
  on_message(name: string, data: any) { JSON.parse(data) },
  update() {
    if (this.state.keep === "x") JSON.parse("x")
    if (this.state.keep === "stuck") for (;;) {}
    this.state.updates++
  },
}))";

Json status_of(const Seat& seat) { return at(seat("script.status"), "result.scripts.0"); }

struct Table {
    std::shared_ptr<net::Carrier> carrier = net::memory_carrier();
    Seat host{carrier, kFragile}, one{carrier}, two{carrier};
    Table() {
        host.step();
        one.step();
        two.step();
        REQUIRE_OK(host("net.host"));
        host.step();
        REQUIRE_OK(one.join(host, "ann"));
        REQUIRE_OK(two.join(host, "bo"));
        one.step();
        two.step();
        host.step();
    }
    void say(const Seat& who, const std::string& word) const { REQUIRE_OK(who("net.send", R"({"data":")" + word + "\"}")); }
};

}  // namespace

TEST_CASE("at a table a call that fails is skipped and the script stays on, and the game hears whose message it was") {
    Table t;
    for (const char* word : {"throw", "memory", "steps", "later"}) t.say(t.one, word);
    t.say(t.two, "hello");
    t.host.step(5);
    for (int i = 0; i < 100; ++i) t.say(t.one, "throw");
    t.host.step(8);
    t.say(t.one, "after");
    t.host.step(2);
    // A player also waits out what their calls took beyond the counted steps, here the one that fills the memory: how many
    // ticks that is depends on how busy the computer is, so the test waits for the line and not for a number of ticks.
    for (int i = 0; i < 1000 && said(t.host).find("steps of work in one call") == std::string::npos; ++i) t.host.step();
    CHECK(at(status_of(t.host), "running").as_bool() == true);
    CHECK(str(t.host("script.status"), "result.scripts.0.error").empty());
    CHECK(str(t.host("script.status"), "result.scripts.0.last_error").find("on what player 2 sent") != std::string::npos);
    CHECK(at(status_of(t.host), "resting").is_null());  // a player's message rests nothing
    const std::string log = said(t.host);
    CHECK(log.find("out of memory") == std::string::npos);
    CHECK(log.find("MB of memory") != std::string::npos);
    CHECK(log.find("steps of work in one call") != std::string::npos);
    CHECK(log.find("this call was skipped") != std::string::npos);
}

TEST_CASE("at a table update that keeps failing rests for a second and is tried again; after the table it is off") {
    Table t;
    t.say(t.one, "store");
    t.host.step(70);
    CHECK(at(status_of(t.host), "running").as_bool() == true);
    CHECK(str(t.host("script.status"), "result.scripts.0.resting").starts_with("update rests: "));
    t.host.step(60);  // the second is over, and it is tried again
    CHECK(at(status_of(t.host), "running").as_bool() == true);
    CHECK(at(status_of(t.host), "resting").is_null());
    REQUIRE_OK(t.host("net.leave"));
    t.host.step(2);
    CHECK(at(status_of(t.host), "running").as_bool() == false);
}

TEST_CASE("at a table three calls in a row out of steps rest the call, and the others run") {
    Table t;
    t.say(t.one, "stuck");
    t.host.step(5);
    CHECK(str(t.host("script.status"), "result.scripts.0.resting").starts_with("update rests: "));
    t.say(t.two, "hello");
    t.host.step(2);
    CHECK(at(status_of(t.host), "running").as_bool() == true);
    CHECK(said(t.host).find("this call rests for 1 s") != std::string::npos);
}

TEST_CASE("what a player sends and a script throws does not name the file of the error") {
    constexpr std::string_view thrower = R"(export default script({
  on_net(event: NetEvent) {
    if (event.type === "message") throw JSON.parse(event.data as string)
  },
}))";
    const auto carrier = net::memory_carrier();
    Seat host(carrier, thrower), guest(carrier);
    host.step();
    guest.step();
    REQUIRE_OK(host("net.host", R"({"name":"gm"})"));
    host.step();
    REQUIRE_OK(guest.join(host));
    guest.step();
    host.step();
    REQUIRE_OK(guest("net.send", R"({"data":"{\"stack\":\"zzzz?1:7:7\",\"a\":1}"})"));
    host.step(2);
    const std::string all = write_json(host("log.query", R"({"limit":1000})")) + write_json(host("script.status"));
    CHECK(all.find("zzzz") == std::string::npos);
    CHECK(all.find("scripts/table.ts") != std::string::npos);
}

TEST_CASE("one player's costly messages wait their turn and leave the others' alone") {
    Table t;
    write(t.host.dir.path / "scripts/count.ts", R"(export default script({
  state: { heavy: 0 },
  on_net(event: NetEvent) {
    if (event.data === "heavy") this.entity.transform.position = [++this.state.heavy, 0, 0]
    if (event.data === "mine") console.log("mine after " + this.state.heavy)
  },
}))");
    REQUIRE_OK(t.host("entity.create", R"({"path":"/count","set":{"Script":{"file":"scripts/count.ts"}}})"));
    Table& u = t;
    u.host.step(2);
    for (int i = 0; i < 40; ++i) u.say(u.one, "heavy");
    u.say(u.two, "mine");
    u.host.step(1);
    CHECK(said(u.host).find("mine after 1\n") != std::string::npos);
    CHECK(u.host.x("/count") <= 3);
    // Each of these messages counts more steps than a tick allows a player, so 40 take some 50 ticks at the least. What a
    // slow computer takes beyond the counted steps the player owes too, so how many more depends on the computer.
    for (int i = 0; i < 2000 && u.host.x("/count") < 40; ++i) u.host.step();
    CHECK(u.host.x("/count") == 40);
}

TEST_CASE("the room code is shown in ui() and is nowhere else") {
    const auto carrier = net::memory_carrier();
    Seat host(carrier, R"(export default script({
  state: { tried: "" },
  start() { net.host() },
  update() {
    if (this.state.tried) return
    try { this.state.tried = net.code() } catch (e) { this.state.tried = String(e); console.log(String(e)) }
  },
  ui() { return ui.text("code " + net.code()) },
}))"), player(carrier);
    host.step(2);
    player.step();
    const std::string code = host.code();
    REQUIRE(code.size() == 19);
    CHECK(net::key_of_room_code(code));
    CHECK(write_json(host("ui.tree")).find("code " + code) != std::string::npos);
    CHECK(said(host).find("the room code is for ui() to show") != std::string::npos);
    // A wrong one, and one that is none, are answered without repeating them.
    // A code typed wrong is an outcome like any other, not an error: a script goes on, and a replay, which has dots where the
    // code was, takes the same way.
    const Json none = player("net.join", R"({"address":"localhost","code":"my secret words"})");
    REQUIRE_OK(none);
    CHECK(write_json(none).find("secret") == std::string::npos);
    player.step();
    CHECK(player.heard().find("that is no room code") != std::string::npos);
    CHECK(player.heard().find("secret") == std::string::npos);
    REQUIRE_OK(player("net.join", R"({"address":"localhost","code":"ZZZZ-ZZZZ-ZZZZ-ZZZZ"})"));
    player.step();
    CHECK(player.heard().find("did not let us in") != std::string::npos);
    REQUIRE_OK(player.join(host));
    player.step();
    host.step();
    REQUIRE_OK(host("game.save", R"({"slot":"s"})"));
    host.step();
    const std::string squeezed = code.substr(0, 4) + code.substr(5, 4) + code.substr(10, 4) + code.substr(15);
    const auto absent = [&](const std::string& where, const std::string& text) {
        INFO(where);
        for (const std::string& form : {code, squeezed, std::string("ZZZZ-ZZZZ")}) CHECK(text.find(form) == std::string::npos);
    };
    for (const Seat* seat : {&host, &player}) {
        absent("recording", seat->heard());
        absent("log", write_json((*seat->call)("log.query", R"({"limit":1000})")));
        absent("status", write_json((*seat->call)("script.status")));
        absent("peers", seat->peers());
        absent("state", write_json((*seat->call)("scene.query", R"({"world":"running"})")));
    }
    std::size_t saves = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(host.dir.path)) {
        if (!entry.is_regular_file()) continue;
        std::ifstream in(entry.path(), std::ios::binary);
        absent(entry.path().string(), {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
        saves += entry.path().extension() == ".save";
    }
    CHECK(saves == 1);
    // And not the host's once the table is closed.
    REQUIRE_OK(host("net.leave"));
    CHECK(host.code().empty());
}

TEST_CASE("a script or a tool puts a player out and changes the code, and a message may be as long as the table says") {
    const auto carrier = net::memory_carrier();
    Seat host(carrier, R"(export default script({
  start() { net.host({ max_message_kb: 1 }) },
  on_net(event: NetEvent) {
    if (event.data === "out") { net.drop(event.peer!, "enough"); net.newCode() }
    if (event.data === "after") console.log("heard after")
  },
}))"), one(carrier), two(carrier);
    host.step(2);
    one.step();
    two.step();
    const std::string before = host.code();
    REQUIRE_OK(one.join(host, "ann"));
    REQUIRE_OK(two.join(host, "bo"));
    one.step();
    two.step();
    host.step();
    REQUIRE_OK(one("net.send", R"({"data":"out"})"));
    REQUIRE_OK(one("net.send", R"({"data":"after"})"));
    host.step(3);
    one.step();
    CHECK(said(host).find("heard after") == std::string::npos);  // what still waited of who was put out
    CHECK(said(one).empty());
    CHECK(one.heard().find("enough") != std::string::npos);
    CHECK(host.code() != before);
    CHECK(host.peers().find("ann") == std::string::npos);
    CHECK(at(host("net.drop", R"({"player":99})"), "result.dropped").as_bool() == false);
    REQUIRE_OK(two("net.send", R"({"data":")" + std::string(1025, 'x') + "\"}"));
    host.step(2);
    two.step();
    CHECK(two.heard().find("a message longer than this table takes") != std::string::npos);
    CHECK(host.peers().find("bo") == std::string::npos);
}

TEST_CASE("the sample table: two players see one die and one figure, and a guest who comes back finds them") {
    const std::uint16_t port = net::tcp_carrier()->host({.code = net::make_room_code()})->port();
    REQUIRE(port != 0);
    // Each from a folder of its own, as two copies of the sample are.
    Seat host(net::tcp_carrier(), {}, false), guest(net::tcp_carrier(), {}, false);
    for (Seat* seat : {&host, &guest}) {
        std::filesystem::copy(AETHER_SAMPLES "/table", seat->dir.path, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
        write(seat->dir.path / "network.json", std::format(R"({{"enabled": true, "port": {}}})", port));
        REQUIRE_OK((*seat)("scene.load", R"({"path":"main.scene"})"));
        seat->step(2);
    }
    const Json checked = host("script.check", R"({"file":"scripts/table.ts"})");
    REQUIRE_MESSAGE(at(checked, "result.ok").as_bool() == true, write_json(checked));
    const auto screen = [](const Seat& seat) { return write_json(at(seat("ui.tree"), "result")); };
    const auto step_both = [&] {
        host.step();
        guest.step();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    };
    const auto until = [&](const std::function<bool()>& done) {
        for (int i = 0; i < 1000 && !done(); ++i) step_both();
        return done();
    };
    const auto shows = [&](const Seat& seat, const std::string& what) { return until([&] { return screen(seat).find(what) != std::string::npos; }); };
    const auto press = [&](const Seat& seat, const std::string& name) {
        REQUIRE_OK(seat("ui.press", R"({"name":")" + name + R"("})"));
        step_both();
    };
    // As a player does it: the code into the secret field, and Enter.
    const auto type_code = [&](const std::string& code) {
        REQUIRE(shows(guest, "Or join one"));
        REQUIRE_OK(guest("ui.type", R"({"name":"code","text":")" + code + R"(","submit":true})"));
        step_both();
    };
    const auto join = [&] { type_code(host.code()); };

    press(host, "Host a table");
    CHECK(shows(host, "Whoever has the code is trusted"));
    type_code("a typo");
    REQUIRE(shows(guest, "Not at a table: that is no room code."));
    CHECK(screen(guest).find("typo") == std::string::npos);
    join();
    // The guest first reads that they are at the table; the host's news, which follows at once, replaces that.
    REQUIRE(shows(host, "Guest sat down."));
    REQUIRE(shows(guest, "Guest sat down."));

    press(guest, "Roll");
    REQUIRE(shows(guest, "Guest rolled "));
    REQUIRE(shows(host, "Guest rolled "));
    const auto die = [&](const Seat& seat) {
        const std::string all = screen(seat);
        const std::size_t from = all.find("Die: ");
        return all.substr(from, all.find('"', from) - from);
    };
    CHECK(die(host) == die(guest));
    press(guest, "Right");
    press(host, "Up");
    REQUIRE(until([&] { return guest.x("/figure") == 1 && host.x("/figure") == 1; }));
    REQUIRE(shows(guest, "Host moved up."));

    press(guest, "Leave");
    REQUIRE(shows(host, "The guest left."));
    press(host, "Right");
    CHECK(guest.x("/figure") == 1);
    join();
    REQUIRE(until([&] { return guest.x("/figure") == 2; }));
    CHECK(die(host) == die(guest));
    CHECK(host.peers().find(R"("id":3)") != std::string::npos);  // a new number

    // What a guest makes up moves nothing.
    for (const char* made_up : {"not json", "{\\\"want\\\":\\\"__proto__\\\"}", "null", "{\\\"x\\\":3}"})
        REQUIRE_OK(guest("net.send", std::string(R"({"data":")") + made_up + "\"}"));
    for (int i = 0; i < 20; ++i) step_both();
    CHECK(host.x("/figure") == 2);
    CHECK(said(host).find("Error") == std::string::npos);

    // The code is in neither record; and the guest's run replays, with dots for the code and nobody at the other end.
    const std::string code = host.code();
    for (const Seat* seat : {&host, &guest}) CHECK(write_json((*seat->call)("sim.recording")).find(code) == std::string::npos);
    CHECK(screen(guest).find(code) == std::string::npos);
    const Json recorded = at(guest("sim.recording"), "result.runs");
    const int ticks = static_cast<int>(at(guest("sim.hash"), "result.tick").as_number().value_or(0));
    const std::string there = guest.hash();
    REQUIRE_OK(guest("sim.reset"));
    REQUIRE_OK(guest("sim.input", write_json(Json(Json::Object{{"runs", recorded}}))));
    guest.step(ticks);
    CHECK(guest.x("/figure") == 2);
    CHECK(guest.hash() == there);
}

TEST_CASE("long messages and work that no step counts hold their sender back, and a replay holds them back the same") {
    // Parsing is inside a built-in function: the script counts next to no steps of its own.
    // The "slow" message has to take far more processor time than its steps say, and stay under the script's limit of
    // 250 ms: a call that the clock cuts is cut in this run and maybe not in its replay, and the two then differ. The
    // record does not say so yet. A debug build takes about ten times as long for the same work.
#ifdef NDEBUG
    const std::string repeats = "100";
#else
    const std::string repeats = "10";
#endif
    std::string busy = R"(export default script({
  state: { heard: 0, slow: 0 },
  on_net(event: NetEvent) {
    if (event.type !== "message" || typeof event.data !== "string") return
    if (event.data === "slow") {
      for (let i = 0; i < REPEATS; i++) JSON.parse("[" + "1,".repeat(20000) + "1]")
      this.state.slow += 1
    } else {
      JSON.parse(event.data)
      this.state.heard += 1
    }
    console.log("m")
  },
}))";
    busy.replace(busy.find("REPEATS"), 7, repeats);
    const auto carrier = net::memory_carrier();
    Seat host(carrier, busy), one(carrier), two(carrier), three(carrier), four(carrier);
    for (const Seat* s : {&host, &one, &two, &three, &four}) s->step();
    REQUIRE_OK(host("net.host"));
    host.step();
    for (const Seat* s : {&one, &two, &three, &four}) {
        s->join(host);
        s->step();
    }
    host.step();
    const auto heard = [&] {
        const std::string log = said(host);
        return std::ranges::count(log, '\n');
    };
    const std::string long_one = "[" + std::string(60'000, ' ') + "1]";
    for (const Seat* s : {&one, &two, &three, &four})
        for (int i = 0; i < 6; ++i) REQUIRE_OK((*s)("net.send", write_json(Json(Json::Object{{"data", long_one}}))));
    const auto before = heard();
    host.step();
    CHECK(heard() - before <= 2);  // not all 24
    host.step(60);
    CHECK(heard() - before == 24);

    // Far more time than steps: the player owes it, the record says so, and a replay does the same without a clock.
    for (int i = 0; i < 3; ++i) REQUIRE_OK(one("net.send", R"({"data":"slow"})"));
    host.step(2);
    CHECK(heard() - before == 25);  // one, and then that player waits
    CHECK(host.heard().find(R"("type":"debt")") != std::string::npos);
    host.step(1200);
    CHECK(heard() - before == 27);
    const std::string hash = host.hash();
    const Json record = at(host("sim.recording"), "result");
    Seat again(net::memory_carrier(), busy);
    REQUIRE_OK(again("sim.input", write_json(Json(Json::Object{{"runs", *record.find("runs")}}))));
    again.step(static_cast<int>(num(host("sim.hash"), "result.tick")));
    // Neither run was cut by the clock: without that the two need not be the same.
    for (const Seat* s : {&host, &again}) CHECK(write_json((*s->call)("log.query", R"({"limit":1000})")).find("of processor time") == std::string::npos);
    CHECK(again.hash() == hash);
}

TEST_CASE("what a player makes the scripts send cannot use up the game's own mail") {
    constexpr std::string_view script_of = R"(export default script({
  state: { own: 0, theirs: 0 },
  update() { this.entity.send("own") },
  on_net(event: NetEvent) {
    if (event.type === "message") for (let i = 0; i < 100; i++) this.entity.send("theirs")
  },
  on_message(name: string) {
    if (name === "own") { this.state.own += 1; this.entity.transform.position = [this.state.own, 0, 0] }
    else for (let i = 0; i < 3000; i++) Math.random()
  },
}))";
    const auto carrier = net::memory_carrier();
    Seat host(carrier, script_of), player(carrier);
    host.step();
    player.step();
    REQUIRE_OK(host("net.host"));
    host.step();
    player.join(host);
    player.step();
    host.step();
    const double before = host.x("/table");
    for (int i = 0; i < 100; ++i) REQUIRE_OK(player("net.send", R"({"data":"go"})"));
    host.step(20);
    CHECK(host.x("/table") - before == 20);
}

TEST_CASE("a table is open to other machines only when the game and the run both ask, and the script says where in ui() alone") {
    constexpr std::string_view host_script = R"(export default script({
  state: { tried: "" },
  start() { net.host() },
  update() {
    if (this.state.tried) return
    try { this.state.tried = String(net.addresses()) } catch (e) { this.state.tried = String(e); console.log(String(e)) }
  },
  ui() { return ui.text("open at " + net.addresses().join(" ")) },
}))";
    for (const auto [game, run] : {std::pair{false, false}, {true, false}, {false, true}, {true, true}}) {
        INFO("game " << game << " run " << run);
        const auto carrier = net::memory_carrier();
        Seat host(carrier, host_script, true, game, run);
        host.step(3);
        const bool is_open = game && run;
        CHECK((write_json(host("net.addresses")).find("memory:47800") != std::string::npos) == is_open);
        CHECK((write_json(host("ui.tree")).find("open at memory:47800") != std::string::npos) == is_open);
        CHECK(said(host).find("addresses are for ui() to show") != std::string::npos);
        CHECK(host.heard().find("memory:47800") == std::string::npos);
    }
}

TEST_CASE("the player's key is a file made at the first join, the same every time, and a damaged one is not replaced") {
    const auto carrier = net::memory_carrier();
    Seat host(carrier);
    host.step();
    REQUIRE_OK(host("net.host", R"({"table":"campaign one"})"));
    host.step(2);
    CHECK(host.heard().find(R"("table":"campaign one")") != std::string::npos);
    TempDir keys;
    const std::filesystem::path file = keys.path / "player.key";
    std::string who;
    for (int evening = 0; evening < 2; ++evening) {
        Seat guest(carrier, {}, true, false, false, file);
        CHECK(!std::filesystem::exists(file) == (evening == 0));
        guest.step();
        guest.join(host, "Ann");
        guest.step(2);
        host.step(2);
        const std::string now = write_json(host("net.peers"));
        const auto at = now.find(R"("who":")");
        REQUIRE(at != std::string::npos);
        if (evening == 0) who = now.substr(at + 7, 32);
        CHECK(now.substr(at + 7, 32) == who);
        guest("net.leave");
        guest.step(1);
        host.step(2);
    }
    CHECK(std::filesystem::file_size(file) == 32);
#ifndef _WIN32
    CHECK((std::filesystem::status(file).permissions() & (std::filesystem::perms::group_all | std::filesystem::perms::others_all)) == std::filesystem::perms::none);
#endif
    // Two runs with one key: the second has the seat, and the host hears of no one going or coming.
    Seat first(carrier, {}, true, false, false, file), second(carrier, {}, true, false, false, file);
    first.step();
    second.step();
    first.join(host, "Ann");
    first.step(2);
    host.step(2);
    const std::string before = host.peers();
    second.join(host, "Ann");
    second.step(2);
    first.step(2);
    host.step(2);
    CHECK(host.peers() == before);
    CHECK(host.heard().find(R"("type":"back")") != std::string::npos);
    CHECK(first.heard().find("taken over by another connection") != std::string::npos);
    CHECK(first.peers() == R"({"role":"","me":0,"peers":[]})");
    write(file, "short");
    Seat damaged(carrier, {}, true, false, false, file);
    damaged.step();
    const Json refused = damaged("net.join", write_json(Json(Json::Object{{"address", "localhost"}, {"code", host.code()}})));
    CHECK(write_json(refused).find("damaged") != std::string::npos);
    CHECK(std::filesystem::file_size(file) == 5);
}

TEST_CASE("what the process above says opens the table again as it was") {
    const auto carrier = net::memory_carrier();
    Seat host(carrier);
    host.step();
    const std::string code = net::make_room_code();
    host.engine->told_by_guard({"table 16 65536 41 " + code + " campaign\x1f" "1 - gm"});
    host.step();
    CHECK(host.code() == code);
    CHECK(host.heard().find(R"("table":"campaign 1")") != std::string::npos);
    Seat ann(carrier);
    ann.step();
    REQUIRE_OK(ann.join(host));
    ann.step();
    host.step();
    CHECK(host.peers().find(R"("id":41)") != std::string::npos);
}

TEST_CASE("an address and a code pasted with blanks around them are taken") {
    const auto carrier = net::memory_carrier();
    Seat host(carrier);
    host.step();
    REQUIRE_OK(host("net.host"));
    host.step();
    Seat ann(carrier);
    ann.step();
    REQUIRE_OK(ann("net.join", write_json(Json(Json::Object{{"address", " 127.0.0.1 \r\n"}, {"name", "ann"}, {"code", "  " + host.code() + " \n"}}))));
    ann.step();
    host.step();
    CHECK(host.peers().find(R"("name":"ann")") != std::string::npos);
}

// What a quiet player waits beside players whose every message costs what 15 ms of the processor's time would be billed
// as. The cost is in counted steps, so that the number of ticks is the same on every computer.
TEST_CASE("players whose messages are costly do not make a quiet one wait longer the more of them there are") {
    constexpr std::string_view work = R"(export default script({
  state: { heard: 0 },
  on_net(event: NetEvent) {
    if (event.data === "heavy") { let n = 0; for (let i = 0; i < 440000; i++) n += i; if (n < 0) console.log(n) }
    if (event.data === "mine") this.entity.transform.position = [++this.state.heard, 0, 0]
  },
}))";
    for (const int loud : {1, 3, 8}) {
        const auto carrier = net::memory_carrier();
        Seat host(carrier);
        write(host.dir.path / "scripts/work.ts", work);
        REQUIRE_OK(host("entity.create", R"({"path":"/work","set":{"Script":{"file":"scripts/work.ts"}}})"));
        host.step();
        REQUIRE_OK(host("net.host"));
        host.step();
        std::vector<std::unique_ptr<Seat>> seats;
        for (int i = 0; i <= loud; ++i) {
            seats.push_back(std::make_unique<Seat>(carrier));
            seats.back()->step();
            REQUIRE_OK(seats.back()->join(host, "p" + std::to_string(i)));
            seats.back()->step();
            host.step();
        }
        const auto say = [](const Seat& who, const std::string& word) { REQUIRE_OK(who("net.send", R"({"data":")" + word + "\"}")); };
        for (int i = 0; i < loud; ++i)
            for (int m = 0; m < 60; ++m) say(*seats[static_cast<std::size_t>(i)], "heavy");
        host.step(20);  // until all of them are known for what they are
        // A step is 100 turns of a loop: each of those costs most of what one event of one entity may take, about 10 ms.
        int worst = 0;
        for (int round = 1; round <= 30; ++round) {
            say(*seats.back(), "mine");
            int ticks = 0;
            while (ticks < 200 && host.x("/work") < round) host.step(), ++ticks;
            worst = std::max(worst, ticks);
            host.step(1 + round % 5);  // at another point of the others' turns each time
        }
        MESSAGE(loud << " costly players: the quiet one waits " << worst << " ticks at worst");
        CHECK(worst <= 1);
    }
}

// Every event it hears, in order, so that the run's hash knows the order; "mine<n>" puts the figure at n.
constexpr std::string_view kOrder = R"(export default script({
  state: { heard: "" },
  on_net(event: NetEvent) {
    const what = typeof event.data === "string" ? event.data : ""
    if (what === "heavy") { let n = 0; for (let i = 0; i < 440000; i++) n += i; if (n < 0) console.log(n) }
    this.state.heard = (this.state.heard + event.type[0] + event.peer + what[0] + ";").slice(-4000)
    if (what.startsWith("mine")) this.entity.transform.position = [Number(what.slice(4)), 0, 0]
  },
}))";

TEST_CASE("a costly player does not get back before the quiet ones by saying cheap things in between, or by leaving") {
    constexpr int kLoud = 14, kRounds = 12;
    for (const bool leaves : {false, true}) {
        CAPTURE(leaves);
        const auto carrier = net::memory_carrier();
        Seat host(carrier);
        write(host.dir.path / "scripts/work.ts", kOrder);
        REQUIRE_OK(host("entity.create", R"({"path":"/work","set":{"Script":{"file":"scripts/work.ts"}}})"));
        host.step();
        REQUIRE_OK(host("net.host", R"({"players":16})"));
        host.step();
        std::vector<std::unique_ptr<Seat>> seats;
        for (int i = 0; i <= kLoud; ++i) {
            seats.push_back(std::make_unique<Seat>(carrier));
            seats.back()->step();
            REQUIRE_OK(seats.back()->join(host, "p" + std::to_string(i)));
            seats.back()->step();
            host.step();
        }
        const auto say = [](const Seat& who, const std::string& word) { REQUIRE_OK(who("net.send", R"({"data":")" + word + "\"}")); };
        // One costly message and sixteen cheap ones, over and over; or only costly ones, many of which still wait at the end.
        std::vector<int> said(kLoud);
        const auto feed = [&] {
            for (int i = 0; i < kLoud; ++i)
                for (int m = 0; m < 24; ++m) say(*seats[static_cast<std::size_t>(i)], leaves || said[static_cast<std::size_t>(i)]++ % 17 == 0 ? "heavy" : "cheap");
        };
        for (int warm = 0; warm < (leaves ? 2 : 4); ++warm) feed(), host.step(leaves ? 10 : 5);
        if (leaves) {
            for (int i = 0; i < kLoud; ++i) REQUIRE_OK((*seats[static_cast<std::size_t>(i)])("net.leave"));
        }
        int worst = 0;
        for (int round = 1; round <= kRounds; ++round) {
            if (!leaves && round % 3 == 1) feed();
            say(*seats.back(), "mine" + std::to_string(round));
            int ticks = 0;
            while (ticks < 400 && host.x("/work") < round) host.step(), ++ticks;
            worst = std::max(worst, ticks);
            host.step(1 + round % 5);
        }
        MESSAGE(std::string(leaves ? "they left with much waiting: " : "cheap ones in between: ") << "the quiet one waits " << worst << " ticks at worst");
        CHECK(worst <= 1);
    }
}

// The game takes in what its players write, as they send it: a script whose reading costs much, over and over. What a load
// costs is the author's, and what the whole message took is the player's. Both are measured by the clock, so a replay has to
// take them from the record.
constexpr std::string_view kTakesScripts = R"(export default script({
  state: { mine: 0, taken: 0, refused: 0, again: 0 },
  on_net(event: NetEvent) {
    const what = typeof event.data === "string" ? event.data : ""
    if (what === "mine") this.state.mine++
    else if (what !== "") {
      try { authors.load("p" + event.peer, "/theirs" + event.peer, what); this.state.taken++ }
      catch (e) { this.state.refused++; if (String(e).includes("load again in")) this.state.again++ }
    }
    this.entity.transform.position = [this.state.mine, this.state.taken, this.state.again]
    this.entity.transform.scale = [1 + this.state.refused, 1, 1]
  },
}))";

TEST_CASE("players whose scripts are costly to read, taken in as they send them, keep nobody waiting, and the run repeats") {
    constexpr int kLoud = 3, kRounds = 20;
    const auto world = [](const Seat& seat) {
        write(seat.dir.path / "scripts/work.ts", kTakesScripts);
        REQUIRE_OK(seat("entity.create", R"({"path":"/work","set":{"Script":{"file":"scripts/work.ts"}}})"));
        for (int id = 2; id <= kLoud + 2; ++id) REQUIRE_OK(seat("entity.create", R"({"path":"/theirs)" + std::to_string(id) + R"(","set":{"Transform":{}}})"));
    };
    const auto place = [](const Seat& seat, const std::string& path, const std::string& what) {
        const Json found = seat("scene.query", R"({"ids":[")" + path + R"("],"fields":["Transform.)" + what.substr(0, what.find('.')) + R"("],"world":"running"})");
        REQUIRE_OK(found);
        return num(found, "result.entities.0.components.Transform." + what);
    };
    const auto carrier = net::memory_carrier();
    Seat host(carrier);
    world(host);
    host.step();
    REQUIRE_OK(host("net.host"));
    host.step();
    std::vector<std::unique_ptr<Seat>> seats;
    for (int i = 0; i <= kLoud; ++i) {
        seats.push_back(std::make_unique<Seat>(carrier));
        seats.back()->step();
        REQUIRE_OK(seats.back()->join(host, "p" + std::to_string(i)));
        seats.back()->step();
        host.step();
    }
    int sent = 0;
    const auto feed = [&] {
        for (int i = 0; i < kLoud; ++i)
            for (int m = 0; m < 10; ++m) {
                // Built-in functions, in which nothing counts steps; another text each time, so that none is known already.
                const std::string js = "const a = new Array(40000).fill(1.5); for (let i = 0; i < 2; i++) JSON.stringify(a)\n"
                                       "export default script({ state: { n: 0 }, update() { this.entity.transform.position = [++this.state.n, 0, 0] } }) // " + std::to_string(++sent);
                REQUIRE_OK((*seats[static_cast<std::size_t>(i)])("net.send", write_json(Json(Json::Object{{"data", js}}))));
            }
    };
    feed();
    host.step(10);  // until all of them are known for what they are
    int worst = 0;
    for (int round = 1; round <= kRounds; ++round) {
        if (round % 4 == 1) feed();
        REQUIRE_OK((*seats.back())("net.send", R"({"data":"mine"})"));
        int ticks = 0;
        while (ticks < 200 && host.x("/work") < round) host.step(), ++ticks;
        worst = std::max(worst, ticks);
        host.step(1 + round % 5);
    }
    const auto heard_so_far = [&] { return place(host, "/work", "position.1") + place(host, "/work", "scale.0") - 1; };
    // What was read for them they owe: of ten more scripts of each, most still wait a tick later.
    host.step(30);
    CHECK(heard_so_far() == sent);
    feed();
    host.step();
    CHECK(heard_so_far() < sent - kLoud * 10 / 2);
    const double taken = place(host, "/work", "position.1"), again = place(host, "/work", "position.2"), refused = place(host, "/work", "scale.0") - 1;
    MESSAGE(std::format("{} sent, {} taken, {} refused, {} of them as too soon; the quiet one waits {} ticks at worst", sent, taken, refused, again, worst));
    CHECK(worst <= 1);
    CHECK(taken >= kLoud);
    // Each loud player's script is there and runs.
    for (int id = 2; id < kLoud + 2; ++id) CHECK(place(host, "/theirs" + std::to_string(id), "position.0") > 0);
    const std::string heard = host.heard();
    CHECK(heard.contains(R"("type":"debt")"));

    // With nobody at the other end, in another engine: nothing is measured there, and the same loads are taken and refused.
    const std::string hash = host.hash();
    const Json record = at(host("sim.recording"), "result");
    Seat again_there(net::memory_carrier());
    world(again_there);
    REQUIRE_OK(again_there("sim.input", write_json(Json(Json::Object{{"runs", *record.find("runs")}}))));
    again_there.step();
    REQUIRE_OK(again_there("net.host"));
    again_there.step(static_cast<int>(record.find("tick")->as_number().value_or(0)) - 1);
    CHECK(place(again_there, "/work", "position.1") == taken);
    CHECK(place(again_there, "/work", "position.2") == again);
    CHECK(again_there.hash() == hash);
    CHECK(again_there.heard() == heard);
}

TEST_CASE("a second run in one engine hears its players in the order that its replay does") {
    const auto carrier = net::memory_carrier();
    Seat host(carrier);
    write(host.dir.path / "scripts/work.ts", kOrder);
    REQUIRE_OK(host("entity.create", R"({"path":"/work","set":{"Script":{"file":"scripts/work.ts"}}})"));
    std::vector<std::unique_ptr<Seat>> seats;
    const auto open = [&] {
        host.step();
        REQUIRE_OK(host("net.host"));
        host.step();
        seats.clear();
        for (int i = 0; i < 3; ++i) {
            seats.push_back(std::make_unique<Seat>(carrier));
            seats.back()->step();
            REQUIRE_OK(seats.back()->join(host, "p" + std::to_string(i)));
            seats.back()->step();
        }
        host.step(2);
    };
    open();
    REQUIRE_OK((*seats[1])("net.send", R"({"data":"a"})"));  // the last whose turn it was: the second
    host.step(3);
    for (const auto& s : seats) REQUIRE_OK((*s)("net.leave"));
    host.step(2);
    REQUIRE_OK(host("sim.reset"));
    open();
    for (const auto& s : seats) REQUIRE_OK((*s)("net.send", R"({"data":"b"})"));
    host.step(5);
    const std::string hash = host.hash();
    const Json record = at(host("sim.recording"), "result");
    Seat again(net::memory_carrier());
    write(again.dir.path / "scripts/work.ts", kOrder);
    REQUIRE_OK(again("entity.create", R"({"path":"/work","set":{"Script":{"file":"scripts/work.ts"}}})"));
    REQUIRE_OK(again("sim.input", write_json(Json(Json::Object{{"runs", *record.find("runs")}}))));
    again.step(static_cast<int>(num(host("sim.hash"), "result.tick")));
    CHECK(again.hash() == hash);
}
