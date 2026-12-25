#pragma once

// The run's table, if it has one. What happens at it reaches the simulation at the start of a tick and is recorded with the
// inputs; a run whose inputs bring such events back is a replay and opens nothing.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "aether/net/noise.h"
#include "aether/net/session.h"
#include "internal.h"

namespace aether::nexus {

// An event back from the form it is recorded in.
net::Event event_of(const Json& event);

class NetSystem final : public SimSystem {
public:
    explicit NetSystem(Engine::Impl& engine) : engine_(engine) {}
    ~NetSystem() override {
        if (own_) net::wipe(*own_);
    }
    std::string_view name() const override { return "net"; }
    bool game_time() const override { return false; }  // a table is served while the game is paused
    void tick(SimContext& context) override;
    void reset() override;

    void set_carrier(std::shared_ptr<net::Carrier> carrier) { carrier_ = std::move(carrier); }
    // `code` empty: a new room code. Another is that of the table which this run hosted before it was started again.
    // `table` empty: a new one.
    Result<void> host(std::string name, std::uint32_t players, std::size_t max_message, std::string table = {}, const std::string& code = {}, std::uint32_t first_peer = 0, std::string limits = {});
    // Of the table this run hosts, for the process above: "<players> <max bytes> <next number> <code> <table> <limits or -> <name>". Else empty.
    std::string hosting() const {
        if (role_ != "host" || code_.empty()) return {};
        // The table's id is one word of that line: its spaces go as a byte that plain text never holds.
        std::string table = table_;
        std::ranges::replace(table, ' ', '\x1f');
        return std::to_string(players_) + " " + std::to_string(max_message_) + " " + std::to_string(next_peer_) + " " + code_ + " " + table + " " + limits() + " " + name_;
    }
    // What the table still counts against addresses, as one word; "-" for nothing.
    std::string limits() const {
        std::string out = session_ ? session_->limits() : std::string();
        return out.empty() ? "-" : out;
    }
    // For a snapshot: {role, peers: [ids]}; null away from a table.
    Json snapshot_state() const;
    // After a snapshot was put back into a run that is not at a table: the game still knows of the one it was at. A host's
    // game hears "leave" for each player of it, a player's game "lost".
    void broke_off(const Json& state);
    Result<void> join(std::string address, std::string name, const std::string& code);
    // Of the table this run hosts; else empty. Only for who shows it: never in the record, a log or a save.
    const std::string& code() const { return code_; }
    // Where the table this run hosts is reached from other machines. Of this computer: for showing only, like the code.
    std::vector<std::string> addresses() const { return session_ ? session_->addresses() : std::vector<std::string>(); }
    void leave();
    // That player's calls took this many steps more than were counted (commands_script.cpp), after `after` of their
    // events of this tick: written into the record. False in a replay, which reads it there.
    bool owe(std::uint32_t player, std::uint64_t steps, std::uint64_t after, std::uint64_t tick);
    bool drop(std::uint32_t player, std::string_view reason);  // false: not the host, or nobody by that number
    Result<void> new_code();                                   // of the table this run hosts
    bool send(std::uint32_t to, std::string_view data, bool bytes);
    Json peers() const;  // {role, me, peers: [{id, name}]}
    bool at_a_table() const { return !role_.empty(); }
    bool guest() const { return role_ == "player"; }
    // Whether a table is open as far as the recorded events tell, so that a replay answers the same.
    bool table_open() const { return open_; }
    // Of this tick, for on_net: the script system hands them out, to scripts and to C++ alike.
    const Json::Array& events() const { return events_; }
    bool send(std::uint32_t to, std::span<const std::byte> data) {
        return send(to, std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), true);
    }

private:
    struct Settings {
        bool enabled = false;
        std::uint16_t port = 47800;
        bool lan = false;
    };
    Result<Settings> allowed() const;  // <project>/network.json
    Result<std::array<unsigned char, 32>> identity();  // the player's secret (EngineOptions::identity)
    void close();

    Engine::Impl& engine_;
    std::shared_ptr<net::Carrier> carrier_ = net::tcp_carrier();  // opens nothing until it is asked to
    std::unique_ptr<net::Session> session_;
    std::vector<std::unique_ptr<net::Session>> leaving_;  // still saying their last words, beside the game
    std::string role_;  // "host", "player" or none
    std::string code_, name_;
    std::uint32_t players_ = 0;
    std::size_t max_message_ = 0;
    std::uint32_t me_ = 0;
    std::uint32_t next_peer_ = 0;  // one above the highest number a player of this table has had
    bool open_ = false;
    std::map<std::uint32_t, std::string> peers_;
    std::string table_;  // the id of the table this run hosts
    std::map<std::uint32_t, std::string> who_;  // at the host: of each player's key
    std::optional<std::array<unsigned char, 32>> own_;  // the secret of a run that keeps none
    Json::Array pending_, events_;  // what the engine itself has to tell at the next tick; what this tick brought
};

}  // namespace aether::nexus
