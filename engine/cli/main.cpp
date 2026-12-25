// The `aether` executable: run the engine, call it, describe it, or bridge it to MCP.

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include "aether/core/json.h"
#include "aether/mcp/bridge.h"
#include "aether/nexus/engine.h"
#include "aether/nexus/export.h"
#include "aether/nexus/protocol.h"
#include "aether/nexus/registry.h"
#include "aether/nexus/server.h"
#include "aether/platform/files.h"
#include "aether/platform/process.h"
#include "aether/scene/schema.h"
#include "aether/gamecode.h"
#include "new_project.h"
#ifdef AETHER_WINDOW
#include "aether/window/viewer.h"
#include "caller.h"
#endif

namespace {

using namespace aether;
namespace fs = std::filesystem;

constexpr const char* kUsage =
    "usage:\n"
    "  aether new DIR                       a project that runs at once, in a new or empty folder\n"
    "  aether run [--headless] [--project DIR] [--scene FILE | --empty] [--socket PATH] [--txn-timeout SECONDS] [--discard-recovery]\n"
    "             [--size WIDTHxHEIGHT] [--display N] [--max-fps N] [--no-even-pace] [--fullscreen] [--no-focus]\n"
    "             [--play] [--mode fast|radiance] [--mute] [--lan] [--pick FILE]... [--trust-code]\n"
    "                                       --lan: a game whose network.json has \"lan\": true may be reached by, and join, other\n"
    "                                       machines of the same network; without it the network is this machine alone\n"
    "  aether call <command> [json | -] [--socket PATH] [--session NAME] [--scope S]...\n"
    "                                   [--dry-run] [--txn ID] [--timeout-ms N] [--project DIR]\n"
    "  aether describe [command | component] [--json]\n"
    "  aether export --out DIR [--project DIR] [--name TITLE] [--id ID] [--scene FILE] [--mode fast|radiance] [--size WIDTHxHEIGHT]\n"
    "                [--all-macs] [--check RECORDING [--display N]]\n"
    "                                       the project as an application, <TITLE>.app, that runs without the engine; with --all-macs\n"
    "                                       its first start is faster on every Mac from M1 to M5, else only on those like this one\n"
    "  aether mcp [--project DIR] [--socket PATH] [--session NAME] [--scope S]... [--no-autostart] [--empty]\n"
    "  A project without scenes starts with a floor, a sun and a camera, or with --empty without them.\n";

int usage(const std::string& problem) {
    std::fprintf(stderr, "aether: %s\n%s", problem.c_str(), kUsage);
    return 2;
}

struct Options {
    std::vector<std::string> words;  // positional
    fs::path socket, project = ".";
    std::string scene, size;
    long display = -1, max_fps = 0;
    bool fullscreen = false, focus = true, even_pace = true;
    std::string session, txn;
    std::vector<std::string> scopes;
    std::vector<fs::path> picks;
    bool project_given = false;
    std::string mode;
    std::string out, name, id, check;  // of export
    bool all_macs = false;
    bool play = false, mute = false, trust_code = false, lan = false;
    bool headless = false, dry_run = false, json = false, autostart = true, discard_recovery = false, empty = false;
    long txn_timeout = 0, timeout_ms = 0;
};

bool parse(int argc, char** argv, Options& out, std::string& problem) {
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto value = [&](std::string& target) {
            if (i + 1 >= argc) {
                problem = arg + " needs a value";
                return false;
            }
            target = argv[++i];
            return true;
        };
        const auto number = [&](long& target, long least = 1) {
            std::string text;
            if (!value(text)) return false;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), target);
            if (error != std::errc{} || end != text.data() + text.size() || target < least) {
                problem = arg + (least > 0 ? " needs a positive number" : " needs a number");
                return false;
            }
            return true;
        };
        std::string text;
        if (arg == "--headless") out.headless = true;
        else if (arg == "--dry-run") out.dry_run = true;
        else if (arg == "--play") out.play = true;
        else if (arg == "--trust-code") out.trust_code = true;
        else if (arg == "--mute") out.mute = true;
        else if (arg == "--lan") out.lan = true;
        else if (arg == "--mode") { if (!value(out.mode)) return false; }
        else if (arg == "--json") out.json = true;
        else if (arg == "--discard-recovery") out.discard_recovery = true;
        else if (arg == "--empty") out.empty = true;
        else if (arg == "--no-autostart") out.autostart = false;
        else if (arg == "--fullscreen") out.fullscreen = true;
        else if (arg == "--no-focus") out.focus = false;
        else if (arg == "--no-even-pace") out.even_pace = false;
        else if (arg == "--scene") { if (!value(out.scene)) return false; }
        else if (arg == "--size") { if (!value(out.size)) return false; }
        else if (arg == "--out") { if (!value(out.out)) return false; }
        else if (arg == "--name") { if (!value(out.name)) return false; }
        else if (arg == "--id") { if (!value(out.id)) return false; }
        else if (arg == "--check") { if (!value(out.check)) return false; }
        else if (arg == "--all-macs") out.all_macs = true;
        else if (arg == "--display") { if (!number(out.display, 0)) return false; }
        else if (arg == "--max-fps") { if (!number(out.max_fps)) return false; }
        else if (arg == "--socket") { if (!value(text)) return false; out.socket = text; }
        else if (arg == "--project") { if (!value(text)) return false; out.project = text; out.project_given = true; }
        else if (arg == "--session") { if (!value(out.session)) return false; }
        else if (arg == "--txn") { if (!value(out.txn)) return false; }
        else if (arg == "--pick") { if (!value(text)) return false; out.picks.emplace_back(text); }
        else if (arg == "--scope") { if (!value(text)) return false; out.scopes.push_back(text); }
        else if (arg == "--txn-timeout") { if (!number(out.txn_timeout)) return false; }
        else if (arg == "--timeout-ms") { if (!number(out.timeout_ms)) return false; }
        else if (arg.starts_with("--")) { problem = "unknown option " + arg; return false; }
        else out.words.push_back(arg);
    }
    return true;
}

