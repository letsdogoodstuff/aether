// Times a 100,000-operation batch and small-command round trips over the socket.
// Usage: nexus_bench (use a release build for figures worth quoting).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "aether/core/json.h"
#include "aether/nexus/protocol.h"
#include "aether/nexus/server.h"
#include "aether/platform/process.h"

using namespace aether;
using Clock = std::chrono::steady_clock;

namespace {

double ms_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::string request_reply(nexus::Client& client, const std::string& request) {
    if (!client.send(request)) std::exit(1);
    auto reply = client.receive();
    if (!reply || reply->find("\"ok\":true") == std::string::npos) {
        std::fprintf(stderr, "failed: %s\n", reply ? reply->substr(0, 500).c_str() : "no reply");
        std::exit(1);
    }
    return std::move(*reply);
}

void round_trips(nexus::Client& client, const char* label, const std::string& request) {
    std::vector<double> times;
    for (int i = 0; i < 2000; ++i) {
        const auto start = Clock::now();
        request_reply(client, request);
        times.push_back(ms_since(start));
    }
    std::ranges::sort(times);
    std::printf("%-40s median %8.3f ms  p99 %8.3f ms\n", label, times[times.size() / 2],
                times[times.size() * 99 / 100]);
}

Json status_of(nexus::Client& client) {
    auto parsed = parse_json(request_reply(client, R"({"id":1,"cmd":"status"})"));
    if (!parsed) std::exit(1);
    return *parsed->find("result")->find("recovery");
}

// What the recovery file costs with 100,000 entities: on the world thread (the snapshot), off it
// (the write), and as seen by a client editing while writes go on.
void recovery_cost(const std::filesystem::path& project) {
    std::filesystem::create_directories(project);
    std::string batch = R"({"id":2,"cmd":"scene.apply","args":{"ops":[)";
    for (int i = 0; i < 100'000; ++i) {
        if (i) batch += ',';
        batch += R"({"op":"create","path":"/g)" + std::to_string(i / 1000) + "/e" + std::to_string(i) +
                 R"(","set":{"Transform":{"position":[1,2,3]},"MeshRenderer":{"mesh":"asset:box"}}})";
    }
    batch += "]}}";
    const std::string patch =
        R"({"id":1,"cmd":"entity.patch","args":{"entity":"/g0/e0","patch":{"Transform":{"position":[1,1,1]}}}})";
    for (const bool recovering : {false, true}) {
        nexus::Engine engine({.project = project});
        auto server = nexus::Server::start(engine, {.socket = project / "s"});
        if (!server) std::exit(1);
        if (recovering) engine.enable_recovery();
        std::thread thread([&] { (*server)->run(); });
        {
            auto client = nexus::Client::connect(project / "s");
            if (!client) std::exit(1);
            request_reply(*client, batch);
            std::this_thread::sleep_for(std::chrono::seconds(3));
            if (recovering) {
                const Json first = status_of(*client);
                std::printf("%-40s %.1f ms\n", "snapshot after 100,000 creates", *first.find("snapshot_ms")->as_number());
            }
            // Six seconds of edits, one every millisecond or so.
            std::vector<double> times;
            const auto until = Clock::now() + std::chrono::seconds(6);
            while (Clock::now() < until) {
                const auto start = Clock::now();
                request_reply(*client, patch);
                times.push_back(ms_since(start));
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            std::ranges::sort(times);
            std::printf("edits for 6 s, recovery %-16s median %8.3f ms  p99 %8.3f ms  max %8.3f ms\n",
                        recovering ? "on" : "off", times[times.size() / 2], times[times.size() * 99 / 100],
                        times.back());
            if (recovering) {
                const Json now = status_of(*client);
                const Json* last = now.find("last_written");
                std::printf("%-40s %.2f ms\n", "snapshot after one edit", *now.find("snapshot_ms")->as_number());
                std::printf("%-40s %.0f ms, %.1f MiB\n", "recovery write (off the world thread)",
                            *last->find("write_ms")->as_number(),
                            static_cast<double>(std::filesystem::file_size(project / ".aether/recovery.scene")) /
                                (1 << 20));
            }
        }
        (*server)->stop();
        thread.join();
    }
    // Destroyed without shutdown, so the next one restores.
    const auto start = Clock::now();
    nexus::Engine engine({.project = project});
    engine.enable_recovery();
    std::printf("%-40s %.0f ms (%zu entities)\n", "restore at start", ms_since(start), engine.authored().size());
}

}  // namespace

int main() {
    const std::filesystem::path dir = std::filesystem::canonical(std::filesystem::temp_directory_path()) / ("aether-bench-" + std::to_string(platform::process_id()));
    if (!std::filesystem::create_directory(dir)) return 1;
    {
        nexus::Engine engine({.project = dir});
        auto server = nexus::Server::start(engine, {.socket = dir / "s"});
        if (!server) return 1;
        std::thread thread([&] { (*server)->run(); });
        {
            auto client = nexus::Client::connect(dir / "s");
            if (!client) return 1;
            const std::string status = R"({"id":1,"cmd":"status"})";
            const std::string create = R"({"id":1,"cmd":"entity.create","args":{}})";
            round_trips(*client, "status round trip", status);
            round_trips(*client, "entity.create round trip (small scene)", create);

            std::string batch = R"({"id":2,"cmd":"scene.apply","args":{"ops":[)";
            for (int i = 0; i < 100'000; ++i) {
                if (i) batch += ',';
                batch += R"({"op":"create","path":"/g)" + std::to_string(i / 1000) + "/e" + std::to_string(i) +
                         R"(","set":{"Transform":{"position":[1,2,3]},"MeshRenderer":{"mesh":"asset:box"}}})";
            }
            batch += "]}}";
            request_reply(*client, R"({"id":3,"cmd":"scene.new","args":{"discard":true}})");
            auto start = Clock::now();
            request_reply(*client, batch);
            std::printf("%-40s %.0f ms (request %.1f MiB, round trip)\n", "scene.apply, 100,000 creates",
                        ms_since(start), static_cast<double>(batch.size()) / (1 << 20));

            std::string patch = R"({"id":4,"cmd":"scene.apply","args":{"ops":[)";
            for (int i = 0; i < 100'000; ++i) {
                if (i) patch += ',';
                patch += R"({"op":"patch","entity":"/g)" + std::to_string(i / 1000) + "/e" + std::to_string(i) +
                         R"(","patch":{"Transform":{"position":[3,2,1]}}})";
            }
            patch += "]}}";
            start = Clock::now();
            request_reply(*client, patch);
            std::printf("%-40s %.0f ms\n", "scene.apply, 100,000 patches", ms_since(start));
            start = Clock::now();
            request_reply(*client, R"({"id":5,"cmd":"txn.undo"})");
            std::printf("%-40s %.0f ms\n", "txn.undo of 100,000 patches", ms_since(start));

            round_trips(*client, "status round trip (101k entities)", status);
            round_trips(*client, "entity.patch round trip (101k entities)",
                        R"({"id":1,"cmd":"entity.patch","args":{"entity":"/g0/e0","patch":{"Transform":{"position":[1,1,1]}}}})");
            start = Clock::now();
            const std::string begun = request_reply(*client, R"({"id":6,"cmd":"txn.begin"})");
            std::printf("%-40s %.1f ms\n", "txn.begin (forks 101k entities)", ms_since(start));
        }
        (*server)->stop();
        thread.join();
    }
    recovery_cost(dir / "recovery");
    std::filesystem::remove_all(dir);
    return 0;
}
