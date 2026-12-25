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
#include "aether/net/noise.h"
#include "aether/net/session.h"
#include "aether/platform/sockets.h"

using namespace aether;
using namespace aether::net;
using namespace std::chrono_literals;

namespace {

using Clock = std::chrono::steady_clock;

constexpr Timings kQuick{.ping_ms = 100, .silence_ms = 700, .admit_ms = 500, .refuse_ms = 200};
constexpr std::string_view kCode = "ABCD-EFGH-JKLM-NPQR";
const Key kKey = *key_of_room_code(kCode);

// A side of the protocol written by hand: it can say anything, under the right key or another.
struct Speaker {
    Link link;
    std::string take() {
        std::string out(link.pending());
        link.sent(out.size());
        return out;
    }
    std::string frame(Link::Kind kind, std::string_view body = {}) {
        link.say(kind, body);
        return take();
    }
};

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

// Takes a player's side of the handshake over `raw`; with `name` it says hello as well.
Speaker sit_down(Raw& raw, std::string_view name, const Key& key = kKey) {
    Speaker me{Link::player_side(key, name)};
    REQUIRE(raw.send(me.take()));
    const auto end = Clock::now() + 3s;
    while (!me.link.secured() && Clock::now() < end) {
        raw.wait(true, false, 20);
        char buffer[4096];
        const auto got = platform::receive_some(raw.socket, buffer);
        if (got > 0) me.link.receive({buffer, static_cast<std::size_t>(got)});
        while (me.link.next()) {}
        REQUIRE(me.link.broken().empty());
    }
    REQUIRE(me.link.secured());
    REQUIRE(raw.send(me.take()));
    return me;
}

// Both sides in memory, the handshake done.
std::pair<Speaker, Speaker> two_sides(std::string_view name = "ann") {
    std::pair<Speaker, Speaker> s{Speaker{Link::player_side(kKey, name)}, Speaker{Link::host_side(kKey)}};
    s.second.link.receive(s.first.take());
    CHECK_FALSE(s.second.link.next());
    s.first.link.receive(s.second.take());
    CHECK_FALSE(s.first.link.next());
    REQUIRE(s.first.link.secured());
    // The third handshake message; the hello stays where it is, to be sent.
    constexpr std::size_t third = 2 + 64;
    s.second.link.receive(s.first.link.pending().substr(0, third));
    s.first.link.sent(third);
    CHECK_FALSE(s.second.link.next());
    REQUIRE(s.second.link.secured());
    return s;
}

std::unique_ptr<Session> open(Carrier& carrier, std::uint32_t players = kMostPlayers) {
    auto host = carrier.host({.name = "gm", .code = std::string(kCode), .players = players, .max_message = kMostMessage});
    REQUIRE(host->port() != 0);
    return host;
}

std::unique_ptr<Session> sit(Carrier& carrier, const Session& host, const std::string& name, const std::string& address = "127.0.0.1") {
    return carrier.join({.address = address, .name = name, .code = std::string(kCode), .port = host.port()});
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
    const auto again = carrier->host({.name = "twice", .code = std::string(kCode), .port = port});
    Heard at_again{*again};
    REQUIRE(at_again.has(Event::Type::failed));
    CHECK(again->port() == 0);
}

TEST_CASE("only this machine can be joined") {
    const auto carrier = tcp_carrier(kQuick);
    for (const char* address : {"192.168.1.20", "10.0.0.1:47800", "example.com", "0.0.0.0", "127.0.0.2", "fe80::1", ":5000", "localhost:x"}) {
        const auto player = carrier->join({.address = address, .name = "a", .code = std::string(kCode), .port = 47800});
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
    REQUIRE(promises.send(std::string("\x00\x30\x01", 3)));  // the 48 bytes of a handshake to come
    CHECK(silent.hung_up());
    CHECK(promises.hung_up());
    CHECK(Clock::now() - began >= 400ms);

    // At the table already, then half a message and no more.
    Raw half(host->port());
    Speaker me = sit_down(half, "half");
    REQUIRE(half.send(me.frame(Link::Kind::text, "a whole one")));
    REQUIRE(half.send(me.frame(Link::Kind::text, std::string(1000, 'a')).substr(0, 100)));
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
    Speaker me = sit_down(deaf, "deaf");
    REQUIRE(at_host.has(Event::Type::join));
    const auto player = sit(*carrier, *host, "ann");
    Heard at_player{*player};
    REQUIRE(at_player.has(Event::Type::joined));
    const std::string big(std::size_t{1} << 20, 'd');
    for (int i = 0; i < 40; ++i) {
        host->send(0, big, true);
        REQUIRE(at_player.has(Event::Type::message, static_cast<std::size_t>(i) + 1));
        deaf.send(me.frame(Link::Kind::ping), 0);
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
    Speaker me = sit_down(fast, "fast");
    std::string many;
    for (int i = 0; i < 1500; ++i) many += me.frame(Link::Kind::text, std::to_string(i));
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
    Speaker flooder = sit_down(flood, "flood");
    const std::string mebibyte(std::size_t{1} << 20, 'f');
    int accepted = 0;
    while (accepted < 200 && flood.send(flooder.frame(Link::Kind::bytes, mebibyte), 300)) ++accepted;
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
    CHECK(open_still <= 16);  // of one address
    for (Raw& one : crowd) CHECK(one.hung_up());
    CHECK(at_host.count(Event::Type::join) == 1);
}

TEST_CASE("a host that vanishes in the middle of a message") {
    std::uint16_t port = 0;
    const int listener = platform::listen_loopback(port, false);
    REQUIRE(listener >= 0);
    const auto carrier = tcp_carrier(kQuick);
    const auto player = carrier->join({.address = "127.0.0.1", .name = "ann", .code = std::string(kCode), .port = port});
    Heard heard{*player};
    int accepted = -1;
    for (const auto end = Clock::now() + 5s; accepted < 0 && Clock::now() < end;) accepted = platform::accept_tcp(listener);
    REQUIRE(accepted >= 0);
    {
        Raw host(accepted);
        Speaker gm{Link::host_side(kKey)};
        const auto read_until = [&](Link::Kind kind) {
            for (const auto end = Clock::now() + 3s; Clock::now() < end;) {
                host.wait(true, false, 20);
                char buffer[4096];
                const auto got = platform::receive_some(host.socket, buffer);
                if (got > 0) gm.link.receive({buffer, static_cast<std::size_t>(got)});
                while (const auto frame = gm.link.next())
                    if (frame->kind == kind) return true;
                REQUIRE(host.send(gm.take()));
            }
            return false;
        };
        REQUIRE(read_until(Link::Kind::hello));
        gm.link.admit(2, "gm");
        REQUIRE(host.send(gm.take()));
        REQUIRE(heard.has(Event::Type::joined));
        REQUIRE(host.send(gm.frame(Link::Kind::text, std::string(5000, 'm')).substr(0, 2000)));
        std::this_thread::sleep_for(100ms);
    }
    REQUIRE(heard.has(Event::Type::lost));
    CHECK(heard.first(Event::Type::lost)->reason == "connection lost");
    CHECK(heard.count(Event::Type::message) == 0);
    platform::close_socket(listener);

    // And one that answers nothing at all.
    std::uint16_t quiet = 0;
    const int deaf = platform::listen_loopback(quiet, false);
    const auto waiting = carrier->join({.address = "localhost", .name = "bo", .code = std::string(kCode), .port = quiet});
    Heard at_waiting{*waiting};
    REQUIRE(at_waiting.has(Event::Type::failed));
    CHECK(at_waiting.first(Event::Type::failed)->reason.starts_with("the host did not let us in"));
    platform::close_socket(deaf);
}

TEST_CASE("a line that delays and splits loses nothing; a stalled or cut one ends the connection") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Heard at_host{*host};
    for (const bool cut : {false, true}) {
        Relay relay(host->port());
        const auto player = carrier->join({.address = "127.0.0.1", .name = "far", .code = std::string(kCode), .port = relay.port});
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
    const std::uint64_t seed = setting("AETHER_FUZZ_SEED", 1), rounds = setting("AETHER_FUZZ_ITERATIONS", 4'000);
    CAPTURE(seed);
    std::mt19937_64 random(seed);
    const auto damage = [&](std::string& bytes) {
        for (std::uint64_t change = random() % 4; change > 0 && !bytes.empty(); --change) {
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
    };
    std::uint64_t got = 0, broke = 0;
    const auto feed = [&](Link& link, std::string_view bytes) {
        for (std::size_t from = 0; from < bytes.size() && link.broken().empty();) {
            const std::size_t piece = 1 + random() % 300;
            link.receive(bytes.substr(from, piece));
            from += piece;
            while (const auto read = link.next()) {
                ++got;
                REQUIRE(link.secured());
                REQUIRE(read->data.size() <= kMostMessage);
                REQUIRE(read->name.size() <= kMostName);
                if (read->kind == Link::Kind::hello) link.admit(2, "gm");
                if (read->kind == Link::Kind::text) REQUIRE(valid_utf8(read->data));
                REQUIRE((link.admitted() || read->kind == Link::Kind::refuse || read->kind == Link::Kind::bye || read->kind == Link::Kind::ping));
            }
        }
        broke += link.broken().empty() ? 0 : 1;
    };
    // Frames as a side that has the key might send them, damaged before they are sealed: what the parser behind the
    // handshake has to stand. And the sealed bytes damaged: what Noise has to turn away.
    for (std::uint64_t round = 0; round < rounds; ++round) {
        const bool at_host = random() & 1, inside = random() & 1;
        // The hello is the player's name, so any name is any hello.
        std::string name = "ann";
        if (at_host && random() % 4 == 0) {
            name.assign(random() % 80, '\0');
            for (char& c : name) c = static_cast<char>(random() % (random() & 1 ? 256 : 128));
        }
        auto [player, host] = two_sides(name);
        Speaker& from = at_host ? player : host;
        Speaker& to = at_host ? host : player;
        std::string frames;
        const auto add = [&](Link::Kind kind, std::string_view body) {
            const auto size = static_cast<std::uint32_t>(body.size() + 1);
            for (int i = 0; i < 4; ++i) frames += static_cast<char>(size >> (8 * i) & 255);
            frames += static_cast<char>(kind);
            frames += body;
        };
        if (!at_host) add(Link::Kind::welcome, std::string("\x02\0\0\0gm", 6));
        add(Link::Kind::text, "hi");
        add(Link::Kind::bytes, "\x01\x02");
        add(Link::Kind::ping, "");
        add(Link::Kind::bye, "over");
        if (inside) damage(frames);
        std::string wire = from.link.seal_as_it_is(frames);  // at the host: after the player's hello, which waits
        if (!inside) damage(wire);
        if (!at_host) REQUIRE(to.link.broken().empty());
        feed(to.link, wire);
        // Strangers: any bytes at all before the handshake.
        Link stranger = Link::host_side(kKey);
        std::string noise(random() % 120, '\0');
        for (char& c : noise) c = static_cast<char>(random());
        if (random() & 1 && noise.size() >= 2) noise[0] = 0, noise[1] = 48;
        feed(stranger, noise);
        REQUIRE_FALSE(stranger.secured());
    }
    CHECK(got > rounds / 4);
    CHECK(broke > rounds / 10);
}

TEST_CASE("Noise_NNpsk0_25519_ChaChaPoly_SHA256 gives the published test vector") {
    // From cacophony (vectors/cacophony.txt, public domain), one of the implementations the Noise wiki lists vectors of:
    // https://github.com/haskell-cryptography/cacophony
    const auto unhex = [](std::string_view text) {
        std::string out;
        for (std::size_t i = 0; i + 1 < text.size(); i += 2) out += static_cast<char>(std::stoi(std::string(text.substr(i, 2)), nullptr, 16));
        return out;
    };
    const auto key = [&](std::string_view text) {
        const std::string raw = unhex(text);
        Key out{};
        std::copy(raw.begin(), raw.end(), out.begin());
        return out;
    };
    const Key psk = key("54686973206973206d7920417573747269616e20706572737065637469766521"), one = key("893e28b9dc6ca8d611ab664754b8ceb7bac5117349a4439a6b0569da977c464a"), other = key("bbdb4cdbd309f1a1f2e1456967fe288cadd6f712d65dc7b7793d5e63da6b375b");
    const std::string prologue = unhex("4a6f686e2047616c74");
    const std::pair<const char*, const char*> messages[]{
        {"4c756477696720766f6e204d69736573",
         "ca35def5ae56cec33dc2036731ab14896bc4c75dbb07a61f879f8e3afa4c794479b962b8aff8485742ac32f905ba45369e2465fb59e138a93d67a0d1266b6a54"},
        {"4d757272617920526f746862617264",
         "95ebc60d2b1fa672c1f46a8aa265ef51bfe38e7ccb39ec5be34069f144808843d6062704d5a9c422a8e834423f8c1feada7e8d0d910a1a2cd030fb584221e3"},
        {"462e20412e20486179656b",
         "e632c3763d7669067383433197a3baddf146e9e70ad4b4e9e59e0f"},
        {"4361726c204d656e676572",
         "64c6bee32ea91c8474bb4c21d7a700109ad45af77b29764ba5eb1e"},
        {"4a65616e2d426170746973746520536179",
         "e2fa0bed0603b62d3ccac2ecabbf3fe33f3e86514909b323361626266cb2471cc8"},
        {"457567656e2042f6686d20766f6e2042617765726b",
         "0c01dc9cec1fe4ddd692e8dd32188aa351088dc91183639a53b57aa4692b5ebdef8b8ca111"}};
    Handshake initiator(true, psk, prologue, &one, Handshake::Pattern::nn_psk0), responder(false, psk, prologue, &other, Handshake::Pattern::nn_psk0);
    const std::string first = initiator.write(unhex(messages[0].first));
    CHECK(first == unhex(messages[0].second));
    CHECK(responder.read(first) == unhex(messages[0].first));
    const std::string second = responder.write(unhex(messages[1].first));
    CHECK(second == unhex(messages[1].second));
    CHECK(initiator.read(second) == unhex(messages[1].first));
    REQUIRE(initiator.done());
    REQUIRE(responder.done());
    CHECK(initiator.hash() == responder.hash());
    CHECK(initiator.hash() == key("f4d03dc34495c95729ea6de9e1b59004b59733102488b3e24bc441e0be208eaf"));
    auto [initiator_sends, initiator_receives] = initiator.split();
    auto [responder_sends, responder_receives] = responder.split();
    for (std::size_t i = 2; i < std::size(messages); ++i) {
        const bool from_initiator = i % 2 == 0;
        const std::string sealed = (from_initiator ? initiator_sends : responder_sends).encrypt(unhex(messages[i].first));
        CHECK(sealed == unhex(messages[i].second));
        CHECK((from_initiator ? responder_receives : initiator_receives).decrypt(sealed) == unhex(messages[i].first));
    }
}

TEST_CASE("Noise_XNpsk3_25519_ChaChaPoly_SHA256 gives the published test vector") {
    // From cacophony, as above. It has every step of XNpsk0, which the table uses, with the pre-shared key mixed in last
    // instead of first; NNpsk0 above has it mixed in first. No published vector of XNpsk0 itself was found.
    const auto unhex = [](std::string_view text) {
        std::string out;
        for (std::size_t i = 0; i + 1 < text.size(); i += 2) out += static_cast<char>(std::stoi(std::string(text.substr(i, 2)), nullptr, 16));
        return out;
    };
    const auto key = [&](std::string_view text) {
        const std::string raw = unhex(text);
        Key out{};
        std::copy(raw.begin(), raw.end(), out.begin());
        return out;
    };
    const Key psk = key("54686973206973206d7920417573747269616e20706572737065637469766521"), mine = key("e61ef9919cde45dd5f82166404bd08e38bceb5dfdfded0a34c8df7ed542214d1"), one = key("893e28b9dc6ca8d611ab664754b8ceb7bac5117349a4439a6b0569da977c464a"), other = key("bbdb4cdbd309f1a1f2e1456967fe288cadd6f712d65dc7b7793d5e63da6b375b");
    const std::string prologue = unhex("4a6f686e2047616c74");
    const std::pair<const char*, const char*> messages[]{
        {"4c756477696720766f6e204d69736573",
         "ca35def5ae56cec33dc2036731ab14896bc4c75dbb07a61f879f8e3afa4c7944f3ef7ece9904d3b488f58eda535e82720ab66c0999797c721aedca869c00482f"},
        {"4d757272617920526f746862617264",
         "95ebc60d2b1fa672c1f46a8aa265ef51bfe38e7ccb39ec5be34069f1448088432dbe66e7d7325bbe1c20944117bd997d72856275f8ee8a3b40e35231358626"},
        {"462e20412e20486179656b",
         "157b2941579b738727f67a7c0990fc4d9527da6d0392b9be53e4aa4ae055f1c9e4357e153473874b445f6d9f4c2021a83128a85deb5e396779ef27bdf476bc7294660766ac17fb221eafd4"},
        {"4361726c204d656e676572",
         "ef7bb1b7521fe1c8eefc0b024f3763a4683f70a1e8713891243545"},
        {"4a65616e2d426170746973746520536179",
         "437b82d61a9c8553ecf104d59b30c7f2c784f5ded7a30acf99c371e8ccaada0252"},
        {"457567656e2042f6686d20766f6e2042617765726b",
         "48462e582831f9f5e3cbace0820b1c67a69a8ee7ceaec553d756367ff631000ea2207bf8ba"}};
    Handshake initiator(true, psk, prologue, &one, Handshake::Pattern::xn_psk3), responder(false, psk, prologue, &other, Handshake::Pattern::xn_psk3);
    initiator.set_static(mine);
    for (std::size_t i = 0; i < 3; ++i) {
        Handshake &from = i == 1 ? responder : initiator, &to = i == 1 ? initiator : responder;
        const std::string sent = from.write(unhex(messages[i].first));
        CHECK(sent == unhex(messages[i].second));
        CHECK(to.read(sent) == unhex(messages[i].first));
    }
    REQUIRE(initiator.done());
    REQUIRE(responder.done());
    CHECK(responder.remote_static() == public_of(mine));
    CHECK(initiator.hash() == key("8b20c9e687e3a40f8669457a82ed091cdd51c82fb7e8529e8fe905c073b67ca5"));
    CHECK(responder.hash() == initiator.hash());
    auto [initiator_sends, initiator_receives] = initiator.split();
    auto [responder_sends, responder_receives] = responder.split();
    // Transport messages go on taking turns: the responder has the fourth.
    for (std::size_t i = 3; i < std::size(messages); ++i) {
        const bool from_initiator = i % 2 == 0;
        const std::string sealed = (from_initiator ? initiator_sends : responder_sends).encrypt(unhex(messages[i].first));
        CHECK(sealed == unhex(messages[i].second));
        CHECK((from_initiator ? responder_receives : initiator_receives).decrypt(sealed) == unhex(messages[i].first));
    }
}

TEST_CASE("a player is the same at one table every time, somebody else at another, and only with the secret") {
    const Key me = make_identity(), table = table_hash("aaaa"), another = table_hash("bbbb");
    const auto who = [](const Key& identity, const Key& at) { return who_of(public_of(player_secret(identity, at))); };
    CHECK(who(me, table).size() == 32);
    CHECK(who(me, table) == who(me, table));
    CHECK(who(me, table) != who(me, another));
    CHECK(who(me, table) != who(make_identity(), table));
    CHECK(make_table_id() != make_table_id());
}

TEST_CASE("over TCP the host is told who a player is; the newer connection of the same key takes the seat") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = carrier->host({.name = "gm", .code = std::string(kCode), .players = 1, .table = "the table"});
    Heard at_host{*host};
    REQUIRE(at_host.has(Event::Type::hosting));
    CHECK(at_host.first(Event::Type::hosting)->table == "the table");
    const Key mine = make_identity();
    const auto come = [&](const std::string& name) {
        return carrier->join({.address = "127.0.0.1", .name = name, .code = std::string(kCode), .port = host->port(), .identity = mine});
    };
    const auto first = come("Ann");
    Heard at_first{*first};
    REQUIRE(at_first.has(Event::Type::joined));
    REQUIRE(at_host.has(Event::Type::join));
    const Event join = *at_host.first(Event::Type::join);
    CHECK(join.who == who_of(public_of(player_secret(mine, table_hash("the table")))));
    // The table has one seat and it is taken: its own player gets in all the same.
    const auto second = come("Ann again");
    Heard at_second{*second};
    REQUIRE(at_second.has(Event::Type::joined));
    REQUIRE(at_first.has(Event::Type::lost));
    CHECK(at_first.first(Event::Type::lost)->reason == "this seat was taken over by another connection of yours");
    REQUIRE(at_host.has(Event::Type::back));
    const Event back = *at_host.first(Event::Type::back);
    CHECK(back.peer == join.peer);
    CHECK(back.who == join.who);
    CHECK(back.name == "Ann again");
    second->send(0, "me", false);
    REQUIRE(at_host.has(Event::Type::message));
    CHECK(at_host.first(Event::Type::message)->peer == join.peer);
    host->send(join.peer, "you", false);
    REQUIRE(at_second.has(Event::Type::message));
    std::this_thread::sleep_for(700ms);  // longer than the last words take
    at_host.until([] { return true; });
    CHECK(at_host.count(Event::Type::leave) == 0);
    CHECK(at_host.count(Event::Type::join) == 1);
    // Another player finds the table full.
    const auto other = sit(*carrier, *host, "Bo");
    Heard at_other{*other};
    REQUIRE(at_other.has(Event::Type::failed));
    CHECK(at_other.first(Event::Type::failed)->reason == "the table is full");
}

TEST_CASE("a room code has 80 bits, no look-alikes, and is taken as people type it") {
    std::string seen;
    for (int i = 0; i < 200; ++i) {
        const std::string code = make_room_code();
        REQUIRE(code.size() == 19);
        CHECK((code[4] == '-' && code[9] == '-' && code[14] == '-'));
        CHECK(code.find_first_of("0O1Iabcdefgh") == std::string::npos);
        CHECK(key_of_room_code(code));
        seen += code;
    }
    std::ranges::sort(seen);
    CHECK(std::unique(seen.begin(), seen.end()) - seen.begin() == 33);  // the 32 and the dash
    CHECK(key_of_room_code("abcd efgh\njklm npqr ") == kKey);
    for (const char* wrong : {"", "ABCD-EFGH-JKLM-NPQ", "ABCD-EFGH-JKLM-NPQRS", "ABCD-EFGH-JKLM-NPQ0", "aaaa", "ABCD_EFGH_JKLM_NPQR"}) CHECK_FALSE(key_of_room_code(wrong));
    CHECK(key_of_room_code("ABCD-EFGH-JKLM-NPQS") != kKey);
}

TEST_CASE("what is sent after the handshake can be neither read, changed, repeated nor left out") {
    auto [player, host] = two_sides();
    host.link.receive(player.take());
    REQUIRE(host.link.next());  // the hello
    host.link.admit(2, "gm");
    const std::string secret = "the dragon is under the bridge";
    const std::string first = player.frame(Link::Kind::text, secret), second = player.frame(Link::Kind::text, secret);
    CHECK(first.find("dragon") == std::string::npos);
    CHECK(first != second);
    const auto ends = [](Link link, const std::string& bytes) {
        link.receive(bytes);
        while (link.next()) {}
        return !link.broken().empty();
    };
    std::string changed = first;
    changed[10] ^= 1;
    CHECK(ends(host.link, changed));
    CHECK(ends(host.link, second));         // one left out
    CHECK(ends(host.link, first + first));  // one twice
    CHECK_FALSE(ends(host.link, first + second));
}

TEST_CASE("a wrong code and garbage get the same nothing, at the same time, and nothing tells what listens") {
    const auto carrier = tcp_carrier({.admit_ms = 2000, .refuse_ms = 300, .slow_after = 100, .lock_after = 200});
    const auto host = open(*carrier);
    Heard at_host{*host};
    const auto answer = [&](const std::string& said) {
        Raw peer(host->port());
        const auto began = Clock::now();
        REQUIRE(peer.send(said));
        CHECK(peer.hung_up());
        CHECK(peer.in.empty());
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count();
    };
    const Key other = *key_of_room_code("ZZZZ-ZZZZ-ZZZZ-ZZZZ");
    const auto wrong_code = answer(std::string(Link::player_side(other, "eve").pending()));
    const auto garbage = answer(std::string("\x00\x30", 2) + std::string(48, 'g'));
    const auto browser = answer("GET / HTTP/1.1\r\nHost: localhost\r\n\r\n");
    const auto frames = answer(std::string("\x20\x00\x00\x00\x01", 5) + std::string(60, 'x'));
    for (const auto took : {wrong_code, garbage, browser, frames}) {
        CHECK(took >= 290);
        CHECK(took < 700);
    }
    CHECK(at_host.until([&] { return at_host.events.size() == 1; }, 100ms));  // hosting, and no word of the four

    // A player with the wrong code is told no more than that.
    const auto player = carrier->join({.address = "127.0.0.1", .name = "eve", .code = "ZZZZ-ZZZZ-ZZZZ-ZZZZ", .port = host->port()});
    Heard at_player{*player};
    REQUIRE(at_player.has(Event::Type::failed));
    CHECK(at_player.first(Event::Type::failed)->reason.starts_with("the host did not let us in"));
    CHECK(at_player.first(Event::Type::failed)->reason.find("ZZZZ") == std::string::npos);
}

TEST_CASE("guessing is slowed down and then shut out, and who is at the table stays") {
    const auto carrier = tcp_carrier({.ping_ms = 100, .silence_ms = 2000, .admit_ms = 1000, .refuse_ms = 50, .slow_after = 3, .slow_ms = 200,
                                      .lock_after = 6, .lock_ms = 1500});
    const auto host = open(*carrier);
    Heard at_host{*host};
    const auto friend_ = sit(*carrier, *host, "ann");
    Heard at_friend{*friend_};
    REQUIRE(at_friend.has(Event::Type::joined));
    const std::string guess = std::string("\x00\x30", 2) + std::string(48, 'g');
    const auto try_one = [&] {
        Raw peer(host->port());
        peer.send(guess);
        CHECK(peer.hung_up());
    };
    auto began = Clock::now();
    for (int i = 0; i < 3; ++i) try_one();
    CHECK(Clock::now() - began < 600ms);
    began = Clock::now();
    for (int i = 0; i < 3; ++i) try_one();
    CHECK(Clock::now() - began > 300ms);  // one each 200 ms

    // Six failures: no one new, the right code or not.
    const auto late = sit(*carrier, *host, "bo");
    Heard at_late{*late};
    REQUIRE(at_late.has(Event::Type::failed));
    friend_->send(0, "still at the table", false);
    CHECK(at_host.has(Event::Type::message));
    host->send(0, "and hearing", false);
    CHECK(at_friend.has(Event::Type::message));
    CHECK(at_host.count(Event::Type::leave) == 0);

    std::this_thread::sleep_for(1700ms);
    still_serves(*carrier, *host, at_host);
}

namespace {

std::atomic<const char*> g_from{"10.0.0.1"};
std::string from_for_tests() { return g_from.load(); }

}  // namespace

TEST_CASE("silent connections from one address do not push out who comes from another") {
    const auto carrier = tcp_carrier({.ping_ms = 1000, .silence_ms = 5000, .admit_ms = 4000, .address_for_tests = &from_for_tests});
    const auto host = open(*carrier);
    Heard at_host{*host};
    std::vector<Raw> crowd;
    const auto flood = [&](int many) {
        g_from = "10.0.0.1";
        for (int i = 0; i < many; ++i) crowd.emplace_back(host->port());
        std::this_thread::sleep_for(150ms);
    };
    flood(40);
    g_from = "10.0.0.2";
    Raw slow(host->port());  // connected, and its first message is long on the way
    std::this_thread::sleep_for(150ms);
    flood(100);
    CHECK_FALSE(slow.hung_up(0));
    sit_down(slow, "slow");
    CHECK(at_host.has(Event::Type::join));
}

TEST_CASE("who has shown the code is not pushed out by who has not") {
    const auto carrier = tcp_carrier({.ping_ms = 1000, .silence_ms = 5000, .admit_ms = 4000});
    const auto host = open(*carrier);
    Raw shown(host->port());
    Speaker me{Link::player_side(kKey, "ann")};
    REQUIRE(shown.send(me.take()));
    REQUIRE(shown.wait(true, false, 2000));  // the host's answer: it knows that the code was shown
    std::vector<Raw> crowd;
    for (int i = 0; i < 100; ++i) crowd.emplace_back(host->port());
    std::this_thread::sleep_for(200ms);
    CHECK_FALSE(shown.hung_up(0));
}

TEST_CASE("an address that guesses is slowed and shut out alone") {
    const auto carrier = tcp_carrier({.ping_ms = 100, .silence_ms = 2000, .admit_ms = 1000, .refuse_ms = 50, .slow_after = 3, .slow_ms = 200,
                                      .lock_after = 6, .lock_ms = 3000, .address_for_tests = &from_for_tests});
    const auto host = open(*carrier);
    Heard at_host{*host};
    g_from = "10.0.0.1";
    const std::string guess = std::string("\x00\x30", 2) + std::string(48, 'g');
    for (int i = 0; i < 12; ++i) {
        Raw peer(host->port());
        peer.send(guess);
        CHECK(peer.hung_up());
    }
    g_from = "10.0.0.2";
    const auto began = Clock::now();
    still_serves(*carrier, *host, at_host);
    CHECK(Clock::now() - began < 1s);
}

TEST_CASE("messages in crumbs end the connection, and names that hide are refused") {
    for (const std::string_view name : {"", "a\xe2\x80\x8b", "a\xe2\x80\x8f", "a\xc2\x9b", "a\x01"}) CHECK_FALSE((!name.empty() && plain_text(name)));
    CHECK(plain_text("b\xc3\xb6"));
    auto [player, host] = two_sides();
    host.link.receive(player.take());
    REQUIRE(host.link.next());  // hello
    host.link.admit(2, "gm");
    const std::string whole("\x06\x00\x00\x00\x05" "hello", 10);
    host.link.receive(player.link.seal_as_it_is(std::string_view(whole).substr(0, 7)));
    CHECK_FALSE(host.link.next());
    CHECK(host.link.broken() == "a message cut into pieces");
}

TEST_CASE("one player who sends much does not hold up another's words") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Heard at_host{*host};
    const auto loud = sit(*carrier, *host, "loud"), quiet = sit(*carrier, *host, "quiet");
    Heard at_loud{*loud}, at_quiet{*quiet};
    REQUIRE(at_loud.has(Event::Type::joined));
    REQUIRE(at_quiet.has(Event::Type::joined));
    REQUIRE(at_host.has(Event::Type::join, 2));
    for (int i = 0; i < 900; ++i) loud->send(0, "much", false);
    std::this_thread::sleep_for(100ms);
    quiet->send(0, "little", false);
    std::this_thread::sleep_for(100ms);
    const std::vector<Event> first = host->poll(64, kMostQueued);
    CHECK(std::ranges::any_of(first, [](const Event& e) { return e.data == "little"; }));
    // And nothing is taken of who is held back.
    const std::uint32_t loud_one = at_loud.first(Event::Type::joined)->peer;
    CHECK(host->poll(1000, kMostQueued, {&loud_one, 1}).empty());
    CHECK_FALSE(host->poll(1000, kMostQueued).empty());
}

TEST_CASE("joining again brings no new allowance") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Heard at_host{*host};
    std::size_t first = 0, second = 0;
    for (std::size_t* heard : {&first, &second}) {
        const auto player = sit(*carrier, *host, "ann");
        Heard at_player{*player};
        REQUIRE(at_player.has(Event::Type::joined));
        const std::size_t before = at_host.count(Event::Type::message);
        for (int i = 0; i < 1000; ++i) player->send(0, "x", false);
        at_host.until([] { return false; }, 300ms);
        *heard = at_host.count(Event::Type::message) - before;
    }
    CHECK(first > 900);
    CHECK(second < 300);  // what 200 a second bring
}

TEST_CASE("the host puts a player out, and gives the table a new code") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Heard at_host{*host};
    const auto one = sit(*carrier, *host, "ann"), two = sit(*carrier, *host, "bo");
    Heard at_one{*one}, at_two{*two};
    REQUIRE(at_one.has(Event::Type::joined));
    REQUIRE(at_two.has(Event::Type::joined));
    REQUIRE(at_host.has(Event::Type::join, 2));
    one->send(0, "not heard", false);
    std::this_thread::sleep_for(100ms);
    host->drop(at_one.first(Event::Type::joined)->peer, "enough");
    REQUIRE(at_one.has(Event::Type::lost));
    CHECK(at_one.first(Event::Type::lost)->reason == "enough");
    REQUIRE(at_host.has(Event::Type::leave));
    CHECK(at_host.first(Event::Type::leave)->reason == "put out: enough");
    CHECK(at_host.count(Event::Type::message) == 0);

    // One who has shown the old code and has no seat yet goes too.
    Raw waiting(host->port());
    Speaker me{Link::player_side(kKey, "cy")};
    REQUIRE(waiting.send(me.take()));
    REQUIRE(waiting.wait(true, false, 2000));
    host->set_code("ZZZZ-ZZZZ-ZZZZ-ZZZZ");
    CHECK(waiting.hung_up());
    const auto old = sit(*carrier, *host, "dee");
    Heard at_old{*old};
    CHECK(at_old.has(Event::Type::failed));
    const auto fresh = carrier->join({.address = "127.0.0.1", .name = "eli", .code = "ZZZZ-ZZZZ-ZZZZ-ZZZZ", .port = host->port()});
    Heard at_fresh{*fresh};
    CHECK(at_fresh.has(Event::Type::joined));
    two->send(0, "still at the table", false);
    CHECK(at_host.has(Event::Type::message));
}

TEST_CASE("a message longer than the table takes puts the player out, who is told so") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = carrier->host({.name = "gm", .code = std::string(kCode)});
    Heard at_host{*host};
    const auto player = sit(*carrier, *host, "ann");
    Heard at_player{*player};
    REQUIRE(at_player.has(Event::Type::joined));
    player->send(0, std::string(kUsualMessage, 'x'), true);
    REQUIRE(at_host.has(Event::Type::message));
    player->send(0, std::string(kUsualMessage + 1, 'x'), true);
    REQUIRE(at_player.has(Event::Type::lost));
    CHECK(at_player.first(Event::Type::lost)->reason == "a message longer than this table takes");
    CHECK(at_host.has(Event::Type::leave));
    CHECK(at_host.count(Event::Type::message) == 1);
}

