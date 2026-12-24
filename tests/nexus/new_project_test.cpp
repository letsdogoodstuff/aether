// `aether new`: the project it makes runs, and what its AGENTS.md says is true: every command, component and field that
// it names exists, and every example in it works.
#include <algorithm>
#include <chrono>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <thread>

#include "aether/nexus/registry.h"
#include "aether/scene/schema.h"
#include "harness.h"
#include "process.h"

using namespace test;
namespace fs = std::filesystem;

namespace {

std::string contents(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

int aether_new(const fs::path& dir) {
    Process p({AETHER_EXE, "new", dir.string()});
    while (!p.read_line().empty()) {}
    return p.wait();
}

// An engine on the project, as an AI would start it, and its command line.
struct Running {
    fs::path project, socket;
    Process engine;
    Running(const fs::path& dir, const fs::path& s, std::vector<std::string> more = {})
        : project(dir), socket(s), engine([&] {
              std::vector<std::string> words{AETHER_EXE, "run", "--headless", "--project", dir.string(), "--socket", s.string()};
              words.insert(words.end(), more.begin(), more.end());
              return words;
          }()) {
        for (int i = 0; i < 500 && !Client::connect(socket); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    Json call(const std::string& command, const std::string& args = "{}") const {
        Process p({AETHER_EXE, "call", command, args, "--socket", socket.string(), "--timeout-ms", "120000"});
        std::string all;
        for (std::string line = p.read_line(); !line.empty(); line = p.read_line()) all += line + "\n";
        return J(all);
    }
};

// A glb with one triangle that a clip "Attack" lifts for a second.
void write_glb(const fs::path& path) {
    const float corners[17]{0, 0, 0, 1, 0, 0, 0, 1, 0, /* times */ 0, 1, /* positions */ 0, 0, 0, 0, 1, 0};
    std::string json = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],)"
                       R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},)"
                       R"({"bufferView":1,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},{"bufferView":2,"componentType":5126,"count":2,"type":"VEC3"}],)"
                       R"("animations":[{"name":"Attack","samplers":[{"input":1,"output":2}],"channels":[{"sampler":0,"target":{"node":0,"path":"translation"}}]}],)"
                       R"("bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":8},{"buffer":0,"byteOffset":44,"byteLength":24}],"buffers":[{"byteLength":68}]})";
    while (json.size() % 4) json += ' ';
    std::string out;
    const auto word = [&](std::uint32_t v) { out.append(reinterpret_cast<const char*>(&v), 4); };
    word(0x46546C67), word(2), word(static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + sizeof corners));
    word(static_cast<std::uint32_t>(json.size())), word(0x4E4F534A), out += json;
    word(sizeof corners), word(0x004E4942), out.append(reinterpret_cast<const char*>(corners), sizeof corners);
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << out;
}

struct Guide {
    std::string prose;                                        // what is outside code blocks
    std::vector<std::pair<std::string, std::string>> calls;   // of the sh blocks, in order
    std::vector<std::pair<std::string, std::string>> scripts;  // of the ts blocks: path and text
};

Guide read(const std::string& text) {
    Guide out;
    std::istringstream in(text);
    std::string line, block, body, path;
    bool inside = false;
    while (std::getline(in, line)) {
        if (line.starts_with("```")) {
            if (inside && block == "ts") out.scripts.emplace_back(path, body);
            inside = !inside;
            block = inside ? line.substr(3) : "";
            body.clear(), path.clear();
        } else if (!inside) {
            out.prose += line + "\n";
        } else if (block == "ts") {
            if (path.empty() && line.starts_with("// ")) path = line.substr(3);
            body += line + "\n";
        } else if (block == "sh" && line.starts_with("aether call ")) {
            std::string rest = line.substr(12);
            const std::size_t space = rest.find(' ');
            const std::string command = rest.substr(0, space);
            std::string args = "{}";
            if (space != std::string::npos) {
                rest = rest.substr(space + 1);
                REQUIRE_MESSAGE((rest.starts_with('\'') && rest.ends_with('\'')), line);
                args = rest.substr(1, rest.size() - 2);
            }
            out.calls.emplace_back(command, args);
        }
    }
    return out;
}

