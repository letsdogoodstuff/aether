#include <format>

#include "aether/nexus/registry.h"
#include "tools.h"

namespace aether::mcp {
namespace {

using nexus::CommandSpec;

const CommandSpec& command(std::string_view name) { return *nexus::builtin_registry().find(name); }

Json object_schema(Json properties, Json required = Json::make_array()) {
    Json out = Json::make_object();
    out.set("type", "object").set("properties", std::move(properties));
    if (!required.as_array()->empty()) out.set("required", std::move(required));
    out.set("additionalProperties", false);
    return out;
}

Json typed(std::string_view type, std::string doc) {
    return Json(Json::Object{{"type", type}, {"description", std::move(doc)}});
}

Json key_property() {
    return typed("string", "Repeat an earlier change safely: the key from its \"may have been applied\" error");
}

Json txn_property() { return typed("string", "Run inside this transaction (from aether_txn action=begin)"); }

// The args schema of a command, with envelope fields added.
Json from_command(std::string_view name, bool txn) {
    Json out = nexus::to_json_schema(command(name).args);
    if (txn) {
        Json properties = *out.find("properties");
        properties.set("txn", txn_property());
        out.set("properties", std::move(properties));
    }
    return out;
}

// One flat object over several commands: each property notes which actions take it.
Json action_schema(const std::vector<ActionRoute>& routes) {
    Json names = Json::make_array();
    std::vector<std::pair<std::string, const nexus::Field*>> fields;
    std::vector<std::string> users;
    for (const ActionRoute& route : routes) {
        names.push(route.action);
        for (const nexus::Field& field : command(route.command).args.fields) {
            std::size_t i = 0;
            while (i < fields.size() && fields[i].first != field.name) ++i;
            if (i == fields.size()) {
                fields.emplace_back(field.name, &field);
                users.emplace_back();
            }
            if (!users[i].empty()) users[i] += ", ";
            users[i] += route.action + (field.required ? std::string(" (required)") : std::string());
        }
    }
    Json properties = Json::make_object();
    properties.set("action", Json(Json::Object{{"type", "string"}, {"enum", std::move(names)}}));
    for (std::size_t i = 0; i < fields.size(); ++i) {
        Json schema = nexus::to_json_schema(fields[i].second->shape);
        std::string doc = fields[i].second->shape.doc;
        schema.set("description", std::format("{}{}For: {}", doc, doc.empty() ? "" : ". ", users[i]));
        properties.set(fields[i].first, std::move(schema));
    }
    properties.set("request_key", key_property());
    return object_schema(std::move(properties), Json(Json::Array{"action"}));
}

// scene.apply with the operation schema spelled out: one object holding every operation's keys.
Json apply_schema() {
    Json operation = Json::make_object();
    Json op_names = Json::make_array();
    std::vector<std::pair<std::string, const nexus::Field*>> fields;
    std::vector<std::string> users;
    for (const nexus::OpSpec& op : nexus::scene_ops()) {
        op_names.push(op.name);
        for (const nexus::Field& field : op.args.fields) {
            std::size_t i = 0;
            while (i < fields.size() && fields[i].first != field.name) ++i;
            if (i == fields.size()) {
                fields.emplace_back(field.name, &field);
                users.emplace_back();
            }
            if (!users[i].empty()) users[i] += ", ";
            users[i] += op.name + (field.required ? std::string("*") : std::string());
        }
    }
    Json properties = Json::make_object();
    properties.set("op", Json(Json::Object{{"type", "string"}, {"enum", std::move(op_names)}}));
    Json definitions = Json::make_object();
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const nexus::Field& field = *fields[i].second;
        Json schema;
        std::string doc = field.shape.doc;
        if (field.shape.kind == nexus::ShapeKind::components) {
            if (!definitions.find("components")) {
                nexus::Shape bare = field.shape;
                bare.doc.clear();
                definitions.set("components", nexus::to_json_schema(bare));
            }
            schema = Json(Json::Object{{"$ref", "#/$defs/components"}});
            if (field.name == "set") doc = "Components; fields you omit take their defaults";
        } else if (field.name == "parent") {
            schema = Json(Json::Object{{"type", Json(Json::Array{"string", "null"})}});
            doc = "Parent: ID, /path or $alias. For reparent, null means root";
        } else {
            schema = nexus::to_json_schema(field.shape);
        }
        schema.set("description", std::format("{} [ops: {}]", doc, users[i]));
        properties.set(fields[i].first, std::move(schema));
    }
    operation = object_schema(std::move(properties), Json(Json::Array{"op"}));

