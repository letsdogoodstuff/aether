// One test per defect an independent review found in the command server: stale reads, scopes that
// failed open, the wrong project's engine, reused IDs, unsafe saves, and their like.

#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <chrono>
#include <fstream>
#include <iterator>
#include <optional>

#include "aether/mcp/bridge.h"
#include "aether/nexus/project.h"
#include "harness.h"
#include "process.h"

using namespace test;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void spit(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

// Two sessions on one in-process engine.
struct World2 {
    TempDir dir;
    Engine engine{{.project = dir.path}};
    Caller a{engine, 1}, b{engine, 2};
};

std::string created(const Caller& who, const std::string& path, const std::string& set = "{}") {
    const Json r = who("entity.create", R"({"path":")" + path + R"(","set":)" + set + "}");
    REQUIRE_MESSAGE(ok(r), write_json(r));
    return str(r, "affected." + std::to_string(at(r, "affected").as_array()->size() - 1));
}

std::string begin(const Caller& who) {
    const Json r = who("txn.begin");
    REQUIRE_OK(r);
    return str(r, "result.txn");
}
Json in(const std::string& txn) { return Json(Json::Object{{"txn", txn}}); }
Json send(const Caller& who, const std::string& txn, std::string_view cmd, const std::string& args) {
    return who(cmd, args, write_json(in(txn)));
}

bool warned(const Json& response, std::string_view code) {
    const Json warnings = at(response, "warnings");
    if (!warnings.as_array()) return false;
    for (const Json& w : *warnings.as_array()) {
        if (str(w, "code") == code) return true;
    }
    return false;
}

}  // namespace

TEST_CASE("t1: a commit conflicts whenever a query it made would now answer differently") {
    struct Case {
        const char* name;
        const char* query;   // made inside the transaction
        const char* change;  // made by the other session; T is /in/t, U is /in/u
        const char* target;
    };
    const Case cases[] = {
        {"parent field", R"({"ids":["/in/t"],"fields":["parent"]})", "scene.apply",
         R"({"ops":[{"op":"reparent","entity":"/in/t","parent":"/other"}]})"},
        {"path field", R"({"ids":["/in/t"],"fields":["path"]})", "entity.set", R"({"entity":"/in","set":{"Name":{"value":"moved"}}})"},
        {"world position", R"({"ids":["/in/t"],"fields":["world_position"]})", "entity.set",
         R"({"entity":"/in","set":{"Transform":{"position":[5,0,0]}}})"},
        {"children", R"({"ids":["/in"],"fields":["children"]})", "entity.create", R"({"path":"/in/new"})"},
        {"default has-list", R"({"ids":["/in/t"]})", "entity.set", R"({"entity":"/in/t","set":{"Camera":{}}})"},
        {"name filter gains", R"({"name":"t*"})", "entity.create", R"({"path":"/t2"})"},
        {"path prefix gains", R"({"path_prefix":"/in"})", "entity.create", R"({"path":"/in/new"})"},
        {"with gains", R"({"with":["PointLight"]})", "entity.set", R"({"entity":"/in/u","set":{"PointLight":{}}})"},
        {"where gains", R"({"where":[{"field":"PointLight.lumens","op":"gt","value":10}]})", "entity.create",
         R"({"path":"/bright","set":{"PointLight":{"lumens":99}}})"},
        {"region gains", R"({"region":{"center":[0,0,0],"radius":1}})", "entity.create", R"({"path":"/near"})"},
        {"count only", R"({"path_prefix":"/in","count_only":true})", "entity.create", R"({"path":"/in/new"})"},
        {"asked for something absent", R"({"name":"ghost"})", "entity.create", R"({"path":"/ghost"})"},
    };
    for (const Case& c : cases) {
        CAPTURE(c.name);
        for (const bool interfere : {true, false}) {
            CAPTURE(interfere);
            World2 w;
            created(w.a, "/in");
            created(w.a, "/other");
            created(w.a, "/in/t", R"({"Transform":{"position":[0,0,0]}})");
            created(w.a, "/in/u", R"({"Transform":{"position":[9,0,0]}})");
            created(w.a, "/elsewhere", R"({"Transform":{"position":[50,0,0]}})");
            const std::string txn = begin(w.a);
            REQUIRE_OK(send(w.a, txn, "scene.query", c.query));
            REQUIRE_OK(send(w.a, txn, "entity.create", R"({"path":"/out"})"));
            if (interfere) REQUIRE_OK(w.b(c.change, c.target));
            else REQUIRE_OK(w.b("entity.set", R"({"entity":"/elsewhere","set":{"Camera":{}}})"));
            // The unrelated change must not matter, except to what counts or lists everything.
            const Json commit = w.a("txn.commit", R"({"txn":")" + txn + R"("})");
            CHECK_MESSAGE(ok(commit) == !interfere, write_json(commit));
            if (interfere) {
                CHECK(str(commit, "error.code") == "conflict");
                CHECK(str(commit, "error.hint").find("closed") != std::string::npos);  // t15
                CHECK(at(commit, "error.retryable").as_bool() == false);
            }
        }
    }
}

