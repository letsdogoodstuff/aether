// Drives the real `aether mcp` process. mcp_room_transcript.jsonl is the conversation: each line
// sends one message (or acts as another session, or kills the engine) and states what must come
// back. Expected objects are matched as subsets; arrays must have the same length.

#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cmath>
#include <fstream>

#include "aether/mcp/bridge.h"
#include "aether/nexus/registry.h"
#include "harness.h"
#include "process.h"

using namespace test;
using namespace std::chrono_literals;

namespace {

// Where `expected` is not met, or empty.
std::string mismatch(const Json& expected, const Json& actual, const std::string& path) {
    if (const Json::Object* object = expected.as_object()) {
        for (const auto& [key, value] : *object) {
            const Json* found = actual.find(key);
            if (!found) return path + "." + key + " is missing";
            if (std::string why = mismatch(value, *found, path + "." + key); !why.empty()) return why;
        }
        return {};
    }
    if (const Json::Array* array = expected.as_array()) {
        const Json::Array* other = actual.as_array();
        if (!other || other->size() != array->size()) return path + " has the wrong length";
        for (std::size_t i = 0; i < array->size(); ++i) {
            if (std::string why = mismatch((*array)[i], (*other)[i], path + "[" + std::to_string(i) + "]");
                !why.empty()) {
                return why;
            }
        }
        return {};
    }
    const auto a = expected.as_number(), b = actual.as_number();
    if (a && b ? std::fabs(*a - *b) < 1e-5 : expected == actual) return {};
    return path + " is " + write_json(actual) + ", not " + write_json(expected);
}

std::vector<std::string> bridge_words(const TempDir& dir) {
    return {AETHER_EXE, "mcp", "--empty", "--socket", (dir.path / "s").string(), "--project", dir.path.string(),
            "--session", "builder"};
}

pid_t engine_pid(const TempDir& dir) {
    auto client = Client::connect(dir.path / "s");
    if (!client) return 0;
    Rpc rpc(dir.path / "s");
    return static_cast<pid_t>(num(rpc("status"), "result.pid"));
}

void kill_engine(const TempDir& dir) {
    const pid_t pid = engine_pid(dir);
    if (pid <= 1) return;
    ::kill(pid, SIGKILL);
    for (int i = 0; i < 500 && Client::connect(dir.path / "s"); ++i) std::this_thread::sleep_for(10ms);
}

// Stops the engine the bridge started, however the test ends.
struct EngineGuard {
    const TempDir& dir;
    ~EngineGuard() {
        if (auto client = Client::connect(dir.path / "s")) kill_engine(dir);
    }
};

const std::string kMeta =
    R"("_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}})";

// Builds without a renderer have no aether_capture.
bool can_capture() { return aether::nexus::builtin_registry().find("capture") != nullptr; }

}  // namespace

TEST_CASE("a scripted MCP client builds a room, queries it, conflicts, undoes, and survives a restart") {
    TempDir dir;
    EngineGuard guard{dir};
    Process bridge(bridge_words(dir));
    std::ifstream transcript(AETHER_TRANSCRIPT);
    REQUIRE(transcript);
    std::ofstream actual(AETHER_TRANSCRIPT_OUT);
    std::string line;
    int number = 0, restarts = 0;
    while (std::getline(transcript, line)) {
        ++number;
        const std::string capture_tool = R"({"name":"aether_capture"},)";
        if (const auto at = line.find(capture_tool); at != std::string::npos && !can_capture()) line.erase(at, capture_tool.size());
        const Json step = J(line);
        CAPTURE(number);
        if (step.find("note")) {
            actual << line << "\n";
            continue;
        }
        if (step.find("restart_engine")) {
            const pid_t before = engine_pid(dir);
            kill_engine(dir);
            REQUIRE(before > 1);
            ++restarts;
            actual << line << "\n";
            continue;
        }
        Json got;
        if (const Json* cli = step.find("cli")) {
            std::vector<std::string> words{AETHER_EXE, "call"};
            for (const Json& word : *cli->as_array()) words.push_back(*word.as_string());
            words.insert(words.end(), {"--socket", (dir.path / "s").string()});
            Process other(words);
            std::string text;
            for (std::string part = other.read_line(); !part.empty(); part = other.read_line()) text += part;
            got = J(text);
        } else {
            got = bridge.exchange(write_json(*step.find("send")));
        }
        actual << write_json(got) << "\n";
        const std::string why = mismatch(*step.find("expect"), got, "reply");
        REQUIRE_MESSAGE(why.empty(), why << "\n" << write_json(got).substr(0, 2000));
    }
    CHECK(restarts == 1);
    CHECK(engine_pid(dir) > 1);
    bridge.close_input();
    CHECK(bridge.wait() == 0);
}