TEST_CASE("putting out somebody who has hung up silences them too, and that they left is still told") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Heard at_host{*host};
    {
        const auto loud = sit(*carrier, *host, "loud");
        Heard at_loud{*loud};
        REQUIRE(at_loud.has(Event::Type::joined));
        REQUIRE(at_host.has(Event::Type::join));
        for (int i = 0; i < 200; ++i) loud->send(0, "word", false);
    }
    std::this_thread::sleep_for(500ms);
    host->drop(at_host.first(Event::Type::join)->peer, "enough");
    REQUIRE(at_host.has(Event::Type::leave));
    CHECK(at_host.count(Event::Type::message) == 0);
}

TEST_CASE("one address does not take seats without end, however fast it hangs up") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Heard at_host{*host};
    std::string last;
    for (int i = 0; i < 80 && last.empty(); ++i) {
        const auto player = sit(*carrier, *host, "again");
        Heard at_player{*player};
        REQUIRE(at_player.until([&] { return at_player.count(Event::Type::joined) + at_player.count(Event::Type::failed) > 0; }));
        if (const Event* failed = at_player.first(Event::Type::failed)) last = failed->reason;
        else CHECK(i < 60);
        at_host.until([] { return true; });
    }
    CHECK(last == "too many joins from this address; wait a minute");
}

