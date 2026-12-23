#include <sys/socket.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <random>

#include "harness.h"

using namespace test;
using namespace std::chrono_literals;

TEST_CASE("the socket is private and only one engine serves it") {
    TestServer server;
    struct stat info {};
    REQUIRE(::stat(server.socket().c_str(), &info) == 0);
    CHECK((info.st_mode & 0777) == 0600);
    Engine other;
    auto second = Server::start(other, {.socket = server.socket()});
    CHECK(!second);
    Rpc rpc = server.connect();
    REQUIRE_OK(rpc("status"));  // the refused second engine did not disturb the first
}

TEST_CASE("many sessions edit at once") {
    TestServer server;
    constexpr int kClients = 8, kEach = 50;
    std::atomic<int> failures = 0;
    std::vector<std::thread> threads;
    for (int c = 0; c < kClients; ++c) {
        threads.emplace_back([&, c] {
            auto client = Client::connect(server.socket());
            if (!client) return void(++failures);
            int id = 0;
            const auto call = [&](const std::string& cmd, const std::string& args, const std::string& txn = {}) {
                std::string request = "{\"id\":" + std::to_string(++id) + ",\"cmd\":\"" + cmd + "\",\"args\":" + args;
                if (!txn.empty()) request += ",\"txn\":\"" + txn + "\"";
                if (!client->send(request + "}")) return std::string();
                auto reply = client->receive(60s);
                return reply ? *reply : std::string();
            };
            for (int i = 0; i < kEach; ++i) {
                const std::string path = "/c" + std::to_string(c) + "/e" + std::to_string(i);
                if (i % 2) {
                    if (call("entity.create", "{\"path\":\"" + path + "\"}").find("\"ok\":true") == std::string::npos) {
                        ++failures;
                    }
                    continue;
                }
                const std::string begun = call("txn.begin", "{}");
                const std::size_t at_txn = begun.find("\"txn\":\"");
                if (at_txn == std::string::npos) {
                    ++failures;
                    continue;
                }
                const std::string txn = begun.substr(at_txn + 7, begun.find('"', at_txn + 7) - at_txn - 7);
                call("entity.create", "{\"path\":\"" + path + "\"}", txn);
                const std::string done = call("txn.commit", "{\"txn\":\"" + txn + "\"}");
                // The first commit creates the group; only that one could collide, and nobody shares it.
                if (done.find("\"ok\":true") == std::string::npos) ++failures;
            }
        });
    }
    for (std::thread& t : threads) t.join();
    CHECK(failures == 0);
    Rpc rpc = server.connect();
    CHECK(num(rpc("status"), "result.scene.entities") == kClients * (kEach + 1));
}

TEST_CASE("disconnecting rolls back open transactions") {
    TestServer server;
    Rpc watcher = server.connect();
    {
        Rpc rpc = server.connect();
        const std::string t = str(rpc("txn.begin"), "result.txn");
        REQUIRE_OK(rpc("entity.create", R"({"path":"/a"})", R"({"txn":")" + t + "\"}"));
        CHECK(at(watcher("status"), "result.open_transactions").as_array()->size() == 1);
    }
    for (int i = 0; i < 100 && !at(watcher("status"), "result.open_transactions").as_array()->empty(); ++i) {
        std::this_thread::sleep_for(10ms);
    }
    CHECK(at(watcher("status"), "result.open_transactions").as_array()->empty());
    CHECK(num(watcher("status"), "result.scene.entities") == 0);
}

