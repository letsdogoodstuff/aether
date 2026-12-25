// Tables over TCP. Each has one thread that does all the reading and writing; the game's thread queues and picks up.

#include <algorithm>
#include <array>
#include <ranges>
#include <charconv>
#include <atomic>
#include <chrono>
#include <deque>
#include <format>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "aether/net/link.h"
#include "aether/net/noise.h"
#include "aether/net/session.h"
#include "aether/platform/sockets.h"
#include "waiting.h"

namespace aether::net {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

// Connections without a seat: those that have not shown the code, and those that have. When there are too many, the
// oldest of the address that holds the most goes, and one that has shown the code never for one that has not.
constexpr std::size_t kMostStrangers = 64, kStrangersEach = 16, kMostUnseated = 16, kUnseatedEach = 4;
constexpr std::size_t kMostAddresses = 1024;  // whose failures are remembered
constexpr std::size_t kMostAllowances = 2 * kMostAddresses;
// Seats taken from one address in a minute: each comes with what it may queue while the game loads.
constexpr std::size_t kJoinsAMinute = 60;
constexpr std::size_t kMostCarried = 64;  // addresses whose counts go on to a table that is opened again
// After that, for this long, nobody starts with a burst: whoever can crash a host gets none back by doing so.
constexpr std::chrono::seconds kNoBurst{60};
constexpr std::size_t kMostDeparted = 64;  // whose waiting words may still give way
// Frames that may arrive from one player, and from all of one address.
constexpr double kFramesPerSecond = 200, kBurst = 1000, kAddressShare = 4, kNeighbourFrames = 100;
constexpr milliseconds kWake{50}, kLastWords{300};
constexpr std::string_view kTakenOver = "this seat was taken over by another connection of yours";

// What may still arrive. It outlasts the connection, so that joining again brings no new allowance.
struct Allowance {
    double rate = kFramesPerSecond, most = kBurst, frames = kBurst;
    Clock::time_point at = Clock::now();
    void refill() {
        const auto now = Clock::now();
        frames = std::min(most, frames + rate * std::chrono::duration<double>(now - at).count());
        at = now;
    }
};

struct Connection {
    int socket = -1;
    Link link;
    std::uint32_t id = 0;
    Clock::time_point opened = Clock::now(), heard = opened, said = opened, ends{};
    std::string address;     // at the host: where it came from
    std::shared_ptr<Allowance> own = std::make_shared<Allowance>(), house;  // house: of the address
    Clock::time_point after{};  // at the host: nothing is read before then
    bool closing = false;    // only what is pending is still sent
    bool dead = false;
    bool metered = false;  // at the host: how fast the other side may send is limited
    bool mute = false;     // at the host: it failed the handshake; nothing is said, and `ends` closes it

    Connection(int s, Link l) : socket(s), link(std::move(l)) {}
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    ~Connection() { platform::close_socket(socket); }

    void end_after_pending() {
        closing = true;
        ends = Clock::now() + kLastWords;
    }
};

std::vector<Adapter> adapters() {
    std::vector<Adapter> out;
    for (platform::Interface& one : platform::interfaces()) out.push_back({std::move(one.name), std::move(one.addresses)});
    return out;
}

// What both kinds of table share: the thread, the events that wait for the game, and the reading and writing.
class Tcp : public Session {
public:
    std::vector<Event> poll(std::size_t most_events, std::size_t most_bytes, std::span<const std::uint32_t> hold) override {
        std::vector<Event> out;
        {
            const std::lock_guard lock(mutex_);
            out = events_.take(most_events, most_bytes, hold);
        }
        if (!out.empty()) wake();  // there may be room to read again
        return out;
    }

public:
    void end() override {
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake();
    }
    bool done() const override { return !thread_.joinable() || finished_; }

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
        end();
        if (thread_.joinable()) thread_.join();
    }
    void wake() {
        if (wake_in_ >= 0) (void)platform::send_some(wake_in_, "!");
    }
    void put(Event event) { events_.put(std::move(event)); }
    // Whether more may be read from this one now.
    bool taking(const Connection& c) const {
        if (c.metered) {
            c.own->refill();
            if (c.house) c.house->refill();
            if (c.own->frames < 1 || (c.house && c.house->frames < 1)) return false;
        }
        return events_.room(c.metered ? c.id : kHost);
    }