// Nothing here listens or connects beyond the loopback: a test machine asks its user before that.
TEST_CASE("near addresses are this machine and the network close by") {
    for (const char* a : {"127.0.0.1", "10.0.0.1", "172.16.0.1", "172.31.255.255", "192.168.1.20", "169.254.3.4", "100.64.0.1", "100.127.9.9", "::1", "::",
                          "fd12:3456:789a::1", "fc00::1", "fe80::1"})
        CHECK_MESSAGE(near_address(a), a);
    for (const char* a : {"8.8.8.8", "172.32.0.1", "172.15.0.1", "192.169.0.1", "100.63.0.1", "100.128.0.1", "0.0.0.0", "1.2.3", "1.2.3.4.5", "10.0.0.256", "2001:db8::1",
                          "2a00:1450::1", "example.com", "10.example.com", "fd.example", ""})
        CHECK_MESSAGE(!near_address(a), a);
}

TEST_CASE("100.64/10 is near only through a tunnel of one's own that has such an address") {
    const std::vector<Adapter> adapters{{"en0", {"100.70.1.2", "192.168.1.5"}},  // a card with a provider's address
                                        {"eth0", {"100.71.0.9"}},
                                        {"utun4", {"100.101.1.1", "fd7a::1"}},
                                        {"utun5", {"10.8.0.2"}},
                                        {"tailscale0", {"100.102.1.1"}},
                                        {"Tailscale", {"100.103.1.1"}},
                                        {"Ethernet", {"100.72.0.1"}}};
    for (const char* mine : {"100.101.1.1", "100.102.1.1", "100.103.1.1"}) CHECK_MESSAGE(near_through("100.64.5.5", mine, adapters), mine);
    // At a network card, at a tunnel's other address, at an address of no interface.
    for (const char* mine : {"100.70.1.2", "100.71.0.9", "100.72.0.1", "192.168.1.5", "10.8.0.2", "100.99.9.9", ""})
        CHECK_MESSAGE(!near_through("100.64.5.5", mine, adapters), mine);
    CHECK_FALSE(near_through("100.64.5.5", "100.101.1.1", {}));
    // The other ranges ask no interface, and what is far stays far through any.
    CHECK(near_through("192.168.1.9", "192.168.1.5", adapters));
    CHECK(near_through("10.1.2.3", "100.70.1.2", {}));
    CHECK(near_through("127.0.0.1", "127.0.0.1", {}));
    CHECK_FALSE(near_through("8.8.8.8", "100.101.1.1", adapters));
    CHECK_FALSE(near_through("100.200.0.1", "100.101.1.1", adapters));
}