TEST_CASE("malformed, oversized and truncated frames") {
    TestServer server({.max_request_bytes = 1 << 16, .stall_timeout = 300ms});
    Rpc rpc = server.connect();
    const auto reply_to = [&](std::string_view payload) {
        REQUIRE(rpc.client.send(payload));
        return rpc.receive();
    };
    CHECK(str(reply_to("{not json"), "error.code") == "invalid_value");
    CHECK(str(reply_to(""), "error.code") == "invalid_value");
    CHECK(str(reply_to("[1,2]"), "error.code") == "invalid_value");
    CHECK(str(reply_to("\xff\xfe"), "error.code") == "invalid_value");
    CHECK(str(reply_to(std::string(500, '[') + std::string(500, ']')), "error.code") == "limit_exceeded");
    CHECK(str(reply_to(R"({"cmd":"status","cmd":"status"})"), "error.code") == "invalid_value");
    CHECK(str(reply_to(R"({"id":{},"cmd":"status"})"), "error.path") == "id");
    REQUIRE_OK(rpc("status"));  // the connection survives bad JSON

    // Oversized: an error, then the connection closes.
    {
        Rpc big = server.connect();
        REQUIRE(big.client.send_raw(std::string("\x7f\xff\xff\xff", 4)));
        CHECK(str(big.receive(), "error.code") == "limit_exceeded");
        CHECK(!big.client.receive(5s));
    }
    // Truncated, then closed.
    {
        Rpc cut = server.connect();
        REQUIRE(cut.client.send_raw(std::string("\x00\x00\x00\x40{\"cmd\"", 10)));
    }
    // Truncated and left open: dropped after the stall timeout, without delaying others.
    {
        Rpc hung = server.connect();
        REQUIRE(hung.client.send_raw(std::string("\x00\x00", 2)));
        const auto start = std::chrono::steady_clock::now();
        REQUIRE_OK(rpc("status"));
        CHECK(std::chrono::steady_clock::now() - start < 2s);
        const auto closed = hung.client.receive(5s);
        REQUIRE(!closed);
        CHECK(closed.error().front().code == ErrorCode::internal);
    }
    REQUIRE_OK(rpc("status"));
}

TEST_CASE("a client that does not read cannot stall the engine") {
    TestServer server({.max_unsent_bytes = 1 << 20, .stall_timeout = 500ms});
    Rpc rpc = server.connect();
    REQUIRE_OK(rpc("scene.apply", R"({"ops":[{"op":"scatter","set":{"Material":{}},"count":2000,
        "area":{"center":[0,0,0],"radius":9},"name":"rock"}]})"));
    Rpc deaf = server.connect();
    for (int i = 0; i < 500; ++i) {
        const std::string request =
            R"({"id":1,"cmd":"scene.query","args":{"limit":200,"fields":["Material","Transform"]}})";
        if (!deaf.client.send(request)) break;
    }
    std::vector<double> waits;
    for (int i = 0; i < 100; ++i) {
        const auto start = std::chrono::steady_clock::now();
        REQUIRE_OK(rpc("status"));
        waits.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    std::ranges::sort(waits);
    MESSAGE("status while another client is not reading: median ", waits[50], " ms, max ", waits.back(), " ms");
    CHECK(waits.back() < 5000);
    // Eventually it is dropped.
    std::this_thread::sleep_for(1500ms);
    CHECK(at(rpc("status"), "result.connected_sessions").as_array()->size() == 1);
}

TEST_CASE("cancel stops a queued or running batch") {
    TestServer server;
    Rpc rpc = server.connect();
    std::string ops = R"({"ops":[)";
    for (int i = 0; i < 20000; ++i) ops += R"({"op":"create","set":{"Material":{}}},)";
    ops += R"({"op":"create"}]})";
    const int batch = rpc.post("scene.apply", ops);
    const int cancel = rpc.post("cancel", R"({"id":)" + std::to_string(batch) + "}");
    bool saw_cancel = false, saw_batch = false;
    for (int i = 0; i < 2; ++i) {
        const Json r = rpc.receive();
        if (num(r, "id") == cancel) saw_cancel = at(r, "result.cancelled").as_bool().value_or(false);
        else if (num(r, "id") == batch) saw_batch = str(r, "error.code") == "cancelled";
    }
    CHECK(saw_cancel);
    CHECK(saw_batch);
    CHECK(num(rpc("status"), "result.scene.entities") == 0);
}

TEST_CASE("client limit") {
    TestServer server({.max_clients = 2});
    Rpc a = server.connect(), b = server.connect();
    REQUIRE_OK(a("status"));
    REQUIRE_OK(b("status"));
    Rpc c = server.connect();
    CHECK(str(c.receive(), "error.code") == "limit_exceeded");
}