TEST_CASE("t1: rows past a page's end do not conflict, rows on it do") {
    for (const bool on_page : {true, false}) {
        World2 w;
        const std::string first = created(w.a, "/a"), second = created(w.a, "/b");
        const std::string txn = begin(w.a);
        REQUIRE_OK(send(w.a, txn, "scene.query", R"({"limit":1})"));
        REQUIRE_OK(w.b("entity.set", R"({"entity":")" + (on_page ? first : second) + R"(","set":{"Camera":{}}})"));
        CHECK(ok(w.a("txn.commit", R"({"txn":")" + txn + R"("})")) == !on_page);
    }
}

TEST_CASE("t1: an acknowledged no-op write and a create under a path are held to what they meant") {
    SUBCASE("reparent to the current parent") {
        World2 w;
        created(w.a, "/p");
        created(w.a, "/q");
        const std::string child = created(w.a, "/p/c");
        const std::string txn = begin(w.a);
        REQUIRE_OK(send(w.a, txn, "entity.reparent", R"({"entity":")" + child + R"(","parent":"/p"})"));
        REQUIRE_OK(w.b("entity.reparent", R"({"entity":")" + child + R"(","parent":"/q"})"));
        CHECK_FALSE(ok(w.a("txn.commit", R"({"txn":")" + txn + R"("})")));
    }
    SUBCASE("setting the value already there") {
        World2 w;
        created(w.a, "/e", R"({"Transform":{"position":[1,2,3]}})");
        const std::string txn = begin(w.a);
        REQUIRE_OK(send(w.a, txn, "entity.set", R"({"entity":"/e","set":{"Transform":{"position":[1,2,3]}}})"));
        REQUIRE_OK(w.b("entity.set", R"({"entity":"/e","set":{"Transform":{"position":[4,5,6]}}})"));
        CHECK_FALSE(ok(w.a("txn.commit", R"({"txn":")" + txn + R"("})")));
    }
    SUBCASE("the path now means another entity") {
        World2 w;
        created(w.a, "/v");
        created(w.a, "/v/inn");
        const std::string txn = begin(w.a);
        REQUIRE_OK(send(w.a, txn, "entity.create", R"({"path":"/v/inn/table"})"));
        REQUIRE_OK(w.b("entity.set", R"({"entity":"/v","set":{"Name":{"value":"old"}}})"));
        created(w.b, "/v");
        created(w.b, "/v/inn");
        const Json commit = w.a("txn.commit", R"({"txn":")" + txn + R"("})");
        CHECK_FALSE(ok(commit));
        CHECK(str(commit, "error.code") == "conflict");
    }
    SUBCASE("more queries than are remembered: any change at all conflicts") {
        World2 w;
        created(w.a, "/e");
        const std::string txn = begin(w.a);
        for (int i = 0; i < 70; ++i) {
            REQUIRE_OK(send(w.a, txn, "scene.query", R"({"name":"n)" + std::to_string(i) + R"("})"));
        }
        REQUIRE_OK(send(w.a, txn, "entity.create", "{}"));
        created(w.b, "/unrelated");
        CHECK_FALSE(ok(w.a("txn.commit", R"({"txn":")" + txn + R"("})")));
    }
}

