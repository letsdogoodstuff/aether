// The protocol and the TCP carrier, on the loopback of this machine alone. Peers that misbehave are written with plain sockets.
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <functional>
#include <random>
#include <thread>
#include <vector>

#include <doctest/doctest.h>

#include "aether/net/link.h"
#include "aether/net/session.h"
#include "aether/platform/sockets.h"

using namespace aether;
using namespace aether::net;
using namespace std::chrono_literals;

namespace {

using Clock = std::chrono::steady_clock;

constexpr Timings kQuick{.ping_ms = 100, .silence_ms = 700, .admit_ms = 500};

// Collects what a session says until `enough`, or the time is over.
struct Heard {
    Session& session;
    std::vector<Event> events{};

    bool until(const std::function<bool()>& enough, std::chrono::milliseconds most = 5s) {
        const auto end = Clock::now() + most;
        for (;;) {
            for (Event& e : session.poll(1000, kMostQueued)) events.push_back(std::move(e));
            if (enough()) return true;
            if (Clock::now() > end) return false;
            std::this_thread::sleep_for(2ms);
        }
    }
    std::size_t count(Event::Type type) const {
        return static_cast<std::size_t>(std::ranges::count_if(events, [type](const Event& e) { return e.type == type; }));
    }
    bool has(Event::Type type, std::size_t many = 1) {
        return until([&] { return count(type) >= many; });
    }
    const Event* first(Event::Type type) const {
        const auto it = std::ranges::find(events, type, &Event::type);
        return it == events.end() ? nullptr : &*it;
    }
};

struct Raw {
    int socket = -1;
    std::string in{};

    explicit Raw(std::uint16_t port, bool six = false) : socket(platform::connect_loopback(port, six)) {
        REQUIRE(socket >= 0);
        wait(false, true, 2000);
    }
    explicit Raw(int accepted) : socket(accepted) {}
    Raw(Raw&& other) noexcept : socket(std::exchange(other.socket, -1)), in(std::move(other.in)) {}
    ~Raw() { platform::close_socket(socket); }

    bool wait(bool read, bool write, int ms) const {
        platform::Waiting w{.socket = socket, .read = read, .write = write};
        platform::wait_sockets({&w, 1}, ms);
        return w.ready;
    }
    // False once the other side will not have it.
    bool send(std::string_view bytes, int ms = 2000) const {
        const auto end = Clock::now() + std::chrono::milliseconds(ms);
        while (!bytes.empty()) {
            const auto wrote = platform::send_some(socket, bytes);
            if (wrote > 0) bytes.remove_prefix(static_cast<std::size_t>(wrote));
            else if (!platform::again() || Clock::now() > end) return false;
            else wait(false, true, 20);
        }
        return true;
    }
    // Reads until the other side hangs up; true if it did within the time.
    bool hung_up(int ms = 5000) {
        const auto end = Clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
            char buffer[4096];
            const auto got = platform::receive_some(socket, buffer);
            if (got == 0 || (got < 0 && !platform::again())) return true;
            if (got > 0) in.append(buffer, static_cast<std::size_t>(got));
            else if (Clock::now() >= end) return false;
            else wait(true, false, 20);
        }
    }
};

std::string greeting(std::string_view name) { return std::string(Link::player_side(name).pending()); }

std::string frame(Link::Kind kind, std::string_view body = {}) {
    Link link = Link::host_side();
    link.say(kind, body);
    return std::string(link.pending());
}

std::unique_ptr<Session> open(Carrier& carrier, std::uint32_t players = kMostPlayers) {
    auto host = carrier.host({.name = "gm", .players = players});
    REQUIRE(host->port() != 0);
    return host;
}

std::unique_ptr<Session> sit(Carrier& carrier, const Session& host, const std::string& name, const std::string& address = "127.0.0.1") {
    return carrier.join({.address = address, .name = name, .port = host.port()});
}

