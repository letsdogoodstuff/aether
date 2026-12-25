#include <deque>
#include <map>
#include <mutex>

#include "aether/net/noise.h"
#include "aether/net/session.h"
#include "waiting.h"

namespace aether::net {
namespace {

struct Table;

struct Hub {
    std::mutex mutex;
    std::map<std::uint16_t, Table*> tables;
};

struct Seat {
    WaitingEvents inbox;
    Table* table = nullptr;  // null once it is over for this player
    std::uint32_t id = 0;
    std::string who;
};

struct Table {
    WaitingEvents inbox;
    Hosting what;
    std::map<std::uint32_t, Seat*> seats;
    std::uint32_t next = kHost + 1;

    // A seat goes: its player hears why unless it left of itself, and the host hears that it went.
    void remove(Seat& seat, const std::string& reason, bool tell_player) {
        if (tell_player) seat.inbox.put({.type = Event::Type::lost, .reason = reason});
        seats.erase(seat.id);
        seat.table = nullptr;
        inbox.put({.type = Event::Type::leave, .peer = seat.id, .reason = reason});
    }
};

class MemoryHost final : public Session {
public:
    MemoryHost(std::shared_ptr<Hub> hub, const Hosting& what) : hub_(std::move(hub)) {
        const std::lock_guard lock(hub_->mutex);
        table_.what = what;
        table_.next = std::max(table_.next, what.first_peer);
        if (table_.what.table.empty()) table_.what.table = make_table_id();
        if (!key_of_room_code(what.code)) table_.inbox.put({.type = Event::Type::failed, .reason = "a table needs a room code"});
        else if (hub_->tables.try_emplace(what.port, &table_).second) table_.inbox.put({.type = Event::Type::hosting, .table = table_.what.table});
        else table_.inbox.put({.type = Event::Type::failed, .reason = "the port is taken"});
    }
    ~MemoryHost() override {
        const std::lock_guard lock(hub_->mutex);
        for (auto& [id, seat] : table_.seats) {
            seat->inbox.put({.type = Event::Type::lost, .reason = "the host left"});
            seat->table = nullptr;
        }
        const auto it = hub_->tables.find(table_.what.port);
        if (it != hub_->tables.end() && it->second == &table_) hub_->tables.erase(it);
    }
    std::vector<Event> poll(std::size_t most_events, std::size_t most_bytes, std::span<const std::uint32_t> hold) override {
        const std::lock_guard lock(hub_->mutex);
        return table_.inbox.take(most_events, most_bytes, hold);
    }
    void drop(std::uint32_t player, std::string_view reason) override {
        const std::lock_guard lock(hub_->mutex);
        table_.inbox.silence(player);  // also of one who has left since
        const auto found = table_.seats.find(player);
        if (found == table_.seats.end()) return;
        Seat& seat = *found->second;
        seat.inbox.put({.type = Event::Type::lost, .reason = std::string(reason.empty() ? "the host put you out" : reason)});
        table_.seats.erase(found);
        seat.table = nullptr;
        table_.inbox.put({.type = Event::Type::leave, .peer = player, .reason = "put out: " + std::string(reason)});
    }
    std::vector<std::string> addresses() const override {
        const std::lock_guard lock(hub_->mutex);
        if (!table_.what.open) return {};
        return {"memory:" + std::to_string(table_.what.port)};  // nothing is opened: tests see that it was asked for
    }
    void set_code(std::string_view code) override {
        const std::lock_guard lock(hub_->mutex);
        if (key_of_room_code(code)) table_.what.code = code;
    }
    void send(std::uint32_t to, std::string_view data, bool bytes) override {
        const std::lock_guard lock(hub_->mutex);
        std::vector<Seat*> slow;
        for (auto& [id, seat] : table_.seats) {
            if (to != 0 && to != id) continue;
            // Messages come all or none: a player who does not take them in goes.
            if (seat->inbox.bytes(kHost) + data.size() > kMostQueued) slow.push_back(seat);
            else seat->inbox.put({.type = Event::Type::message, .peer = kHost, .data = std::string(data), .bytes = bytes});
        }
        for (Seat* seat : slow) table_.remove(*seat, "too slow", true);
    }

private:
    std::shared_ptr<Hub> hub_;
    Table table_;
};

class MemoryPlayer final : public Session {
public:
    MemoryPlayer(std::shared_ptr<Hub> hub, const Joining& who) : hub_(std::move(hub)) {
        const std::lock_guard lock(hub_->mutex);
        const auto address = split_address(who.address, who.port);
        const auto it = hub_->tables.find(address ? address->port : 0);
        if (it == hub_->tables.end()) {
            seat_.inbox.put({.type = Event::Type::failed, .reason = "there is no table at this address"});
            return;
        }
        Table& table = *it->second;
        const auto key = key_of_room_code(who.code);
        if (!key) {
            seat_.inbox.put({.type = Event::Type::failed, .reason = "that is no room code"});
            return;
        }
        if (*key != *key_of_room_code(table.what.code)) {
            seat_.inbox.put({.type = Event::Type::failed, .reason = "the host did not let us in"});
            return;
        }
        const std::string mine = who_of(public_of(player_secret(who.identity.value_or(make_identity()), table_hash(table.what.table))));
        Seat* old = nullptr;
        for (auto& [id, seat] : table.seats)
            if (seat->who == mine) old = seat;
        if (!old && table.seats.size() >= table.what.players) {
            seat_.inbox.put({.type = Event::Type::failed, .reason = "the table is full"});
            return;
        }
        seat_.table = &table;
        seat_.id = old ? old->id : table.next++;
        seat_.who = mine;
        if (old) {
            old->inbox.put({.type = Event::Type::lost, .reason = "this seat was taken over by another connection of yours"});
            old->table = nullptr;
        }
        table.seats.insert_or_assign(seat_.id, &seat_);
        table.inbox.put({.type = old ? Event::Type::back : Event::Type::join, .peer = seat_.id, .name = who.name, .who = mine});
        seat_.inbox.put({.type = Event::Type::joined, .peer = seat_.id, .name = table.what.name});
    }
    ~MemoryPlayer() override {
        const std::lock_guard lock(hub_->mutex);
        if (seat_.table) seat_.table->remove(seat_, "left", false);
    }
    std::vector<Event> poll(std::size_t most_events, std::size_t most_bytes, std::span<const std::uint32_t> hold) override {
        const std::lock_guard lock(hub_->mutex);
        return seat_.inbox.take(most_events, most_bytes, hold);
    }
    void send(std::uint32_t, std::string_view data, bool bytes) override {
        const std::lock_guard lock(hub_->mutex);
        Table* const table = seat_.table;
        if (!table) return;
        if (data.size() > table->what.max_message) table->remove(seat_, "a message longer than this table takes", true);
        else if (table->inbox.bytes(seat_.id) + data.size() > kMostQueued) table->remove(seat_, "the host cannot take in as much", true);
        else table->inbox.put({.type = Event::Type::message, .peer = seat_.id, .data = std::string(data), .bytes = bytes});
    }

private:
    std::shared_ptr<Hub> hub_;
    Seat seat_;
};

class Memory final : public Carrier {
public:
    std::unique_ptr<Session> host(const Hosting& table) override { return std::make_unique<MemoryHost>(hub_, table); }
    std::unique_ptr<Session> join(const Joining& player) override { return std::make_unique<MemoryPlayer>(hub_, player); }

private:
    std::shared_ptr<Hub> hub_ = std::make_shared<Hub>();
};

}  // namespace

std::shared_ptr<Carrier> memory_carrier() { return std::make_shared<Memory>(); }

}  // namespace aether::net