TEST_CASE("t4: entity IDs are never used twice, and others hear that the scene was replaced") {
    TempDir dir;
    std::string old, newest;
    {
        Engine engine({.project = dir.path});
        engine.enable_recovery();
        Caller a{engine, 1}, b{engine, 2};
        REQUIRE_OK(a("session.open", R"({"name":"a"})"));
        REQUIRE_OK(b("session.open", R"({"name":"b"})"));
        old = created(a, "/first");
        REQUIRE_OK(a("scene.save", R"({"path":"one.scene"})"));
        REQUIRE_OK(a("status"));
        REQUIRE_OK(b("scene.new", R"({"discard":true})"));
        const std::string next = created(b, "/second");
        CHECK(next > old);
        const Json stale = a("entity.patch", R"({"entity":")" + old + R"(","patch":{"Name":{"value":"x"}}})");
        CHECK_FALSE(ok(stale));
        CHECK(warned(stale, "scene_replaced"));
        CHECK_FALSE(warned(a("status"), "scene_replaced"));
        CHECK_FALSE(warned(b("status"), "scene_replaced"));
        REQUIRE_OK(b("scene.load", R"({"path":"one","discard":true})"));  // .scene is added back
        newest = created(b, "/third");
        CHECK(newest > next);
        // Destroyed without shutdown(): a crash, with the latest IDs nowhere in any scene file.
    }
    Engine engine({.project = dir.path});
    engine.enable_recovery(/*discard=*/true);
    Caller a{engine, 1};
    CHECK(created(a, "/after") > newest);
}

TEST_CASE("t2: a refused session.open runs nothing, from the CLI or the bridge") {
    TestServer server;
    Rpc owner = server.connect();
    REQUIRE_OK(owner("entity.create", R"({"path":"/castle"})"));
    const std::string socket = server.socket().string();
    const auto cli = [&](std::vector<std::string> extra) {
        std::vector<std::string> words{AETHER_EXE, "call", "entity.destroy", R"({"entity":"/castle"})", "--socket", socket};
        words.insert(words.end(), extra.begin(), extra.end());
        Process p(words);
        p.close_input();
        while (!p.read_line().empty()) {
        }
        return p.wait();
    };
    CHECK(cli({"--session", std::string(129, 'x'), "--scope", "scene.write:/village/**"}) != 0);
    CHECK(num(owner("status"), "result.scene.entities") == 1);

    std::vector<std::string> words{AETHER_EXE, "mcp", "--no-autostart", "--socket", socket, "--project",
                                   server.dir.path.string(), "--scope", "scene.write:/village/**"};
    const std::string call =
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"aether_command","arguments":{"command":"entity.destroy","args":{"entity":"/castle"}},)";
    const auto meta = [](const std::string& client) {
        return R"("_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{},"io.modelcontextprotocol/clientInfo":{"name":")" +
               client + R"(","version":"1"}}}})";
    };
    {
        std::vector<std::string> long_name = words;
        long_name.insert(long_name.end(), {"--session", std::string(129, 'y')});
        Process bridge(long_name);
        const Json r = bridge.exchange(call + meta("review"));
        CHECK(at(r, "result.isError").as_bool() == true);
        CHECK(str(r, "result.structuredContent.error.code") == "permission_denied");
    }
    {
        // A client name whose 64th byte is inside a character: the session opens, still scoped.
        Process bridge(words);
        const Json r = bridge.exchange(call + meta(std::string(63, 'a') + "\xc3\xa9"));
        CHECK(at(r, "result.isError").as_bool() == true);
        CHECK(str(r, "result.structuredContent.error.code") == "permission_denied");
        CHECK(str(r, "result.structuredContent.error.message").find("refused the session") == std::string::npos);
    }
    CHECK(num(owner("status"), "result.scene.entities") == 1);
}