TEST_CASE("a knock costs no look at the interfaces, save from 100.64/10, and then one a second") {
    static std::atomic<int> asked{0};
    Timings timings = kQuick;
    timings.loopback_only_for_tests = true;
    timings.address_for_tests = &from_for_tests;
    timings.adapters_for_tests = [] { return ++asked, std::vector<Adapter>{}; };
    const auto carrier = tcp_carrier(timings);
    const auto host = carrier->host({.name = "gm", .code = std::string(kCode), .open = true});
    const int at_opening = asked;
    for (const char* from : {"127.0.0.1", "192.168.7.7", "8.8.8.8"}) {
        g_from = from;
        for (int i = 0; i < 20; ++i) {
            const Raw knock(host->port());
        }
    }
    g_from = "192.168.7.7";
    Heard at_host{*host};
    still_serves(*carrier, *host, at_host);
    CHECK(asked == at_opening);
    g_from = "100.64.3.3";
    const auto began = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; ++i) {
        Raw knock(host->port());
        CHECK(knock.hung_up());
    }
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - began).count();
    CHECK(asked > at_opening);
    CHECK(asked - at_opening <= seconds + 1);
}

TEST_CASE("a table that is open serves who is near and closes who is far; a closed one says no address") {
    Timings timings = kQuick;
    timings.loopback_only_for_tests = true;
    timings.address_for_tests = &from_for_tests;
    const auto carrier = tcp_carrier(timings);
    const auto closed = open(*carrier);
    CHECK(closed->addresses().empty());
    const auto host = carrier->host({.name = "gm", .code = std::string(kCode), .open = true});
    Heard at_host{*host};
    for (const std::string& a : host->addresses()) {
        CHECK(a.ends_with(":" + std::to_string(host->port())));
        CHECK(a.find('[') == std::string::npos);  // IPv4 alone
    }
    g_from = "203.0.113.7";
    Raw far(host->port());
    CHECK(far.hung_up());
    // Came in at 127.0.0.1, so at no tunnel: as far as a neighbour at a provider.
    g_from = "100.64.3.3";
    Raw neighbour(host->port());
    CHECK(neighbour.hung_up());
    g_from = "192.168.7.7";
    still_serves(*carrier, *host, at_host);
}

