#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>

#include "aether/core/error.h"
#include "aether/nexus/engine.h"
#include "aether/nexus/protocol.h"

namespace aether::nexus {

struct ServerOptions {
    std::filesystem::path socket;  // empty: default_socket_path()
    std::size_t max_clients = 32;
    std::size_t max_request_bytes = kMaxRequestBytes;
    std::size_t max_pending_requests = 64;                    // per client, before it is no longer read
    std::size_t max_pending_bytes = std::size_t{256} << 20;   // requests not yet answered, all clients
    std::size_t max_unsent_bytes = std::size_t{256} << 20;    // per client, before it is dropped
    std::chrono::milliseconds stall_timeout{30'000};          // half a frame, or unread responses
};

// Serves an Engine on a Unix socket (mode 0600). One thread does all socket IO and JSON parsing
// without blocking on any client; run() executes the commands on the caller's thread, between
// ticks.
class Server {
public:
    // Binds and starts listening. Fails if an engine already serves the socket.
    static Result<std::unique_ptr<Server>> start(Engine& engine, ServerOptions options = {});
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // The calling thread becomes the engine's owner. Returns after stop().
    void run();
    // Safe from any thread and from a signal handler.
    void stop();
    const std::filesystem::path& socket() const;

    struct Impl;

private:
    explicit Server(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::nexus
