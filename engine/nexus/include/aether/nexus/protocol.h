#pragma once

// The client side of the engine socket: a frame is a 4-byte big-endian length followed by that
// many bytes of UTF-8 JSON. Clients (CLI, MCP bridge, Preview) need only this.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "aether/core/error.h"

namespace aether::nexus {

inline constexpr std::size_t kFrameHeaderBytes = 4;
inline constexpr std::size_t kMaxRequestBytes = std::size_t{32} << 20;
inline constexpr std::size_t kMaxResponseBytes = std::size_t{128} << 20;

std::string encode_frame(std::string_view payload);

// Accumulates received bytes and hands out whole frames.
class FrameBuffer {
public:
    explicit FrameBuffer(std::size_t max_frame) : max_frame_(max_frame) {}
    void append(std::string_view bytes) { data_.append(bytes); }
    // The next whole frame, nothing if incomplete, or an error if the announced length is over
    // the limit (the stream cannot be used after that).
    Result<std::optional<std::string>> next();
    std::size_t buffered() const { return data_.size() - start_; }

private:
    std::string data_;
    std::size_t start_ = 0;
    std::size_t max_frame_;
};

// $AETHER_SOCKET, else <platform::runtime_directory()>/<hash of the canonical project directory>.sock, so that each
// project has its own engine.
std::filesystem::path default_socket_path(const std::filesystem::path& project = ".");
// Creates the parent directory, closed to other users, and for the default location checks that it is.
Result<void> prepare_socket_directory(const std::filesystem::path& socket);

// A blocking connection. Not thread-safe.
class Client {
public:
    static Result<Client> connect(const std::filesystem::path& socket);
    Client(Client&& other) noexcept;
    Client& operator=(Client&& other) noexcept;
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    ~Client();

    // With a timeout, gives up (ErrorCode::timeout) if the engine does not take the whole request in
    // time; the connection is then unusable. `waiting` runs while it blocks.
    Result<void> send(std::string_view payload, std::chrono::milliseconds timeout = std::chrono::milliseconds(-1),
                      const std::function<void()>& waiting = {});
    // Unframed, for tests.
    Result<void> send_raw(std::string_view bytes, std::chrono::milliseconds timeout = std::chrono::milliseconds(-1),
                          const std::function<void()>& waiting = {});
    // The next frame, waiting at most `timeout`; negative waits for ever.
    Result<std::string> receive(std::chrono::milliseconds timeout = std::chrono::milliseconds(-1));
    // False once the engine has closed the connection.
    bool alive() const;
    int fd() const { return fd_; }

private:
    explicit Client(int fd) : fd_(fd) {}
    int fd_ = -1;
    FrameBuffer buffer_{kMaxResponseBytes};
};

}  // namespace aether::nexus
