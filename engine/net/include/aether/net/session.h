#pragma once

// A table of one host and its players, who talk only to the host. Messages arrive whole and in the order they were sent,
// or the connection ends. Nothing here calls back: what happens is picked up with poll(). Thread-safe.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aether::net {

inline constexpr std::size_t kMostMessage = std::size_t{4} << 20;  // bytes of one message
inline constexpr std::size_t kMostQueued = std::size_t{16} << 20;  // bytes that wait for one player, or the host
inline constexpr std::uint32_t kMostPlayers = 16;                  // besides the host
inline constexpr std::size_t kMostName = 64;
inline constexpr std::uint32_t kHost = 1;  // the host's number; players count on from 2, and 0 means all

struct Event {
    enum class Type : std::uint8_t {
        hosting,  // the table is open
        joined,   // at a table: `peer` is one's own number, `name` the host's
        join,     // at the host: a player came
        leave,    // at the host: a player went
        message,
        lost,    // at a player: the table is gone
        failed,  // it could not be opened or joined
    };
    Type type = Type::failed;
    std::uint32_t peer = 0;
    std::string name, data, reason;
    bool bytes = false;  // `data` is bytes, not text
};

// Ends with its destructor: the others are told.
class Session {
public:
    virtual ~Session() = default;
    // What has happened since the last call, oldest first, up to these many; at least one event if there is one.
    virtual std::vector<Event> poll(std::size_t most_events, std::size_t most_bytes) = 0;
    // From the host to one player or, with `to` 0, to all; from a player to the host, whatever `to`.
    virtual void send(std::uint32_t to, std::string_view data, bool bytes) = 0;
    // The port a host listens at; 0 otherwise.
    virtual std::uint16_t port() const { return 0; }
};

struct Hosting {
    std::string name;
    std::uint32_t players = kMostPlayers;
    std::uint16_t port = 0;
};

struct Joining {
    std::string address, name;
    std::uint16_t port = 0;  // where the address names none
};

struct Address {
    std::string host;
    std::uint16_t port = 0;
};

// "host", "host:port", "::1", "[::1]:port"; nothing for a port that is none.
std::optional<Address> split_address(std::string_view text, std::uint16_t port);

class Carrier {
public:
    virtual ~Carrier() = default;
    // Never null: what goes wrong is an event of the session, `failed`.
    virtual std::unique_ptr<Session> host(const Hosting& table) = 0;
    virtual std::unique_ptr<Session> join(const Joining& player) = 0;
};

// Tables within one process, for two engines in one test: nothing leaves it. The port of an address alone counts.
std::shared_ptr<Carrier> memory_carrier();

struct Timings {
    int ping_ms = 5000;     // said when nothing else was
    int silence_ms = 15000; // then the other side is gone
    int admit_ms = 5000;    // from connecting to being at the table
};

// Over TCP. So far on this machine alone (127.0.0.1, ::1, localhost): without encryption and a room code nothing else may be
// reached or let in.
std::shared_ptr<Carrier> tcp_carrier(const Timings& timings = {});

}  // namespace aether::net
