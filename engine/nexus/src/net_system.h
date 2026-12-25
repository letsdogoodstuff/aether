#pragma once

// The run's table, if it has one. What happens at it reaches the simulation at the start of a tick and is recorded with the
// inputs; a run whose inputs bring such events back is a replay and opens nothing.

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "aether/net/session.h"
#include "internal.h"

namespace aether::nexus {

class NetSystem final : public SimSystem {
public:
    explicit NetSystem(Engine::Impl& engine) : engine_(engine) {}
    std::string_view name() const override { return "net"; }
    bool game_time() const override { return false; }  // a table is served while the game is paused
    void tick(SimContext& context) override;
    void reset() override;

    void set_carrier(std::shared_ptr<net::Carrier> carrier) { carrier_ = std::move(carrier); }
    Result<void> host(std::string name, std::uint32_t players, std::size_t max_message);
    Result<void> join(std::string address, std::string name, const std::string& code);
    // Of the table this run hosts; else empty. Only for who shows it: never in the record, a log or a save.
    const std::string& code() const { return code_; }
    void leave();
    bool drop(std::uint32_t player, std::string_view reason);  // false: not the host, or nobody by that number
    Result<void> new_code();                                   // of the table this run hosts
    bool send(std::uint32_t to, std::string_view data, bool bytes);
    Json peers() const;  // {role, me, peers: [{id, name}]}
    bool at_a_table() const { return !role_.empty(); }
    // Whether a table is open as far as the recorded events tell, so that a replay answers the same.
    bool table_open() const { return open_; }
    // Of this tick, for on_net.
    const Json::Array& events() const { return events_; }
    // The same for code in C++, bytes as they are. Made from what was recorded, so a replay brings the same. Valid until
    // the next tick.
    std::span<const net::Event> received() const { return received_; }
    bool send(std::uint32_t to, std::span<const std::byte> data) {
        return send(to, std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), true);
    }

private:
    struct Settings {
        bool enabled = false;
        std::uint16_t port = 47800;
    };
    Result<Settings> allowed() const;  // <project>/network.json
    void close();

    Engine::Impl& engine_;
    std::shared_ptr<net::Carrier> carrier_ = net::tcp_carrier();  // opens nothing until it is asked to
    std::unique_ptr<net::Session> session_;
    std::vector<std::unique_ptr<net::Session>> leaving_;  // still saying their last words, beside the game
    std::string role_;  // "host", "player" or none
    std::string code_;
    std::uint32_t me_ = 0;
    bool open_ = false;
    std::map<std::uint32_t, std::string> peers_;
    std::vector<net::Event> received_;
    Json::Array pending_, events_;  // what the engine itself has to tell at the next tick; what this tick brought
};

}  // namespace aether::nexus