TEST_CASE("another machine is joined only when both ask, and only a near one by its numeric address") {
    const auto carrier = tcp_carrier(kQuick);
    const auto refused = [&](const std::string& address, bool open) {
        const auto player = carrier->join({.address = address, .name = "ann", .code = std::string(kCode), .port = 47800, .open = open});
        const std::vector<Event> said = player->poll(4, kMostQueued);
        REQUIRE(said.size() == 1);
        CHECK(said[0].type == Event::Type::failed);
        return said[0].reason;
    };
    CHECK(refused("192.168.1.20", false).find("not open to other machines") != std::string::npos);
    for (const char* a : {"8.8.8.8", "example.com", "[2001:db8::1]:47800", "[fd12::1]:47800", "fe80::1"}) CHECK(refused(a, true).find("same network") != std::string::npos);
    std::uint16_t port = 0;
    const int listener = platform::listen_loopback(port, false);
    REQUIRE(listener >= 0);
    const int made = platform::connect_address("127.0.0.1", port);
    CHECK(made >= 0);
    CHECK(platform::connect_address("localhost", port) < 0);  // no name is looked up
    platform::close_socket(made);
    platform::close_socket(listener);
}

namespace {

// Sixteen who join, say much and hang up while the host's game asks for nothing; then one who stays.
void seats_come_back(Carrier& carrier, Session& host, std::uint32_t first) {
    for (int i = 0; i < 16; ++i) {
        const auto player = sit(carrier, host, std::format("g{}", i));
        Heard at_player{*player};
        REQUIRE(at_player.has(Event::Type::joined));
        for (int m = 0; m < 300; ++m) player->send(kHost, "x", false);
    }
    std::this_thread::sleep_for(1s);
    const auto honest = sit(carrier, host, "ann");
    Heard at_honest{*honest};
    CHECK(at_honest.until([&] { return at_honest.count(Event::Type::joined) + at_honest.count(Event::Type::failed) > 0; }));
    REQUIRE(at_honest.count(Event::Type::joined) == 1);
    CHECK(at_honest.first(Event::Type::joined)->peer == first + 16);
}

TEST_CASE("who hangs up while nobody takes in their words gives the seat back") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier, 16);
    seats_come_back(*carrier, *host, kHost + 1);
}

