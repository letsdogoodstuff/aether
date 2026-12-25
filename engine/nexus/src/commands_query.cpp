#include <algorithm>
#include <cmath>
#include <format>

#include "internal.h"
#include "aether/platform/process.h"
#include "query.h"

namespace aether::nexus {
namespace {

std::string text_of(const Json& args, std::string_view key) {
    const Json* v = args.find(key);
    return v && v->as_string() ? *v->as_string() : std::string();
}

std::string_view state_name(Simulation::State state) {
    switch (state) {
        case Simulation::State::stopped: return "stopped";
        case Simulation::State::playing: return "playing";
        case Simulation::State::paused: return "paused";
    }
    return "stopped";
}

Json limits_json(const EngineOptions& o) {
    Json out = Json::make_object();
    out.set("ops_per_batch", o.max_batch_ops).set("query_page", o.max_page).set("entities", o.max_entities);
    out.set("request_bytes", std::size_t{32} << 20).set("open_transactions", o.max_transactions);
    out.set("snapshots", o.max_snapshots).set("command_timeout_ms", o.command_timeout.count());
    out.set("txn_idle_timeout_ms", o.txn_timeout.count());
    return out;
}

Result<Reply> status(Call& call) {
    Engine::Impl& e = call.engine;
    Reply reply;
    Json& out = reply.result;
    out.set("engine", "aether").set("mode", e.window ? "window" : "headless").set("instance", e.instance).set("pid", platform::process_id());
    Json build = Json::make_object();
    build.set("version", "0.1.0").set("compiler", __VERSION__);
#ifdef NDEBUG
    build.set("type", "release");
#else
    build.set("type", "debug");
#endif
    out.set("build", std::move(build));
    out.set("project", std::filesystem::absolute(e.options.project).lexically_normal().string());
    Json scene = Json::make_object();
    scene.set("path", e.scene_path.empty() ? Json() : Json(e.scene_path)).set("dirty", e.dirty());
    scene.set("entities", e.authored.size()).set("revision", e.revision());
    out.set("scene", std::move(scene));
    out.set("recovery", e.recovery_status());
    out.set("assets", e.assets_status());
    Json sim = Json::make_object();
    sim.set("state", state_name(e.sim.state)).set("tick", e.sim.tick).set("tick_hz", e.options.tick_hz);
    sim.set("systems", e.systems.size());
    if (Json loading = loading_status(e); !loading.is_null()) sim.set("loading", std::move(loading));
    out.set("simulation", std::move(sim));
#ifdef AETHER_RENDER
    if (Json gpu = e.gpu_status(); !gpu.is_null()) out.set("gpu_failures", std::move(gpu));
#endif
    out.set("session", call.session.session);
    Json scopes = Json::make_array();
    for (const std::string& s : call.session.scopes) scopes.push(s);
    out.set("scopes", std::move(scopes));
    Json sessions = Json::make_array();
    for (const auto& [id, connection] : e.connections) sessions.push(connection.session);
    out.set("connected_sessions", std::move(sessions));
    Json transactions = Json::make_array();
    for (const auto& [id, txn] : e.transactions) {
        Json t = Json::make_object();
        t.set("txn", id).set("session", txn->session).set("label", txn->label);
        transactions.push(std::move(t));
    }
    out.set("open_transactions", std::move(transactions));
    Json errors = Json::make_array();
    for (const LogRecord& r : e.logger.query({.min_level = LogLevel::error, .limit = 5})) errors.push(r.message);
    out.set("recent_errors", std::move(errors));
    out.set("limits", limits_json(e.options));
    return reply;
}

Result<Reply> describe(Call& call) {
    Reply reply;
    const Registry& registry = builtin_registry();
    const std::string command = text_of(call.args, "command");
    const std::string component = text_of(call.args, "component");
    if (!command.empty()) {
        const CommandSpec* spec = registry.find(command);
        if (!spec) return fail(ErrorCode::not_found, "no such command", "command");
        reply.result = describe_command(*spec);
        return reply;
    }
    if (!component.empty()) {
        reply.result = scene::describe_component(scene::find_component(component)->type);
        return reply;
    }
    const std::string topic = text_of(call.args, "topic");
    if (topic.empty() || topic == "commands") {
        Json commands = Json::make_array();
        for (const CommandSpec& spec : registry.all()) {
            Json c = Json::make_object();
            c.set("name", spec.name).set("doc", spec.doc.substr(0, spec.doc.find('\n')));
            commands.push(std::move(c));
        }
        reply.result.set("commands", std::move(commands));
    }
    if (topic.empty() || topic == "components") {
        Json names = Json::make_array();
        for (const scene::ComponentSchema& c : scene::component_schemas()) {
            names.push(Json(Json::Object{{"name", c.name}, {"doc", c.doc}}));
        }
        reply.result.set("components", topic.empty() ? std::move(names) : scene::describe_components());
    }
    if (topic.empty() || topic == "limits") reply.result.set("limits", limits_json(call.engine.options));
    if (topic.empty() || topic == "errors") {
        Json codes = Json::make_array();
        for (int i = 0; i <= static_cast<int>(ErrorCode::internal); ++i) {
            codes.push(to_string(static_cast<ErrorCode>(i)));
        }
        reply.result.set("error_codes", std::move(codes));
    }
    return reply;
}

Result<Reply> log_query(Call& call) {
    LogQuery query;
    query.limit = 100;
    const std::string level = text_of(call.args, "level");
    constexpr std::array<std::string_view, 5> kLevels{"trace", "debug", "info", "warn", "error"};
    for (std::size_t i = 0; i < kLevels.size(); ++i) {
        if (level == kLevels[i]) query.min_level = static_cast<LogLevel>(i);
    }
    query.category = text_of(call.args, "category");
    query.contains = text_of(call.args, "contains");
    if (const Json* v = call.args.find("after")) {
        query.after_sequence = static_cast<std::uint64_t>(*v->as_number());
        query.from_oldest = true;
    }
    if (const Json* v = call.args.find("limit")) query.limit = static_cast<std::size_t>(*v->as_number());
    Json records = Json::make_array();
    for (const LogRecord& r : call.engine.logger.query(query)) {
        Json out = Json::make_object();
        out.set("sequence", r.sequence).set("level", kLevels[static_cast<std::size_t>(r.level)]);
        out.set("time_ms", std::chrono::duration_cast<std::chrono::milliseconds>(r.time.time_since_epoch()).count());
        out.set("category", r.category).set("message", r.message);
        if (!r.fields.is_null()) out.set("fields", r.fields);
        records.push(std::move(out));
    }
    Reply reply;
    reply.result.set("records", std::move(records)).set("dropped", call.engine.logger.dropped());
    return reply;
}

Result<Reply> query(Call& call) {
    Engine::Impl& engine = call.engine;
    const Json& args = call.args;
    const bool running = text_of(args, "world") == "running";
    if (running && call.txn) return fail(ErrorCode::invalid_value, "a transaction sees only the authored world", "world");
    if (running && !engine.sim.world) {
        return fail({.code = ErrorCode::not_found, .message = "simulation is stopped; there is no running world",
                     .path = "world", .hint = "Use sim.play or sim.step first"});
    }
    const World& world = call.txn ? call.txn->overlay : running ? *engine.sim.world : engine.authored;
    // Recorded even if it fails below: "no such entity" is an answer too.
    if (call.txn) call.txn->record_query(args);

    auto parsed = Query::parse(args, engine.options.max_page);
    if (!parsed) return fail(std::move(parsed.error()));
    parsed->mesh_bounds = [&](std::string_view reference) {
        if (call.script) await_file(engine, reference);
        return mesh_bounds(engine, reference);
    };
    const Query& q = *parsed;

    std::vector<EntityId> candidates;
    if (q.by_id) {
        Errors errors;
        for (std::size_t i = 0; i < q.ids.size(); ++i) {
            auto id = world.resolve(q.ids[i]);
            if (!id) {
                Error e = std::move(id.error().front());
                e.path = index_path("ids", i);
                add_error(errors, std::move(e));
            } else {
                candidates.push_back(*id);
            }
        }
        if (!errors.empty()) return fail(std::move(errors));
        std::ranges::sort(candidates);
        const auto [first, last] = std::ranges::unique(candidates);
        candidates.erase(first, last);
    } else {
        candidates = world.query(q.with);
    }

    std::size_t total = 0, remaining = 0, seen = 0;
    std::vector<EntityId> page;
    for (const EntityId id : candidates) {
        if (++seen % 1024 == 0) {
            if (auto live = call.checkpoint(); !live) return fail(std::move(live.error()));
        }
        if (!q.matches(world, id)) continue;
        ++total;
        if (id <= q.after) continue;
        ++remaining;
        if (!q.count_only && page.size() < q.limit) page.push_back(id);
    }

    Reply reply;
    reply.result.set("total", total);
    if (!q.count_only) {
        Json entities = Json::make_array();
        for (const EntityId id : page) entities.push(q.row(world, id));
        reply.result.set("entities", std::move(entities));
        if (remaining > page.size() && !page.empty()) reply.result.set("next_after", to_string(page.back()));
    }
    return reply;
}

Result<Reply> session_open(Call& call) {
    if (call.session.opened) {
        return fail(ErrorCode::permission_denied, "this connection already has a session");
    }
    if (call.args.find("name")) call.session.session = text_of(call.args, "name");
    if (call.session.session.empty() || call.session.session.size() > 128) {
        return fail(ErrorCode::invalid_value, "a session name is 1 to 128 bytes", "name");
    }
    if (const Json* v = call.args.find("scopes")) {
        call.session.scopes.clear();
        for (const Json& s : *v->as_array()) call.session.scopes.push_back(*s.as_string());
    }
    if (const std::string wanted = text_of(call.args, "project"); !wanted.empty()) {
        std::error_code error;
        const auto theirs = std::filesystem::weakly_canonical(std::filesystem::absolute(wanted, error), error);
        const auto ours = std::filesystem::weakly_canonical(std::filesystem::absolute(call.engine.options.project, error),
                                                            error);
        if (theirs != ours) {
            return fail({.code = ErrorCode::conflict,
                         .message = "this engine serves another project: " + ours.string() +
                                    ". Nothing was done; use that project's directory or another socket",
                         .path = "project"});
        }
    }
    call.session.opened = true;
    const std::string previous = text_of(call.args, "previous_instance");
    call.session.saw_other_instance = !previous.empty() && previous != call.engine.instance;
    Reply reply;
    reply.result.set("session", call.session.session).set("instance", call.engine.instance);
    return reply;
}

// Handled by the server as soon as it arrives; in process there is nothing left to cancel.
Result<Reply> cancel(Call&) {
    Reply reply;
    reply.result.set("cancelled", false);
    return reply;
}

}  // namespace

void register_query_commands(Registry& registry) {
    using namespace shape;
    registry.add({.name = "status", .doc = "Engine, scene, simulation, sessions, open transactions and limits. simulation.loading is there while a run waits for files: "
                                           "how many are left, which, what for, whether the clock stands meanwhile, and for how long at most if no more come.",
                  .handler = &status});
    registry.add({.name = "describe",
                  .doc = "List commands and components, or give one command's or component's full schema.",
                  .args = object({{"command", string("Command name")},
                                  {"component", component_name("Component type")},
                                  {"topic", one_of({"commands", "components", "limits", "errors"},
                                                   "Default: a summary of all")}}),
                  .handler = &describe});
    registry.add({.name = "log.query", .doc = "Recent engine log records.",
                  .args = object({{"level", one_of({"trace", "debug", "info", "warn", "error"}, "Minimum level")},
                                  {"category", string("Exact category")},
                                  {"contains", string("Substring of the message")},
                                  {"after", integer("Only records after this sequence number", 0)},
                                  {"limit", integer("Default 100", 1, 1000)}}),
                  .result = object({{"records", array(map(""), "")}, {"dropped", integer("")}}),
                  .handler = &log_query});

    const Shape vector = array(number(""), "[x,y,z]", 3, 3);
    const Shape where = object({{"field", string("Component.field, or Component.field.x"), true},
                                {"op", one_of({"eq", "ne", "lt", "le", "gt", "ge", "contains"}, "Comparison"), true},
                                {"value", any("Value to compare with"), true}});
    registry.add({.name = "scene.query", .game = true,
                  .doc = "Find entities; all filters must match. Ordered by ID and paged.",
                  .args = object({{"ids", array(string("ID or /path"), "Only these entities", 0, 1000)},
                                  {"with", array(component_name(""), "Must have all these components")},
                                  {"name", string("Name, with * and ? wildcards")},
                                  {"path_prefix", string("This path and everything below it")},
                                  {"region", object({{"center", vector}, {"radius", number("m", 0)},
                                                     {"min", vector}, {"max", vector}},
                                                    "World position within a sphere (center, radius) or box (min, max)")},
                                  {"where", array(where, "Field comparisons", 0, 16)},
                                  {"fields", array(string(""),
                                                   "Return these: Component, Component.field, path, parent, children, "
                                                   "world_position, bounds (the world box in metres around its meshes and "
                                                   "those below it: min, max, size). Default: component names only", 0, 64)},
                                  {"limit", integer("Page size, default 50", 1, 200)},
                                  {"after", string("next_after of the previous page")},
                                  {"count_only", boolean("Only the total")},
                                  {"world", one_of({"authored", "running"}, "Default authored")}}),
                  .result = object({{"total", integer("Matches")}, {"entities", array(map(""), "")},
                                    {"next_after", string("Present if there is another page")}}),
                  .in_txn = true, .handler = &query});

    registry.add({.name = "session.open",
                  .doc = "Name this connection's session, optionally limiting its scopes. Once per connection.",
                  .args = object({{"name", string("Shown in history and conflicts; omit to keep the current one")},
                                  {"previous_instance", string("The engine instance last connected to", 64)},
                                  {"project", string("Refuse unless the engine serves this project directory", 4096)},
                                  {"scopes", array(string("e.g. scene.write:/village/**", 1024), "Default: everything", 0, 32)}}),
                  .result = object({{"session", string("")}, {"instance", string("")}}), .handler = &session_open});
    registry.add({.name = "cancel", .doc = "Cancel an earlier request of this connection that has not finished.",
                  .args = object({{"id", any("The id of the request"), true}}),
                  .result = object({{"cancelled", boolean("")}}), .handler = &cancel});
}

}  // namespace aether::nexus