// Is there still a table that a player can come to, and do messages go both ways?
void still_serves(Carrier& carrier, Session& host, Heard& at_host) {
    const std::size_t joins = at_host.count(Event::Type::join);
    const auto player = sit(carrier, host, "late");
    Heard at_player{*player};
    REQUIRE(at_player.has(Event::Type::joined));
    REQUIRE(at_host.has(Event::Type::join, joins + 1));
    const std::size_t messages = at_host.count(Event::Type::message);
    player->send(0, "still here", false);
    CHECK(at_host.has(Event::Type::message, messages + 1));
}

// Passes bytes between a player and a host: in small pieces, with pauses, and until it is cut.
struct Relay {
    std::uint16_t port = 0;
    std::atomic<bool> stalled{false}, cut{false}, over{false};
    std::thread thread;

    explicit Relay(std::uint16_t to) {
        const int listener = platform::listen_loopback(port, false);
        REQUIRE(listener >= 0);
        thread = std::thread([this, listener, to] {
            int a = -1;
            while (a < 0 && !over) a = platform::accept_tcp(listener);
            const int b = platform::connect_loopback(to, false);
            std::mt19937 random(7);
            std::string there, back;
            const auto pass = [&](int from, int into, std::string& held) {
                char buffer[4096];
                const auto got = platform::receive_some(from, buffer);
                if (got == 0 || (got < 0 && !platform::again())) return false;
                if (got > 0) held.append(buffer, static_cast<std::size_t>(got));
                if (!held.empty()) {
                    const std::size_t piece = 1 + random() % std::min<std::size_t>(held.size(), 700);
                    const auto wrote = platform::send_some(into, std::string_view(held).substr(0, piece));
                    if (wrote > 0) held.erase(0, static_cast<std::size_t>(wrote));
                }
                return true;
            };
            while (!over && !cut) {
                if (!stalled && (!pass(a, b, there) || !pass(b, a, back))) break;
                if (there.empty() && back.empty()) std::this_thread::sleep_for(1ms);
            }
            platform::close_socket(a);
            platform::close_socket(b);
            platform::close_socket(listener);
        });
    }
    ~Relay() {
        over = true;
        thread.join();
    }
};

}  // namespace

TEST_CASE("a table over TCP: both loopback addresses, text and bytes, full, farewells") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier, 2);
    Heard at_host{*host};
    REQUIRE(at_host.has(Event::Type::hosting));
    auto one = sit(*carrier, *host, "ann");
    Heard at_one{*one};
    REQUIRE(at_one.has(Event::Type::joined));
    CHECK(at_one.first(Event::Type::joined)->name == "gm");
    CHECK(at_one.first(Event::Type::joined)->peer == 2);
    auto two = sit(*carrier, *host, "bö", "[::1]:" + std::to_string(host->port()));
    Heard at_two{*two};
    REQUIRE(at_two.has(Event::Type::joined));
    REQUIRE(at_host.has(Event::Type::join, 2));

    const auto third = sit(*carrier, *host, "cy");
    Heard at_third{*third};
    REQUIRE(at_third.has(Event::Type::failed));
    CHECK(at_third.first(Event::Type::failed)->reason == "the table is full");

    const std::string big(kMostMessage, 'x');
    one->send(0, big, true);
    one->send(0, "after it", false);
    REQUIRE(at_host.has(Event::Type::message, 2));
    CHECK(at_host.events[at_host.events.size() - 2].data == big);
    CHECK(at_host.events.back().data == "after it");
    host->send(0, "all", false);
    host->send(3, "bö only", false);
    REQUIRE(at_two.has(Event::Type::message, 2));
    REQUIRE(at_one.has(Event::Type::message, 1));
    CHECK(at_two.events.back().data == "bö only");

    one.reset();
    REQUIRE(at_host.has(Event::Type::leave));
    CHECK(at_host.first(Event::Type::leave)->reason == "left");
    host->send(0, "and then the host goes", false);
    const std::uint16_t port = host->port();
    const auto again = carrier->host({.name = "twice", .port = port});
    Heard at_again{*again};
    REQUIRE(at_again.has(Event::Type::failed));
    CHECK(again->port() == 0);
}

