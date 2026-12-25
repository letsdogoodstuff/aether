// Tables over TCP. Each has one thread that does all the reading and writing; the game's thread queues and picks up.

#include <algorithm>
#include <chrono>
#include <deque>
#include <list>
#include <mutex>
#include <thread>
#include <vector>

#include "aether/net/link.h"
#include "aether/net/session.h"
#include "aether/platform/sockets.h"

namespace aether::net {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr std::size_t kMostEventsWaiting = 4096;
constexpr std::size_t kMostStrangers = 8;  // connections that are not at the table yet
constexpr double kFramesPerSecond = 200, kBurst = 1000;
constexpr milliseconds kWake{50}, kLastWords{300};

struct Connection {
    int socket = -1;
    Link link;
    std::uint32_t id = 0;
    Clock::time_point opened = Clock::now(), heard = opened, said = opened, ends{};
    double frames = kBurst;  // how many more may arrive now
    bool closing = false;    // only what is pending is still sent
    bool dead = false;
    bool metered = false;  // at the host: how fast the other side may send is limited

    Connection(int s, Link l) : socket(s), link(std::move(l)) {}
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    ~Connection() { platform::close_socket(socket); }

    void end_after_pending() {
        closing = true;
        ends = Clock::now() + kLastWords;
    }
};

// What both kinds of table share: the thread, the events that wait for the game, and the reading and writing.
class Tcp : public Session {
public:
    std::vector<Event> poll(std::size_t most_events, std::size_t most_bytes) override {
        const std::lock_guard lock(mutex_);
        std::vector<Event> out;
        std::size_t taken = 0;
        while (!events_.empty() && out.size() < most_events && (out.empty() || taken + events_.front().data.size() <= most_bytes)) {
            taken += events_.front().data.size();
            out.push_back(std::move(events_.front()));
            events_.pop_front();
        }
        waiting_bytes_ -= taken;
        return out;
    }

protected:
    Tcp(const Timings& timings) : timings_(timings) {
        if (!platform::join_local(wake_in_, wake_out_)) wake_in_ = wake_out_ = -1;
    }
    ~Tcp() override {
        platform::close_socket(wake_in_);
        platform::close_socket(wake_out_);
    }

    void start() {
        thread_ = std::thread([this] { run(); });
    }
    // Called by the destructor of the derived class: the thread uses its members.
    void stop() {
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake();
        if (thread_.joinable()) thread_.join();
    }
    void wake() {
        if (wake_in_ >= 0) (void)platform::send_some(wake_in_, "!");
    }
    void put(Event event) {
        waiting_bytes_ += event.data.size();
        events_.push_back(std::move(event));
    }
    bool room() const { return events_.size() < kMostEventsWaiting && waiting_bytes_ < kMostQueued; }

    // Queues a message, unless the other side has not been taking what it is sent.
    static bool give(Connection& c, std::string_view data, bool bytes) {
        if (c.link.pending().size() + data.size() > kMostQueued + 64) return false;
        c.link.say(bytes ? Link::Kind::bytes : Link::Kind::text, data);
        return true;
    }

    void want(const Connection& c, std::vector<platform::Waiting>& out) const {
        out.push_back({.socket = c.socket, .read = c.closing || ((!c.metered || c.frames >= 1) && room()), .write = !c.link.pending().empty()});
    }