TEST_CASE("call works from a folder inside the project, and names the project when no engine is there") {
    TempDir dir;
    const fs::path game = dir.path / "game";
    REQUIRE(aether_new(game) == 0);
    fs::create_directories(game / "tools" / "deep");
    const auto from_inside = [&] {
        Process p({"/bin/sh", "-c", "cd '" + (game / "tools" / "deep").string() + "' && '" AETHER_EXE "' call status 2>&1"});
        std::string all;
        for (std::string line = p.read_line(); !line.empty(); line = p.read_line()) all += line + "\n";
        return all;
    };
    const std::string without = from_inside();
    CHECK_MESSAGE(without.find("The project is " + fs::canonical(game).string()) != std::string::npos, without);
    Process engine({AETHER_EXE, "run", "--headless", "--project", game.string()});
    std::string answer;
    for (int i = 0; i < 500; ++i) {
        answer = from_inside();
        if (answer.find("\"ok\": true") != std::string::npos || answer.find("\"ok\":true") != std::string::npos) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_MESSAGE(answer.find("true") != std::string::npos, answer);
}

}  // namespace

TEST_CASE("new makes a project in a new or empty folder and in no other") {
    TempDir dir;
    CHECK(aether_new(dir.path / "game") == 0);
    for (const char* file : {"main.scene", "input.json", "scripts/walk.ts", "scripts/follow_camera.ts", "aether.d.ts", ".mcp.json", ".gitignore", "AGENTS.md"})
        CHECK_MESSAGE(fs::is_regular_file(dir.path / "game" / file), file);
    const Json mcp = J(contents(dir.path / "game/.mcp.json"));
    CHECK(str(mcp, "mcpServers.aether.args.0") == "mcp");
    CHECK(aether_new(dir.path / "game") == 1);  // not empty any more
    std::ofstream(dir.path / "file") << "x";
    CHECK(aether_new(dir.path / "file") == 1);
    fs::create_directories(dir.path / "repository/.git");
    CHECK(aether_new(dir.path / "repository") == 0);
}