TEST_CASE("only this machine can be joined") {
    const auto carrier = tcp_carrier(kQuick);
    for (const char* address : {"192.168.1.20", "10.0.0.1:47800", "example.com", "0.0.0.0", "127.0.0.2", "fe80::1", ":5000", "localhost:x"}) {
        const auto player = carrier->join({.address = address, .name = "a", .port = 47800});
        Heard heard{*player};
        CHECK(heard.has(Event::Type::failed));
    }
}

TEST_CASE("who leaves is told the reason, and the host leaving ends the table for all") {
    const auto carrier = tcp_carrier(kQuick);
    auto host = open(*carrier);
    const auto player = sit(*carrier, *host, "ann");
    Heard at_player{*player};
    REQUIRE(at_player.has(Event::Type::joined));
    host->send(0, "last words", false);
    host.reset();
    REQUIRE(at_player.has(Event::Type::lost));
    CHECK(at_player.first(Event::Type::lost)->reason == "the host left");
    CHECK(at_player.count(Event::Type::message) == 1);
}

TEST_CASE("a connection that says nothing, or sends a length and never the bytes, is closed") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Heard at_host{*host};
    const auto began = Clock::now();
    Raw silent(host->port());
    Raw promises(host->port());
    REQUIRE(promises.send(std::string("\x20\x00\x00\x00\x01", 5)));  // 32 bytes to come
    CHECK(silent.hung_up());
    CHECK(promises.hung_up());
    CHECK(Clock::now() - began >= 400ms);

    // A length that cannot be is not waited for.
    Raw huge(host->port());
    REQUIRE(huge.send(std::string("\xff\xff\xff\x7f", 4)));
    const auto sent = Clock::now();
    CHECK(huge.hung_up());
    CHECK(Clock::now() - sent < 400ms);
    Raw browser(host->port());
    REQUIRE(browser.send("GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"));
    CHECK(browser.hung_up());

    // At the table already, then half a message and no more.
    Raw half(host->port());
    REQUIRE(half.send(greeting("half")));
    REQUIRE(half.send(frame(Link::Kind::text, "a whole one")));
    REQUIRE(half.send(frame(Link::Kind::text, std::string(1000, 'a')).substr(0, 100)));
    REQUIRE(at_host.has(Event::Type::leave));
    CHECK(at_host.first(Event::Type::leave)->reason == "no sign of life");
    CHECK(at_host.count(Event::Type::join) == 1);
    CHECK(at_host.count(Event::Type::message) == 1);
    still_serves(*carrier, *host, at_host);
}

TEST_CASE("one who does not read what is sent is dropped, and the others are not held up") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Heard at_host{*host};
    Raw deaf(host->port());
    REQUIRE(deaf.send(greeting("deaf")));
    REQUIRE(at_host.has(Event::Type::join));
    const auto player = sit(*carrier, *host, "ann");
    Heard at_player{*player};
    REQUIRE(at_player.has(Event::Type::joined));
    const std::string big(std::size_t{1} << 20, 'd');
    for (int i = 0; i < 40; ++i) {
        host->send(0, big, true);
        REQUIRE(at_player.has(Event::Type::message, static_cast<std::size_t>(i) + 1));
        deaf.send(frame(Link::Kind::ping), 0);
    }
    REQUIRE(at_host.has(Event::Type::leave));
    CHECK(at_host.first(Event::Type::leave)->peer == 2);
    CHECK(at_host.first(Event::Type::leave)->reason == "too slow");
    CHECK(at_player.count(Event::Type::message) == 40);
}

