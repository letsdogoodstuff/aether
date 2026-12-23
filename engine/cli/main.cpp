// The `aether` executable: run the engine, call it, describe it, or bridge it to MCP.

#include <signal.h>
#include <unistd.h>

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include "aether/core/json.h"
#include "aether/mcp/bridge.h"
#include "aether/nexus/engine.h"
#include "aether/nexus/protocol.h"
#include "aether/nexus/registry.h"
#include "aether/nexus/server.h"
#include "aether/scene/schema.h"

namespace {

using namespace aether;
namespace fs = std::filesystem;

constexpr const char* kUsage =
    "usage:\n"
    "  aether run --headless [--project DIR] [--socket PATH] [--txn-timeout SECONDS] [--discard-recovery]\n"
    "  aether call <command> [json | -] [--socket PATH] [--session NAME] [--scope S]...\n"
    "                                   [--dry-run] [--txn ID] [--timeout-ms N] [--project DIR]\n"
    "  aether describe [command | component] [--json]\n"
    "  aether mcp [--project DIR] [--socket PATH] [--session NAME] [--scope S]... [--no-autostart]\n";

int usage(const std::string& problem) {
    std::fprintf(stderr, "aether: %s\n%s", problem.c_str(), kUsage);
    return 2;
}

struct Options {
    std::vector<std::string> words;  // positional
    fs::path socket, project = ".";
    std::string session, txn;
    std::vector<std::string> scopes;
    bool project_given = false;
    bool headless = false, dry_run = false, json = false, autostart = true, discard_recovery = false;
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
        const auto number = [&](long& target) {
            std::string text;
            if (!value(text)) return false;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), target);
            if (error != std::errc{} || end != text.data() + text.size() || target <= 0) {
                problem = arg + " needs a positive number";
                return false;
            }
            return true;
        };
        std::string text;
        if (arg == "--headless") out.headless = true;
        else if (arg == "--dry-run") out.dry_run = true;
        else if (arg == "--json") out.json = true;
        else if (arg == "--discard-recovery") out.discard_recovery = true;
        else if (arg == "--no-autostart") out.autostart = false;
        else if (arg == "--socket") { if (!value(text)) return false; out.socket = text; }
        else if (arg == "--project") { if (!value(text)) return false; out.project = text; out.project_given = true; }
        else if (arg == "--session") { if (!value(out.session)) return false; }
        else if (arg == "--txn") { if (!value(out.txn)) return false; }
        else if (arg == "--scope") { if (!value(text)) return false; out.scopes.push_back(text); }
        else if (arg == "--txn-timeout") { if (!number(out.txn_timeout)) return false; }
        else if (arg == "--timeout-ms") { if (!number(out.timeout_ms)) return false; }
        else if (arg.starts_with("--")) { problem = "unknown option " + arg; return false; }
        else out.words.push_back(arg);
    }
    return true;
}

nexus::Server* g_server = nullptr;
extern "C" void on_signal(int) {
    if (g_server) g_server->stop();  // only stores a flag and writes to a pipe
}

int run(const Options& options) {
    if (!options.headless) return usage("only --headless is available; there is no renderer yet");
    std::error_code error;
    if (!fs::is_directory(options.project, error)) return usage("--project must be a directory");
    nexus::EngineOptions engine_options;
    engine_options.project = fs::canonical(options.project);
    if (options.txn_timeout) engine_options.txn_timeout = std::chrono::seconds(options.txn_timeout);
    nexus::Engine engine(engine_options);
    engine.log().set_sink([](const LogRecord& r) {
        if (r.level >= LogLevel::info) std::fprintf(stderr, "[%s] %s\n", r.category.c_str(), r.message.c_str());
    });
    const fs::path socket = options.socket.empty() ? nexus::default_socket_path(engine_options.project)
                                                   : options.socket;
    auto server = nexus::Server::start(engine, {.socket = socket});
    if (!server) {
        std::fprintf(stderr, "aether: %s\n", server.error().front().message.c_str());
        return 1;
    }
    // After the socket is ours and before any request runs.
    engine.enable_recovery(options.discard_recovery);
    g_server = server->get();
    ::signal(SIGPIPE, SIG_IGN);
    ::signal(SIGINT, on_signal);
    ::signal(SIGTERM, on_signal);
    engine.log().log(LogLevel::info, "server", "listening on " + (*server)->socket().string());
    (*server)->run();
    g_server = nullptr;
    engine.shutdown();
    return 0;
}

int call(const Options& options) {
    if (options.words.empty() || options.words.size() > 2) return usage("call takes a command and optional JSON");
    std::string text = options.words.size() > 1 ? options.words[1] : "{}";
    if (text == "-") text.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
    auto args = parse_json(text);
    if (!args) return usage("arguments are not valid JSON: " + args.error().front().message);

    auto client = nexus::Client::connect(options.socket.empty() ? nexus::default_socket_path(options.project)
                                                                : options.socket);
    if (!client) {
        std::fprintf(stderr, "aether: %s\nStart one with: aether run --headless\n",
                     client.error().front().message.c_str());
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
            open_args.set("project", fs::absolute(options.project, error).string());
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

// Where this program is, to start an engine from the bridge.
fs::path self(const char* argv0) {
    const std::string name = argv0;
    std::error_code error;
    if (name.contains('/')) return fs::absolute(name, error);
    const char* path = std::getenv("PATH");
    std::string_view rest = path ? path : "";
    while (!rest.empty()) {
        const std::size_t end = rest.find(':');
        const fs::path candidate = fs::path(rest.substr(0, end)) / name;
        if (::access(candidate.c_str(), X_OK) == 0) return fs::absolute(candidate, error);
        if (end == std::string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    return {};
}

int bridge_mode(const Options& options, const char* argv0) {
    mcp::BridgeOptions bridge;
    bridge.socket = options.socket;
    std::error_code error;
    bridge.project = fs::absolute(options.project, error);
    if (options.autostart) bridge.executable = self(argv0);
    bridge.session = options.session;
    bridge.scopes = options.scopes;
    return mcp::run_bridge(std::move(bridge), STDIN_FILENO, STDOUT_FILENO);
}

}  // namespace

int main(int argc, char** argv) {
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
    if (mode == "run") return run(options);
    if (mode == "call") return call(options);
    if (mode == "describe") return describe(options);
    if (mode == "mcp") return bridge_mode(options, argv[0]);
    return usage("unknown subcommand " + mode);
}
