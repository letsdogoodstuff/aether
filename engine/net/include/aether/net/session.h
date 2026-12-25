#pragma once

// A table of one host and its players, who talk only to the host. Messages arrive whole and in the order they were sent,
// or the connection ends. Nothing here calls back: what happens is picked up with poll(). Thread-safe.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aether::net {

inline constexpr std::size_t kMostMessage = std::size_t{4} << 20;  // bytes of one message
inline constexpr std::size_t kMostQueued = std::size_t{16} << 20;  // bytes that wait for one player, or the host
inline constexpr std::uint32_t kMostPlayers = 16;                  // besides the host
inline constexpr std::size_t kMostName = 64;
inline constexpr std::size_t kUsualMessage = std::size_t{64} << 10;  // what a host takes of a player unless it says more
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
        back,    // at the host: a player who has a seat has come again on a new connection, which has it now
    };
    Type type = Type::failed;
    std::uint32_t peer = 0;
    std::string name, data, reason;
    bool bytes = false;  // `data` is bytes, not text
    // At the host, of join and back: what stands for the player's key at this table, the same every time (`name` proves
    // nothing). Of hosting: `table` is the table's id.
    std::string who{}, table{};
};

// Ends with its destructor: the others are told.
class Session {
public:
    virtual ~Session() = default;
    // What has happened since the last call, up to these many; at least one event if there is one. What one player sent
    // is in the order of sending; the players take turns. Nothing is picked up of those in `hold`.
    virtual std::vector<Event> poll(std::size_t most_events, std::size_t most_bytes, std::span<const std::uint32_t> hold = {}) = 0;
    // At the host: that player goes and is told `reason`; what they had sent and has not been picked up is dropped.
    virtual void drop(std::uint32_t player, std::string_view reason) { static_cast<void>(player), static_cast<void>(reason); }
    // At the host: from now on the table is joined with this code. Who has a seat stays; who is on the way in goes.
    virtual void set_code(std::string_view code) { static_cast<void>(code); }
    // From the host to one player or, with `to` 0, to all; from a player to the host, whatever `to`.
    virtual void send(std::uint32_t to, std::string_view data, bool bytes) = 0;
    // Begins to end without waiting: the last words are sent beside the caller. done() says when destroying it will not
    // wait for them, which takes a moment at most; destroying it sooner waits.
    virtual void end() {}
    virtual bool done() const { return true; }
    // At the host of a table that is open to other machines: "address:port" for each address of this machine that a guest
    // on the same network may type; else empty.
    virtual std::vector<std::string> addresses() const { return {}; }
    // At the host: the wrong codes and joins that still count against an address, as one word without spaces, for
    // Hosting.limits. Empty: none, or a table that counts none.
    virtual std::string limits() const { return {}; }
    // The port a host listens at; 0 otherwise.
    virtual std::uint16_t port() const { return 0; }
};

struct Hosting {
    std::string name, code;  // code: the room code (make_room_code); without one there is no table
    std::uint32_t players = kMostPlayers;
    std::uint16_t port = 0;
    std::size_t max_message = kUsualMessage;  // bytes of a player's message; at most kMostMessage
    bool open = false;                        // to other machines of the same network, not this machine alone
    // The number of the first player to join; 0: from the start. A table opened again after a crash goes on counting, so
    // that nobody is given a number that the game still knows as somebody else's.
    std::uint32_t first_peer = 0;
    // Session::limits() of the table before, so that a table opened again after a crash does not forget who it had slowed.
    std::string limits{};
    // The table's id, which the game keeps with its campaign: a player is somebody else at each table. Empty: a new one.
    std::string table{};
};

struct Joining {
    std::string address, name, code;
    std::uint16_t port = 0;  // where the address names none
    bool open = false;       // another machine of the same network may be joined
    // The player's own secret (aether::net::Key), from which their key at each table is made. None: somebody new.
    std::optional<std::array<unsigned char, 32>> identity{};
};

struct Address {
    std::string host;
    std::uint16_t port = 0;
};

// "host", "host:port", "::1", "[::1]:port"; nothing for a port that is none.
std::optional<Address> split_address(std::string_view text, std::uint16_t port);

// A numeric address of this machine or of a network close by: loopback, the private and link-local ranges (RFC 1918,
// RFC 4193, RFC 3927) and 100.64/10, which mesh networks between one's own machines use. A table open to other machines
// takes and makes connections to these alone.
bool near_address(std::string_view address);

// The same for a connection that has come in from `from` to this machine's `local`. 100.64/10 is also what providers give
// their customers behind one address of theirs, so it counts only where `local` is an address out of it on a tunnel of
// the person's own (utun, tailscale; on Windows the adapter "Tailscale"), never on a network card. The other ranges count
// as near_address says.
struct Adapter {
    std::string name;
    std::vector<std::string> addresses;
};
bool near_through(std::string_view from, std::string_view local, std::span<const Adapter> adapters);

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
    // Against guessing the room code. A first message that fails is answered with silence, and the connection closed this
    // long after it came, whatever was wrong with it.
    int refuse_ms = 1000;
    // Failures of one address within `lock_ms`: from `slow_after` on, one new connection of it each `slow_ms`; at
    // `lock_after`, none for `lock_ms`. Others and who is at the table are not touched.
    int slow_after = 5, slow_ms = 1000;
    int lock_after = 20, lock_ms = 60000;
    // For tests, whose connections all come from one address: what a new connection counts as instead.
    std::string (*address_for_tests)() = nullptr;
    // For tests: asked for this machine's interfaces in place of the system.
    std::vector<Adapter> (*adapters_for_tests)() = nullptr;
    // For tests, which must open nothing: an open table does all it does, and listens on the loopback alone.
    bool loopback_only_for_tests = false;
};

// Over TCP, encrypted under the room code (aether/net/link.h). This machine alone (127.0.0.1, ::1, localhost) unless the
// table or the player says `open`.
std::shared_ptr<Carrier> tcp_carrier(const Timings& timings = {});

}  // namespace aether::net