// What the guard does after a crash: the same code and port, and counting on.
TEST_CASE("a table opened again goes on counting and gives seats back") {
    const auto carrier = tcp_carrier(kQuick);
    auto host = open(*carrier, 16);
    const std::uint16_t port = host->port();
    const auto before = sit(*carrier, *host, "ann");
    Heard at_before{*before};
    REQUIRE(at_before.has(Event::Type::joined));
    host.reset();
    host = carrier->host({.name = "gm", .code = std::string(kCode), .players = 16, .port = port, .first_peer = 41});
    Heard at_host{*host};
    REQUIRE(at_host.has(Event::Type::hosting));
    seats_come_back(*carrier, *host, 41);
}

TEST_CASE("a table in memory goes on counting too") {
    const auto carrier = memory_carrier();
    const auto host = carrier->host({.name = "gm", .code = std::string(kCode), .port = 47800, .first_peer = 41});
    const auto player = carrier->join({.address = "127.0.0.1", .name = "ann", .code = std::string(kCode), .port = 47800});
    Heard at_player{*player};
    REQUIRE(at_player.has(Event::Type::joined));
    CHECK(at_player.first(Event::Type::joined)->peer == 41);
}

TEST_CASE("loud players at an address leave a quiet one there room") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    Heard at_host{*host};
    std::vector<std::unique_ptr<Session>> loud;
    for (int i = 0; i < 4; ++i) {
        loud.push_back(sit(*carrier, *host, std::format("loud{}", i)));
        Heard at_player{*loud.back()};
        REQUIRE(at_player.has(Event::Type::joined));
    }
    const auto quiet = sit(*carrier, *host, "quiet");
    Heard at_quiet{*quiet};
    REQUIRE(at_quiet.has(Event::Type::joined));
    for (const auto& one : loud)
        for (int m = 0; m < 3000; ++m) one->send(kHost, "x", false);
    for (int m = 0; m < 30; ++m) quiet->send(kHost, "q", false);
    CHECK(at_host.until([&] { return std::ranges::count_if(at_host.events, [](const Event& e) { return e.data == "q"; }) == 30; }, 20s));
}