    // Queues a message, unless the other side has not been taking what it is sent.
    static bool give(Connection& c, std::string_view data, bool bytes) {
        if (c.link.pending().size() + data.size() > kMostQueued + 64) return false;
        c.link.say(bytes ? Link::Kind::bytes : Link::Kind::text, data);
        return true;
    }

    void want(const Connection& c, std::vector<platform::Waiting>& out) const {
        out.push_back({.socket = c.socket, .read = c.closing || c.mute || (Clock::now() >= c.after && taking(c)), .write = !c.link.pending().empty()});
    }

    // Reads and writes what can be. False when the connection is over, for the reason given.
    bool serve(Connection& c, bool ready, std::unique_lock<std::mutex>& lock, std::string& why) {
        const auto now = Clock::now();
        const bool reading = c.closing || c.mute || (now >= c.after && taking(c));
        if (!reading) c.heard = now;  // not its silence but ours
        // One that is not being read, its queue full or its allowance used up, would keep its seat after hanging up.
        if (!reading && c.metered && !c.closing && !c.mute && platform::hung_up(c.socket)) {
            why = "connection lost";
            return false;
        }
        if (ready && reading) {
            char buffer[std::size_t{1} << 16];
            const auto got = platform::receive_some(c.socket, buffer);
            if (got == 0 || (got < 0 && !platform::again())) {
                why = "connection lost";
                return false;
            }
            if (got > 0) {
                c.heard = now;
                if (!c.closing && !c.mute) c.link.receive({buffer, static_cast<std::size_t>(got)});
            }
        }
        if (c.mute) return now < c.ends;
        if (!c.closing) {
            // What is not taken now stays where it is, and nothing more is read until it has been.
            while (!c.closing && taking(c)) {
                // Opening a message is the costly part. At the table it touches nothing that the game's thread does, so
                // the game is not made to wait for it.
                const bool free = c.link.admitted();
                if (free) lock.unlock();
                auto frame = c.link.next();
                if (free) lock.lock();
                if (!frame || c.closing) break;
                if (c.metered) {
                    c.own->frames -= 1;
                    if (c.house) c.house->frames -= 1;
                }
                if (!handle(c, *frame, why)) return false;
                if (c.closing) break;
            }
            if (c.metered && !c.house && c.link.secured()) showed(c);
            if (!c.link.broken().empty()) {
                if (c.metered && !c.link.shown()) {  // the host's side of a stranger
                    c.mute = true;
                    c.link.discard_pending();
                    c.ends = now + milliseconds(timings_.refuse_ms);
                    guessed_wrong(c);
                    return true;
                }
                why = c.link.broken();
                if (c.metered) {  // the player is told why
                    c.link.say(Link::Kind::bye, why);
                    (void)write(c);
                }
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
    virtual void work(std::span<const platform::Waiting> ready, std::unique_lock<std::mutex>& lock) = 0;
    virtual bool handle(Connection& c, Link::Got& frame, std::string& why) = 0;
    virtual void farewell() = 0;
    virtual void guessed_wrong(const Connection&) {}
    virtual void showed(Connection&) {}  // at the host: it has the code

    mutable std::mutex mutex_;
    Timings timings_;

private:
    void run() {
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
            std::unique_lock lock(mutex_);
            work(std::span(waits).subspan(1), lock);
        }
        {
            const std::lock_guard lock(mutex_);
            farewell();
        }
        finished_ = true;
    }

protected:
    WaitingEvents events_;

private:
    std::thread thread_;
    int wake_in_ = -1, wake_out_ = -1;
    bool stopping_ = false;
    std::atomic<bool> finished_{false};
};

bool is_ready(std::span<const platform::Waiting> waits, int socket) {
    return std::ranges::any_of(waits, [socket](const platform::Waiting& w) { return w.socket == socket && w.ready; });
}

class TcpHost final : public Tcp {
public:
    TcpHost(const Timings& timings, const Hosting& table) : Tcp(timings), table_(table), port_(table.port) {
        next_ = std::max(next_, table.first_peer);
        if (table.first_peer != 0) no_burst_until_ = Clock::now() + kNoBurst;
        recall(table.limits);
        const auto key = key_of_room_code(table.code);
        wipe(table_.code);
        if (table_.table.empty()) table_.table = make_table_id();
        table_hash_ = table_hash(table_.table);
        table_.max_message = std::min(table_.max_message, kMostMessage);
        if (!key) {
            put({.type = Event::Type::failed, .reason = "a table needs a room code"});
            return;
        }
        key_ = *key;
        const bool open = table_.open && !timings_.loopback_only_for_tests;
        four_ = open ? platform::listen_open(port_, false) : platform::listen_loopback(port_, false);
        if (four_ < 0) {
            put({.type = Event::Type::failed, .reason = "the port is taken"});
            return;
        }
        std::uint16_t same = port_;
        // Other machines come over IPv4 alone for now: what limits an address cannot tell IPv6 guests apart (they share a /64),
        // nor hold one machine that has thousands. ::1 is served as before.
        six_ = platform::listen_loopback(same, true);  // a machine may be without IPv6
        listening_ = true;
        if (table_.open) {
            // Those that a guest would be let in at.
            const std::vector<Adapter> mine = asked_adapters();
            for (const std::string& a : platform::local_addresses())
                if (a.find(':') == std::string::npos && near_through(a, a, mine)) addresses_.push_back(std::format("{}:{}", a, port_));
        }
        put({.type = Event::Type::hosting, .table = table_.table});
        start();
    }
    ~TcpHost() override {
        stop();
        platform::close_socket(four_);
        platform::close_socket(six_);
    }

    std::uint16_t port() const override { return listening_ ? port_ : 0; }
    std::vector<std::string> addresses() const override { return addresses_; }  // set before the thread starts

    // "address,failures,newest,joins,newest,locked until;" for each. The times are of the steady clock, which the
    // processes of one machine share, in ms.
    std::string limits() const override {
        const std::lock_guard lock(mutex_);
        const auto now = Clock::now();
        const auto ms = [](Clock::time_point at) { return std::chrono::duration_cast<milliseconds>(at.time_since_epoch()).count(); };
        std::string out;
        std::size_t carried = 0;
        // The locked and the guessing first: they are what must not be forgotten when there are too many.
        for (const bool guessing : {true, false}) {
            for (const auto& [address, guard] : guards_) {
                const bool wrong = now < guard.locked_until || (!guard.failures.empty() && now - guard.failures.back() <= milliseconds(timings_.lock_ms));
                const bool joined = !guard.joins.empty() && now - guard.joins.back() <= std::chrono::seconds(60);
                if (wrong != guessing || (!wrong && !joined) || carried == kMostCarried) continue;
                ++carried;
                out += std::format("{},{},{},{},{},{};", address, guard.failures.size(), guard.failures.empty() ? 0 : ms(guard.failures.back()),
                                   guard.joins.size(), guard.joins.empty() ? 0 : ms(guard.joins.back()), ms(guard.locked_until));
            }
        }
        return out;
    }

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

    void drop(std::uint32_t player, std::string_view reason) override {
        {
            const std::lock_guard lock(mutex_);
            events_.silence(player);  // also of one who has hung up since
            for (Connection& c : connections_) {
                if (c.id != player || !c.link.admitted() || c.closing) continue;
                c.link.say(Link::Kind::bye, reason.empty() ? std::string_view("the host put you out") : reason.substr(0, kMostReason));
                c.end_after_pending();
                put({.type = Event::Type::leave, .peer = player, .reason = "put out: " + std::string(reason)});
            }
        }
        wake();
    }

    void set_code(std::string_view code) override {
        const auto key = key_of_room_code(code);
        if (!key) return;
        {
            const std::lock_guard lock(mutex_);
            key_ = *key;
            // Also those who have shown the old one and have no seat yet. The thread takes them away.
            for (Connection& c : connections_)
                if (!c.link.admitted()) c.dead = true;
        }
        wake();
    }

private:
    // The failures of one address.
    struct Guard {
        std::deque<Clock::time_point> failures, joins;
        Clock::time_point locked_until{}, next_newcomer{};
    };

    void prepare(std::vector<platform::Waiting>& out) override {
        if (Clock::now() >= accept_after_) {
            out.push_back({.socket = four_, .read = true});
            out.push_back({.socket = six_, .read = true});
        }
        for (const Connection& c : connections_) want(c, out);
    }

    void work(std::span<const platform::Waiting> ready, std::unique_lock<std::mutex>& lock) override {
        for (const int listener : {four_, six_})
            if (listener >= 0 && is_ready(ready, listener))
                for (int i = 0; i < 32 && accept(listener); ++i) {}
        for (auto it = connections_.begin(); it != connections_.end();) {
            Connection& c = *it;
            std::string why = "too slow";
            bool stays = !c.dead && serve(c, is_ready(ready, c.socket), lock, why);
            if (stays && !c.link.admitted() && !c.closing && !c.mute && Clock::now() - c.opened > milliseconds(timings_.admit_ms)) stays = false;
            if (stays) {
                ++it;
                continue;
            }
            // A player who was at the table and was not already said to be gone.
            if (c.link.admitted() && !c.closing) {
                put({.type = Event::Type::leave, .peer = c.id, .reason = why});
                if (departed_.size() >= kMostDeparted) departed_.erase(departed_.begin());
                departed_.push_back(c.id);
            }
            it = connections_.erase(it);
        }
        // A household's rate grows with those of it who have a seat, so that loud ones do not use up a quiet one's.
        std::map<Allowance*, std::size_t> seated;
        for (const Connection& c : connections_)
            if (c.house && c.link.admitted() && !c.closing) ++seated[c.house.get()];
        for (const auto& [house, players] : seated) {
            const double share = std::max(kAddressShare, static_cast<double>(players));
            house->rate = kFramesPerSecond * share;
            house->most = kBurst * share;
        }
        // Those who have the code and take no seat are not without limit either.
        while (crowd([](const Connection& c) { return !c.link.admitted() && c.link.shown(); }, kMostUnseated, kUnseatedEach, {})) {}
    }

    // Of the connections that `of` picks: if there are more than `most`, or more than `each` of one address, the oldest
    // of the address that holds the most goes. With `coming`, room is made for one more of that address.
    bool crowd(bool (*of)(const Connection&), std::size_t most, std::size_t each, const std::string& coming) {
        std::map<std::string_view, std::size_t> by;
        std::size_t all = 0;
        for (const Connection& c : connections_)
            if (of(c)) ++by[c.address], ++all;
        const std::size_t room = coming.empty() ? 0 : 1;
        std::string_view busiest;
        std::size_t held = 0;
        for (const Connection& c : connections_)  // oldest first: among equals, the address of the oldest
            if (of(c) && by[c.address] > held) busiest = c.address, held = by[c.address];
        std::string_view from;
        if (!coming.empty() && by.contains(coming) && by[coming] + room > each) from = coming;
        else if (held > each || (all != 0 && all + room > most)) from = busiest;
        else return false;
        const auto oldest = std::ranges::find_if(connections_, [&](const Connection& c) { return of(c) && c.address == from; });
        if (oldest == connections_.end()) return false;
        if (oldest->link.admitted()) return false;
        connections_.erase(oldest);
        return true;
    }

    // A first message that failed. Nothing but the room code would have passed, so each is a guess.
    void guessed_wrong(const Connection& c) override {
        const auto now = Clock::now();
        Guard& guard = guard_of(c.address, now);
        forget_old(guard, now);
        guard.failures.push_back(now);
        if (guard.failures.size() >= static_cast<std::size_t>(timings_.lock_after)) {
            guard.locked_until = now + milliseconds(timings_.lock_ms);
            guard.failures.clear();
            for (Connection& other : connections_)
                if (other.address == c.address && !other.link.shown() && !other.mute) other.dead = true;
        }
    }

    // What limits() of the table before said; what does not fit is passed over.
    void recall(std::string_view limits) {
        const auto now = Clock::now();
        for (const auto part : std::views::split(limits, ';')) {
            std::array<std::string_view, 6> word;
            std::size_t n = 0;
            for (const auto field : std::views::split(std::string_view(part.begin(), part.end()), ',')) {
                if (n < word.size()) word[n] = std::string_view(field.begin(), field.end());
                ++n;
            }
            if (n != word.size() || guards_.size() >= kMostAddresses) continue;
            const auto number = [](std::string_view text) {
                std::int64_t out = 0;
                std::from_chars(text.data(), text.data() + text.size(), out);
                return out;
            };
            // Held to what can be meant before it becomes a time, which counts finer and would overflow.
            const std::int64_t latest = std::chrono::duration_cast<milliseconds>(now.time_since_epoch()).count() + timings_.lock_ms;
            const auto at = [&](std::string_view text) { return Clock::time_point(milliseconds(std::clamp<std::int64_t>(number(text), 0, latest))); };
            Guard& guard = guards_[std::string(word[0])];
            guard.failures.assign(static_cast<std::size_t>(std::clamp<std::int64_t>(number(word[1]), 0, timings_.lock_after)), std::min(at(word[2]), now));
            guard.joins.assign(static_cast<std::size_t>(std::clamp<std::int64_t>(number(word[3]), 0, kJoinsAMinute)), std::min(at(word[4]), now));
            guard.locked_until = std::min(at(word[5]), now + milliseconds(timings_.lock_ms));
        }
    }

    void forget_old(Guard& guard, Clock::time_point now) {
        while (!guard.failures.empty() && now - guard.failures.front() > milliseconds(timings_.lock_ms)) guard.failures.pop_front();
    }

    Guard& guard_of(const std::string& address, Clock::time_point now) {
        if (guards_.size() >= kMostAddresses && !guards_.contains(address)) {
            std::erase_if(guards_, [&](auto& g) {
                forget_old(g.second, now);
                return g.second.failures.empty() && now >= g.second.locked_until && (g.second.joins.empty() || now - g.second.joins.back() > std::chrono::seconds(60));
            });
            if (guards_.size() >= kMostAddresses) guards_.erase(guards_.begin());
        }
        return guards_[address];
    }

    void showed(Connection& c) override { c.house = allowance(c.address, kAddressShare); }

    std::shared_ptr<Allowance> allowance(const std::string& key, double share) {
        if (const auto found = allowances_.find(key); found != allowances_.end()) return found->second;
        const auto now = Clock::now();
        if (allowances_.size() >= kMostAddresses && now >= prune_after_) {
            // Full again long since: nothing is lost with it. Not gone through more than once a second.
            std::erase_if(allowances_, [now](const auto& a) { return a.second.use_count() == 1 && now - a.second->at > std::chrono::seconds(60); });
            prune_after_ = now + std::chrono::seconds(1);
        }
        // Never more: one that nobody holds goes.
        if (allowances_.size() >= kMostAllowances) {
            const auto idle = std::ranges::find_if(allowances_, [](const auto& a) { return a.second.use_count() == 1; });
            if (idle != allowances_.end()) allowances_.erase(idle);
        }
        auto made = std::make_shared<Allowance>(Allowance{.rate = kFramesPerSecond * share, .most = kBurst * share, .frames = kBurst * share});
        if (now < no_burst_until_) made->frames = std::min(made->frames, kNeighbourFrames);
        allowances_.emplace(key, made);
        return made;
    }

    std::vector<Adapter> asked_adapters() const { return timings_.adapters_for_tests ? timings_.adapters_for_tests() : adapters(); }

    bool accept(int listener) {
        const auto now = Clock::now();
        std::string address;
        const int socket = platform::accept_tcp(listener, &address);
        if (socket < 0) {
            // Out of file numbers the listener stays ready: not to turn without a pause.
            if (!platform::again()) accept_after_ = now + milliseconds(100);
            return false;
        }
        if (timings_.address_for_tests) address = timings_.address_for_tests();
        // An open port is reached from wherever the machine can be: only what is close by gets further.
        // Asking the system for its interfaces takes long beside the rest, and the lock is held: only for the one range
        // that needs it, and once a second.
        const auto through = [&] {
            if (now >= adapters_until_) adapters_ = asked_adapters(), adapters_until_ = now + std::chrono::seconds(1);
            return near_through(address, platform::local_of(socket), adapters_);
        };
        if (table_.open && !(near_address(address) && (near_through(address, {}, {}) || through()))) {
            platform::close_socket(socket);
            return true;
        }
        Clock::time_point after{};
        if (const auto found = guards_.find(address); found != guards_.end()) {
            Guard& guard = found->second;
            forget_old(guard, now);
            const bool slowed = guard.failures.size() >= static_cast<std::size_t>(timings_.slow_after);
            // A slowed address waits its turn, one each `slow_ms`; where the turn is too far off to be reached in time,
            // or the address is locked, it is turned away.
            if (slowed) after = std::max(now, guard.next_newcomer);
            if (now < guard.locked_until || (slowed && after - now >= milliseconds(timings_.admit_ms))) {
                platform::close_socket(socket);
                return true;
            }
            if (slowed) guard.next_newcomer = after + milliseconds(timings_.slow_ms);
        }
        (void)crowd([](const Connection& c) { return !c.link.shown(); }, kMostStrangers, kStrangersEach, address);
        Connection& c = connections_.emplace_back(socket, Link::host_side(key_, table_.max_message, table_hash_));
        c.metered = true;
        c.address = address;
        c.after = after;
        if (after > c.opened) c.opened = after;
        return true;
    }

    bool handle(Connection& c, Link::Got& frame, std::string& why) override {
        switch (frame.kind) {
        case Link::Kind::hello: {
            // The same key at the table already: the newer connection has the seat. Somebody whose line dropped comes back
            // while the old one still looks alive.
            const auto held = std::ranges::find_if(connections_, [&](const Connection& one) {
                return &one != &c && one.link.admitted() && !one.closing && one.link.who() == c.link.who();
            });
            Connection* const old = held == connections_.end() ? nullptr : &*held;
            const auto seated = std::ranges::count_if(connections_, [](const Connection& one) { return one.link.admitted() && !one.closing; });
            const bool full = !old && static_cast<std::uint32_t>(seated) >= std::min(table_.players, kMostPlayers);
            const auto now = Clock::now();
            Guard& guard = guard_of(c.address, now);
            while (!guard.joins.empty() && now - guard.joins.front() > std::chrono::seconds(60)) guard.joins.pop_front();
            const bool often = guard.joins.size() >= kJoinsAMinute;
            // What those said who have hung up gives way, if it is what keeps a newcomer out.
            if (!full && !often && events_.full()) {
                for (const std::uint32_t gone : departed_) events_.silence(gone);
                departed_.clear();
            }
            if (full || often || events_.full()) {
                c.link.say(Link::Kind::refuse, full ? "the table is full" : often ? "too many joins from this address; wait a minute" : "the table is busy");
                c.end_after_pending();
                return true;
            }
            guard.joins.push_back(now);
            c.id = old ? old->id : next_++;
            const bool neighbour = std::ranges::any_of(connections_, [&](const Connection& one) { return &one != old && one.link.admitted() && !one.closing && one.address == c.address; });
            const std::string who = c.address + '\n' + frame.name;
            const bool fresh = !allowances_.contains(who);
            c.own = allowance(who, 1);
            // A new name where somebody sits already starts with little: joining under new names brings no new bursts.
            if (fresh && neighbour) c.own->frames = kNeighbourFrames;
            c.link.admit(c.id, table_.name);
            if (old) {
                old->link.say(Link::Kind::bye, kTakenOver);
                old->end_after_pending();
            }
            put({.type = old ? Event::Type::back : Event::Type::join, .peer = c.id, .name = std::move(frame.name), .who = std::move(frame.who)});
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
        // Nobody more, from now on; the last words take a moment.
        listening_ = false;
        platform::close_socket(std::exchange(four_, -1));
        platform::close_socket(std::exchange(six_, -1));
        flush(all);
        connections_.clear();
    }

    Hosting table_;
    Key key_{}, table_hash_{};
    std::map<std::string, Guard> guards_;
    std::map<std::string, std::shared_ptr<Allowance>> allowances_;
    Clock::time_point accept_after_{}, prune_after_{}, no_burst_until_{}, adapters_until_{};
    std::vector<Adapter> adapters_;
    std::uint16_t port_;  // set before the thread starts
    std::atomic<bool> listening_{false};  // port() is asked from the game's thread
    int four_ = -1, six_ = -1;
    std::list<Connection> connections_;  // oldest first
    std::vector<std::string> addresses_;
    std::deque<std::uint32_t> departed_;
    std::uint32_t next_ = kHost + 1;
};

class TcpPlayer final : public Tcp {
public:
    TcpPlayer(const Timings& timings, const Joining& who) : Tcp(timings), name_(who.name), identity_(who.identity.value_or(make_identity())) {
        const auto address = split_address(who.address, who.port);
        const bool here = address && (address->host == "127.0.0.1" || address->host == "::1" || address->host == "localhost");
        if (!here && !who.open) {
            put({.type = Event::Type::failed, .reason = "only tables on this machine can be joined: the game or this run is not open to other machines"});
            return;
        }
        if (!here && (!address || address->host.find(':') != std::string::npos || !near_address(address->host))) {
            put({.type = Event::Type::failed, .reason = "a table is joined by the IPv4 address of a machine on the same network, as its host shows it"});
            return;
        }
        const auto key = key_of_room_code(who.code);
        if (!key) {
            put({.type = Event::Type::failed, .reason = "that is no room code"});
            return;
        }
        key_ = *key;
        port_ = address->port;
        six_ = address->host == "::1";
        if (!here) host_ = address->host;
        if (!connect()) {
            put({.type = Event::Type::failed, .reason = "there is no table at this address"});
            return;
        }
        start();
    }
    ~TcpPlayer() override {
        stop();
        wipe(identity_);
    }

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
    bool connect() {
        const int socket = host_.empty() ? platform::connect_loopback(port_, six_) : platform::connect_address(host_, port_);
        connected_ = false;
        if (socket < 0) return false;
        connection_ = std::make_unique<Connection>(socket, Link::player_side(key_, name_, &identity_));
        return true;
    }

    void prepare(std::vector<platform::Waiting>& out) override {
        if (!connection_) return;
        if (connected_) want(*connection_, out);
        else out.push_back({.socket = connection_->socket, .write = true});
    }

    void work(std::span<const platform::Waiting> ready, std::unique_lock<std::mutex>& lock) override {
        const auto now = Clock::now();
        const bool late = now - began_ > milliseconds(timings_.admit_ms);
        if (!connection_) {
            if (again_ == Clock::time_point{} || now < again_) return;
            again_ = {};
            if (!connect()) {
                put({.type = Event::Type::failed, .reason = kTurnedAway});
                return;
            }
        }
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
            stays = serve(c, is, lock, why);
        }
        if (stays && !c.link.admitted() && late) {
            stays = false;
            why = "no answer";
        }
        if (stays) return;
        // A host turns a wrong code away no sooner than `refuse_ms`. Closed before that, it has not been looked at:
        // connections that crowd in can do that, and it is tried again within the time that joining has.
        if (connected_ && !c.link.secured() && !late && now - c.opened < milliseconds(timings_.refuse_ms)) {
            connection_.reset();
            again_ = now + kWake * 2;
            tried_ = true;
            return;
        }
        // Where an earlier try reached the host, one that cannot connect is tried again too.
        if (!connected_ && tried_ && !late) {
            connection_.reset();
            again_ = now + kWake * 2;
            return;
        }
        // The host says nothing to who it will not have, whatever the reason.
        if ((connected_ && !c.link.secured()) || (tried_ && !c.link.secured())) why = kTurnedAway;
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
    std::string name_, host_;  // host_: of another machine; empty: this one
    Key key_{}, identity_;  // identity_: the same for every try
    Clock::time_point began_ = Clock::now(), again_{};
    std::uint16_t port_ = 0;
    bool six_ = false, connected_ = false, tried_ = false;
    static constexpr const char* kTurnedAway = "the host did not let us in: a wrong room code, another version, or it takes no one new just now";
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