TEST_CASE("one who sends faster than the host reads is made to wait, and nothing is lost") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Raw fast(host->port());
    REQUIRE(fast.send(greeting("fast")));
    std::string many;
    for (int i = 0; i < 1500; ++i) many += frame(Link::Kind::text, std::to_string(i));
    REQUIRE(fast.send(many));
    Heard at_host{*host};
    // A burst of about a thousand, then 200 a second.
    const auto began = Clock::now();
    REQUIRE(at_host.until([&] { return at_host.count(Event::Type::message) == 1500; }, 8s));
    CHECK(Clock::now() - began > 1500ms);
    int next = 0;
    for (const Event& e : at_host.events)
        if (e.type == Event::Type::message) CHECK(e.data == std::to_string(next++));
    CHECK(at_host.count(Event::Type::leave) == 0);

    // A host that picks nothing up stops reading, so the sender's own queue fills and nothing piles up without end.
    const auto other = open(*carrier);
    Raw flood(other->port());
    REQUIRE(flood.send(greeting("flood")));
    const std::string big = frame(Link::Kind::bytes, std::string(std::size_t{1} << 20, 'f'));
    int accepted = 0;
    while (accepted < 200 && flood.send(big, 300)) ++accepted;
    CHECK(accepted < 64);  // 16 MiB waiting at the host, and what the system holds
    Heard at_other{*other};
    CHECK(at_other.until([&] { return at_other.count(Event::Type::message) >= static_cast<std::size_t>(accepted); }, 8s));
}

TEST_CASE("a hundred connections at once") {
    const auto carrier = tcp_carrier({.ping_ms = 100, .silence_ms = 700, .admit_ms = 2000});
    const auto host = open(*carrier);
    Heard at_host{*host};
    std::vector<Raw> crowd;
    for (int i = 0; i < 100; ++i) crowd.emplace_back(host->port());
    // All but a few are turned out at once, the oldest first; a player who comes then still gets a seat.
    std::this_thread::sleep_for(200ms);
    still_serves(*carrier, *host, at_host);
    int open_still = 0;
    for (Raw& one : crowd) open_still += one.hung_up(0) ? 0 : 1;
    CHECK(open_still <= 8);
    for (Raw& one : crowd) CHECK(one.hung_up());
    CHECK(at_host.count(Event::Type::join) == 1);
}

TEST_CASE("a host that vanishes in the middle of a message") {
    std::uint16_t port = 0;
    const int listener = platform::listen_loopback(port, false);
    REQUIRE(listener >= 0);
    const auto carrier = tcp_carrier(kQuick);
    const auto player = carrier->join({.address = "127.0.0.1", .name = "ann", .port = port});
    Heard heard{*player};
    int accepted = -1;
    for (const auto end = Clock::now() + 5s; accepted < 0 && Clock::now() < end;) accepted = platform::accept_tcp(listener);
    REQUIRE(accepted >= 0);
    {
        Raw host(accepted);
        Link link = Link::host_side();
        link.admit(2, "gm");
        REQUIRE(host.send(link.pending()));
        REQUIRE(heard.has(Event::Type::joined));
        REQUIRE(host.send(frame(Link::Kind::text, std::string(5000, 'm')).substr(0, 2000)));
        std::this_thread::sleep_for(100ms);
    }
    REQUIRE(heard.has(Event::Type::lost));
    CHECK(heard.first(Event::Type::lost)->reason == "connection lost");
    CHECK(heard.count(Event::Type::message) == 0);
    platform::close_socket(listener);

    // And one that answers nothing at all.
    std::uint16_t quiet = 0;
    const int deaf = platform::listen_loopback(quiet, false);
    const auto waiting = carrier->join({.address = "localhost", .name = "bo", .port = quiet});
    Heard at_waiting{*waiting};
    REQUIRE(at_waiting.has(Event::Type::failed));
    CHECK(at_waiting.first(Event::Type::failed)->reason == "no answer");
    platform::close_socket(deaf);
}