TEST_CASE("a table that ends stops listening without being asked anything") {
    const auto carrier = tcp_carrier(kQuick);
    const auto host = open(*carrier);
    const std::uint16_t port = host->port();
    host->end();
    for (int i = 0; i < 500 && !host->done(); ++i) std::this_thread::sleep_for(2ms);
    REQUIRE(host->done());
    CHECK(host->port() == 0);
    const int late = platform::connect_loopback(port, false);
    if (late >= 0) {  // it is refused, at once or when it can be asked
        std::this_thread::sleep_for(100ms);
        CHECK(platform::connect_failed(late));
        platform::close_socket(late);
    }
}

}  // namespace

namespace {

TEST_CASE("a table opened again under its id knows who comes back") {
    const auto carrier = tcp_carrier(kQuick);
    const Key mine = make_identity();
    const auto come = [&](Session& host, Heard& at_host) {
        auto player = carrier->join({.address = "127.0.0.1", .name = "ann", .code = std::string(kCode), .port = host.port(), .identity = mine});
        REQUIRE(at_host.has(Event::Type::join));
        return player;
    };
    auto host = carrier->host({.name = "gm", .code = std::string(kCode), .table = "campaign-1"});
    Heard first{*host};
    REQUIRE(first.has(Event::Type::hosting));
    const std::uint16_t port = host->port();
    const auto before = come(*host, first);
    const std::string who = first.first(Event::Type::join)->who;
    REQUIRE(who.size() == 32);
    host.reset();
    host = carrier->host({.name = "gm", .code = std::string(kCode), .port = port, .first_peer = 41, .table = "campaign-1"});
    Heard again{*host};
    REQUIRE(again.has(Event::Type::hosting));
    const auto after = come(*host, again);
    CHECK(again.first(Event::Type::join)->who == who);
    CHECK(again.first(Event::Type::join)->peer == 41);
}

}  // namespace

