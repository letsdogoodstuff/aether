#include <algorithm>
#include <cmath>
#include <format>
#include <unistd.h>

#include "internal.h"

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
    out.set("engine", "aether").set("mode", "headless").set("instance", e.instance).set("pid", ::getpid());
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
    Json sim = Json::make_object();
    sim.set("state", state_name(e.sim.state)).set("tick", e.sim.tick).set("tick_hz", e.options.tick_hz);
    sim.set("systems", e.systems.size());
    out.set("simulation", std::move(sim));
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

// '*' matches any run of characters, '?' any one.
bool glob(std::string_view pattern, std::string_view text) {
    std::size_t p = 0, t = 0, star = std::string_view::npos, resume = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            resume = t;
        } else if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++resume;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

struct Condition {
    ComponentType type{};
    std::string field;
    int element = -1;  // .x .y .z
    std::string op;
    Json value;
};

// "Component" or "Component.field" (and, for conditions, ".x", ".y", ".z").
Result<std::pair<const scene::ComponentSchema*, std::vector<std::string>>> split_field(const std::string& text,
                                                                                      const std::string& path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (;;) {
        const std::size_t end = text.find('.', start);
        parts.push_back(text.substr(start, end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    const scene::ComponentSchema* schema = scene::find_component(parts[0]);
    if (!schema) return fail(ErrorCode::invalid_value, "unknown component in '" + text.substr(0, 100) + "'", path);
    if (parts.size() > 1 && std::ranges::none_of(schema->fields, [&](const auto& f) { return f.name == parts[1]; })) {
        return fail(ErrorCode::invalid_value, "unknown field in '" + text.substr(0, 100) + "'", path);
    }
    parts.erase(parts.begin());
    return std::pair{schema, parts};
}

bool compare(const Condition& c, const Json& actual) {
    const bool equal = actual == c.value;
    if (c.op == "eq") return equal;
    if (c.op == "ne") return !equal;
    if (c.op == "contains") {
        const std::string* a = actual.as_string();
        const std::string* b = c.value.as_string();
        return a && b && a->contains(*b);
    }
    const auto a = actual.as_number();
    const auto b = c.value.as_number();
    if (!a || !b) return false;
    // Fields are floats; compare in float so that "eq 0.1" and "le 0.1" agree.
    const float x = static_cast<float>(*a), y = static_cast<float>(*b);
    if (c.op == "lt") return x < y;
    if (c.op == "le") return x <= y;
    if (c.op == "gt") return x > y;
    return x >= y;
}

bool matches(const World& world, EntityId id, const Condition& c) {
    const auto value = world.component(id, c.type);
    if (!value) return false;
    const Json fields = scene::component_to_json(*value);
    const Json* field = fields.find(c.field);
    if (c.element >= 0) {
        const Json::Array* array = field->as_array();
        if (!array || static_cast<std::size_t>(c.element) >= array->size()) return false;
        field = &(*array)[static_cast<std::size_t>(c.element)];
    }
    // Vectors compare element by element, in float.
    if (const Json::Array* a = field->as_array()) {
        const Json::Array* b = c.value.as_array();
        bool equal = b && a->size() == b->size();
        for (std::size_t i = 0; equal && i < a->size(); ++i) {
            const auto x = (*a)[i].as_number(), y = (*b)[i].as_number();
            equal = x && y && !(static_cast<float>(*x) < static_cast<float>(*y)) &&
                    !(static_cast<float>(*y) < static_cast<float>(*x));
        }
        return c.op == "eq" ? equal : c.op == "ne" && !equal;
    }
    if (field->as_number() && c.value.as_number() && (c.op == "eq" || c.op == "ne")) {
        const bool equal = static_cast<float>(*field->as_number()) >= static_cast<float>(*c.value.as_number()) &&
                           static_cast<float>(*field->as_number()) <= static_cast<float>(*c.value.as_number());
        return equal == (c.op == "eq");
    }
    return compare(c, *field);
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

    Errors errors;
    std::vector<ComponentType> with;
    if (const Json* v = args.find("with")) {
        for (const Json& name : *v->as_array()) with.push_back(scene::find_component(*name.as_string())->type);
    }
    std::vector<Condition> conditions;
    if (const Json* v = args.find("where")) {
        const Json::Array& list = *v->as_array();
        for (std::size_t i = 0; i < list.size(); ++i) {
            const std::string at = index_path("where", i);
            auto split = split_field(text_of(list[i], "field"), at + ".field");
            if (!split) {
                add_error(errors, std::move(split.error().front()));
                continue;
            }
            auto& [schema, parts] = *split;
            int element = -1;
            if (parts.size() == 2) {
                element = parts[1] == "x" ? 0 : parts[1] == "y" ? 1 : parts[1] == "z" ? 2 : parts[1] == "w" ? 3 : -1;
            }
            if (parts.empty() || parts.size() > 2 || (parts.size() == 2 && element < 0)) {
                add_error(errors, {.code = ErrorCode::invalid_value, .message = "expected Component.field",
                                   .path = at + ".field"});
                continue;
            }
            conditions.push_back({schema->type, parts[0], element, text_of(list[i], "op"), *list[i].find("value")});
        }
    }
    std::vector<std::string> fields;
    if (const Json* v = args.find("fields")) {
        for (std::size_t i = 0; i < v->as_array()->size(); ++i) {
            const std::string& name = *(*v->as_array())[i].as_string();
            if (name != "path" && name != "parent" && name != "children" && name != "world_position") {
                auto split = split_field(name, index_path("fields", i));
                if (!split || split->second.size() > 1) {
                    add_error(errors, {.code = ErrorCode::invalid_value,
                                       .message = "expected path, parent, children, world_position, Component or "
                                                  "Component.field",
                                       .path = index_path("fields", i), .got = summarize(Json(name))});
                    continue;
                }
            }
            fields.push_back(name);
        }
    }

    std::vector<EntityId> candidates;
    if (const Json* v = args.find("ids")) {
        const Json::Array& list = *v->as_array();
        for (std::size_t i = 0; i < list.size(); ++i) {
            auto id = world.resolve(*list[i].as_string());
            if (!id) {
                Error e = std::move(id.error().front());
                e.path = index_path("ids", i);
                add_error(errors, std::move(e));
            } else {
                candidates.push_back(*id);
            }
        }
        std::ranges::sort(candidates);
        const auto [first, last] = std::ranges::unique(candidates);
        candidates.erase(first, last);
        std::erase_if(candidates, [&](EntityId id) {
            return std::ranges::any_of(with, [&](ComponentType t) { return !world.component(id, t); });
        });
    } else {
        candidates = world.query(with);
    }
    if (!errors.empty()) return fail(std::move(errors));

    const std::string name = text_of(args, "name");
    std::string prefix = text_of(args, "path_prefix");
    while (prefix.ends_with('/')) prefix.pop_back();
    const Json* region = args.find("region");
    Vec3 low{}, high{};
    float radius = -1;
    Vec3 center{};
    if (region) {
        const auto vec = [&](const Json& v) {
            const Json::Array& a = *v.as_array();
            return Vec3{static_cast<float>(*a[0].as_number()), static_cast<float>(*a[1].as_number()),
                        static_cast<float>(*a[2].as_number())};
        };
        if (region->find("center") && region->find("radius") && !region->find("min") && !region->find("max")) {
            center = vec(*region->find("center"));
            radius = static_cast<float>(*region->find("radius")->as_number());
        } else if (region->find("min") && region->find("max") && !region->find("center") && !region->find("radius")) {
            low = vec(*region->find("min"));
            high = vec(*region->find("max"));
        } else {
            return fail(ErrorCode::invalid_value, "give center and radius, or min and max", "region");
        }
    }
    const auto inside = [&](EntityId id) {
        const Mat4 m = *world.world_transform(id);
        const Vec3 p{m.m[12], m.m[13], m.m[14]};
        if (radius >= 0) {
            const float x = p.x - center.x, y = p.y - center.y, z = p.z - center.z;
            return x * x + y * y + z * z <= radius * radius;
        }
        return p.x >= low.x && p.x <= high.x && p.y >= low.y && p.y <= high.y && p.z >= low.z && p.z <= high.z;
    };

    std::size_t limit = 50;
    if (const Json* v = args.find("limit")) limit = static_cast<std::size_t>(*v->as_number());
    limit = std::min(limit, engine.options.max_page);
    EntityId after{};
    if (const Json* v = args.find("after")) {
        const auto parsed = parse_entity_id(*v->as_string());
        if (!parsed) return fail(ErrorCode::invalid_value, "after is the next_after of the previous page", "after");
        after = *parsed;
    }
    const bool count_only = args.find("count_only") && *args.find("count_only")->as_bool();

    std::size_t total = 0, remaining = 0, seen = 0;
    std::vector<EntityId> page;
    for (const EntityId id : candidates) {
        if (++seen % 1024 == 0) {
            if (auto live = call.checkpoint(); !live) return fail(std::move(live.error()));
        }
        if (!name.empty()) {
            const auto* n = world.get<scene::Name>(id);
            if (!n || !glob(name, n->value)) continue;
        }
        if (!prefix.empty()) {
            const auto path = world.path(id);
            if (!path || !path->starts_with(prefix) || (path->size() > prefix.size() && (*path)[prefix.size()] != '/')) {
                continue;
            }
        }
        if (region && !inside(id)) continue;
        if (!std::ranges::all_of(conditions, [&](const Condition& c) { return matches(world, id, c); })) continue;
        ++total;
        if (id <= after) continue;
        ++remaining;
        if (!count_only && page.size() < limit) page.push_back(id);
    }

    // Components a transaction reads here must not change before it commits.
    std::uint32_t read = 0;
    for (const ComponentType t : with) read |= bit(t);
    for (const Condition& c : conditions) read |= bit(c.type);

    Json entities = Json::make_array();
    for (const EntityId id : page) {
        const EntityRecord record = *world.record(id);
        Json out = Json::make_object();
        out.set("id", to_string(id));
        if (const auto path = world.path(id)) out.set("path", *path);
        if (record.parent) out.set("parent", to_string(record.parent));
        std::uint32_t slots = read;
        Json components = Json::make_object();
        if (fields.empty()) {
            Json has = Json::make_array();
            for (const ComponentValue& c : record.components) has.push(scene::schema_of(scene::type_of(c)).name);
            out.set("has", std::move(has));
        }
        for (const std::string& field : fields) {
            if (field == "path" || field == "parent") continue;
            if (field == "children") {
                Json children = Json::make_array();
                for (const EntityId child : world.children(id)) children.push(to_string(child));
                out.set("children", std::move(children));
                continue;
            }
            if (field == "world_position") {
                const Mat4 m = *world.world_transform(id);
                out.set("world_position", Json(Json::Array{m.m[12], m.m[13], m.m[14]}));
                slots |= bit(ComponentType::transform) | bit(kParentSlot);
                continue;
            }
            const std::size_t dot = field.find('.');
            const std::string component = field.substr(0, dot);
            const ComponentType type = scene::find_component(component)->type;
            slots |= bit(type);
            const ComponentValue* value = component_in(record, type);
            if (!value) continue;
            const Json full = scene::component_to_json(*value);
            if (dot == std::string::npos) {
                components.set(component, full);
            } else {
                Json part = components.find(component) ? *components.find(component) : Json::make_object();
                part.set(field.substr(dot + 1), *full.find(field.substr(dot + 1)));
                components.set(component, std::move(part));
            }
        }
        if (!fields.empty()) out.set("components", std::move(components));
        entities.push(std::move(out));
        if (call.txn && slots) {
            const auto [it, fresh] = call.txn->touched.try_emplace(id);
            if (fresh) it->second.before = record;
            it->second.read |= slots;
        }
    }
    Reply reply;
    reply.result.set("total", total);
    if (!count_only) {
        reply.result.set("entities", std::move(entities));
        if (remaining > page.size() && !page.empty()) reply.result.set("next_after", to_string(page.back()));
    }
    return reply;
}

Result<Reply> session_open(Call& call) {
    if (call.session.opened) {
        return fail(ErrorCode::permission_denied, "this connection already has a session");
    }
    call.session.session = text_of(call.args, "name");
    if (call.session.session.empty() || call.session.session.size() > 128) {
        return fail(ErrorCode::invalid_value, "a session name is 1 to 128 bytes", "name");
    }
    if (const Json* v = call.args.find("scopes")) {
        call.session.scopes.clear();
        for (const Json& s : *v->as_array()) call.session.scopes.push_back(*s.as_string());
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
    registry.add({.name = "status", .doc = "Engine, scene, simulation, sessions, open transactions and limits.",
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
    registry.add({.name = "scene.query",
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
                                                   "world_position. Default: component names only", 0, 64)},
                                  {"limit", integer("Page size, default 50", 1, 200)},
                                  {"after", string("next_after of the previous page")},
                                  {"count_only", boolean("Only the total")},
                                  {"world", one_of({"authored", "running"}, "Default authored")}}),
                  .result = object({{"total", integer("Matches")}, {"entities", array(map(""), "")},
                                    {"next_after", string("Present if there is another page")}}),
                  .in_txn = true, .handler = &query});

    registry.add({.name = "session.open",
                  .doc = "Name this connection's session, optionally limiting its scopes. Once per connection.",
                  .args = object({{"name", string("Shown in history and conflicts"), true},
                                  {"previous_instance", string("The engine instance last connected to", 64)},
                                  {"scopes", array(string("e.g. scene.write:/village/**", 1024), "Default: everything", 0, 32)}}),
                  .result = object({{"session", string("")}, {"instance", string("")}}), .handler = &session_open});
    registry.add({.name = "cancel", .doc = "Cancel an earlier request of this connection that has not finished.",
                  .args = object({{"id", any("The id of the request"), true}}),
                  .result = object({{"cancelled", boolean("")}}), .handler = &cancel});
}

}  // namespace aether::nexus
