#include <fstream>

#include "input_system.h"
#include "net_system.h"

namespace aether::nexus {
namespace {

constexpr std::size_t kEventsPerTick = 64;
constexpr std::string_view kTypes[]{"hosting", "joined", "join", "leave", "message", "lost", "failed"};

Json json_of(const net::Event& e) {
    Json out = Json::make_object();
    out.set("type", std::string(kTypes[static_cast<std::size_t>(e.type)]));
    if (e.peer) out.set("peer", e.peer);
    if (!e.name.empty()) out.set("name", e.name);
    if (e.type == net::Event::Type::message) out.set(e.bytes ? "bytes" : "data", e.bytes ? base64_of(e.data) : e.data);
    if (!e.reason.empty()) out.set("reason", e.reason);
    return out;
}

Result<Reply> net_host(Call& call) {
    const Json* name = call.args.find("name");
    const Json* players = call.args.find("players");
    if (auto done = call.engine.net->host(name ? *name->as_string() : std::string(),
                                       players ? static_cast<std::uint32_t>(*players->as_number()) : net::kMostPlayers); !done) return fail(std::move(done.error()));
    return Reply{};
}

Result<Reply> net_join(Call& call) {
    const Json* name = call.args.find("name");
    if (auto done = call.engine.net->join(*call.args.find("address")->as_string(), name ? *name->as_string() : std::string()); !done) return fail(std::move(done.error()));
    return Reply{};
}

Result<Reply> net_leave(Call& call) {
    call.engine.net->leave();
    return Reply{};
}

Result<Reply> net_send(Call& call) {
    const Json* data = call.args.find("data");
    const Json* bytes = call.args.find("bytes");
    if ((data == nullptr) == (bytes == nullptr)) return fail(ErrorCode::invalid_value, "give either data (text) or bytes (base64)", "data");
    std::string decoded;
    if (bytes) {
        auto read = bytes_of(*bytes->as_string());
        if (!read) return fail(ErrorCode::invalid_value, "not base64", "bytes");
        decoded = std::move(*read);
    }
    const std::string& payload = data ? *data->as_string() : decoded;
    if (payload.size() > net::kMostMessage) return fail(ErrorCode::limit_exceeded, "a message may be 4 MiB", data ? "data" : "bytes");
    const Json* to = call.args.find("to");
    Reply reply;
    reply.result.set("sent", call.engine.net->send(to ? static_cast<std::uint32_t>(*to->as_number()) : 0, payload, bytes != nullptr));
    return reply;
}

Result<Reply> net_peers(Call& call) {
    Reply reply;
    reply.result = call.engine.net->peers();
    return reply;
}

}  // namespace

Result<NetSystem::Settings> NetSystem::allowed() const {
    Settings out;
    std::ifstream file(engine_.options.project / "network.json", std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto parsed = file.is_open() ? parse_json(text) : parse_json("{}");
    if (!parsed) return fail(ErrorCode::invalid_value, "network.json: " + parsed.error().front().message);
    const Json* enabled = parsed->find("enabled");
    out.enabled = enabled && enabled->as_bool().value_or(false);
    if (const Json* port = parsed->find("port")) {
        const auto number = port->as_uint();
        if (!number || *number < 1024 || *number > 65535) return fail(ErrorCode::invalid_value, "network.json: port is from 1024 to 65535");
        out.port = static_cast<std::uint16_t>(*number);
    }
    if (!out.enabled)
        return fail({.code = ErrorCode::permission_denied, .message = "this game does not play over the network",
                     .hint = "network.json in the project: {\"enabled\": true}"});
    return out;
}

Result<void> NetSystem::host(std::string name, std::uint32_t players) {
    if (!engine_.sim.world) return fail(ErrorCode::invalid_value, "simulation is stopped");
    const auto settings = allowed();
    if (!settings) return fail(settings.error());
    if (at_a_table()) return fail(ErrorCode::invalid_value, "this run is at a table already; net.leave first");
    role_ = "host";
    me_ = net::kHost;
    // Recorded, so that a replay is told apart from a live run before it gets here.
    pending_.push_back(Json(Json::Object{{"type", "open"}}));
    if (engine_.input->replaying()) return {};
    if (carrier_) session_ = carrier_->host({.name = std::move(name), .players = players, .port = settings->port});
    else pending_.push_back(json_of({.type = net::Event::Type::failed, .reason = "this engine has no network"}));
    return {};
}

Result<void> NetSystem::join(std::string address, std::string name) {
    if (!engine_.sim.world) return fail(ErrorCode::invalid_value, "simulation is stopped");
    const auto settings = allowed();
    if (!settings) return fail(settings.error());
    if (at_a_table()) return fail(ErrorCode::invalid_value, "this run is at a table already; net.leave first");
    if (!net::split_address(address, settings->port)) return fail(ErrorCode::invalid_value, "not host or host:port", "address");
    role_ = "player";
    pending_.push_back(Json(Json::Object{{"type", "open"}}));
    if (engine_.input->replaying()) return {};
    if (carrier_) session_ = carrier_->join({.address = std::move(address), .name = std::move(name), .port = settings->port});
    else pending_.push_back(json_of({.type = net::Event::Type::failed, .reason = "this engine has no network"}));
    return {};
}

void NetSystem::close() {
    session_.reset();
    role_.clear();
    open_ = false;
    me_ = 0;
    peers_.clear();
}

void NetSystem::leave() {
    close();
    // Nothing of the table that was left is to be heard of.
    std::erase_if(pending_, [](const Json& e) { return *e.find("type")->as_string() != "open"; });
}

bool NetSystem::send(std::uint32_t to, std::string_view data, bool bytes) {
    // By what the simulation has heard alone, so that a replay answers the same.
    if (role_ == "player") to = net::kHost;
    if (to == 0 ? peers_.empty() : !peers_.contains(to)) return false;
    if (session_) session_->send(to, data, bytes);
    return true;
}

Json NetSystem::peers() const {
    Json list = Json::make_array();
    for (const auto& [id, name] : peers_) list.push(Json(Json::Object{{"id", id}, {"name", name}}));
    return Json(Json::Object{{"role", role_}, {"me", me_}, {"peers", std::move(list)}});
}

void NetSystem::reset() {
    events_.clear();
    // The table outlasts a change of level and a saved game that is loaded; a run that starts again or ends leaves it.
    if (engine_.changing_level || engine_.keeping_table) return;
    close();
    pending_.clear();
}

void NetSystem::tick(SimContext& context) {
    Json::Array now = engine_.input->take_net();
    if (engine_.input->replaying()) {
        pending_.clear();
    } else {
        Json::Array live = std::exchange(pending_, {});
        std::ranges::move(live, std::back_inserter(now));
        if (session_)
            for (const net::Event& e : session_->poll(kEventsPerTick, net::kMostMessage)) now.push_back(json_of(e));
    }
    events_.clear();
    if (now.empty()) return;
    engine_.input->keep_net(now, context.tick());
    for (Json& e : now) {
        const std::string type = *e.find("type")->as_string();
        if (type == "open") {
            open_ = true;
            continue;
        }
        const Json* peer = e.find("peer");
        const Json* name = e.find("name");
        const auto id = peer ? static_cast<std::uint32_t>(peer->as_uint().value_or(0)) : 0;
        const std::string called = name && name->as_string() ? *name->as_string() : std::string();
        if (type == "join") {
            peers_[id] = called;
        } else if (type == "joined") {
            me_ = id;
            peers_[net::kHost] = called;
        } else if (type == "leave") {
            peers_.erase(id);
        } else if (type == "lost" || type == "failed") {
            close();
        }
        events_.push_back(std::move(e));
    }
}

void add_net(Engine::Impl& engine) {
    auto system = std::make_unique<NetSystem>(engine);
    engine.net = system.get();
    engine.systems.push_back(std::move(system));
}

void Engine::set_network(std::shared_ptr<net::Carrier> carrier) { impl_->net->set_carrier(std::move(carrier)); }

void register_net_commands(Registry& registry) {
    using namespace shape;
    const std::string where = " The game asks for the network in network.json: {\"enabled\": true, \"port\": 47800}. What happens then arrives in on_net.";
    registry.add({.name = "net.host", .game = true,
                  .doc = "Open a table for other players; this run is its host." + where,
                  .kind = CommandKind::mutation,
                  .args = object({{"name", string("What players see as the host's name", net::kMostName)},
                                  {"players", integer("Most players besides the host; default 16", 1, net::kMostPlayers)}}),
                  .result = object({}), .permission = "sim.control", .handler = &net_host});
    registry.add({.name = "net.join", .game = true, .doc = "Join a host's table." + where,
                  .kind = CommandKind::mutation,
                  .args = object({{"address", string("host:port; the port may be left out", 260), true}, {"name", string("One's own name", net::kMostName)}}),
                  .result = object({}), .permission = "sim.control", .handler = &net_join});
    registry.add({.name = "net.leave", .game = true, .doc = "Leave the table; the host closes it for all.",
                  .kind = CommandKind::mutation, .result = object({}), .permission = "sim.control", .handler = &net_leave});
    registry.add({.name = "net.send", .game = true,
                  .doc = "Send a message of up to 4 MiB, whole and in order. From a player it goes to the host; from the host to `to`, or to all.",
                  .kind = CommandKind::mutation,
                  .args = object({{"data", string("Text", net::kMostMessage)}, {"bytes", string("Or bytes, as base64", (net::kMostMessage + 2) / 3 * 4)},
                                  {"to", integer("A player's number; default all", 0, 1e9)}}),
                  .result = object({{"sent", boolean("False when there is nobody by that number")}}),
                  .permission = "sim.control", .handler = &net_send});
    registry.add({.name = "net.peers", .game = true, .doc = "Who is at the table. A player sees the host alone.",
                  .kind = CommandKind::query,
                  .result = object({{"role", string("host, player, or empty")}, {"me", integer("One's own number; the host is 1")},
                                    {"peers", array(any("{id, name}"), "The others")}}),
                  .handler = &net_peers});
}

}  // namespace aether::nexus