TEST_CASE("a line that delays and splits loses nothing; a stalled or cut one ends the connection") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Heard at_host{*host};
    for (const bool cut : {false, true}) {
        Relay relay(host->port());
        const auto player = carrier->join({.address = "127.0.0.1", .name = "far", .port = relay.port});
        Heard at_player{*player};
        REQUIRE(at_player.has(Event::Type::joined));
        const std::size_t before = at_host.count(Event::Type::message), gone = at_host.count(Event::Type::leave);
        for (int i = 0; i < 50; ++i) player->send(0, std::string(static_cast<std::size_t>(i * 97), 'r') + std::to_string(i), false);
        REQUIRE(at_host.has(Event::Type::message, before + 50));
        CHECK(at_host.events.back().data == std::string(49 * 97, 'r') + "49");
        if (cut) relay.cut = true;
        else relay.stalled = true;
        REQUIRE(at_host.has(Event::Type::leave, gone + 1));
        REQUIRE(at_player.has(Event::Type::lost));
    }
    still_serves(*carrier, *host, at_host);
}

TEST_CASE("the protocol takes any bytes in any pieces and stays within its limits") {
    const auto setting = [](const char* name, std::uint64_t fallback) {
        const char* text = std::getenv(name);
        return text ? std::strtoull(text, nullptr, 10) : fallback;
    };
    const std::uint64_t seed = setting("AETHER_FUZZ_SEED", 1), rounds = setting("AETHER_FUZZ_ITERATIONS", 20'000);
    CAPTURE(seed);
    std::mt19937_64 random(seed);
    Link admitted = Link::host_side();
    admitted.admit(2, "gm");
    const std::string welcome(admitted.pending());
    const std::string honest_player = greeting("ann") + frame(Link::Kind::text, "hi") + frame(Link::Kind::bytes, "\x01\x02") + frame(Link::Kind::ping) + frame(Link::Kind::bye);
    const std::string honest_host = welcome + frame(Link::Kind::text, "hi") + frame(Link::Kind::refuse, "no") + frame(Link::Kind::bye, "over");
    std::uint64_t got = 0, broke = 0;
    for (std::uint64_t round = 0; round < rounds; ++round) {
        const bool at_host = random() & 1;
        std::string bytes = at_host ? honest_player : honest_host;
        for (std::uint64_t change = random() % 6; change > 0 && !bytes.empty(); --change) {
            const std::size_t at = random() % bytes.size();
            switch (random() % 5) {
            case 0: bytes[at] = static_cast<char>(random()); break;
            case 1: bytes.erase(at, 1 + random() % 8); break;
            case 2: bytes.insert(at, 1 + random() % 2000, static_cast<char>(random())); break;
            case 3: bytes += bytes.substr(at); break;
            default:
                for (std::size_t i = at; i < std::min(bytes.size(), at + 4); ++i) bytes[i] = static_cast<char>(random());
            }
        }
        Link link = at_host ? Link::host_side() : Link::player_side("x");
        for (std::size_t from = 0; from < bytes.size() && link.broken().empty();) {
            const std::size_t piece = 1 + random() % 300;
            link.receive(std::string_view(bytes).substr(from, piece));
            from += piece;
            while (const auto frame_read = link.next()) {
                ++got;
                REQUIRE(frame_read->data.size() <= kMostMessage);
                REQUIRE(frame_read->name.size() <= kMostName);
                if (frame_read->kind == Link::Kind::hello) link.admit(2, "gm");
                if (frame_read->kind == Link::Kind::text) REQUIRE(valid_utf8(frame_read->data));
                REQUIRE((link.admitted() || frame_read->kind == Link::Kind::refuse || frame_read->kind == Link::Kind::bye || frame_read->kind == Link::Kind::ping));
            }
        }
        broke += link.broken().empty() ? 0 : 1;
    }
    CHECK(got > rounds / 4);
    CHECK(broke > rounds / 10);
}