nexus::Server* g_server = nullptr;
void on_stop() {
    if (g_server) g_server->stop();  // only stores a flag and writes to a pipe
}

#ifdef AETHER_WINDOW
// The window needs the main thread, so the engine and its server work on another. Returns when either ends.
int show(const Options& options, window::Size size, nexus::Engine& engine, nexus::Server& server) {
    window::ViewerDesc desc{.window = {.pixels = size, .focus = options.focus}, .fullscreen = options.fullscreen, .max_fps = static_cast<std::uint32_t>(options.max_fps), .even_pace = options.even_pace, .shaders = AETHER_SHADER_DIR, .start_time = platform::process_start()};
    if (options.display >= 0) desc.window.display = static_cast<std::uint32_t>(options.display);
    if (!options.scene.empty()) desc.title = "Aether | " + fs::path(options.scene).filename().string();
    desc.window.title = desc.title;
    // Through the engine's own socket, so that the key does what any client can do.
    Caller caller(server.socket(), engine.log());
    desc.choose_mode = [&caller](render::Mode mode) { caller.send("render.settings", Json(Json::Object{{"mode", render::to_string(mode)}})); };
    desc.input = engine.input_devices();
    auto viewer = window::Viewer::create(desc, engine.live_scene(), engine.log());
    if (!viewer) {
        std::fprintf(stderr, "aether: %s\n", viewer.error().front().message.c_str());
        return 1;
    }
    engine.set_window(viewer->get());
    engine.set_file_chooser([window = viewer->get()](bool image, nexus::Engine::FileAnswer done) {
        window->choose_file(image ? "Images" : "Models", image ? "png;jpg;jpeg" : "glb;gltf;stl", std::move(done));
    });
    const auto work = [&] {
        server.run();
        (*viewer)->stop();
    };
    // As much stack as the main thread, which has this work without a window. A std::thread would get 512 KB, half of which a script may use.
    auto thread = platform::DeepThread::start(std::size_t{8} << 20, work);
    if (!thread) {
        engine.set_window(nullptr);
        engine.set_file_chooser({});
        std::fputs("aether: no thread for the engine\n", stderr);
        return 1;
    }
    const auto ended = (*viewer)->run();
    server.stop();
    thread->join();
    engine.bind_thread();
    engine.set_window(nullptr);
    engine.set_file_chooser({});
    if (!ended) std::fprintf(stderr, "aether: %s\n", ended.error().front().message.c_str());
    return ended ? 0 : 1;
}
#endif

