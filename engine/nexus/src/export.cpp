// The export: the player program, the compiled shaders, the scenes with what they and their scripts name, and the
// scripts compiled. What a script names is found in the text of its strings; a name that is computed is not.


#include <algorithm>
#include <cctype>
#include <deque>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#include "aether/assets/database.h"
#include "aether/assets/import.h"
#include "aether/core/jobs.h"
#include "aether/core/json.h"
#include "aether/nexus/engine.h"
#include "aether/nexus/export.h"
#include "aether/platform/files.h"
#include "aether/platform/process.h"
#include "aether/ui/ui.h"
#include "export_platform.h"
#include "internal.h"

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;

// The strings written in a piece of JavaScript; of a template, the text before its first `${`.
std::vector<std::string> literals(std::string_view code) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < code.size(); ++i) {
        const char c = code[i];
        if (c == '/' && i + 1 < code.size() && code[i + 1] == '/') {
            i = std::min(code.find('\n', i), code.size());
        } else if (c == '/' && i + 1 < code.size() && code[i + 1] == '*') {
            const std::size_t end = code.find("*/", i + 2);
            i = end == std::string_view::npos ? code.size() : end + 1;
        } else if (c == '"' || c == '\'' || c == '`') {
            std::string text;
            bool whole = true;  // no `${` so far
            std::size_t j = i + 1;
            // A quote that is not closed on its line was none (in a regular expression, say).
            for (; j < code.size() && code[j] != c && (c == '`' || code[j] != '\n'); ++j) {
                if (c == '`' && code.substr(j, 2) == "${") whole = false;
                if (code[j] == '\\' && j + 1 < code.size()) ++j;
                if (whole) text += code[j];
            }
            if (j < code.size() && code[j] == c) {
                if (!text.empty()) out.push_back(std::move(text));
                i = j;
            }
        }
    }
    return out;
}

void strings_of(const Json& value, std::vector<std::string>& out) {
    if (const std::string* text = value.as_string()) out.push_back(*text);
    if (const Json::Array* array = value.as_array())
        for (const Json& one : *array) strings_of(one, out);
    if (const Json::Object* object = value.as_object())
        for (const auto& [key, one] : *object) strings_of(one, out);
}

struct Gathered {
    fs::path project;
    std::vector<std::string> all;  // the project's files, except what the engine writes; ascending
    std::set<std::string> assets, scripts;
    std::deque<std::string> new_scripts;

    // `text` may name a file, a part of one ("models/a.glb#mesh/0"), or the start of names ("sounds/step_").
    Result<void> name(std::string_view text) {
        text = text.substr(0, text.find('#'));
        if (text.starts_with("./")) text.remove_prefix(2);
        if (text.empty()) return {};
        if (std::ranges::binary_search(all, text)) return add(std::string(text));
        const std::size_t slash = text.find('/');
        if (slash == std::string_view::npos || slash == 0) return {};
        for (auto it = std::ranges::lower_bound(all, text); it != all.end() && it->starts_with(text); ++it)
            if (auto added = add(*it); !added) return added;
        return {};
    }

    Result<void> add(const std::string& path) {
        if (path.ends_with(".scene")) return {};  // all of them go along anyway
        if (path.ends_with(".ts") || path.ends_with(".js")) {
            if (!path.ends_with(".d.ts") && scripts.insert(path).second) new_scripts.push_back(path);
            return {};
        }
        assets.insert(path);
        return {};
    }
};

Result<void> write(const fs::path& path, std::string_view content) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
    if (!out) return fail(ErrorCode::permission_denied, "cannot write " + path.string());
    return {};
}

Result<void> bring(const fs::path& from, const fs::path& to) {
    std::error_code error;
    fs::create_directories(to.parent_path(), error);
    if (!error) fs::copy_file(from, to, fs::copy_options::overwrite_existing, error);
    if (error) return fail(ErrorCode::permission_denied, "cannot copy " + from.string() + ": " + error.message());
    return {};
}