TEST_CASE("t3: each project has its own socket, and a client of another is refused") {
    TempDir one, two;
    CHECK(default_socket_path(one.path) != default_socket_path(two.path));
    CHECK(default_socket_path(one.path) == default_socket_path(one.path.string() + "/"));
    TestServer server;
    Rpc other = server.connect();
    const Json refused = other("session.open", R"({"project":")" + two.path.string() + R"("})");
    CHECK_FALSE(ok(refused));
    CHECK(str(refused, "error.message").find("another project") != std::string::npos);
    Rpc same = server.connect();
    CHECK(ok(same("session.open", R"({"project":")" + server.dir.path.string() + R"("})")));
    Process bridge({AETHER_EXE, "mcp", "--no-autostart", "--socket", server.socket().string(), "--project",
                    two.path.string()});
    const Json r = bridge.exchange(
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"aether_apply","arguments":{"ops":[{"op":"create"}]},"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}}})");
    CHECK(at(r, "result.isError").as_bool() == true);
    CHECK(num(other("status"), "result.scene.entities") == 0);
}

TEST_CASE("t8: scene.save writes only new files and Aether scenes") {
    TempDir dir;
    Engine engine({.project = dir.path});
    engine.enable_recovery();
    Caller a{engine, 1};
    created(a, "/e");
    spit(dir.path / "CMakeLists.txt", "project(x)\n");
    fs::create_directories(dir.path / ".git");
    spit(dir.path / ".git" / "config", "[core]\n");
    spit(dir.path / "notes.scene", "not a scene");
    for (const char* target : {"CMakeLists.txt", ".git/config", ".git/new.scene", ".aether/recovery.scene",
                               ".aether/x", ".hidden.scene", "notes.scene", "notes"}) {
        CAPTURE(target);
        const Json r = a("scene.save", std::string(R"({"path":")") + target + R"("})");
        CHECK_FALSE(ok(r));
        CHECK(str(r, "error.code") == "permission_denied");
    }
    CHECK(slurp(dir.path / "CMakeLists.txt") == "project(x)\n");
    CHECK(slurp(dir.path / ".git" / "config") == "[core]\n");
    REQUIRE_OK(a("scene.save", R"({"path":"levels/main"})"));
    CHECK(fs::exists(dir.path / "levels" / "main.scene"));
    REQUIRE_OK(a("scene.save", R"({"path":"levels/main.scene"})"));  // an existing scene
}

TEST_CASE("t6b: an engine killed between saving and removing the recovery file does not go back") {
    TempDir dir;
    const fs::path recovery = dir.path / ".aether" / "recovery.scene";
    std::string older;
    {
        Engine engine({.project = dir.path});
        engine.enable_recovery();
        Caller a{engine, 1};
        created(a, "/old");
        engine.shutdown();  // writes the recovery file
        older = slurp(recovery);
        REQUIRE_FALSE(older.empty());
    }
    {
        Engine engine({.project = dir.path});
        engine.enable_recovery();
        Caller a{engine, 1};
        created(a, "/newer");
        REQUIRE_OK(a("scene.save", R"({"path":"main.scene"})"));
        CHECK_FALSE(fs::exists(recovery));
    }
    spit(recovery, older);  // as if the save's removal never happened
    {
        Engine engine({.project = dir.path});
        engine.enable_recovery();
        Caller a{engine, 1};
        CHECK(num(a("status"), "result.scene.entities") == 0);
        CHECK_FALSE(fs::exists(recovery));
    }
    // But if the save never reached the file, the older work is still the best there is.
    fs::remove(dir.path / "main.scene");
    spit(recovery, older);
    Engine engine({.project = dir.path});
    engine.enable_recovery();
    Caller a{engine, 1};
    CHECK(num(a("status"), "result.scene.entities") == 1);
}

TEST_CASE("t16: symbolic links in .aether are not followed") {
    for (const char* name : {"running", "recovery.scene", "lock", "state"}) {
        CAPTURE(name);
        TempDir dir, outside;
        spit(outside.path / "victim", "precious");
        fs::create_directories(dir.path / ".aether");
        fs::create_symlink(outside.path / "victim", dir.path / ".aether" / name);
        Engine engine({.project = dir.path});
        engine.enable_recovery();
        Caller a{engine, 1};
        created(a, "/e");
        engine.shutdown();
        CHECK(slurp(outside.path / "victim") == "precious");
        CHECK(at(a("status"), "result.recovery.enabled").as_bool() == false);
    }
}

TEST_CASE("t5: a retry under the same request key is answered, not repeated") {
    World2 w;
    const char* ops = R"({"ops":[{"op":"create"}]})";
    const Json first = w.a("scene.apply", ops, R"({"request_key":"k1"})");
    REQUIRE_OK(first);
    const Json again = w.a("scene.apply", ops, R"({"request_key":"k1"})");
    REQUIRE_OK(again);
    CHECK(at(again, "replayed").as_bool() == true);
    CHECK(at(again, "affected") == at(first, "affected"));
    CHECK(num(w.a("status"), "result.scene.entities") == 1);
    CHECK_FALSE(ok(w.a("scene.apply", R"({"ops":[]})", R"({"request_key":"k1"})")));
    // A commit whose answer was lost, asked again after its transaction has closed.
    const std::string txn = begin(w.a);
    REQUIRE_OK(send(w.a, txn, "entity.create", "{}"));
    const std::string commit = R"({"txn":")" + txn + R"("})";
    REQUIRE_OK(w.a("txn.commit", commit, R"({"request_key":"k2"})"));
    REQUIRE_OK(w.a("txn.commit", commit, R"({"request_key":"k2"})"));
    CHECK(num(w.a("status"), "result.scene.entities") == 2);
}

TEST_CASE("run --play --mode starts a running game in that mode; a mode that is none is refused") {
    TempDir dir;
    const std::filesystem::path socket = dir.path / "s";
    Process engine({AETHER_EXE, "run", "--headless", "--empty", "--play", "--mode", "radiance", "--mute", "--project", dir.path.string(), "--socket", socket.string()});
    const auto ask = [&](const char* command) {
        for (int i = 0; i < 500 && !std::filesystem::exists(socket); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        Process call({AETHER_EXE, "call", command, "--socket", socket.string()});
        std::string all;
        for (std::string line = call.read_line(); !line.empty(); line = call.read_line()) all += line + "\n";
        return J(all);
    };
    const Json first = ask("audio.state");
    CHECK(at(first, "result.paused") == Json(false));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(num(ask("audio.state"), "result.tick") > num(first, "result.tick"));
    CHECK(str(ask("render.settings"), "result.mode") == "radiance");
    Process wrong({AETHER_EXE, "run", "--headless", "--mode", "pretty", "--project", dir.path.string()});
    const int ended = wrong.wait();
    CHECK(WEXITSTATUS(ended) == 2);
}

TEST_CASE("t5: a stalled engine neither hangs the bridge nor invites a second copy") {
    TempDir dir;
    const fs::path socket = dir.path / "s";
    Process engine({AETHER_EXE, "run", "--headless", "--empty", "--project", dir.path.string(), "--socket", socket.string()});
    for (int i = 0; i < 1000 && !Client::connect(socket); ++i) std::this_thread::sleep_for(10ms);

    int to[2], from[2];
    REQUIRE(::pipe(to) == 0);
    REQUIRE(::pipe(from) == 0);
    std::thread bridge([&] {
        mcp::run_bridge({.socket = socket, .project = dir.path, .session = "s", .call_timeout = 500ms}, to[0], from[1]);
        ::close(from[1]);
    });
    std::string buffer;
    const auto say = [&](const std::string& line) {
        const std::string text = line + "\n";
        for (std::size_t sent = 0; sent < text.size();) {
            const ssize_t n = ::write(to[1], text.data() + sent, text.size() - sent);
            REQUIRE(n > 0);
            sent += static_cast<std::size_t>(n);
        }
    };
    const auto hear = [&] {
        for (;;) {
            if (const auto end = buffer.find('\n'); end != std::string::npos) {
                const Json out = J(buffer.substr(0, end));
                buffer.erase(0, end + 1);
                return out;
            }
            char chunk[4096];
            const ssize_t n = ::read(from[0], chunk, sizeof(chunk));
            REQUIRE(n > 0);
            buffer.append(chunk, static_cast<std::size_t>(n));
        }
    };
    const std::string meta =
        R"("_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}})";
    const auto call = [&](int id, const std::string& tool, const std::string& args) {
        say(R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + R"(,"method":"tools/call","params":{"name":")" + tool +
            R"(","arguments":)" + args + "," + meta + "}}");
    };
    call(1, "aether_status", "{}");
    CHECK(at(hear(), "result.isError").as_bool() == false);

    REQUIRE(::kill(engine.pid, SIGSTOP) == 0);
    call(2, "aether_apply", R"({"ops":[{"op":"create"}]})");
    const Json late = hear();
    CHECK(at(late, "result.structuredContent.error.retryable").as_bool() == false);
    const std::string message = str(late, "result.structuredContent.error.message");
    CHECK(message.find("may have been applied") != std::string::npos);
    const auto quoted = message.find("request_key \"") + 13;
    const std::string key = message.substr(quoted, message.find('"', quoted) - quoted);
    ::kill(engine.pid, SIGCONT);
    call(3, "aether_apply", R"({"ops":[{"op":"create"}],"request_key":")" + key + R"("})");
    // Whichever of the two the engine runs first, there is one entity.
    CHECK(at(hear(), "result.isError").as_bool() == false);
    call(4, "aether_status", "{}");
    CHECK(num(hear(), "result.structuredContent.result.scene.entities") == 1);

    // A request too big for the socket's buffer, to an engine that is not reading.
    REQUIRE(::kill(engine.pid, SIGSTOP) == 0);
    std::string ops;
    for (int i = 0; i < 40'000; ++i) ops += R"({"op":"create","set":{"Material":{}}},)";
    call(5, "aether_apply", R"({"ops":[)" + ops + R"({"op":"create"}]})");
    const Json refused = hear();
    CHECK(str(refused, "result.structuredContent.error.code") == "timeout");
    CHECK(str(refused, "result.structuredContent.error.message").find("nothing was applied") != std::string::npos);
    ::kill(engine.pid, SIGCONT);
    ::close(to[1]);
    bridge.join();
    ::close(to[0]);
    ::close(from[0]);
}

