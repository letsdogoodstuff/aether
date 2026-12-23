#include "aether/nexus/protocol.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <system_error>
#include <utility>

namespace aether::nexus {
namespace {

std::unexpected<Errors> socket_error(std::string_view what, int code) {
    return fail(Error{.code = ErrorCode::internal,
                      .message = std::format("{}: {}", what, std::system_category().message(code)),
                      .retryable = true});
}

std::string default_directory() { return std::format("/tmp/aether-{}", ::getuid()); }

struct Nonblocking {
    int fd, flags = 0;
    explicit Nonblocking(int socket) : fd(socket) {
        if (fd < 0) return;
        flags = ::fcntl(fd, F_GETFL);
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    Nonblocking(const Nonblocking&) = delete;
    Nonblocking& operator=(const Nonblocking&) = delete;
    ~Nonblocking() {
        if (fd >= 0) ::fcntl(fd, F_SETFL, flags);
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
    while (canonical.size() > 1 && canonical.ends_with('/')) canonical.pop_back();
    std::uint64_t hash = 0xcbf29ce484222325u;  // FNV-1a
    for (const char c : canonical) hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3u;
    return std::format("{}/{:016x}.sock", default_directory(), hash);
}

Result<void> prepare_socket_directory(const std::filesystem::path& socket) {
    const std::string directory = socket.parent_path().string();
    if (directory.empty()) return {};
    if (::mkdir(directory.c_str(), 0700) != 0 && errno != EEXIST) return socket_error("cannot create " + directory, errno);
    if (directory == default_directory()) {
        // /tmp is shared: refuse a directory somebody else made or can enter.
        struct stat info {};
        if (::lstat(directory.c_str(), &info) != 0) return socket_error("cannot stat " + directory, errno);
        if (!S_ISDIR(info.st_mode) || info.st_uid != ::getuid() || (info.st_mode & 077) != 0) {
            return fail(ErrorCode::permission_denied, directory + " must be a directory owned by you with mode 0700");
        }
    }
    return {};
}

Result<Client> Client::connect(const std::filesystem::path& socket) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const std::string path = socket.string();
    if (path.size() >= sizeof(address.sun_path)) return fail(ErrorCode::invalid_value, "socket path is too long", path);
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return socket_error("cannot create a socket", errno);
    Client client(fd);
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    const int on = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        return socket_error("cannot connect to the engine at " + path, errno);
    }
    // Only talk to an engine run by the same user.
    uid_t uid = 0;
    gid_t gid = 0;
    if (::getpeereid(fd, &uid, &gid) != 0 || uid != ::getuid()) {
        return fail(ErrorCode::permission_denied, "the socket belongs to another user", path);
    }
    return client;
}

Client::Client(Client&& other) noexcept : fd_(std::exchange(other.fd_, -1)), buffer_(std::move(other.buffer_)) {}

Client& Client::operator=(Client&& other) noexcept {
    if (this != &other) {
        if (fd_ >= 0) ::close(fd_);
        fd_ = std::exchange(other.fd_, -1);
        buffer_ = std::move(other.buffer_);
    }
    return *this;
}

Client::~Client() {
    if (fd_ >= 0) ::close(fd_);
}

Result<void> Client::send_raw(std::string_view bytes, std::chrono::milliseconds timeout,
                              const std::function<void()>& waiting) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const bool bounded = timeout.count() >= 0;
    // The socket itself must not block: macOS does so despite MSG_DONTWAIT.
    const Nonblocking nonblocking(bounded ? fd_ : -1);
    while (!bytes.empty()) {
        const ssize_t n = ::send(fd_, bytes.data(), bytes.size(), MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (!bounded || (errno != EAGAIN && errno != EWOULDBLOCK)) return socket_error("cannot send to the engine", errno);
            if (std::chrono::steady_clock::now() >= deadline) {
                return fail(Error{.code = ErrorCode::timeout, .message = "the engine is not reading"});
            }
            if (waiting) waiting();
            pollfd entry{fd_, POLLOUT, 0};
            ::poll(&entry, 1, 20);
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
        pollfd entry{fd_, POLLIN, 0};
        const int ready = ::poll(&entry, 1, wait);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) return socket_error("cannot wait for the engine", errno);
        if (ready == 0) return fail(Error{.code = ErrorCode::timeout, .message = "no response from the engine"});
        const ssize_t n = ::recv(fd_, chunk.data(), chunk.size(), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            return fail(Error{.code = ErrorCode::internal, .message = "the engine closed the connection",
                              .retryable = true});
        }
        buffer_.append({chunk.data(), static_cast<std::size_t>(n)});
    }
}

bool Client::alive() const {
    char byte = 0;
    const ssize_t n = ::recv(fd_, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    return n > 0 || (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR));
}

}  // namespace aether::nexus