int run(const Options& options) {
#ifdef AETHER_WINDOW
    window::Size size{1280, 720};
    if (!options.size.empty()) {
        int read = 0;
        if (std::sscanf(options.size.c_str(), "%ux%u%n", &size.width, &size.height, &read) != 2 || static_cast<std::size_t>(read) != options.size.size() || size.width < 16 || size.height < 16)
            return usage("--size needs pixels, as in 1920x1080");
    }
#else
    if (!options.headless) return usage("this build has no window; use --headless");
#endif
    if (options.empty && !options.scene.empty()) return usage("--scene and --empty exclude each other");
    if (!options.mode.empty() && options.mode != "fast" && options.mode != "radiance") return usage("--mode is fast or radiance");
    std::error_code error;
    if (!fs::is_directory(options.project, error)) return usage("--project must be a directory");
    nexus::EngineOptions engine_options;
    engine_options.project = fs::canonical(options.project);
    for (const fs::path& file : options.picks) engine_options.picks.push_back(fs::absolute(file));
    engine_options.open_network = options.lan;
    engine_options.trust_code = options.trust_code;
#ifdef AETHER_WINDOW
    // Somebody sits at a window that may take the focus: ask them. Otherwise the engine says in game.status what allows it.
    if (!options.headless && options.focus && !options.trust_code && gamecode::has_code(engine_options.project) &&
        !gamecode::trusted({}, engine_options.project))
        engine_options.trust_code = window::confirm(
            "Run this project's C++?",
            engine_options.project.string() + "\n\nIts game/ folder is C++, which can do anything on this computer that you can. Allow it only if you "
                                              "trust where the project is from. The answer yes is remembered.",
            "Allow", "Don't allow");
#endif
    if (options.txn_timeout) engine_options.txn_timeout = std::chrono::seconds(options.txn_timeout);
    nexus::Engine engine(engine_options);
    engine.log().set_sink([](const LogRecord& r) {
        if (r.level >= LogLevel::info) std::fprintf(stderr, "[%s] %s\n", r.category.c_str(), r.message.c_str());
    });
    const fs::path socket = options.socket.empty() ? nexus::default_socket_path(engine_options.project)
                                                   : options.socket;
    // One engine per project, whatever socket or path it was started with.
    if (auto claimed = engine.claim_project(socket); !claimed) {
        std::fprintf(stderr, "aether: %s\n", claimed.error().front().message.c_str());
        return 3;
    }
    auto server = nexus::Server::start(engine, {.socket = socket});
    if (!server) {
        std::fprintf(stderr, "aether: %s\n", server.error().front().message.c_str());
        return 1;
    }
    // After the socket is ours and before any request runs.
    engine.enable_recovery(options.discard_recovery);
    if (!options.scene.empty()) {
        const Json loaded = engine.handle(0, Json(Json::Object{{"id", 0}, {"cmd", "scene.load"}, {"args", Json(Json::Object{{"path", options.scene}})}}));
        if (!loaded.find("ok") || !loaded.find("ok")->as_bool().value_or(false)) {
            const Json* const problem = loaded.find("error");
            std::fprintf(stderr, "aether: cannot load %s: %s\n", options.scene.c_str(), write_json(problem ? *problem : loaded).c_str());
            const Json* const code = problem ? problem->find("code") : nullptr;
            if (!options.discard_recovery && code && code->as_string() && *code->as_string() == "conflict")
                std::fputs("The last run ended with unsaved changes, and they were restored. Start without --scene to go on with them, "
                           "or add --discard-recovery to drop them.\n", stderr);
            return 1;
        }
    } else if (!options.empty) {
        engine.open_default_scene();
    }
    // What `call render.settings` and `call sim.play` would do, before anyone else can.
    const auto ask = [&](const char* command, Json args) {
        const Json done = engine.handle(0, Json(Json::Object{{"id", 0}, {"cmd", command}, {"args", std::move(args)}}));
        if (done.find("ok") && done.find("ok")->as_bool().value_or(false)) return true;
        const Json* const problem = done.find("error");
        std::fprintf(stderr, "aether: %s: %s\n", command, write_json(problem ? *problem : done).c_str());
        return false;
    };
    if (!options.mode.empty() && !ask("render.settings", Json(Json::Object{{"mode", options.mode}}))) return 1;
    if (options.play && !ask("sim.play", Json::make_object())) return 1;
    g_server = server->get();
    platform::ignore_hang_ups();
    platform::on_stop_request(on_stop);
    const platform::FineTimer timer;
    engine.log().log(LogLevel::info, "server", "listening on " + (*server)->socket().string());
    int code = 0;
#ifdef AETHER_WINDOW
    if (!options.headless) {
        if (auto opened = engine.open_audio_device(options.mute); !opened) engine.log().log(LogLevel::warn, "audio", opened.error().front().message);
        code = show(options, size, engine, **server);
    }
    else
#endif
        (*server)->run();
    g_server = nullptr;
    engine.shutdown();
    return code;
}

