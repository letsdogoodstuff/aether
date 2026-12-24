#include "new_project.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>

#include <unistd.h>

#include "aether/core/json.h"
#include "aether/nexus/engine.h"
#include "project_files.h"  // made at configure time from the sources: see CMakeLists.txt

namespace aether::cli {
namespace {

namespace fs = std::filesystem;

// What the keys, mouse buttons and gamepad do, written out so that it can be changed. These are the engine's defaults.
constexpr std::string_view kInput = R"({
  "dead_zone": 0.15,
  "actions": {
    "move": {"keys": {"up": ["W", "Up"], "down": ["S", "Down"], "left": ["A", "Left"], "right": ["D", "Right"]}, "stick": "left"},
    "look": {"mouse": 0.1, "stick": "right", "stick_rate": 150},
    "jump": {"keys": ["Space"], "pad": ["a"]},
    "attack": {"mouse": ["left"], "pad": ["x"]},
    "interact": {"keys": ["E"], "pad": ["y"]},
    "run": {"keys": ["Left Shift"], "pad": ["left_stick"]}
  }
}
)";

// The floor gets a top to stand on, 200 m across: all 1000 m would be more than navigation has tiles for. The figure looks away from the camera, towards -z; its nose shows which way it faces.
constexpr std::string_view kScene = R"({"ops":[
 {"op":"patch","entity":"/floor","patch":{"Collider":{"size":[0.2,0.1,0.2],"offset":[0,-0.05,0]}}},
 {"op":"create","path":"/player","set":{"Transform":{"position":[0,0.9,0],"rotation":{"deg":[0,180,0]}},"CharacterController":{},"Script":{"file":"scripts/walk.ts"}}},
 {"op":"create","path":"/player/body","set":{"Transform":{"scale":[1.2,1.8,1.2]},"MeshRenderer":{"mesh":"asset:capsule"},"Material":{"base_color":{"srgb":"#3f7fbf"},"roughness":0.5}}},
 {"op":"create","path":"/player/nose","set":{"Transform":{"position":[0,0.55,0.3],"scale":[0.12,0.12,0.2]},"MeshRenderer":{"mesh":"asset:box"},"Material":{"base_color":{"srgb":"#f2c14e"},"roughness":0.5}}},
 {"op":"patch","entity":"/camera","patch":{"Script":{"file":"scripts/follow_camera.ts"}}}
]})";

bool write(const fs::path& path, std::string_view text) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    std::ofstream file(path, std::ios::binary);
    file << text;
    file.close();
    if (file) return true;
    std::fprintf(stderr, "aether: cannot write %s\n", path.c_str());
    return false;
}

// "aether" if that is what a shell would run, else where this program is.
std::string command_for(const fs::path& self) {
    const char* path = std::getenv("PATH");
    std::string_view rest = path ? path : "";
    while (!rest.empty()) {
        const std::size_t end = rest.find(':');
        const fs::path candidate = fs::path(rest.substr(0, end)) / "aether";
        std::error_code error;
        if (::access(candidate.c_str(), X_OK) == 0) return fs::equivalent(candidate, self, error) ? "aether" : self.string();
        if (end == std::string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    return self.string();
}

}  // namespace

int new_project(const fs::path& directory, const fs::path& self) {
    std::error_code error;
    if (fs::exists(directory, error)) {
        if (!fs::is_directory(directory, error)) {
            std::fprintf(stderr, "aether: %s is a file; aether new takes a folder\n", directory.c_str());
            return 1;
        }
        for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
            const std::string name = it->path().filename().string();
            if (name == ".git" || name == ".DS_Store") continue;
            std::fprintf(stderr, "aether: %s is not empty (it has %s); aether new takes a new or empty folder\n", directory.c_str(), name.c_str());
            return 1;
        }
    }
    fs::create_directories(directory, error);
    if (error) {
        std::fprintf(stderr, "aether: cannot create %s: %s\n", directory.c_str(), error.message().c_str());
        return 1;
    }
    const fs::path project = fs::canonical(directory);
    const std::string mcp = write_json(Json(Json::Object{{"mcpServers", Json(Json::Object{{"aether", Json(Json::Object{
                                           {"command", command_for(self)}, {"args", Json(Json::Array{"mcp", "--project", "."})}})}})}}),
                                       JsonStyle::pretty) + "\n";
    if (!write(project / "input.json", kInput) || !write(project / ".gitignore", ".aether/\n") || !write(project / ".mcp.json", mcp) ||
        !write(project / "AGENTS.md", kAgents) || !write(project / "scripts/walk.ts", kWalk) || !write(project / "scripts/follow_camera.ts", kFollowCamera))
        return 1;

    // The scene and the types come from the engine itself, so that they cannot fall behind it.
    nexus::Engine engine({.project = project});
    const auto ask = [&](const char* command, const Json& args) -> Json {
        const Json reply = engine.handle(0, Json(Json::Object{{"id", 0}, {"cmd", command}, {"args", args}}));
        if (const Json* ok = reply.find("ok"); ok && ok->as_bool().value_or(false))
            if (const Json* result = reply.find("result")) return *result;
        std::fprintf(stderr, "aether: %s: %s\n", command, write_json(reply).c_str());
        return Json();
    };
    const auto ops = parse_json(kScene);
    bool made = ops && !ask("scene.new", Json(Json::Object{{"content", "default"}})).is_null() && !ask("scene.apply", *ops).is_null() &&
                !ask("scene.save", Json(Json::Object{{"path", "main.scene"}})).is_null();
    if (made) {
        const Json types = ask("script.types", Json::make_object());
        const Json* text = types.find("text");
        made = text && text->as_string() && write(project / "aether.d.ts", *text->as_string());
    }
    engine.shutdown();
    if (!made) return 1;
    std::printf("A new project in %s. Play it:  aether run --project %s --play --mode radiance\nAn AI starts from AGENTS.md there.\n", project.c_str(), directory.c_str());
    return 0;
}

}  // namespace aether::cli