    // Reads and writes what can be. False when the connection is over, for the reason given.
    bool serve(Connection& c, bool ready, milliseconds passed, std::string& why) {
        const auto now = Clock::now();
        c.frames = std::min(kBurst, c.frames + kFramesPerSecond * static_cast<double>(passed.count()) / 1000);
        const auto taking = [&] { return (!c.metered || c.frames >= 1) && room(); };
        const bool reading = c.closing || taking();
        if (!reading) c.heard = now;  // not its silence but ours
        if (ready && reading) {
            char buffer[std::size_t{1} << 16];
            const auto got = platform::receive_some(c.socket, buffer);
            if (got == 0 || (got < 0 && !platform::again())) {
                why = "connection lost";
                return false;
            }
            if (got > 0) {
                c.heard = now;
                if (!c.closing) c.link.receive({buffer, static_cast<std::size_t>(got)});
            }
        }
        if (!c.closing) {
            // What is not taken now stays where it is, and nothing more is read until it has been.
            while (taking()) {
                auto frame = c.link.next();
                if (!frame) break;
                c.frames -= 1;
                if (!handle(c, *frame, why)) return false;
                if (c.closing) break;
            }
            if (!c.link.broken().empty()) {
                why = c.link.broken();
                return false;
            }
        }
        if (!write(c)) {
            why = "connection lost";
            return false;
        }
        // Read and thrown away until the other side hangs up, so that the last words are not lost in a reset.
        if (c.closing) return now < c.ends;
        if (now - c.heard > milliseconds(timings_.silence_ms)) {
            why = "no sign of life";
            return false;
        }
        if (c.link.admitted() && c.link.pending().empty() && now - c.said > milliseconds(timings_.ping_ms)) {
            c.link.say(Link::Kind::ping);
            c.said = now;
        }
        return true;
    }

    static bool write(Connection& c) {
        while (!c.link.pending().empty()) {
            const auto wrote = platform::send_some(c.socket, c.link.pending());
            if (wrote < 0) return platform::again();
            c.link.sent(static_cast<std::size_t>(wrote));
            c.said = Clock::now();
        }
        return true;
    }

    // Sends what is left, for a moment at most.
    static void flush(const std::vector<Connection*>& all) {
        const auto until = Clock::now() + kLastWords;
        for (;;) {
            std::vector<platform::Waiting> waits;
            for (Connection* c : all)
                if (write(*c) && !c->link.pending().empty()) waits.push_back({.socket = c->socket, .write = true});
            if (waits.empty() || Clock::now() > until || !platform::wait_sockets(waits, 20)) return;
        }
    }

    virtual void prepare(std::vector<platform::Waiting>& out) = 0;
    virtual void work(std::span<const platform::Waiting> ready, milliseconds passed) = 0;
    virtual bool handle(Connection& c, Link::Got& frame, std::string& why) = 0;
    virtual void farewell() = 0;

    mutable std::mutex mutex_;
    Timings timings_;

private:
    void run() {
        auto last = Clock::now();
        std::vector<platform::Waiting> waits;
        for (;;) {
            waits.clear();
            {
                const std::lock_guard lock(mutex_);
                if (stopping_) break;
                waits.push_back({.socket = wake_out_, .read = true});
                prepare(waits);
            }
            if (!platform::wait_sockets(waits, static_cast<int>(kWake.count()))) std::this_thread::sleep_for(kWake);
            if (waits[0].ready) {
                char buffer[256];
                (void)platform::receive_some(wake_out_, buffer);
            }
            const auto passed = std::chrono::duration_cast<milliseconds>(Clock::now() - last);
            last += passed;
            const std::lock_guard lock(mutex_);
            work(std::span(waits).subspan(1), passed);
        }
        const std::lock_guard lock(mutex_);
        farewell();
    }

    std::deque<Event> events_;
    std::size_t waiting_bytes_ = 0;
    std::thread thread_;
    int wake_in_ = -1, wake_out_ = -1;
    bool stopping_ = false;
};

bool is_ready(std::span<const platform::Waiting> waits, int socket) {
    return std::ranges::any_of(waits, [socket](const platform::Waiting& w) { return w.socket == socket && w.ready; });
}

class TcpHost final : public Tcp {
public:
    TcpHost(const Timings& timings, const Hosting& table) : Tcp(timings), table_(table), port_(table.port) {
        four_ = platform::listen_loopback(port_, false);
        if (four_ < 0) {
            put({.type = Event::Type::failed, .reason = "the port is taken"});
            return;
        }
        std::uint16_t same = port_;
        six_ = platform::listen_loopback(same, true);  // a machine may be without ::1
        put({.type = Event::Type::hosting});
        start();
    }
    ~TcpHost() override {
        stop();
        platform::close_socket(four_);
        platform::close_socket(six_);
    }