// Where `call` works from: the folder given, or else the nearest folder from here upward that looks like a project, as git
// looks for its own.
fs::path project_from_here(const Options& options) {
    std::error_code error;
    const fs::path here = fs::absolute(options.project, error);
    if (options.project_given) return here;
    const fs::path home = platform::home_directory();
    for (fs::path at = here; !at.empty(); at = at.parent_path()) {
        for (const char* sign : {"main.scene", "aether.d.ts", ".aether"})
            if (fs::exists(at / sign, error)) return at;
        if (at == at.parent_path() || at == home) break;
    }
    return here;
}

int call(const Options& options) {
    if (options.words.empty() || options.words.size() > 2) return usage("call takes a command and optional JSON");
    std::string text = options.words.size() > 1 ? options.words[1] : "{}";
    if (text == "-") text.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
    auto args = parse_json(text);
    if (!args) return usage("arguments are not valid JSON: " + args.error().front().message);

    const fs::path project = project_from_here(options);
    auto client = nexus::Client::connect(options.socket.empty() ? nexus::default_socket_path(project)
                                                                : options.socket);
    if (!client) {
        std::fprintf(stderr, "aether: %s\nThe project is %s. Start an engine for it with: aether run --project '%s'\n",
                     client.error().front().message.c_str(), project.string().c_str(), project.string().c_str());
        return 2;
    }
    const auto exchange = [&](const Json& request) -> Result<Json> {
        if (auto sent = client->send(write_json(request)); !sent) return fail(std::move(sent.error()));
        auto reply = client->receive();
        if (!reply) return fail(std::move(reply.error()));
        return parse_json(*reply, {.max_bytes = nexus::kMaxResponseBytes});
    };
    // An engine named by --socket alone is whichever one the caller says. Otherwise it must be this project's.
    const bool check_project = options.project_given || options.socket.empty();
    if (check_project || !options.session.empty() || !options.scopes.empty()) {
        Json open_args = Json::make_object();
        if (!options.session.empty()) open_args.set("name", options.session);
        else if (!options.scopes.empty()) open_args.set("name", "cli");
        if (check_project) {
            std::error_code error;
            open_args.set("project", project.string());
        }
        if (!options.scopes.empty()) {
            Json scopes = Json::make_array();
            for (const std::string& s : options.scopes) scopes.push(s);
            open_args.set("scopes", std::move(scopes));
        }
        auto opened = exchange(Json(Json::Object{{"id", 0}, {"cmd", "session.open"}, {"args", open_args}}));
        if (!opened) {
            std::fprintf(stderr, "aether: %s\n", opened.error().front().message.c_str());
            return 2;
        }
        // Refused means nothing is run: going on would be without the session and scopes asked for.
        const Json* accepted = opened->find("ok");
        if (!accepted || !accepted->as_bool().value_or(false)) {
            std::printf("%s\n", write_json(*opened, JsonStyle::pretty).c_str());
            std::fprintf(stderr, "aether: the engine refused the session; nothing was run\n");
            return 1;
        }
    }
    Json request = Json::make_object();
    request.set("id", 1).set("cmd", options.words[0]).set("args", std::move(*args));
    if (options.dry_run) request.set("dry_run", true);
    if (!options.txn.empty()) request.set("txn", options.txn);
    if (options.timeout_ms) request.set("timeout_ms", options.timeout_ms);
    auto response = exchange(request);
    if (!response) {
        std::fprintf(stderr, "aether: %s\n", response.error().front().message.c_str());
        return 2;
    }
    std::printf("%s\n", write_json(*response, JsonStyle::pretty).c_str());
    const Json* ok = response->find("ok");
    return ok && ok->as_bool().value_or(false) ? 0 : 1;
}