TEST_CASE("protocol errors, the legacy handshake, tool errors and cancellation") {
    TempDir dir;
    EngineGuard guard{dir};
    Process bridge(bridge_words(dir));
    CHECK(num(bridge.exchange("{oops"), "error.code") == -32700);
    CHECK(num(bridge.exchange("[1]"), "error.code") == -32600);
    CHECK(num(bridge.exchange(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})"), "error.code") == -32602);
    const Json incomplete = bridge.exchange(
        R"({"jsonrpc":"2.0","id":2,"method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28"}}})");
    CHECK(num(incomplete, "error.code") == -32602);
    const Json old = bridge.exchange(
        R"({"jsonrpc":"2.0","id":3,"method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"1900-01-01"}}})");
    CHECK(num(old, "error.code") == -32022);
    CHECK(str(old, "error.data.supported.0") == "2026-07-28");
    CHECK(num(bridge.exchange(R"({"jsonrpc":"2.0","id":4,"method":"resources/list","params":{)" + kMeta + "}}"),
              "error.code") == -32601);
    CHECK(num(bridge.exchange(R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"aether_teleport",)" +
                              kMeta + "}}"),
              "error.code") == -32602);

    // 2025-11-25 and earlier.
    const Json hello = bridge.exchange(
        R"({"jsonrpc":"2.0","id":6,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"old","version":"1"}}})");
    CHECK(str(hello, "result.protocolVersion") == "2025-06-18");
    CHECK(at(hello, "result.capabilities.tools").as_object());
    bridge.write_line(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    CHECK(at(bridge.exchange(R"({"jsonrpc":"2.0","id":7,"method":"ping"})"), "result").as_object());
    const Json list = bridge.exchange(R"({"jsonrpc":"2.0","id":8,"method":"tools/list"})");
    CHECK(at(list, "result.tools").as_array()->size() == (can_capture() ? 8 : 7));
    CHECK(at(list, "result.resultType").is_null());

    const auto call = [&](int id, const std::string& name, const std::string& arguments) {
        return bridge.exchange(R"({"jsonrpc":"2.0","id":)" + std::to_string(id) +
                               R"(,"method":"tools/call","params":{"name":")" + name + R"(","arguments":)" + arguments +
                               "}}");
    };
    CHECK(str(call(9, "aether_txn", R"({"action":"fly"})"), "result.structuredContent.error.code") == "invalid_value");
    CHECK(str(call(10, "aether_query", R"({"bogus":1})"), "result.structuredContent.error.path") == "bogus");
    CHECK(num(call(11, "aether_sim", R"({"action":"step","ticks":5})"), "result.structuredContent.result.tick") == 5);
    CHECK(str(call(12, "aether_describe", R"({"command":"entity.create"})"),
              "result.structuredContent.result.name") == "entity.create");

    // The engine dies holding a change it has not answered: the client is told, the change is not
    // silently repeated, and the next call works. SIGSTOP makes the moment exact.
    const pid_t engine = engine_pid(dir);
    REQUIRE(engine > 1);
    REQUIRE(::kill(engine, SIGSTOP) == 0);
    bridge.write_line(
        R"({"jsonrpc":"2.0","id":20,"method":"tools/call","params":{"name":"aether_apply","arguments":{"ops":[{"op":"create"}]}}})");
    std::this_thread::sleep_for(500ms);
    REQUIRE(::kill(engine, SIGKILL) == 0);
    const Json lost = J(bridge.read_line());
    CHECK(num(lost, "id") == 20);
    CHECK(at(lost, "result.isError").as_bool().value_or(false));
    CHECK(str(lost, "result.structuredContent.error.message").find("may have been applied") != std::string::npos);
    CHECK_FALSE(at(lost, "result.structuredContent.error.retryable").as_bool().value_or(true));
    CHECK(num(call(21, "aether_status", "{}"), "result.structuredContent.result.scene.entities") == 0);

    // A cancelled request gets no response and changes nothing.
    std::string ops;
    for (int i = 0; i < 30'000; ++i) ops += R"({"op":"create","set":{"Material":{}}},)";
    bridge.write_line(R"({"jsonrpc":"2.0","id":13,"method":"tools/call","params":{"name":"aether_apply","arguments":{"ops":[)" +
                      ops + R"({"op":"create"}]}}})");
    bridge.write_line(R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":13}})");
    const Json after = call(14, "aether_status", "{}");
    CHECK(num(after, "id") == 14);
    CHECK(num(after, "result.structuredContent.result.scene.entities") == 0);
}

TEST_CASE("an engine that dies during the handshake is replaced, not reported") {
    // A process being killed can still take a connection, which then drops.
    TempDir dir;
    EngineGuard guard{dir};
    const std::string path = (dir.path / "s").string();
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    REQUIRE(path.size() < sizeof address.sun_path);
    path.copy(address.sun_path, path.size());
    const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    REQUIRE(::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0);
    REQUIRE(::listen(listener, 4) == 0);
    std::thread dying([&] {
        const int taken = ::accept(listener, nullptr, nullptr);
        ::close(listener);
        ::unlink(path.c_str());
        ::close(taken);
    });
    Process bridge(bridge_words(dir));
    const Json status = bridge.exchange(
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"aether_status","arguments":{},)" + kMeta + "}}");
    dying.join();
    CHECK_MESSAGE(num(status, "result.structuredContent.result.scene.entities") == 0, write_json(status).substr(0, 600));
}

TEST_CASE("the CLI prints generated help and says when there is no engine") {
    TempDir dir;
    const auto run = [](std::vector<std::string> words) {
        Process process(std::move(words));
        std::string text;
        for (std::string part = process.read_line(); !part.empty(); part = process.read_line()) text += part + "\n";
        const int status = process.wait();
        return std::pair{WEXITSTATUS(status), text};
    };
    const auto [code, help] = run({AETHER_EXE, "describe", "entity.reparent"});
    CHECK(code == 0);
    CHECK(help.find("keep <local|world>") != std::string::npos);
    CHECK(run({AETHER_EXE, "call", "status", "--socket", (dir.path / "none").string()}).first == 2);
    CHECK(run({AETHER_EXE, "frobnicate"}).first == 2);
}
