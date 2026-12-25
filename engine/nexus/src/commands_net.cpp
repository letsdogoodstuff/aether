#include <cstring>
#include <fstream>

#include "aether/net/link.h"
#include "aether/net/noise.h"
#include "aether/platform/files.h"
#include "aether/platform/process.h"
#include "input_system.h"
#include "net_system.h"

namespace aether::nexus {
namespace {

constexpr std::size_t kEventsPerTick = 64;
constexpr std::string_view kTypes[]{"hosting", "joined", "join", "leave", "message", "lost", "failed", "back"};

}  // namespace

net::Event event_of(const Json& e) {
    net::Event out;
    const auto text = [&](const char* key) {
        const Json* v = e.find(key);
        return v && v->as_string() ? *v->as_string() : std::string();
    };
    const std::string type = text("type");
    for (std::size_t i = 0; i < std::size(kTypes); ++i)
        if (type == kTypes[i]) out.type = static_cast<net::Event::Type>(i);
    if (const Json* peer = e.find("peer")) out.peer = static_cast<std::uint32_t>(peer->as_uint().value_or(0));
    out.name = text("name");
    out.reason = text("reason");
    out.who = text("who");
    out.table = text("table");
    out.bytes = e.find("bytes") != nullptr;
    out.data = out.bytes ? bytes_of(text("bytes")).value_or(std::string()) : text("data");
    return out;
}

namespace {

Json json_of(const net::Event& e) {
    Json out = Json::make_object();
    out.set("type", std::string(kTypes[static_cast<std::size_t>(e.type)]));
    if (e.peer) out.set("peer", e.peer);
    if (!e.name.empty()) out.set("name", e.name);
    if (e.type == net::Event::Type::message) out.set(e.bytes ? "bytes" : "data", e.bytes ? base64_of(e.data) : e.data);
    if (!e.reason.empty()) out.set("reason", e.reason);
    if (!e.who.empty()) out.set("who", e.who);
    if (!e.table.empty()) out.set("table", e.table);
    return out;
}

Result<Reply> net_host(Call& call) {
    const Json* name = call.args.find("name");
    const Json* players = call.args.find("players");
    const Json* longest = call.args.find("max_message_kb");
    const Json* table = call.args.find("table");
    if (auto done = call.engine.net->host(name ? *name->as_string() : std::string(),
                                          players ? static_cast<std::uint32_t>(*players->as_number()) : net::kMostPlayers,
                                          longest ? static_cast<std::size_t>(*longest->as_number()) << 10 : net::kUsualMessage,
                                          table ? *table->as_string() : std::string());
        !done)
        return fail(std::move(done.error()));
    return Reply{};
}

Result<Reply> net_join(Call& call) {
    const Json* name = call.args.find("name");
    if (auto done = call.engine.net->join(*call.args.find("address")->as_string(), name ? *name->as_string() : std::string(),
                                          *call.args.find("code")->as_string());
        !done)
        return fail(std::move(done.error()));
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

Result<Reply> net_drop(Call& call) {
    const Json* reason = call.args.find("reason");
    Reply reply;
    reply.result.set("dropped", call.engine.net->drop(static_cast<std::uint32_t>(*call.args.find("player")->as_number()),
                                                      reason ? *reason->as_string() : std::string()));
    return reply;
}

Result<Reply> net_new_code(Call& call) {
    if (auto done = call.engine.net->new_code(); !done) return fail(std::move(done.error()));
    return Reply{};
}

Result<Reply> net_code(Call& call) {
    Reply reply;
    reply.result.set("code", call.engine.net->code());
    return reply;
}

Result<Reply> net_addresses(Call& call) {
    Json list = Json::make_array();
    for (std::string& a : call.engine.net->addresses()) list.push(std::move(a));
    Reply reply;
    reply.result.set("addresses", std::move(list));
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
    const Json* lan = parsed->find("lan");
    // Both ask: the game, and whoever runs it.
    out.lan = engine_.options.open_network && lan && lan->as_bool().value_or(false);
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

bool NetSystem::owe(std::uint32_t player, std::uint64_t steps, std::uint64_t after, std::uint64_t tick) {
    if (engine_.input->replaying() || role_ != "host") return false;
    engine_.input->keep_debt(Json(Json::Object{{"type", "debt"}, {"peer", player}, {"steps", steps}, {"after", after}}), tick);
    return true;
}

bool NetSystem::drop(std::uint32_t player, std::string_view reason) {
    if (role_ != "host" || !peers_.contains(player)) return false;
    // The leave event that follows is what the simulation knows of it, and what a replay brings back.
    if (session_) session_->drop(player, reason);
    return true;
}

Result<void> NetSystem::new_code() {
    if (role_ != "host") return fail(ErrorCode::invalid_value, "only the host of a table has a room code");
    if (engine_.input->replaying()) return {};
    net::wipe(code_);
    code_ = net::make_room_code();
    if (session_) session_->set_code(code_);
    return {};
}

Result<std::array<unsigned char, 32>> NetSystem::identity() {
    namespace fs = std::filesystem;
    fs::path file = engine_.options.identity;
    if (file.empty() && engine_.options.user_identity) {
        const auto folder = platform::application_data("aether.player");
        if (!folder) return fail(folder.error());
        file = *folder / "player.key";
    }
    if (file.empty()) {
        if (!own_) own_ = net::make_identity();
        return *own_;
    }
    std::error_code error;
    if (!fs::exists(file, error)) {
        const net::Key made = net::make_identity();
        const auto written = platform::create_private_file(file, std::string_view(reinterpret_cast<const char*>(made.data()), made.size()));
        // Another run of this user may have made it just now: then that one is read.
        if (!written && written.error().front().code != ErrorCode::conflict) return fail(written.error());
    }
    // One that is damaged is not replaced: it is who the player is at every table they have sat at.
    const auto text = platform::read_file(file, 33);
    if (!text || text->size() != 32) return fail(ErrorCode::invalid_value, "the player's key file is damaged or cannot be read: " + file.string());
    net::Key out;
    std::memcpy(out.data(), text->data(), out.size());
    return out;
}

Result<void> NetSystem::host(std::string name, std::uint32_t players, std::size_t max_message, std::string table, const std::string& code, std::uint32_t first_peer, std::string limits) {
    if (!net::plain_text(table)) return fail(ErrorCode::invalid_value, "a table's id is plain text", "table");
    if (!engine_.sim.world) return fail(ErrorCode::invalid_value, "simulation is stopped");
    const auto settings = allowed();
    if (!settings) return fail(settings.error());
    if (at_a_table()) return fail(ErrorCode::invalid_value, "this run is at a table already; net.leave first");
    role_ = "host";
    me_ = net::kHost;
    // Recorded, so that a replay is told apart from a live run before it gets here; and with it what the run is from now on,
    // whether a script or a tool asked.
    pending_.push_back(Json(Json::Object{{"type", "open"}, {"name", role_}}));
    if (engine_.input->replaying()) return {};
    code_ = code.empty() ? net::make_room_code() : code;
    name_ = name, players_ = players, max_message_ = max_message;
    next_peer_ = first_peer;
    leaving_.clear();  // one that is still ending holds the port
    table_ = table.empty() ? net::make_table_id() : std::move(table);
    if (carrier_) session_ = carrier_->host({.name = std::move(name), .code = code_, .players = players, .port = settings->port, .max_message = max_message, .open = settings->lan, .first_peer = first_peer, .limits = std::move(limits), .table = table_});
    else pending_.push_back(json_of({.type = net::Event::Type::failed, .reason = "this engine has no network"}));
    return {};
}

Result<void> NetSystem::join(std::string address, std::string name, const std::string& code) {
    if (!engine_.sim.world) return fail(ErrorCode::invalid_value, "simulation is stopped");
    const auto settings = allowed();
    if (!settings) return fail(settings.error());
    if (at_a_table()) return fail(ErrorCode::invalid_value, "this run is at a table already; net.leave first");
    // A pasted address brings its surroundings along.
    constexpr std::string_view kBlank = " \t\r\n";
    address.erase(0, address.find_first_not_of(kBlank));
    address.erase(address.find_last_not_of(kBlank) + 1);
    if (!net::split_address(address, settings->port)) return fail(ErrorCode::invalid_value, "not host or host:port", "address");
    std::optional<net::Key> secret;
    if (!engine_.input->replaying()) {
        const auto own = identity();
        if (!own) return fail(own.error());
        secret = *own;
    }
    role_ = "player";
    pending_.push_back(Json(Json::Object{{"type", "open"}, {"name", role_}}));
    if (engine_.input->replaying()) return {};
    leaving_.clear();
    if (carrier_) session_ = carrier_->join({.address = std::move(address), .name = std::move(name), .code = code, .port = settings->port, .open = settings->lan, .identity = secret});
    else pending_.push_back(json_of({.type = net::Event::Type::failed, .reason = "this engine has no network"}));
    if (secret) net::wipe(*secret);
    return {};
}

void NetSystem::close() {
    // Not waited for on the game's thread.
    if (session_) {
        session_->end();
        if (!session_->done()) leaving_.push_back(std::move(session_));
        session_.reset();
    }
    role_.clear();
    open_ = false;
    net::wipe(code_);
    table_.clear();
    me_ = 0;
    next_peer_ = 0;
    peers_.clear();
    who_.clear();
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
    for (const auto& [id, name] : peers_) {
        Json one(Json::Object{{"id", id}, {"name", name}});
        if (const auto found = who_.find(id); found != who_.end()) one.set("who", found->second);
        list.push(std::move(one));
    }
    return Json(Json::Object{{"role", role_}, {"me", me_}, {"peers", std::move(list)}});
}

Json NetSystem::snapshot_state() const {
    if (role_.empty()) return {};
    Json ids = Json::make_array();
    for (const auto& [id, name] : peers_) ids.push(std::uint64_t{id});
    return Json(Json::Object{{"role", role_}, {"peers", std::move(ids)}});
}

void NetSystem::broke_off(const Json& state) {
    if (at_a_table() || engine_.input->replaying()) return;
    const Json* role = state.find("role");
    const Json* ids = state.find("peers");
    if (!role || !role->as_string()) return;
    const std::string why = "the game was started again";
    if (*role->as_string() != "host") {
        pending_.push_back(json_of({.type = net::Event::Type::lost, .reason = why}));
    } else if (ids && ids->as_array()) {
        for (const Json& id : *ids->as_array())
            pending_.push_back(json_of({.type = net::Event::Type::leave, .peer = static_cast<std::uint32_t>(id.as_uint().value_or(0)), .reason = why}));
    }
}

void NetSystem::reset() {
    events_.clear();
    // The table outlasts a change of level and a saved game that is loaded; a run that starts again or ends leaves it.
    if (engine_.changing_level || engine_.keeping_table) return;
    close();
    pending_.clear();
}

void NetSystem::tick(SimContext& context) {
    std::erase_if(leaving_, [](const auto& one) { return one->done(); });
    Json::Array now = engine_.input->take_net();
    if (engine_.input->replaying()) {
        pending_.clear();
    } else {
        Json::Array live = std::exchange(pending_, {});
        std::ranges::move(live, std::back_inserter(now));
        // Nothing more is taken from a player whose words the scripts have not caught up with.
        if (session_)
            for (const net::Event& e : session_->poll(kEventsPerTick, net::kMostMessage, players_behind(engine_))) now.push_back(json_of(e));
    }
    events_.clear();
    if (now.empty()) return;
    engine_.input->keep_net(now, context.tick());
    for (Json& e : now) {
        const std::string type = *e.find("type")->as_string();
        if (type == "open") {
            open_ = true;
            if (const Json* role = e.find("name"); role && role->as_string()) {
                role_ = *role->as_string() == "host" ? "host" : "player";
                if (role_ == "host") me_ = net::kHost;
            }
            continue;
        }
        if (type == "debt") {  // the script system's own
            events_.push_back(std::move(e));
            continue;
        }
        const Json* peer = e.find("peer");
        const Json* name = e.find("name");
        const auto id = peer ? static_cast<std::uint32_t>(peer->as_uint().value_or(0)) : 0;
        const std::string called = name && name->as_string() ? *name->as_string() : std::string();
        if (type == "join" || type == "back") {
            peers_[id] = called;
            next_peer_ = std::max(next_peer_, id + 1);
            if (const Json* who = e.find("who"); who && who->as_string()) who_[id] = *who->as_string();
        } else if (type == "joined") {
            me_ = id;
            peers_[net::kHost] = called;
        } else if (type == "leave") {
            peers_.erase(id);
            who_.erase(id);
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
                                  {"players", integer("Most players besides the host; default 16", 1, net::kMostPlayers)},
                                  {"table", string("The table's id, which the game keeps with its campaign: the \"hosting\" event brings it. Without it the "
                                                   "table is a new one, and everybody at it is somebody new", 64)},
                                  {"max_message_kb", integer("Most of one message of a player, in KiB; default 64. A longer one puts the player out", 1,
                                                             net::kMostMessage >> 10)}}),
                  .result = object({}), .permission = "sim.control", .handler = &net_host});
    registry.add({.name = "net.join", .game = true, .doc = "Join a host's table." + where,
                  .kind = CommandKind::mutation,
                  .args = object({{"address", string("host:port; the port may be left out", 260), true},
                                  {"code", string("The room code the host shows, as typed or pasted", 64), true},
                                  {"name", string("One's own name", net::kMostName)}}),
                  .result = object({}), .permission = "sim.control", .handler = &net_join});
    registry.add({.name = "net.leave", .game = true, .doc = "Leave the table; the host closes it for all.",
                  .kind = CommandKind::mutation, .result = object({}), .permission = "sim.control", .handler = &net_leave});
    registry.add({.name = "net.send", .game = true,
                  .doc = "Send a message, whole and in order. From a player it goes to the host, which takes 64 KiB unless net.host said more; "
                         "from the host, up to 4 MiB to `to`, or to all.",
                  .kind = CommandKind::mutation,
                  .args = object({{"data", string("Text", net::kMostMessage)}, {"bytes", string("Or bytes, as base64", (net::kMostMessage + 2) / 3 * 4)},
                                  {"to", integer("A player's number; default all", 0, 1e9)}}),
                  .result = object({{"sent", boolean("False when there is nobody by that number")}}),
                  .permission = "sim.control", .handler = &net_send});
    registry.add({.name = "net.code", .game = true,
                  .doc = "The room code of the table this run hosts, for the player to pass on; else empty. A script may ask in ui() alone.",
                  .kind = CommandKind::query, .result = object({{"code", string("Four groups of four")}}), .handler = &net_code});
    registry.add({.name = "net.drop", .game = true,
                  .doc = "The host puts a player out, who is told the reason. They may join again with the code: to keep them out, net.new_code.",
                  .kind = CommandKind::mutation,
                  .args = object({{"player", integer("The player's number", 2, 1e9), true}, {"reason", string("For the player", net::kMostReason)}}),
                  .result = object({{"dropped", boolean("False when there is no such player, or this run is not the host")}}),
                  .permission = "sim.control", .handler = &net_drop});
    registry.add({.name = "net.new_code", .game = true,
                  .doc = "The host's table gets a new room code and the old one ends. Who is at the table stays.",
                  .kind = CommandKind::mutation, .result = object({}), .permission = "sim.control", .handler = &net_new_code});
    registry.add({.name = "net.addresses", .game = true,
                  .doc = "Where a guest on the same network reaches the table this run hosts, as address:port; empty while it is open to this machine "
                         "alone. A script may ask in ui() alone.",
                  .kind = CommandKind::query, .result = object({{"addresses", array(any(""), "")}}), .handler = &net_addresses});
    registry.add({.name = "net.peers", .game = true, .doc = "Who is at the table. A player sees the host alone.",
                  .kind = CommandKind::query,
                  .result = object({{"role", string("host, player, or empty")}, {"me", integer("One's own number; the host is 1")},
                                    {"peers", array(any("{id, name, who}; `name` proves nothing, `who` (at the host) stands for the player's key at this table"), "The others")}}),
                  .handler = &net_peers});
}

}  // namespace aether::nexus