int describe(const Options& options) {
    const nexus::Registry& registry = nexus::builtin_registry();
    if (options.words.empty()) {
        if (options.json) {
            Json all = Json::make_array();
            for (const nexus::CommandSpec& spec : registry.all()) all.push(nexus::describe_command(spec));
            std::printf("%s\n", write_json(all, JsonStyle::pretty).c_str());
            return 0;
        }
        std::printf("Commands (aether describe <name> for arguments):\n");
        for (const nexus::CommandSpec& spec : registry.all()) {
            std::printf("  %-18s %s\n", spec.name.c_str(), spec.doc.substr(0, spec.doc.find('\n')).c_str());
        }
        std::printf("Components:\n");
        for (const scene::ComponentSchema& c : scene::component_schemas()) {
            std::printf("  %-18s %s\n", std::string(c.name).c_str(), std::string(c.doc).c_str());
        }
        return 0;
    }
    if (const nexus::CommandSpec* spec = registry.find(options.words[0])) {
        const std::string out = options.json ? write_json(nexus::describe_command(*spec), JsonStyle::pretty) + "\n"
                                             : nexus::command_help(*spec);
        std::printf("%s", out.c_str());
        return 0;
    }
    if (const scene::ComponentSchema* component = scene::find_component(options.words[0])) {
        std::printf("%s\n", write_json(scene::describe_component(component->type), JsonStyle::pretty).c_str());
        return 0;
    }
    return usage("no command or component named " + options.words[0]);
}

int bridge_mode(const Options& options, const char* argv0) {
    mcp::BridgeOptions bridge;
    bridge.socket = options.socket;
    std::error_code error;
    bridge.project = fs::absolute(options.project, error);
    if (options.autostart) bridge.executable = platform::this_program(argv0);
    bridge.session = options.session;
    bridge.scopes = options.scopes;
    bridge.empty = options.empty;
    return mcp::run_bridge(std::move(bridge), 0, 1);
}

