#include <algorithm>
#include <format>

#include "internal.h"

namespace aether::nexus {

#ifdef AETHER_WINDOW
void register_window_commands(Registry& registry);  // commands_window.cpp
#endif

void Registry::add(CommandSpec spec) { specs_.push_back(std::move(spec)); }

void Registry::keep_game_commands() {
    std::erase_if(specs_, [](const CommandSpec& spec) { return !spec.game; });
}

const CommandSpec* Registry::find(std::string_view name) const {
    for (const CommandSpec& spec : specs_) {
        if (spec.name == name) return &spec;
    }
    return nullptr;
}

const Registry& builtin_registry() {
    static const Registry instance = [] {
        Registry out;
        register_query_commands(out);
        register_scene_commands(out);
        register_txn_commands(out);
        register_sim_commands(out);
        register_animation_commands(out);
        register_physics_commands(out);
        register_script_commands(out);
        register_author_commands(out);
        register_ui_commands(out);
        register_nav_commands(out);
        register_save_commands(out);
        register_document_commands(out);
        register_mesh_commands(out);
        register_terrain_commands(out);
        register_input_commands(out);
        register_net_commands(out);
        register_game_commands(out);
        register_guard_commands(out);
        register_audio_commands(out);
        register_asset_commands(out);
        register_pick_commands(out);
#ifndef AETHER_SHIPPED
        register_export_commands(out);
#endif
#ifdef AETHER_RENDER
        register_render_commands(out);
#endif
#ifdef AETHER_WINDOW
        register_window_commands(out);
#endif
#ifdef AETHER_SHIPPED
        out.keep_game_commands();
#endif
        return out;
    }();
    return instance;
}

namespace {
std::string_view kind_of(CommandKind kind) {
    switch (kind) {
        case CommandKind::query: return "query";
        case CommandKind::mutation: return "mutation";
        case CommandKind::job: return "job";
    }
    return "query";
}
}  // namespace

Json describe_command(const CommandSpec& spec) {
    Json out = Json::make_object();
    out.set("name", spec.name).set("version", spec.version).set("kind", kind_of(spec.kind)).set("doc", spec.doc);
    out.set("args", to_json_schema(spec.args)).set("result", to_json_schema(spec.result));
    out.set("permission", spec.permission).set("undoable", spec.undoable).set("dry_run", spec.dry_run);
    out.set("txn", spec.in_txn).set("dev_only", spec.dev_only);
    return out;
}

std::string command_help(const CommandSpec& spec) {
    std::string out = std::format("{} (v{}, {})\n  {}\n", spec.name, spec.version, kind_of(spec.kind), spec.doc);
    if (spec.undoable) out += "  Undoable.";
    if (spec.dry_run) out += " Supports --dry-run.";
    if (spec.in_txn) out += " Accepts --txn.";
    if (spec.undoable || spec.dry_run || spec.in_txn) out += "\n";
    if (!spec.args.fields.empty()) out += "Arguments:\n" + help_text(spec.args);
    if (!spec.result.fields.empty()) out += "Result:\n" + help_text(spec.result);
    return out;
}

}  // namespace aether::nexus