TEST_CASE("t9: every new spell of failed writes is announced") {
    TempDir dir;
    Engine engine({.project = dir.path});
    engine.enable_recovery();
    Caller a{engine, 1};
    auto now = std::chrono::steady_clock::now();
    const auto settle = [&](bool until_problem) {
        for (int i = 0; i < 2000; ++i) {
            engine.advance(now += 10s);
            std::this_thread::sleep_for(5ms);
            const Json status = a("status", "{}", R"({"session":"watch"})");
            const bool problem = !str(status, "result.recovery.problem").empty();
            const bool pending = at(status, "result.recovery.unsaved_changes_pending").as_bool().value_or(false);
            if (until_problem ? problem : !problem && !pending) return;
        }
        FAIL("recovery did not reach the expected state");
    };
    const fs::path store = dir.path / ".aether";
    int announced = 0;
    for (int episode = 0; episode < 2; ++episode) {
        REQUIRE(::chmod(store.c_str(), 0500) == 0);
        created(a, "/e" + std::to_string(episode));
        settle(true);
        announced += warned(a("status"), "recovery_problem");
        CHECK_FALSE(warned(a("status"), "recovery_problem"));
        REQUIRE(::chmod(store.c_str(), 0700) == 0);
        settle(false);
    }
    CHECK(announced == 2);
}