namespace {

// Pings 20 s apart, so that a failing ping cannot free the seat: only asking the system about a connection that is not
// being read does. The one test of platform::hung_up(), to be run on every system.
TEST_CASE("who hangs up with a full queue gives the seat back before any ping would tell") {
    const auto carrier = tcp_carrier({.ping_ms = 20000, .silence_ms = 60000, .admit_ms = 2000, .refuse_ms = 200});
    const auto host = open(*carrier, 1);
    {
        const auto loud = sit(*carrier, *host, "loud");
        Heard at_loud{*loud};
        REQUIRE(at_loud.has(Event::Type::joined));
        for (int m = 0; m < 300; ++m) loud->send(kHost, "x", false);
        std::this_thread::sleep_for(300ms);
    }  // and hangs up
    bool in = false;
    for (const auto end = Clock::now() + 3s; !in && Clock::now() < end;) {
        const auto next = sit(*carrier, *host, "next");
        Heard at_next{*next};
        (void)at_next.until([&] { return at_next.count(Event::Type::joined) + at_next.count(Event::Type::failed) > 0; }, 1s);
        in = at_next.count(Event::Type::joined) == 1;
    }
    CHECK(in);
}

}  // namespace

namespace {

TEST_CASE("a table opened again still locks out who had guessed, and gives nobody a burst back") {
    Timings timings = kQuick;
    timings.slow_after = 100;
    timings.lock_after = 3;
    timings.lock_ms = 60000;
    const auto carrier = tcp_carrier(timings);
    auto host = carrier->host({.name = "gm", .code = std::string(kCode)});
    const std::uint16_t port = host->port();
    const auto tries = [&](const std::string& code) {
        const auto player = carrier->join({.address = "127.0.0.1", .name = "ann", .code = code, .port = port});
        Heard at{*player};
        at.until([&] { return at.count(Event::Type::joined) + at.count(Event::Type::failed) + at.count(Event::Type::lost) > 0; });
        return at.count(Event::Type::joined) == 1;
    };
    CHECK(host->limits().empty());
    for (int i = 0; i < 3; ++i) CHECK_FALSE(tries(make_room_code()));
    CHECK_FALSE(tries(std::string(kCode)));  // locked
    const std::string carried = host->limits();
    CHECK(carried.find(' ') == std::string::npos);
    CHECK_FALSE(carried.empty());
    host.reset();
    host = carrier->host({.name = "gm", .code = std::string(kCode), .port = port, .first_peer = 41, .limits = carried});
    CHECK_FALSE(tries(std::string(kCode)));
    host.reset();
    // A lock until the end of time is one of lock_ms, not one long past.
    host = carrier->host({.name = "gm", .code = std::string(kCode), .port = port, .first_peer = 41, .limits = "127.0.0.1,0,0,0,0,9223372036854775807;"});
    CHECK_FALSE(tries(std::string(kCode)));
    host.reset();
    host = carrier->host({.name = "gm", .code = std::string(kCode), .port = port, .first_peer = 41, .limits = "rubbish;1,2;"});
    CHECK(tries(std::string(kCode)));
    // Nobody starts with a burst there: of many sent at once, those beyond the little one come at the rate.
    Heard at_host{*host};
    const auto loud = carrier->join({.address = "127.0.0.1", .name = "loud", .code = std::string(kCode), .port = port});
    Heard at_loud{*loud};
    REQUIRE(at_loud.has(Event::Type::joined));
    for (int m = 0; m < 900; ++m) loud->send(kHost, "x", false);
    at_host.until([] { return false; }, 1s);
    CHECK(at_host.count(Event::Type::message) < 600);
    CHECK(at_host.count(Event::Type::message) > 50);
}

}  // namespace