    Json out = object_schema(
        Json(Json::Object{
            {"ops", Json(Json::Object{{"type", "array"}, {"items", std::move(operation)}, {"maxItems", 100'000},
                                      {"description", "Applied in order, all or nothing"}})},
            {"label", typed("string", "Shown in the history")},
            {"dry_run", typed("boolean", "Check and report without changing anything")},
            {"txn", txn_property()},
            {"request_key", key_property()}}),
        Json(Json::Array{"ops"}));
    out.set("$defs", std::move(definitions));
    return out;
}

Json tool(std::string_view name, std::string description, Json schema, bool read_only) {
    Json out = Json::make_object();
    out.set("name", name).set("description", std::move(description)).set("inputSchema", std::move(schema));
    out.set("annotations", Json(Json::Object{{"readOnlyHint", read_only}, {"openWorldHint", false}}));
    return out;
}

}  // namespace

const std::vector<ActionRoute>& txn_actions() {
    static const std::vector<ActionRoute> routes{
        {"begin", "txn.begin"},           {"commit", "txn.commit"},     {"rollback", "txn.rollback"},
        {"undo", "txn.undo"},             {"redo", "txn.redo"},         {"history", "txn.history"},
        {"snapshot", "snapshot.create"},  {"snapshots", "snapshot.list"}, {"diff", "snapshot.diff"},
        {"restore", "snapshot.restore"},  {"delete_snapshot", "snapshot.delete"}};
    return routes;
}

const std::vector<ActionRoute>& sim_actions() {
    static const std::vector<ActionRoute> routes{{"play", "sim.play"},   {"pause", "sim.pause"},
                                                 {"step", "sim.step"},   {"reset", "sim.reset"},
                                                 {"keep", "sim.keep"}};
    return routes;
}

Json tool_list() {
    Json out = Json::make_array();
    out.push(tool("aether_status",
                  "Current state of the Aether engine: project directory, scene file and unsaved flag, entity count, "
                  "revision, simulation state, your session, open transactions, recent errors and limits.",
                  from_command("status", false), true));
    out.push(tool("aether_describe",
                  "Discover what the engine can do. With no arguments: every command and component name. "
                  "command=\"entity.set\" gives that command's full argument schema; component=\"SpotLight\" gives "
                  "each field's type, unit, range and default.",
                  from_command("describe", false), true));
    out.push(tool(
        "aether_query",
        "Find entities in the scene. All filters must match. Returns total and one page of entities (id, path, "
        "parent and component names; ask for values with fields). Examples: {\"with\":[\"PointLight\"],"
        "\"fields\":[\"PointLight\",\"world_position\"]}; {\"path_prefix\":\"/room\"}; {\"where\":[{\"field\":"
        "\"PointLight.lumens\",\"op\":\"gt\",\"value\":500}]}. Pass next_after back as after for the next page.",
        from_command("scene.query", true), true));
    out.push(tool(
        "aether_apply",
        "Create and edit scene content. Runs a list of operations as one atomic, undoable change: if any "
        "operation is invalid nothing changes and each error names its path, e.g. ops[3].set.Material.roughness.\n"
        "Operations (* = required): create{path, parent, set, as}; set{entity*, set*} replaces whole components; "
        "patch{entity*, patch*} changes only the given fields; remove{entity*, components*}; destroy{entity*} "
        "(with descendants); reparent{entity*, parent*, keep}; duplicate{entity*, parent, name, set, as}; "
        "scatter{count*, area*, source or set, seed, parent, name, random_yaw, scale_range}.\n"
        "Entities are referred to by ID (e_ plus 16 hex digits), by path (/room/lamp) or by a $alias set with "
        "\"as\" earlier in the same batch. Units are metres, Y is up, -Z is forward; angles are radians or "
        "{\"deg\":45}; colours are linear [r,g,b] or {\"srgb\":\"#ffb070\"}. Lights: directional lux, point and "
        "spot lumens, rect nits; directional, spot and rect lights and cameras face their -Z, so "
        "{\"deg\":[-90,0,0]} points straight down. Surfaces use the Material component. Meshes are asset "
        "references in MeshRenderer.mesh: asset:box, sphere, plane, cylinder, cone and capsule are built in and 1 m in "
        "size (the capsule 0.5 across), so scale is the size in metres; Material.base_color_texture asset:tiles gives any ground tiles of 1 m, "
        "which show scale; glTF models in the "
        "project are imported with assets.import and placed with assets.instantiate (run them with aether_command; see "
        "aether_describe). A DirectionalLight also makes a sky; a SkyLight is only needed to scale it (intensity) or for a uniform sky instead (nits).\n"
        "Example: {\"ops\":[{\"op\":\"create\",\"path\":\"/room\",\"as\":\"$room\"},{\"op\":\"create\","
        "\"parent\":\"$room\",\"path\":\"lamp\",\"set\":{\"Transform\":{\"position\":[0,2.5,0]},"
        "\"PointLight\":{\"lumens\":800}}}]}",
        apply_schema(), false));
    out.push(tool(
        "aether_txn",
        "Transactions, history and snapshots. begin returns a txn id: pass it to aether_apply and aether_query to "
        "work privately, then commit (fails with code conflict, changing nothing, if others changed what you read "
        "or wrote; the report gives base, current and proposed values and the session responsible) or rollback. "
        "undo and redo act on your session's latest change, or on a given entry from history (agents sharing one "
        "connection are one session: pass the entry your apply returned). snapshot names the "
        "current scene; diff compares two names (or \"current\"); restore goes back, as an undoable change.",
        action_schema(txn_actions()), false));
    out.push(tool(
        "aether_sim",
        "Simulation control. play or step run a copy of the scene (the running world, read it with aether_query "
        "world=\"running\"); reset discards it and the saved scene is untouched. step advances exactly N ticks of "
        "1/60 s and stays paused. keep copies chosen components from the running world back into the scene. "
        "Scripts, physics, animation and sound run only here. To press keys first: aether_command sim.input.",
        action_schema(sim_actions()), false));

    if (nexus::builtin_registry().find("capture")) {
        out.push(tool(
            "aether_capture",
            "See the scene: renders an image, returned inline and saved to the path in the result, with statistics, GPU "
            "times and the settings used. With no arguments it shows the active camera, or the whole scene if there is "
            "no camera. While there is a run it shows the running world; world=\"authored\" shows the scene itself. Examples: {\"camera\":\"/cam\"}; {\"view\":{\"frame\":\"/room/table\"}}; {\"view\":"
            "{\"position\":[4,2,6],\"look_at\":[0,1,0]},\"exposure\":\"auto\"}. Look at the warnings and at "
            "exposure: it follows the light, unless a camera has manual_exposure; then a night scene needs a lower "
            "exposure_ev100. To find faults ask for "
            "other buffers, such as normal, albedo, direct or indirect, and compare their statistics. "
            "settings {\"mode\":\"radiance\"} adds global illumination, which is light that bounces and light from "
            "emissive surfaces, and reflections of the scene. The default mode, fast, only estimates how much sky light reaches a place: closed rooms "
            "have black shadows, light does not bounce off sunlit walls, and emissive surfaces light nothing, and mirrors and metal reflect only the sky.",
            from_command("capture", true), true));
    }

    Json commands = Json::make_array();
    for (const CommandSpec& spec : nexus::builtin_registry().all()) {
        if (spec.name != "cancel" && spec.name != "session.open") commands.push(spec.name);
    }
    out.push(tool(
        "aether_command",
        "Run any engine command by name, for those without their own tool: scene.new, scene.load, scene.save, "
        "scene.validate, render.settings, log.query and the single-entity forms entity.create, .set, .patch, .remove, .destroy, "
        ".reparent, .duplicate. Get a command's arguments from aether_describe first.",
        object_schema(Json(Json::Object{
                          {"command", Json(Json::Object{{"type", "string"}, {"enum", std::move(commands)}})},
                          {"args", typed("object", "The command's arguments")},
                          {"dry_run", typed("boolean", "For commands that support it")},
                          {"txn", txn_property()},
                          {"request_key", key_property()}}),
                      Json(Json::Array{"command"})),
        false));
    return out;
}

}  // namespace aether::mcp