TEST_CASE("t13: protocol points") {
    TestServer server;
    Process bridge({AETHER_EXE, "mcp", "--no-autostart", "--socket", server.socket().string(), "--project",
                    server.dir.path.string()});
    const Json fractional = bridge.exchange(R"({"jsonrpc":"2.0","id":1.5,"method":"tools/list"})");
    CHECK(num(fractional, "error.code") == -32600);
    REQUIRE(bridge.exchange(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{}}})")
                .find("result"));
    CHECK(bridge.exchange(R"({"jsonrpc":"2.0","id":2,"method":"ping","params":{"_meta":{"progressToken":7}}})").find("result"));
    const Json batch = bridge.exchange(
        R"([{"jsonrpc":"2.0","id":"b1","method":"ping"},{"jsonrpc":"2.0","method":"notifications/initialized"},{"jsonrpc":"2.0","id":"b2","method":"tools/list"}])");
    REQUIRE(batch.as_array());
    CHECK(batch.as_array()->size() == 2);
    const Json unreadable = bridge.exchange("nonsense");
    CHECK(unreadable.find("id"));  // the version-specific shapes are below
}

TEST_CASE("t16: a request of very many values is refused before it is built") {
    TestServer server;
    Rpc rpc = server.connect();
    std::string values = R"({"id":1,"cmd":"status","args":{"x":[)";
    for (int i = 0; i < (1 << 22); ++i) values += "1,";
    values += "1]}}";
    REQUIRE(rpc.client.send(values));
    const Json reply = rpc.receive();
    CHECK_FALSE(ok(reply));
    CHECK(str(reply, "error.code") == "limit_exceeded");
}

