// Network play without a network: two engines in one process, joined by the memory carrier.
#include <format>
#include <fstream>
#include <thread>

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

    Seat(const std::shared_ptr<net::Carrier>& carrier, std::string_view script = {}, bool allowed = true) {
        if (allowed) write(dir.path / "network.json", R"({"enabled": true})");
        if (!script.empty()) write(dir.path / "scripts/table.ts", script);
        engine = std::make_unique<Engine>(EngineOptions{.project = dir.path});
        engine->set_network(carrier);
        call = std::make_unique<Caller>(*engine);
        if (!script.empty()) REQUIRE_OK((*call)("entity.create", R"({"path":"/table","set":{"Script":{"file":"scripts/table.ts"}}})"));
    }
    Json operator()(const std::string& command, const std::string& args = "{}") const { return (*call)(command, args); }
    void step(int ticks = 1) const { REQUIRE_OK((*call)("sim.step", "{\"ticks\":" + std::to_string(ticks) + "}")); }
    std::string peers() const { return write_json(at((*call)("net.peers"), "result")); }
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
    REQUIRE_OK(one("net.join", R"({"address":"localhost","name":"ann"})"));
    REQUIRE_OK(two("net.join", R"({"address":"localhost","name":"bo"})"));
    one.step();
    two.step();
    host.step();
    CHECK(host.peers() == R"({"role":"host","me":1,"peers":[{"id":2,"name":"ann"},{"id":3,"name":"bo"}]})");
    CHECK(one.peers() == R"({"role":"player","me":2,"peers":[{"id":1,"name":"gm"}]})");

    for (int i = 0; i < 100; ++i) REQUIRE_OK(one("net.send", std::format(R"({{"data":"m{}"}})", i)));
    REQUIRE_OK(one("net.send", R"({"bytes":"AAEC/w=="})"));
    host.step(3);  // 64 events a tick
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
    REQUIRE_OK(three("net.join", R"({"address":"localhost","name":"cy"})"));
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
    const auto carrier = net::memory_carrier();
    Seat host(carrier), other(carrier);
    host.step();
    other.step();
    REQUIRE_OK(other("net.join", R"({"address":"localhost"})"));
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
    REQUIRE_OK(sleeper("net.join", R"({"address":"localhost","name":"z"})"));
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
    REQUIRE_OK(player("net.join", R"({"address":"localhost","name":"ann"})"));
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
    REQUIRE_OK(player("net.join", R"({"address":"localhost","name":"ann"})"));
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
    Seat player(carrier, R"(export default script({
  state: { got: "" },
  start() { net.join("localhost", { name: "ann" }) },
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
}))");
    host.step();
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
    std::uint16_t port = net::tcp_carrier()->host({})->port();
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
    REQUIRE_OK(player("net.join", R"({"address":"localhost","name":"ann"})"));
    REQUIRE(until(player, "joined gm"));
    REQUIRE(until(host, "join ann"));
    REQUIRE_OK(player("net.send", R"({"data":"over the wire"})"));
    CHECK(until(host, "message over the wire"));
    REQUIRE_OK(host("net.send", R"({"bytes":"AAEC/w=="})"));
    CHECK(until(player, "message bytes0.1.2.255"));
    REQUIRE_OK(host("sim.reset"));
    CHECK(until(player, "lost the host left"));
}