// Plays a recording (what sim.recording answered) in the exported application, silently, and tells what went wrong in
// it: an asset that a computed name asks for and the export could not see shows up here.
int check_game(const std::string& program, const fs::path& recording, long display) {
    std::error_code error;
    const auto text = platform::read_file(recording, std::size_t{64} << 20);
    const auto parsed = text ? parse_json(*text, {.max_bytes = std::size_t{64} << 20}) : Result<Json>(std::unexpected(text.error()));
    const Json* const tick = parsed ? parsed->find("tick") : nullptr;
    if (!tick || !tick->as_uint() || *tick->as_uint() == 0 || !parsed->find("runs")) return usage("--check needs a file with what sim.recording answered");
    const fs::path data = fs::temp_directory_path(error) / std::format("aether-check-{}", platform::process_id());
    fs::remove_all(data, error);
    if (!fs::create_directories(data, error)) return usage("--check cannot make a folder to play in");
    const fs::path said = data / "said";
    std::vector<std::string> words{program, "--mute", "--no-focus", "--data", data.string(), "--ticks", std::to_string(*tick->as_uint()), "--inputs", fs::absolute(recording, error).string()};
    if (display >= 0) words.insert(words.end(), {"--display", std::to_string(display)});
    auto started = platform::Background::start(words, said);
    const int code = started ? started->wait() : -1;
    const auto printed = platform::read_file(said, std::size_t{1} << 20);
    fs::remove_all(data, error);
    // The player names every warning in a line that starts so.
    const bool warned = !printed || printed->starts_with("problem: ") || printed->find("\nproblem: ") != std::string::npos;
    if (code != 0 || warned) {
        std::fprintf(stderr, "aether: the check found trouble in %llu ticks:\n%s", static_cast<unsigned long long>(*tick->as_uint()), printed ? printed->c_str() : "");
        return 1;
    }
    std::fprintf(stderr, "aether: %llu ticks of the recording ran in the application without a warning\n", static_cast<unsigned long long>(*tick->as_uint()));
    return 0;
}

// The player is built beside this program.
int export_game(const Options& options) {
    nexus::ExportOptions what{.project = options.project, .out = options.out, .title = options.name, .id = options.id,
                              .scene = options.scene, .all_macs = options.all_macs};
    what.mode = options.mode;
    if (!options.size.empty()) {
        int read = 0;
        if (std::sscanf(options.size.c_str(), "%ux%u%n", &what.width, &what.height, &read) != 2 || static_cast<std::size_t>(read) != options.size.size() || what.width < 16 || what.height < 16)
            return usage("--size needs pixels, as in 1920x1080");
    }
    const auto done = nexus::export_game(what);
    if (!done) {
        for (const Error& e : done.error()) std::fprintf(stderr, "aether: %s\n", e.message.c_str());
        return 1;
    }
    std::printf("%s\n", write_json(*done, JsonStyle::pretty).c_str());
    return options.check.empty() ? 0 : check_game(*done->find("program")->as_string(), options.check, options.display);
}

}  // namespace

int main(int argc, char** argv) {
    platform::use_plain_stdio();
    if (argc < 2) return usage("no subcommand");
    const std::string mode = argv[1];
    if (mode == "--help" || mode == "-h" || mode == "help") {
        if (argc > 2) {
            Options options;
            options.words = {argv[2]};
            return describe(options);
        }
        std::printf("%s", kUsage);
        return 0;
    }
    Options options;
    std::string problem;
    if (!parse(argc, argv, options, problem)) return usage(problem);
    if (mode == "new") {
        if (options.words.size() != 1) return usage("new takes one folder");
        return aether::cli::new_project(options.words[0], platform::this_program(argv[0]));
    }
    if (mode == "export") {
        if (!options.words.empty()) return usage("export takes only options");
        return export_game(options);
    }
    if (mode == "run") return run(options);
    if (mode == "call") return call(options);
    if (mode == "describe") return describe(options);
    if (mode == "mcp") return bridge_mode(options, argv[0]);
    return usage("unknown subcommand " + mode);
}
