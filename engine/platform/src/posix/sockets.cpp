#include "aether/platform/sockets.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <format>
#include <string>
#include <vector>

namespace aether::platform {
namespace {

bool address_of(const std::filesystem::path& path, sockaddr_un& address) {
    address.sun_family = AF_UNIX;
    if (path.native().size() > max_socket_path()) {
        errno = ENAMETOOLONG;
        return false;
    }
    std::memcpy(address.sun_path, path.c_str(), path.native().size() + 1);
    return true;
}

// Neither handed on to programs we start, nor ending us with a signal when the other end is gone.
void prepare(int fd) {
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    const int on = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
}

int failed(int fd) {
    const int code = errno;
    if (fd >= 0) ::close(fd);
    errno = code;
    return -1;
}

}  // namespace

std::size_t max_socket_path() { return sizeof(sockaddr_un::sun_path) - 1; }

std::filesystem::path runtime_directory() { return std::format("/tmp/aether-{}", ::getuid()); }

bool make_private_directory(const std::filesystem::path& directory) { return ::mkdir(directory.c_str(), 0700) == 0 || errno == EEXIST; }

bool is_private_directory(const std::filesystem::path& directory) {
    struct stat info {};
    return ::lstat(directory.c_str(), &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == ::getuid() && (info.st_mode & 077) == 0;
}

int listen_local(const std::filesystem::path& path) {
    sockaddr_un address{};
    if (!address_of(path, address)) return -1;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    prepare(fd);
    ::unlink(path.c_str());
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || ::chmod(path.c_str(), 0600) != 0 ||
        ::listen(fd, 64) != 0) {
        return failed(fd);
    }
    set_waiting(fd, false);
    return fd;
}

int accept_local(int listener) {
    const int fd = ::accept(listener, nullptr, nullptr);
    if (fd < 0) return -1;
    prepare(fd);
    set_waiting(fd, false);
    return fd;
}

int connect_local(const std::filesystem::path& path) {
    sockaddr_un address{};
    if (!address_of(path, address)) return -1;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    prepare(fd);
    return ::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 ? fd : failed(fd);
}

bool join_local(int& a, int& b) {
    int ends[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, ends) != 0) return false;
    for (const int fd : ends) {
        prepare(fd);
        set_waiting(fd, false);
    }
    a = ends[0];
    b = ends[1];
    return true;
}

void set_waiting(int socket, bool waits) {
    const int flags = ::fcntl(socket, F_GETFL);
    ::fcntl(socket, F_SETFL, waits ? flags & ~O_NONBLOCK : flags | O_NONBLOCK);
}

bool is_same_user(int socket) {
    uid_t uid = 0;
    gid_t gid = 0;
    return ::getpeereid(socket, &uid, &gid) == 0 && uid == ::getuid();
}

void close_socket(int socket) {
    if (socket >= 0) ::close(socket);
}

std::ptrdiff_t send_some(int socket, std::string_view bytes) { return ::send(socket, bytes.data(), bytes.size(), MSG_NOSIGNAL); }
std::ptrdiff_t receive_some(int socket, std::span<char> into) { return ::recv(socket, into.data(), into.size(), 0); }

std::ptrdiff_t peek(int socket) {
    char byte = 0;
    return ::recv(socket, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
}

bool again() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
int socket_error() { return errno; }

bool wait_sockets(std::span<Waiting> sockets, int timeout_ms) {
    std::vector<pollfd> entries;
    entries.reserve(sockets.size());
    for (Waiting& each : sockets) {
        each.ready = false;
        entries.push_back({each.socket, static_cast<short>((each.read ? POLLIN : 0) | (each.write ? POLLOUT : 0)), 0});
    }
    if (::poll(entries.data(), static_cast<nfds_t>(entries.size()), timeout_ms) < 0) return errno == EINTR;
    for (std::size_t i = 0; i < entries.size(); ++i) sockets[i].ready = entries[i].revents != 0;
    return true;
}

}  // namespace aether::platform