// `*` is any run of characters and `?` any one, neither of them a "/".
bool matches(std::string_view pattern, std::string_view path) {
    if (pattern.empty()) return path.empty();
    if (pattern.front() == '*') return matches(pattern.substr(1), path) || (!path.empty() && path.front() != '/' && matches(pattern, path.substr(1)));
    return !path.empty() && (pattern.front() == path.front() || (pattern.front() == '?' && path.front() != '/')) && matches(pattern.substr(1), path.substr(1));
}

// Imports each of `sources` with all that it needs, textures in their final form, into cooked files in `directory`.
Result<void> cook(const fs::path& project, const std::vector<std::string>& sources, const fs::path& directory) {
    Json index = Json::make_object();
    if (!sources.empty()) {
        JobSystem jobs;
        // No limit: nothing that goes along may be trimmed away again.
        auto db = assets::AssetDatabase::open({.root = project, .cache_dir = directory, .max_cache_bytes = 0, .release_pixels = true}, jobs);
        if (!db) return std::unexpected(std::move(db.error()));
        for (const std::string& source : sources) {
            if (auto imported = (*db)->import_now(source); !imported) return std::unexpected(std::move(imported.error()));
            do {
                (*db)->wait_idle();
                (*db)->apply_completed();
            } while ((*db)->pending() != 0 || (*db)->encoding() != 0);
            const std::string key = (*db)->cache_key_of(source);
            std::error_code error;
            if (key.empty() || !fs::is_regular_file(directory / (key + ".aecook"), error))
                return fail(ErrorCode::internal, "it could not be cooked", source);
            index.set(source, key);
        }
    }
    return write(directory / "index.json", write_json(index, JsonStyle::pretty));
}

}  // namespace

