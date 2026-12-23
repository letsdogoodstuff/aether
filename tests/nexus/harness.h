#pragma once

#include <stdlib.h>  // mkdtemp
#include <unistd.h>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include <doctest/doctest.h>

#include "aether/core/json.h"
#include "aether/nexus/engine.h"
#include "aether/nexus/protocol.h"
#include "aether/nexus/server.h"

namespace test {

using namespace aether;
using namespace aether::nexus;

// Short, because socket paths are limited to about 100 bytes.
struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::string pattern = "/tmp/aether-test-XXXXXX";
        REQUIRE(::mkdtemp(pattern.data()));
        path = std::filesystem::canonical(pattern);
    }
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

inline Json J(std::string_view text) {
    auto parsed = parse_json(text, {.max_bytes = kMaxResponseBytes});
    REQUIRE_MESSAGE(parsed, std::string(text.substr(0, 200)));
    return std::move(*parsed);
}

// "a.b.0.c" lookup; a null Json if absent.
inline Json at(const Json& value, std::string_view path) {
    const Json* current = &value;
    while (!path.empty()) {
        const std::size_t end = std::min(path.find('.'), path.size());
        const std::string_view key = path.substr(0, end);
        path.remove_prefix(std::min(end + 1, path.size()));
        if (const Json::Array* array = current->as_array()) {
            const std::size_t i = static_cast<std::size_t>(std::atoi(std::string(key).c_str()));
            if (i >= array->size()) return Json();
            current = &(*array)[i];
        } else {
            current = current->find(key);
            if (!current) return Json();
        }
    }
    return *current;
}
inline std::string str(const Json& value, std::string_view path) {
    const Json v = at(value, path);
    return v.as_string() ? *v.as_string() : std::string();
}
inline double num(const Json& value, std::string_view path) { return at(value, path).as_number().value_or(-1e300); }
inline bool ok(const Json& response) { return at(response, "ok").as_bool().value_or(false); }

inline Json envelope(std::string_view cmd, std::string_view args, std::string_view extra = "{}") {
    Json out = J(extra);
    out.set("cmd", cmd).set("args", J(args));
    return out;
}

// In-process caller.
struct Caller {
    Engine& engine;
    std::uint64_t connection = 1;
    Json operator()(std::string_view cmd, std::string_view args = "{}", std::string_view extra = "{}") const {
        return engine.handle(connection, envelope(cmd, args, extra));
    }
};

#define REQUIRE_OK(response)                                  \
    do {                                                      \
        const ::aether::Json r_ = (response);                 \
        REQUIRE_MESSAGE(test::ok(r_), ::aether::write_json(r_)); \
    } while (false)

// Socket client that speaks the protocol.
struct Rpc {
    Client client;
    int next = 1;
    explicit Rpc(const std::filesystem::path& socket) : client(connect(socket)) {}
    static Client connect(const std::filesystem::path& socket) {
        auto client = Client::connect(socket);
        REQUIRE(client);
        return std::move(*client);
    }
    Json receive() {
        auto frame = client.receive(std::chrono::seconds(60));
        REQUIRE_MESSAGE(frame, frame.error().front().message);
        return J(*frame);
    }
    int post(std::string_view cmd, std::string_view args = "{}", std::string_view extra = "{}") {
        Json request = envelope(cmd, args, extra);
        request.set("id", next);
        REQUIRE(client.send(write_json(request)));
        return next++;
    }
    Json operator()(std::string_view cmd, std::string_view args = "{}", std::string_view extra = "{}") {
        post(cmd, args, extra);
        return receive();
    }
};

struct TestServer {
    TempDir dir;
    std::unique_ptr<Engine> engine;
    std::unique_ptr<Server> server;
    std::thread thread;

    explicit TestServer(ServerOptions options = {}, EngineOptions engine_options = {}) {
        engine_options.project = dir.path;
        engine = std::make_unique<Engine>(engine_options);
        options.socket = dir.path / "s";
        auto started = Server::start(*engine, options);
        REQUIRE_MESSAGE(started, started.error().front().message);
        server = std::move(*started);
        thread = std::thread([this] { server->run(); });
    }
    ~TestServer() {
        server->stop();
        thread.join();
    }
    std::filesystem::path socket() const { return dir.path / "s"; }
    Rpc connect() const { return Rpc(socket()); }
};

}  // namespace test