    std::uint16_t port() const override { return four_ < 0 ? 0 : port_; }

    void send(std::uint32_t to, std::string_view data, bool bytes) override {
        if (data.size() > kMostMessage) return;
        {
            const std::lock_guard lock(mutex_);
            for (Connection& c : connections_) {
                if (!c.link.admitted() || c.closing || c.dead || (to != 0 && to != c.id)) continue;
                if (!give(c, data, bytes)) c.dead = true;  // the thread takes it away and says so
            }
        }
        wake();
    }

private:
    void prepare(std::vector<platform::Waiting>& out) override {
        out.push_back({.socket = four_, .read = true});
        out.push_back({.socket = six_, .read = true});
        for (const Connection& c : connections_) want(c, out);
    }

    void work(std::span<const platform::Waiting> ready, milliseconds passed) override {
        // A few at a time, so that who has said hello gets a seat before newer ones push them out.
        for (const int listener : {four_, six_})
            if (listener >= 0 && is_ready(ready, listener))
                for (int i = 0; i < 4 && accept(listener); ++i) {}
        const auto now = Clock::now();
        for (auto it = connections_.begin(); it != connections_.end();) {
            Connection& c = *it;
            std::string why = "too slow";
            bool stays = !c.dead && serve(c, is_ready(ready, c.socket), passed, why);
            if (stays && !c.link.admitted() && !c.closing && now - c.opened > milliseconds(timings_.admit_ms)) stays = false;
            if (stays) {
                ++it;
                continue;
            }
            // A player who was at the table and was not already said to be gone.
            if (c.link.admitted() && !c.closing) put({.type = Event::Type::leave, .peer = c.id, .reason = why});
            it = connections_.erase(it);
        }
    }

    bool accept(int listener) {
        const int socket = platform::accept_tcp(listener);
        if (socket < 0) return false;
        // Of those who are not at the table only a few are kept, the newest: connections that say nothing cannot keep
        // a player out.
        const auto stranger = [](const Connection& c) { return !c.link.admitted(); };
        if (static_cast<std::size_t>(std::ranges::count_if(connections_, stranger)) >= kMostStrangers)
            connections_.erase(std::ranges::find_if(connections_, stranger));
        connections_.emplace_back(socket, Link::host_side()).metered = true;
        return true;
    }

    bool handle(Connection& c, Link::Got& frame, std::string& why) override {
        switch (frame.kind) {
        case Link::Kind::hello: {
            const auto seated = std::ranges::count_if(connections_, [](const Connection& one) { return one.link.admitted() && !one.closing; });
            if (static_cast<std::uint32_t>(seated) >= std::min(table_.players, kMostPlayers)) {
                c.link.say(Link::Kind::refuse, "the table is full");
                c.end_after_pending();
                return true;
            }
            c.id = next_++;
            c.link.admit(c.id, table_.name);
            put({.type = Event::Type::join, .peer = c.id, .name = std::move(frame.name)});
            return true;
        }
        case Link::Kind::text:
        case Link::Kind::bytes:
            put({.type = Event::Type::message, .peer = c.id, .data = std::move(frame.data), .bytes = frame.kind == Link::Kind::bytes});
            return true;
        case Link::Kind::bye: why = "left"; return false;
        default: return true;
        }
    }

    void farewell() override {
        std::vector<Connection*> all;
        for (Connection& c : connections_) {
            if (c.link.admitted() && !c.closing) c.link.say(Link::Kind::bye, "the host left");
            all.push_back(&c);
        }
        flush(all);
        connections_.clear();
    }

