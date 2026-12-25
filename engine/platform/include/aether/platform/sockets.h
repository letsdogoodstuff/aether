#pragma once

// Streams between processes of one user on one machine: Unix sockets, which Windows has as well. A socket is a small number, -1 for
// none. What fails returns -1 or false, and socket_error() is the system's code for it (std::system_category) until the next call.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aether::platform {

// Longest path of a socket, in bytes.
std::size_t max_socket_path();
// Where the sockets of this user are, unless told otherwise.
std::filesystem::path runtime_directory();
// Creates a directory that only this user can enter, if there is none. True if it is there, whoever made it.
bool make_private_directory(const std::filesystem::path& directory);
// Whether the directory itself, not a link to one, belongs to this user and nobody else can enter it.
bool is_private_directory(const std::filesystem::path& directory);

// Listens at `path`, in place of any file there, for this user only. Accepting never waits, nor do the sockets accepted.
int listen_local(const std::filesystem::path& path);
int accept_local(int listener);
int connect_local(const std::filesystem::path& path);  // waits when it reads and writes
// Two ends joined to each other. Neither waits.
bool join_local(int& a, int& b);
void set_waiting(int socket, bool waits);
// Whether the process at the other end runs as this user.
bool is_same_user(int socket);
void close_socket(int socket);

// TCP. Neither accepting, connecting, reading nor writing waits. The sockets are used like the others below.
int listen_loopback(std::uint16_t& port, bool six);  // 127.0.0.1, or ::1 with `six`; port 0: any free one, and says which
// At every address of this machine (IPv4, or IPv6 with `six`): other machines can reach it. Who calls this has been asked
// to by the game and by whoever runs it, and turns away what comes from far (aether::net::near_address).
int listen_open(std::uint16_t& port, bool six);
int connect_loopback(std::uint16_t port, bool six);  // done when it can be written; then connect_failed() says how
// To a numeric address, IPv4 or IPv6; no name is looked up.
int connect_address(const std::string& address, std::uint16_t port);
// This machine's network interfaces that are up, without the loopback: each one's name (on Windows the name its user sees,
// such as "Tailscale") and addresses, without the link-local ones.
struct Interface {
    std::string name;
    std::vector<std::string> addresses;
};
std::vector<Interface> interfaces();
// The addresses of all of them.
std::vector<std::string> local_addresses();
// The address of this machine that a connection is at; empty if it cannot be told.
std::string local_of(int socket);
// `from`, if given, gets who came, as far as connections are told apart: an IPv4 address, or the /64 of an IPv6 one.
int accept_tcp(int listener, std::string* from = nullptr);
bool connect_failed(int socket);
// The other side of a TCP connection has closed or reset it, also while what it sent before has not been read.
bool hung_up(int socket);

// Bytes sent or received, 0 at the end of the stream, or -1; then again() tells whether it is only not possible now.
std::ptrdiff_t send_some(int socket, std::string_view bytes);
std::ptrdiff_t receive_some(int socket, std::span<char> into);
std::ptrdiff_t peek(int socket);  // looks for a byte without taking it or waiting
bool again();
int socket_error();

struct Waiting {
    int socket = -1;  // -1 is passed over
    bool read = false, write = false;
    bool ready = false;  // set: it can be read or written, or has ended
};
// Waits until one is ready or the time is over (negative: for ever). False only on a failure, not when nothing happened.
bool wait_sockets(std::span<Waiting> sockets, int timeout_ms);

}  // namespace aether::platform