TEST_CASE("one engine holds a project, whatever leads to it, and a killed one does not keep it") {
    TempDir dir, links;
    const fs::path alias = links.path / "alias";
    fs::create_directory_symlink(dir.path, alias);
    const auto run = [&](const fs::path& project, const std::string& socket) {
        return std::vector<std::string>{AETHER_EXE, "run", "--headless", "--empty", "--project", project.string(),
                                        "--socket", (links.path / socket).string()};
    };
    const auto listening = [&](const std::string& socket) {
        for (int i = 0; i < 1000; ++i) {
            if (Client::connect(links.path / socket)) return true;
            std::this_thread::sleep_for(10ms);
        }
        return false;
    };
    Process first(run(dir.path, "one"));
    REQUIRE(listening("one"));
    for (const fs::path& project : {dir.path, alias}) {
        Process second(run(project, "two"));
        const int status = second.wait();
        CHECK(WIFEXITED(status));
        CHECK(WEXITSTATUS(status) == 3);
        CHECK_FALSE(Client::connect(links.path / "two"));
    }
    const auto holder = project_holder(alias);
    REQUIRE(holder);
    CHECK(holder->pid == first.pid);
    CHECK(holder->socket == (links.path / "one").string());
    {
        // A bridge pointed elsewhere says who has it, and does not wait out its start timeout.
        Process bridge({AETHER_EXE, "mcp", "--empty", "--project", alias.string(), "--socket", (links.path / "two").string()});
        const Json r = bridge.exchange(
            R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"aether_status","arguments":{},"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}}})");
        CHECK(at(r, "result.isError").as_bool() == true);
        CHECK(str(r, "result.structuredContent.error.message").find("another engine") != std::string::npos);
    }
    {
        // An engine in this process, refused the project, cannot save over the holder's files.
        Engine engine({.project = alias});
        engine.enable_recovery();
        Caller a{engine, 1};
        created(a, "/e");
        const Json saved = a("scene.save", R"({"path":"main"})");
        CHECK_FALSE(ok(saved));
        CHECK(str(saved, "error.code") == "conflict");
        CHECK_FALSE(fs::exists(dir.path / "main.scene"));
    }
    ::kill(first.pid, SIGKILL);
    first.wait();
    CHECK_FALSE(project_holder(dir.path));
    Process next(run(alias, "two"));
    CHECK(listening("two"));
}