Result<Json> export_game(const ExportOptions& options) {
    std::error_code error;
    const fs::path project = fs::canonical(options.project, error);
    if (error) return fail(ErrorCode::not_found, "there is no such project folder", "project");
    Json kept = Json::make_object();
    const fs::path settings_file = project / "export.json";
    if (fs::is_regular_file(settings_file, error)) {
        const auto text = platform::read_file(settings_file, 1 << 20);
        if (!text) return std::unexpected(text.error());
        auto parsed = parse_json(*text);
        if (!parsed || !parsed->as_object()) return fail(ErrorCode::invalid_value, "export.json is not a JSON object", "export.json");
        kept = std::move(*parsed);
    }
    const auto setting = [&](const std::string& given, const char* key, std::string otherwise = {}) {
        if (!given.empty()) return given;
        const Json* value = kept.find(key);
        return value && value->as_string() ? *value->as_string() : otherwise;
    };
    const std::string title = setting(options.title, "name", project.filename().string());
    const std::string mode = setting(options.mode, "mode", "fast");
    if (title.empty() || title.size() > 64 || title.starts_with('.') || title.find_first_of("/\\:") != std::string::npos)
        return fail(ErrorCode::invalid_value, "a title has 1 to 64 characters, no / \\ : and no leading dot", "name");
    if (options.out.empty()) return fail(ErrorCode::invalid_value, "say where to write the application", "out");
    if (mode != "fast" && mode != "radiance") return fail(ErrorCode::invalid_value, "the mode is fast or radiance", "mode");
    const auto layout = bundle(fs::absolute(options.out), title);
    if (!layout) return std::unexpected(layout.error());
    std::string id = setting(options.id, "id");
    if (id.empty()) {
        id = "local.";
        for (const char c : title) id += std::isalnum(static_cast<unsigned char>(c)) ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '-';
    }
    if (id.size() > 128 || id.starts_with('.') || !std::ranges::all_of(id, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-'; }))
        return fail(ErrorCode::invalid_value, "a bundle id has letters, digits, dots and hyphens", "id");
    if (!fs::is_regular_file(options.player, error)) return fail(ErrorCode::not_found, "the player program is not there: " + options.player.string(), "player");

    Gathered gathered{.project = project};
    std::vector<std::string> scenes;
    for (fs::recursive_directory_iterator it(project, fs::directory_options::follow_directory_symlink, error), end; !error && it != end; it.increment(error)) {
        const std::string name = it->path().filename().string();
        const fs::path within = it->path().lexically_relative(project);
        // What a link leads to outside the project is not the game's, as the engine has it too.
        const bool outside = platform::is_link(it->path()) && !platform::resolve_within(project, within);
        if (it->is_directory() && (outside || it.depth() > 32 || name.starts_with('.') || name.ends_with(".app") || (it.depth() == 0 && name == "saves"))) {
            it.disable_recursion_pending();
        } else if (!outside && it->is_regular_file()) {
            gathered.all.push_back(within.generic_string());
        }
    }
    if (error) return fail(ErrorCode::permission_denied, "cannot read the project: " + error.message(), "project");
    std::ranges::sort(gathered.all);
    for (const std::string& path : gathered.all)
        if (path.ends_with(".scene")) scenes.push_back(path);
    std::string start = setting(options.scene, "scene");
    if (start.empty()) start = std::ranges::contains(scenes, "main.scene") || scenes.size() != 1 ? "main.scene" : scenes.front();
    if (!std::ranges::contains(scenes, start)) return fail(ErrorCode::not_found, "there is no scene " + start + "; say which one the game starts with", "scene");

    for (const std::string& scene : scenes) {
        const auto text = platform::read_file(project / scene, std::size_t{256} << 20);
        if (!text) return std::unexpected(text.error());
        const auto parsed = parse_json(*text, {.max_bytes = std::size_t{256} << 20});
        if (!parsed) return fail(ErrorCode::invalid_value, scene + ": " + parsed.error().front().message, "scene");
        std::vector<std::string> strings;
        strings_of(*parsed, strings);
        for (const std::string& one : strings)
            if (auto named = gathered.name(one); !named) return std::unexpected(named.error());
    }

    if (const Json* include = kept.find("include")) {
        if (!include->as_array()) return fail(ErrorCode::invalid_value, "\"include\" is a list of paths and patterns", "include");
        for (const Json& one : *include->as_array()) {
            const std::string* pattern = one.as_string();
            if (!pattern) return fail(ErrorCode::invalid_value, "\"include\" is a list of paths and patterns", "include");
            std::size_t found = 0;
            for (const std::string& path : gathered.all) {
                if (path != *pattern && !(pattern->ends_with('/') && path.starts_with(*pattern)) && !matches(*pattern, path)) continue;
                ++found;
                if (auto added = gathered.add(path); !added) return std::unexpected(added.error());
            }
            if (found == 0) return fail(ErrorCode::not_found, "\"include\" names nothing in the project: " + *pattern, "include");
        }
    }

    // Scripts, and the scripts and files that their compiled text names.
    Engine engine({.project = project});
    Json scripts = Json::make_object();
    while (!gathered.new_scripts.empty()) {
        const std::vector<std::string> entries(gathered.new_scripts.begin(), gathered.new_scripts.end());
        gathered.new_scripts.clear();
        const auto compiled = engine.compile_scripts(entries);
        if (!compiled) return std::unexpected(compiled.error());
        for (const auto& [entry, value] : *compiled->find("scripts")->as_object()) {
            scripts.set(entry, value);
            for (const Json& file : *value.find("files")->as_array())
                for (const std::string& literal : literals(*file.find("code")->as_string()))
                    if (auto named = gathered.name(literal); !named) return std::unexpected(named.error());
        }
    }

    const fs::path &app = layout->app, &resources = layout->resources, game = resources / "game";
    if (fs::exists(app, error)) {
        // Only what an export made is replaced.
        if (!fs::is_regular_file(resources / "game.json", error))
            return fail(ErrorCode::conflict, app.string() + " is there and is not an exported game", "out");
        fs::remove_all(app, error);
        if (error) return fail(ErrorCode::permission_denied, "cannot replace " + app.string() + ": " + error.message(), "out");
    }
    std::vector<std::string> files = scenes, cooked;
    // Models and textures go along cooked, without their sources; everything else as it is.
    for (const std::string& asset : gathered.assets) (assets::is_importable(asset) ? cooked : files).push_back(asset);
    for (const char* const settings : {"project.json", "input.json", "physics.json", "audio.json"})
        if (std::ranges::binary_search(gathered.all, settings) && !gathered.assets.contains(settings)) files.emplace_back(settings);
    // The player shows this picture itself, before the engine reads anything: it goes along as it is.
    if (std::ranges::binary_search(gathered.all, "project.json")) {
        const auto text = platform::read_file(project / "project.json", 1 << 20);
        if (!text) return std::unexpected(text.error());
        const auto parsed = parse_json(*text);
        const Json* loading = parsed ? parsed->find("loading") : nullptr;
        if (const Json* ground = loading ? loading->find("background") : nullptr; ground && (!ground->as_string() || !ui::color_from(*ground->as_string())))
            return fail(ErrorCode::invalid_value, "project.json: loading.background is a colour, as \"#101218\"", "project.json");
        // What it shows: its image, and what the nodes of its screen name.
        std::vector<std::string> pictures;
        if (const Json* image = loading ? loading->find("image") : nullptr) pictures.push_back(image->as_string() ? *image->as_string() : std::string());
        if (const Json* screen = loading ? loading->find("ui") : nullptr) {
            const auto tree = ui::parse(*screen);
            if (!tree) return fail(ErrorCode::invalid_value, "project.json: loading.ui: " + tree.error().front().message, "project.json");
            const auto walk = [&](const auto& self, const ui::Node& node) -> void {
                if (!node.src.empty()) pictures.push_back(node.src);
                for (const ui::Node& child : node.children) self(self, child);
            };
            walk(walk, *tree);
        }
        for (const std::string& name : pictures) {
            if (!std::ranges::binary_search(gathered.all, name))
                return fail(ErrorCode::not_found, "project.json: loading names a picture that the project does not have: " + name, "project.json");
            if (std::ranges::find(files, name) == files.end()) files.push_back(name);
        }
    }
    for (const std::string& file : files)
        if (auto copied = bring(project / file, game / file); !copied) return std::unexpected(copied.error());
    if (auto done = cook(project, cooked, resources / "cooked"); !done) return std::unexpected(done.error());

    const fs::path shaders = options.shaders.empty() ? fs::path(AETHER_SHADER_DIR) : options.shaders;
    for (fs::directory_iterator it(shaders, error), end; !error && it != end; it.increment(error))
        if (it->path().extension() == ".shader")
            if (auto copied = bring(it->path(), resources / "shaders" / it->path().filename()); !copied) return std::unexpected(copied.error());
    if (error) return fail(ErrorCode::not_found, "cannot read the compiled shaders: " + error.message(), "shaders");
    const auto compiled_shaders = precompile_shaders(resources / "shaders", project / ".aether/export/shaders");
    if (!compiled_shaders) return std::unexpected(compiled_shaders.error());

    const fs::path licences = options.licences.empty() ? options.player.parent_path() / "LICENSES.txt" : options.licences;
    if (auto copied = bring(licences, resources / "LICENSES.txt"); !copied) return std::unexpected(copied.error());

    if (auto copied = bring(options.player, layout->program); !copied) return std::unexpected(copied.error());
    const Json settings(Json::Object{{"title", title}, {"id", id}, {"scene", start}, {"mode", mode},
                                     {"width", options.width}, {"height", options.height}});
    if (auto written = write(resources / "game.json", write_json(settings, JsonStyle::pretty)); !written) return std::unexpected(written.error());
    if (auto written = write(resources / "scripts.json", write_json(Json(Json::Object{{"scripts", scripts}}))); !written) return std::unexpected(written.error());
    if (auto finished = finish_bundle(*layout, title, id); !finished) return std::unexpected(finished.error());

    if (const Json* before = kept.find("id"); !before || !before->as_string() || *before->as_string() != id) {
        kept.set("id", id);
        if (auto written = write(settings_file, write_json(kept, JsonStyle::pretty) + "\n"); !written) return std::unexpected(written.error());
    }

    std::uintmax_t bytes = 0;
    for (fs::recursive_directory_iterator it(app, error), end; !error && it != end; it.increment(error))
        if (it->is_regular_file()) bytes += it->file_size();
    Json listed = Json::make_array(), compiled = Json::make_array(), made = Json::make_array();
    for (const std::string& source : cooked) made.push(source);
    for (const std::string& file : files) listed.push(file);
    for (const std::string& script : gathered.scripts) compiled.push(script);
    return Json(Json::Object{{"app", app.string()}, {"program", layout->program.string()}, {"scene", start}, {"files", std::move(listed)}, {"cooked", std::move(made)}, {"scripts", std::move(compiled)},
                             {"shaders", *compiled_shaders ? "compiled" : "partly as source: without Xcode, the game takes about ten seconds when it first shows radiance mode"},
                             {"bytes", bytes}});
}

namespace {

// The command form. It writes only inside the project, like every command; the command line writes anywhere.
Result<Reply> project_export(Call& call) {
    const auto text = [&](const char* key) {
        const Json* value = call.args.find(key);
        return value && value->as_string() ? *value->as_string() : std::string();
    };
    const fs::path& project = call.engine.options.project;
    std::string out = text("out");
    if (out.empty()) out = "build";
    const auto inside = platform::resolve_within(project, out);
    if (!inside) return std::unexpected(inside.error());
    ExportOptions what{.project = project, .out = *inside, .title = text("name"), .id = text("id"), .scene = text("scene"), .mode = text("mode"),
                       .player = platform::executable_path().parent_path() / "aether_player"};
    if (const Json* value = call.args.find("width"); value && value->as_uint()) what.width = static_cast<std::uint32_t>(*value->as_uint());
    if (const Json* value = call.args.find("height"); value && value->as_uint()) what.height = static_cast<std::uint32_t>(*value->as_uint());
    auto done = export_game(what);
    if (!done) return std::unexpected(done.error());
    Reply reply;
    reply.result = std::move(*done);
    if (call.engine.dirty())
        reply.warnings.push_back(Json(Json::Object{{"code", "unsaved_changes"}, {"message", "the export holds the scene files as saved, not the unsaved changes"}}));
    return reply;
}

}  // namespace

void register_export_commands(Registry& registry) {
    using namespace shape;
    registry.add({.name = "project.export",
                  .doc = "Make the game an application that runs without the engine: <out>/<name>.app with the player, the scenes, what they "
                         "and their scripts name, and the scripts compiled. Settings not given come from export.json. Takes a few seconds, "
                         "during which the engine does nothing else.",
                  .kind = CommandKind::mutation,
                  .args = object({{"out", string("Folder within the project; default build")},
                                  {"name", string("Title of the game; default: the project folder's name")},
                                  {"id", string("Bundle id, which names the folder of saved games")},
                                  {"scene", string("The one it starts with")},
                                  {"mode", one_of({"fast", "radiance"}, "")},
                                  {"width", integer("Of the window; default 1280", 16, 16384)},
                                  {"height", integer("Default 720", 16, 16384)}}),
                  .result = object({{"app", string("")}, {"program", string("The player inside it")}, {"scene", string("")}, {"files", array(string(""), "Copied")},
                                    {"cooked", array(string(""), "Models and textures")}, {"shaders", string("compiled, or partly as source and what that costs")}, {"scripts", array(string(""), "Compiled")}, {"bytes", integer("")}}),
                  .permission = "project.write", .handler = &project_export});
}

}  // namespace aether::nexus
