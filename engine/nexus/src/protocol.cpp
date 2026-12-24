#include "aether/nexus/protocol.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <system_error>
#include <utility>

#include "aether/platform/sockets.h"

namespace aether::nexus {
namespace {

std::unexpected<Errors> socket_error(std::string_view what, int code) {
    return fail(Error{.code = ErrorCode::internal,
                      .message = std::format("{}: {}", what, std::system_category().message(code)),
                      .retryable = true});
}

// For as long as it exists, the socket does not wait.
struct Nonblocking {
    int socket;
    explicit Nonblocking(int which) : socket(which) {
        if (socket >= 0) platform::set_waiting(socket, false);
    }
    Nonblocking(const Nonblocking&) = delete;
    Nonblocking& operator=(const Nonblocking&) = delete;
    ~Nonblocking() {
        if (socket >= 0) platform::set_waiting(socket, true);
    }
};

}  // namespace

std::string encode_frame(std::string_view payload) {
    const auto size = static_cast<std::uint32_t>(payload.size());
    std::string out;
    out.reserve(kFrameHeaderBytes + payload.size());
    for (const int shift : {24, 16, 8, 0}) out += static_cast<char>((size >> shift) & 0xFFu);
    out += payload;
    return out;
}

Result<std::optional<std::string>> FrameBuffer::next() {
    if (buffered() < kFrameHeaderBytes) return std::optional<std::string>{};
    std::size_t size = 0;
    for (std::size_t i = 0; i < kFrameHeaderBytes; ++i) {
        size = (size << 8) | static_cast<unsigned char>(data_[start_ + i]);
    }
    if (size > max_frame_) {
        return fail(ErrorCode::limit_exceeded,
                    std::format("frame of {} bytes exceeds the limit of {}", size, max_frame_));
    }
    if (buffered() < kFrameHeaderBytes + size) return std::optional<std::string>{};
    std::string frame = data_.substr(start_ + kFrameHeaderBytes, size);
    start_ += kFrameHeaderBytes + size;
    // Compact only once most of the buffer is spent, so many small frames stay linear.
    if (start_ == data_.size()) {
        data_.clear();
        if (data_.capacity() > (std::size_t{1} << 20)) data_.shrink_to_fit();
        start_ = 0;
    } else if (start_ > data_.size() / 2) {
        data_.erase(0, start_);
        start_ = 0;
    }
    return std::optional<std::string>(std::move(frame));
}

std::filesystem::path default_socket_path(const std::filesystem::path& project) {
    if (const char* env = std::getenv("AETHER_SOCKET"); env && *env) return env;
    std::error_code error;
    auto canonical = std::filesystem::weakly_canonical(std::filesystem::absolute(project, error), error).string();
    while (canonical.size() > 1 && (canonical.ends_with('/') || canonical.ends_with(static_cast<char>(std::filesystem::path::preferred_separator)))) canonical.pop_back();
    std::uint64_t hash = 0xcbf29ce484222325u;  // FNV-1a
    for (const char c : canonical) hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3u;
    return platform::runtime_directory() / std::format("{:016x}.sock", hash);
}

Result<void> prepare_socket_directory(const std::filesystem::path& socket) {
    const std::filesystem::path directory = socket.parent_path();
    if (directory.empty()) return {};
    if (!platform::make_private_directory(directory)) return socket_error("cannot create " + directory.string(), platform::socket_error());
    // The default one may be in a place that others share: refuse a directory somebody else made or can enter.
    if (directory == platform::runtime_directory() && !platform::is_private_directory(directory)) {
        return fail(ErrorCode::permission_denied, directory.string() + " must be a directory owned by you that nobody else can enter (mode 0700)");
    }
    return {};
}

Result<Client> Client::connect(const std::filesystem::path& socket) {
    const std::string path = socket.string();
    if (path.size() > platform::max_socket_path()) return fail(ErrorCode::invalid_value, "socket path is too long", path);
    const int fd = platform::connect_local(socket);
    if (fd < 0) return socket_error("cannot connect to the engine at " + path, platform::socket_error());
    Client client(fd);
    // Only talk to an engine run by the same user.
    if (!platform::is_same_user(fd)) return fail(ErrorCode::permission_denied, "the socket belongs to another user", path);
    return client;
}

Client::Client(Client&& other) noexcept : fd_(std::exchange(other.fd_, -1)), buffer_(std::move(other.buffer_)) {}

Client& Client::operator=(Client&& other) noexcept {
    if (this != &other) {
        platform::close_socket(fd_);
        fd_ = std::exchange(other.fd_, -1);
        buffer_ = std::move(other.buffer_);
    }
    return *this;
}

Client::~Client() {
    platform::close_socket(fd_);
}

Result<void> Client::send_raw(std::string_view bytes, std::chrono::milliseconds timeout,
                              const std::function<void()>& waiting) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const bool bounded = timeout.count() >= 0;
    // The socket itself must not block: macOS does so despite MSG_DONTWAIT.
    const Nonblocking nonblocking(bounded ? fd_ : -1);
    while (!bytes.empty()) {
        const std::ptrdiff_t n = platform::send_some(fd_, bytes);
        if (n < 0) {
            if (!platform::again()) return socket_error("cannot send to the engine", platform::socket_error());
            if (!bounded) continue;
            if (std::chrono::steady_clock::now() >= deadline) {
                return fail(Error{.code = ErrorCode::timeout, .message = "the engine is not reading"});
            }
            if (waiting) waiting();
            std::array wait{platform::Waiting{.socket = fd_, .write = true}};
            (void)platform::wait_sockets(wait, 20);
            continue;
        }
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    return {};
}

Result<void> Client::send(std::string_view payload, std::chrono::milliseconds timeout,
                          const std::function<void()>& waiting) {
    if (payload.size() > kMaxRequestBytes) {
        return fail(ErrorCode::limit_exceeded, std::format("request is {} bytes; the limit is {}", payload.size(),
                                                           kMaxRequestBytes));
    }
    return send_raw(encode_frame(payload), timeout, waiting);
}

Result<std::string> Client::receive(std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::array<char, 1 << 16> chunk;
    for (;;) {
        auto frame = buffer_.next();
        if (!frame) return fail(std::move(frame.error()));
        if (*frame) return std::move(**frame);
        int wait = -1;
        if (timeout.count() >= 0) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            wait = static_cast<int>(std::max<std::int64_t>(left.count(), 0));
        }
        std::array entry{platform::Waiting{.socket = fd_, .read = true}};
        if (!platform::wait_sockets(entry, wait)) return socket_error("cannot wait for the engine", platform::socket_error());
        if (!entry[0].ready) {
            if (wait < 0 || std::chrono::steady_clock::now() < deadline) continue;  // a signal came
            return fail(Error{.code = ErrorCode::timeout, .message = "no response from the engine"});
        }
        const std::ptrdiff_t n = platform::receive_some(fd_, chunk);
        if (n < 0 && platform::again()) continue;
        if (n <= 0) {
            return fail(Error{.code = ErrorCode::internal, .message = "the engine closed the connection",
                              .retryable = true});
        }
        buffer_.append({chunk.data(), static_cast<std::size_t>(n)});
    }
}

bool Client::alive() const {
    const std::ptrdiff_t n = platform::peek(fd_);
    return n > 0 || (n < 0 && platform::again());
}

}  // namespace aether::nexus
