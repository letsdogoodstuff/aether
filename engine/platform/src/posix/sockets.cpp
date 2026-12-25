#include "aether/platform/sockets.h"

#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#if defined(__APPLE__)
#include <netinet/tcp_fsm.h>
#endif
#include <poll.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <format>
#include <iterator>
#include <memory>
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

socklen_t loopback(sockaddr_storage& out, std::uint16_t port, bool six) {
    out = {};
    if (six) {
        auto& a = reinterpret_cast<sockaddr_in6&>(out);
        a.sin6_family = AF_INET6;
        a.sin6_addr = in6addr_loopback;
        a.sin6_port = htons(port);
        return sizeof(a);
    }
    auto& a = reinterpret_cast<sockaddr_in&>(out);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    return sizeof(a);
}

void prepare_tcp(int fd) {
    prepare(fd);
    const int on = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    set_waiting(fd, false);
}

}  // namespace

namespace {

int listen_at(sockaddr_storage address, socklen_t size, std::uint16_t& port, bool six) {
    const int fd = ::socket(address.ss_family, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    prepare(fd);
    // So that a table can be opened again at once. Two listeners at the same address of one port it does not allow; on
    // macOS one at every address and another at the loopback alone it does.
    const int on = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    // IPv4 has a listener of its own.
    if (six) ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof(on));
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), size) != 0 || ::listen(fd, 128) != 0 ||
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size) != 0) {
        return failed(fd);
    }
    port = ntohs(six ? reinterpret_cast<const sockaddr_in6&>(address).sin6_port : reinterpret_cast<const sockaddr_in&>(address).sin_port);
    set_waiting(fd, false);
    return fd;
}

}  // namespace

int listen_loopback(std::uint16_t& port, bool six) {
    sockaddr_storage address{};
    const socklen_t size = loopback(address, port, six);
    return listen_at(address, size, port, six);
}

int listen_open(std::uint16_t& port, bool six) {
    sockaddr_storage address{};
    const socklen_t size = loopback(address, port, six);
    if (six) reinterpret_cast<sockaddr_in6&>(address).sin6_addr = in6addr_any;
    else reinterpret_cast<sockaddr_in&>(address).sin_addr.s_addr = htonl(INADDR_ANY);
    return listen_at(address, size, port, six);
}

int connect_address(const std::string& text, std::uint16_t port) {
    sockaddr_storage address{};
    socklen_t size = 0;
    if (auto& four = reinterpret_cast<sockaddr_in&>(address); ::inet_pton(AF_INET, text.c_str(), &four.sin_addr) == 1) {
        four.sin_family = AF_INET;
        four.sin_port = htons(port);
        size = sizeof(four);
    } else if (auto& six = reinterpret_cast<sockaddr_in6&>(address); ::inet_pton(AF_INET6, text.c_str(), &six.sin6_addr) == 1) {
        six.sin6_family = AF_INET6;
        six.sin6_port = htons(port);
        size = sizeof(six);
    } else {
        return -1;
    }
    const int fd = ::socket(address.ss_family, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    prepare_tcp(fd);
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), size) == 0 || errno == EINPROGRESS) return fd;
    return failed(fd);
}

std::vector<Interface> interfaces() {
    std::vector<Interface> out;
    ifaddrs* all = nullptr;
    if (::getifaddrs(&all) != 0) return out;
    const std::unique_ptr<ifaddrs, decltype(&::freeifaddrs)> owned(all, &::freeifaddrs);
    for (const ifaddrs* one = all; one; one = one->ifa_next) {
        if (!one->ifa_addr || !(one->ifa_flags & IFF_UP) || (one->ifa_flags & IFF_LOOPBACK)) continue;
        char text[INET6_ADDRSTRLEN] = {};
        if (one->ifa_addr->sa_family == AF_INET) {
            const in_addr& a = reinterpret_cast<const sockaddr_in*>(one->ifa_addr)->sin_addr;
            if ((ntohl(a.s_addr) >> 16) != 0xa9fe) ::inet_ntop(AF_INET, &a, text, sizeof(text));
        } else if (one->ifa_addr->sa_family == AF_INET6) {
            const in6_addr& a = reinterpret_cast<const sockaddr_in6*>(one->ifa_addr)->sin6_addr;
            if (!IN6_IS_ADDR_LINKLOCAL(&a)) ::inet_ntop(AF_INET6, &a, text, sizeof(text));
        }
        if (!text[0]) continue;
        const auto found = std::ranges::find(out, std::string_view(one->ifa_name), &Interface::name);
        (found != out.end() ? *found : out.emplace_back(Interface{one->ifa_name, {}})).addresses.emplace_back(text);
    }
    return out;
}

std::vector<std::string> local_addresses() {
    std::vector<std::string> out;
    for (Interface& one : interfaces()) std::ranges::move(one.addresses, std::back_inserter(out));
    return out;
}

std::string local_of(int socket) {
    sockaddr_storage at{};
    socklen_t size = sizeof(at);
    char text[INET6_ADDRSTRLEN] = {};
    if (::getsockname(socket, reinterpret_cast<sockaddr*>(&at), &size) != 0) return {};
    if (at.ss_family == AF_INET) ::inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(&at)->sin_addr, text, sizeof(text));
    else if (at.ss_family == AF_INET6) ::inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6*>(&at)->sin6_addr, text, sizeof(text));
    return text;
}

int connect_loopback(std::uint16_t port, bool six) {
    sockaddr_storage address{};
    const socklen_t size = loopback(address, port, six);
    const int fd = ::socket(address.ss_family, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    prepare_tcp(fd);
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), size) == 0 || errno == EINPROGRESS) return fd;
    return failed(fd);
}

int accept_tcp(int listener, std::string* from) {
    sockaddr_storage who{};
    socklen_t size = sizeof(who);
    const int fd = ::accept(listener, reinterpret_cast<sockaddr*>(&who), &size);
    if (fd >= 0) prepare_tcp(fd);
    if (fd >= 0 && from) {
        char text[INET6_ADDRSTRLEN] = {};
        if (who.ss_family == AF_INET) {
            ::inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(&who)->sin_addr, text, sizeof(text));
        } else if (who.ss_family == AF_INET6) {
            in6_addr address = reinterpret_cast<const sockaddr_in6*>(&who)->sin6_addr;
            if (IN6_IS_ADDR_V4MAPPED(&address)) {
                ::inet_ntop(AF_INET, &address.s6_addr[12], text, sizeof(text));
            } else {
                for (int i = 8; i < 16; ++i) address.s6_addr[i] = 0;
                ::inet_ntop(AF_INET6, &address, text, sizeof(text));
            }
        }
        *from = text;
    }
    return fd;
}

bool connect_failed(int socket) {
    int error = 0;
    socklen_t size = sizeof(error);
    return ::getsockopt(socket, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0;
}

bool hung_up(int socket) {
#if defined(__APPLE__)
    tcp_connection_info info{};
    socklen_t size = sizeof(info);
    if (::getsockopt(socket, IPPROTO_TCP, TCP_CONNECTION_INFO, &info, &size) != 0) return true;
    return info.tcpi_state == TCPS_CLOSE_WAIT || info.tcpi_state == TCPS_CLOSED;
#else
    tcp_info info{};
    socklen_t size = sizeof(info);
    if (::getsockopt(socket, IPPROTO_TCP, TCP_INFO, &info, &size) != 0) return true;
    return info.tcpi_state == TCP_CLOSE_WAIT || info.tcpi_state == TCP_CLOSE;
#endif
}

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