TEST_CASE("scene.save does not overwrite what something else changed") {
    TempDir dir;
    const fs::path file = dir.path / "main.scene";
    std::string theirs;
    const auto change = [&] {
        theirs = slurp(file) + "\n";  // still a scene, not the bytes this engine wrote
        spit(file, theirs);
    };
    {
        Engine engine({.project = dir.path});
        engine.enable_recovery();
        Caller a{engine, 1};
        created(a, "/e");
        REQUIRE_OK(a("scene.save", R"({"path":"main"})"));
        REQUIRE_OK(a("scene.save"));
        change();
        const Json refused = a("scene.save");
        CHECK_FALSE(ok(refused));
        CHECK(str(refused, "error.code") == "conflict");
        CHECK(str(refused, "error.hint").find("overwrite") != std::string::npos);
        CHECK(slurp(file) == theirs);
        REQUIRE_OK(a("scene.save", R"({"overwrite":true})"));
        CHECK(slurp(file) != theirs);
        REQUIRE_OK(a("scene.load", R"({"path":"main"})"));
        change();
        CHECK_FALSE(ok(a("scene.save")));
        // Unsaved work survives a restart, and so does the knowledge of what it was loaded from.
        REQUIRE_OK(a("scene.load", R"({"path":"main"})"));
        created(a, "/unsaved");
        engine.shutdown();
    }
    change();
    Engine engine({.project = dir.path});
    engine.enable_recovery();
    Caller a{engine, 1};
    CHECK_FALSE(ok(a("scene.save")));
    CHECK(slurp(file) == theirs);
    fs::remove(file);
    CHECK(ok(a("scene.save")));  // nothing there to lose
}

TEST_CASE("a session limited to part of the scene cannot take what is others'") {
    World2 w;
    created(w.a, "/village");
    REQUIRE_OK(w.a("session.open", R"({"name":"owner"})"));
    REQUIRE_OK(w.b("session.open", R"({"name":"narrow","scopes":["scene.write:/village/**"]})"));
    REQUIRE_OK(w.a("snapshot.create", R"({"name":"keep"})"));
    CHECK(str(w.b("snapshot.delete", R"({"name":"keep"})"), "error.code") == "permission_denied");
    // Taking the owner's name is not enough.
    Caller impostor{w.engine, 3};
    REQUIRE_OK(impostor("session.open", R"({"name":"owner","scopes":["scene.write:/village/**"]})"));
    CHECK_FALSE(ok(impostor("snapshot.delete", R"({"name":"keep"})")));
    REQUIRE_OK(w.b("snapshot.create", R"({"name":"mine"})"));
    REQUIRE_OK(w.b("snapshot.delete", R"({"name":"mine"})"));
    int kept = 0;
    while (ok(w.b("snapshot.create", R"({"name":"n)" + std::to_string(kept) + R"("})"))) ++kept;
    CHECK(kept == 8);
    CHECK(ok(w.a("snapshot.delete", R"({"name":"n0"})")));

    int mine = 0;
    while (ok(w.b("txn.begin"))) ++mine;
    CHECK(mine == 4);
    int theirs = 0;
    for (std::uint64_t connection = 10; connection < 16; ++connection) {
        Caller another{w.engine, connection};
        REQUIRE_OK(another("session.open", R"({"name":"n)" + std::to_string(connection) +
                                               R"(","scopes":["scene.write:/village/**"]})"));
        while (ok(another("txn.begin"))) ++theirs;
    }
    CHECK(mine + theirs == 8);
    int owners = 0;
    while (ok(w.a("txn.begin"))) ++owners;
    CHECK(owners == 8);
}

TEST_CASE("a parse error follows the negotiated revision's schema") {
    TestServer server;
    for (const std::string version : {"2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25"}) {
        CAPTURE(version);
        Process bridge({AETHER_EXE, "mcp", "--no-autostart", "--socket", server.socket().string()});
        REQUIRE(bridge.exchange(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":")" + version +
                                R"(","capabilities":{}}})")
                    .find("result"));
        const Json reply = bridge.exchange("nonsense");
        CHECK(num(reply, "error.code") == -32700);
        // Before 2025-11-25 `id` is required and a string or number; from then on it may be left out.
        if (version == "2025-11-25") CHECK_FALSE(reply.find("id"));
        else CHECK((reply.find("id") && reply.find("id")->as_string()));
    }
}