TEST_CASE("the new project plays: 120 ticks without a script error, and a key moves the figure") {
    TempDir dir;
    REQUIRE(aether_new(dir.path / "game") == 0);
    std::vector<std::string> options{"--play", "--mute"};
    if (draws()) options.insert(options.end(), {"--mode", "radiance"});
    const Running run(dir.path / "game", dir.path / "s", options);  // as the guide has a person play
    for (int i = 0; i < 600 && num(run.call("status"), "result.simulation.tick") < 120; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const Json status = run.call("status");
    REQUIRE_MESSAGE(num(status, "result.simulation.tick") >= 120, write_json(status));
    const Json scripts = run.call("script.status");
    CHECK(at(scripts, "result.scripts").as_array()->size() == 2);
    for (const Json& one : *at(scripts, "result.scripts").as_array()) CHECK_MESSAGE(str(one, "error").empty(), write_json(one));

    run.call("sim.reset");
    const auto where = [&] { return run.call("scene.query", R"({"ids":["/player"],"fields":["Transform.position"],"world":"running"})"); };
    run.call("sim.step", R"({"ticks":30})");
    const Json before = where();
    CHECK(num(before, "result.entities.0.components.Transform.position.1") == doctest::Approx(0.9).epsilon(0.05));  // it stands on the floor
    run.call("sim.input", R"({"actions":{"move":[0,1]},"ticks":60})");
    run.call("sim.step", R"({"ticks":60})");
    const Json after = where();
    CHECK(num(after, "result.entities.0.components.Transform.position.2") < num(before, "result.entities.0.components.Transform.position.2") - 2);  // forward, away from the camera
}

TEST_CASE("placing a model imports it, fits a collider and tells its bounds") {
    TempDir dir;
    const fs::path game = dir.path / "game";
    REQUIRE(aether_new(game) == 0);
    write_glb(game / "models/thing.glb");
    const Running run(game, dir.path / "s");
    const Json placed = run.call("assets.instantiate", R"({"asset":"models/thing.glb","name":"thing","position":[5,0,0],"scale":[2,2,2],"collider":"box"})");
    REQUIRE_MESSAGE(at(placed, "ok") == Json(true), write_json(placed));
    CHECK(num(placed, "result.bounds.size.0") == doctest::Approx(2));
    CHECK(num(placed, "result.bounds.min.0") == doctest::Approx(5));
    CHECK(num(placed, "revision") > 0);
    const Json asked = run.call("scene.query", R"({"ids":["/thing"],"fields":["Collider.size","bounds"]})");
    CHECK(num(asked, "result.entities.0.components.Collider.size.0") == doctest::Approx(1));  // the scale is the entity's
    CHECK(num(asked, "result.entities.0.bounds.max.0") == doctest::Approx(7));
    CHECK(at(run.call("assets.instantiate", R"({"asset":"models/thing.glb","name":"wall","collider":"mesh"})"), "ok") == Json(true));
    CHECK(num(run.call("scene.query", R"({"path_prefix":"/wall","with":["Collider","MeshRenderer"],"count_only":true})"), "result.total") == 1);
    const Json missing = run.call("assets.instantiate", R"({"asset":"models/none.glb"})");
    CHECK(str(missing, "error.message").contains("there is no file models/none.glb"));
}

TEST_CASE("AGENTS.md names only what there is") {
    TempDir dir;
    REQUIRE(aether_new(dir.path / "game") == 0);
    const std::string text = contents(dir.path / "game/AGENTS.md");
    CHECK(std::ranges::count(text, '\n') <= 150);
    const std::string prose = read(text).prose;
    std::set<std::string> groups;
    const nexus::Registry& registry = nexus::builtin_registry();
    for (const nexus::CommandSpec& spec : registry.all())
        if (const std::size_t dot = spec.name.find('.'); dot != std::string::npos) groups.insert(spec.name.substr(0, dot));
    const std::regex span("`([^`\n]+)`"), dotted("([A-Za-z_]+)\\.([a-z_]+)");
    std::size_t checked = 0;
    for (std::sregex_iterator it(prose.begin(), prose.end(), span), end; it != end; ++it) {
        const std::string word = (*it)[1];
        std::smatch parts;
        if (std::regex_match(word, parts, dotted)) {
            if (const scene::ComponentSchema* component = scene::find_component(parts[1].str())) {
                const bool has = std::ranges::any_of(component->fields, [&](const scene::FieldSchema& f) { return f.name == parts[2].str(); });
                CHECK_MESSAGE(has, word);
                ++checked;
            } else if (groups.contains(parts[1])) {
                CHECK_MESSAGE(registry.find(word), word);
                ++checked;
            }
        } else if (word[0] >= 'A' && word[0] <= 'Z' && word.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos) {
            CHECK_MESSAGE(scene::find_component(word), word);
            ++checked;
        }
    }
    CHECK(checked > 15);
}

TEST_CASE("every example in AGENTS.md works, in its order") {
    TempDir dir;
    const fs::path game = dir.path / "game";
    REQUIRE(aether_new(game) == 0);
    write_glb(game / "models/thing.glb");
    const Guide guide = read(contents(game / "AGENTS.md"));
    REQUIRE(guide.scripts.size() >= 2);
    REQUIRE(guide.calls.size() >= 20);
    for (const auto& [path, text] : guide.scripts) {
        REQUIRE(!path.empty());
        std::ofstream(game / path) << text;
    }
    const Running run(game, dir.path / "s", {"--mute"});
    bool told = false, arrived = false;
    for (const auto& [command, args] : guide.calls) {
        if (!draws() && !nexus::builtin_registry().find(command) && (command == "capture" || command.starts_with("render."))) continue;
        const Json out = run.call(command, args);
        CHECK_MESSAGE(at(out, "ok") == Json(true), command, " ", args, " -> ", write_json(out));
        if (const Json* warned = out.find("warnings"); warned && !warned->as_array()->empty()) MESSAGE(command, " ", args, " warns ", write_json(*warned));
        if (command == "assets.inspect") {
            Json now = out;
            for (int i = 0; i < 600 && str(now, "result.status") == "pending"; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50)), now = run.call(command, args);
            CHECK(str(now, "result.status") == "ready");
        }
        if (command == "script.check") CHECK_MESSAGE(at(out, "result.ok") == Json(true), write_json(out));
        if (command == "script.status")
            for (const Json& one : *at(out, "result.scripts").as_array()) CHECK_MESSAGE(str(one, "error").empty(), write_json(one));
        if (command == "log.query") told = write_json(out).find("the door is open: true") != std::string::npos;
        if (command == "nav.state") {
            MESSAGE(write_json(out));
            arrived = write_json(out).find("\"arrived\"") != std::string::npos;
        }
    }
    CHECK(arrived);
    CHECK(told);
}