    Hosting table_;
    std::uint16_t port_;
    int four_ = -1, six_ = -1;
    std::list<Connection> connections_;
    std::uint32_t next_ = kHost + 1;
};

class TcpPlayer final : public Tcp {
public:
    TcpPlayer(const Timings& timings, const Joining& who) : Tcp(timings) {
        const auto address = split_address(who.address, who.port);
        if (!address || (address->host != "127.0.0.1" && address->host != "::1" && address->host != "localhost")) {
            put({.type = Event::Type::failed, .reason = "only tables on this machine can be joined so far (127.0.0.1, ::1, localhost)"});
            return;
        }
        const int socket = platform::connect_loopback(address->port, address->host == "::1");
        if (socket < 0) {
            put({.type = Event::Type::failed, .reason = "there is no table at this address"});
            return;
        }
        connection_ = std::make_unique<Connection>(socket, Link::player_side(who.name));
        start();
    }
    ~TcpPlayer() override { stop(); }

    void send(std::uint32_t, std::string_view data, bool bytes) override {
        if (data.size() > kMostMessage) return;
        {
            const std::lock_guard lock(mutex_);
            if (!connection_ || !connection_->link.admitted() || connection_->dead) return;
            if (!give(*connection_, data, bytes)) connection_->dead = true;
        }
        wake();
    }

private:
    void prepare(std::vector<platform::Waiting>& out) override {
        if (!connection_) return;
        if (connected_) want(*connection_, out);
        else out.push_back({.socket = connection_->socket, .write = true});
    }

    void work(std::span<const platform::Waiting> ready, milliseconds passed) override {
        if (!connection_) return;
        Connection& c = *connection_;
        std::string why = "the host cannot take in as much";
        const bool admitted = c.link.admitted();
        bool stays = !c.dead;
        const bool is = is_ready(ready, c.socket);
        if (stays && !connected_) {
            if (is) {
                connected_ = !platform::connect_failed(c.socket);
                stays = connected_;
                why = "there is no table at this address";
            }
        } else if (stays) {
            stays = serve(c, is, passed, why);
        }
        if (stays && !c.link.admitted() && Clock::now() - c.opened > milliseconds(timings_.admit_ms)) {
            stays = false;
            why = "no answer";
        }
        if (stays) return;
        put({.type = admitted || c.link.admitted() ? Event::Type::lost : Event::Type::failed, .reason = why});
        connection_.reset();
    }

    bool handle(Connection&, Link::Got& frame, std::string& why) override {
        switch (frame.kind) {
        case Link::Kind::welcome: put({.type = Event::Type::joined, .peer = frame.peer, .name = std::move(frame.name)}); return true;
        case Link::Kind::text:
        case Link::Kind::bytes:
            put({.type = Event::Type::message, .peer = kHost, .data = std::move(frame.data), .bytes = frame.kind == Link::Kind::bytes});
            return true;
        case Link::Kind::refuse:
        case Link::Kind::bye: why = std::move(frame.data); return false;
        default: return true;
        }
    }

    void farewell() override {
        if (!connection_ || !connection_->link.admitted()) return;
        connection_->link.say(Link::Kind::bye);
        flush({connection_.get()});
    }

    std::unique_ptr<Connection> connection_;
    bool connected_ = false;
};

class TcpCarrier final : public Carrier {
public:
    explicit TcpCarrier(const Timings& timings) : timings_(timings) {}
    std::unique_ptr<Session> host(const Hosting& table) override { return std::make_unique<TcpHost>(timings_, table); }
    std::unique_ptr<Session> join(const Joining& player) override { return std::make_unique<TcpPlayer>(timings_, player); }

private:
    Timings timings_;
};

}  // namespace

std::shared_ptr<Carrier> tcp_carrier(const Timings& timings) { return std::make_shared<TcpCarrier>(timings); }

}  // namespace aether::net
