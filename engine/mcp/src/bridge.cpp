#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <deque>
#include <format>
#include <optional>
#include <random>
#include <thread>

#include "aether/core/json.h"
#include "aether/nexus/project.h"
#include "aether/nexus/protocol.h"
#include "aether/nexus/registry.h"
#include "tools.h"

extern char** environ;

namespace aether::mcp {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxLine = nexus::kMaxRequestBytes + (std::size_t{1} << 16);
constexpr std::array<std::string_view, 4> kLegacyVersions{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

constexpr std::ptrdiff_t kMaxAffected = 50;

constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;
constexpr int kInvalidParams = -32602;
constexpr int kUnsupportedVersion = -32022;

constexpr const char* kInstructions =
    "Aether is a game engine; these tools build and run a game in a running engine without a window. "
    "Read AGENTS.md in the project folder first: how to import, light, script, run and check.\n"
    "1. aether_status, then aether_query: see what exists before you create.\n"
    "2. aether_apply creates and changes many things at once, all or nothing.\n"
    "3. aether_describe gives every command's arguments and every component's fields, units and defaults. Do not guess names.\n"
    "4. Units are metres and seconds, Y is up, cameras and lights face -Z, a figure's front is +Z.\n"
    "5. Only what has a Collider is solid.\n"
    "6. aether_sim step runs the game; script.status and log.query (via aether_command) show script errors and output.\n"
    "7. aether_capture shows a picture: look at it after changes; while there is a run it shows the run.\n"
    "8. sim.input plays by command; the same inputs give the same run.\n"
    "9. Scripts are files in scripts/, declared by aether.d.ts; script.check checks them.\n"
    "10. Nothing is on disk until scene.save (via aether_command).";

std::string text_of(const Json& object, std::string_view key) {
    const Json* v = object.find(key);
    return v && v->as_string() ? *v->as_string() : std::string();
}

Json server_info() { return Json(Json::Object{{"name", "aether"}, {"version", "0.1.0"}}); }

class Bridge {
public:
    Bridge(BridgeOptions options, int input, int output) : options_(std::move(options)), in_(input), out_(output) {
        if (options_.socket.empty()) options_.socket = nexus::default_socket_path(options_.project);
        // Built once: the list must not vary between requests.
        tools_ = tool_list();
        std::random_device random;
        key_prefix_ = std::format("{:08x}{:08x}", random(), random());
    }

    int run() {
        for (;;) {
            while (!queue_.empty()) {
                const Json message = std::move(queue_.front());
                queue_.pop_front();
                if (batches_ && message.as_array() && !message.as_array()->empty()) process_batch(message);
                else process(message);
                if (broken_) return 1;
            }
            if (ended_) return 0;
            pollfd entry{in_, POLLIN, 0};
            if (::poll(&entry, 1, -1) < 0 && errno != EINTR) return 1;
            read_input();
        }
    }

private:
    // ---- stdio ----

    void write(const Json& message) {
        if (batch_) {
            batch_->push_back(message);
            return;
        }
        std::string line = write_json(message);
        line += '\n';
        std::string_view rest = line;
        while (!rest.empty()) {
            const ssize_t n = ::write(out_, rest.data(), rest.size());
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN) {
                    pollfd entry{out_, POLLOUT, 0};
                    ::poll(&entry, 1, -1);
                    continue;
                }
                broken_ = true;
                return;
            }
            rest.remove_prefix(static_cast<std::size_t>(n));
        }
    }

    void respond(const Json& id, Json result) {
        write(Json(Json::Object{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}));
    }

    void error(const Json& id, int code, std::string message, Json data = {}) {
        Json detail = Json::make_object();
        detail.set("code", code).set("message", std::move(message));
        if (!data.is_null()) detail.set("data", std::move(data));
        Json out = Json::make_object();
        out.set("jsonrpc", "2.0");
        // An unreadable request has no id. 2025-11-25 and later omit it; the schemas before that require
        // a string or number, so it is the empty string, which answers no request.
        if (!id.is_null()) out.set("id", id);
        else if (legacy_ && agreed_ != "2025-11-25") out.set("id", "");
        out.set("error", std::move(detail));
        write(out);
    }

    void read_input() {
        std::array<char, 1 << 16> chunk;
        const ssize_t n = ::read(in_, chunk.data(), chunk.size());
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) return;
        if (n <= 0) {
            ended_ = true;
            return;
        }
        std::string_view data(chunk.data(), static_cast<std::size_t>(n));
        for (;;) {
            const std::size_t end = data.find('\n');
            const std::string_view part = data.substr(0, end);
            if (!skipping_) {
                if (line_.size() + part.size() > kMaxLine) {
                    skipping_ = true;
                    line_.clear();
                    line_.shrink_to_fit();
                    error({}, kParseError, "message is too long");
                } else {
                    line_ += part;
                }
            }
            if (end == std::string_view::npos) return;
            if (!skipping_ && line_.find_first_not_of(" \t\r") != std::string::npos) accept_line();
            skipping_ = false;
            line_.clear();
            data.remove_prefix(end + 1);
        }
    }

    void accept_line() {
        auto parsed = parse_json(line_, {.max_bytes = kMaxLine, .max_depth = 68});
        if (!parsed) return error({}, kParseError, "parse error: " + parsed.error().front().message);
        const Json& message = *parsed;
        const std::string method = text_of(message, "method");
        const Json* id = message.find("id");
        // Cancellation takes effect now, not after the request it names.
        if (!id && method == "notifications/cancelled") {
            const Json* params = message.find("params");
            const Json* target = params ? params->find("requestId") : nullptr;
            if (!target) return;
            if (current_id_ && *current_id_ == *target) {
                cancel_current_ = true;
                return;
            }
            std::erase_if(queue_, [&](const Json& queued) {
                const Json* queued_id = queued.find("id");
                return queued_id && *queued_id == *target;
            });
            return;
        }
        // Pings are answered at once, even during a long call.
        if (current_id_ && method == "ping" && id) return respond(*id, Json::make_object());
        if (queue_.size() >= 256) return error(id ? *id : Json(), kInvalidRequest, "too many requests are waiting");
        queue_.push_back(std::move(*parsed));
    }

    // ---- protocol ----

    // Revision 2025-03-26 alone allows JSON-RPC batches, answered as one.
    void process_batch(const Json& messages) {
        if (messages.as_array()->size() > 256) return error({}, kInvalidRequest, "the batch is too long");
        batch_.emplace();
        for (const Json& each : *messages.as_array()) process(each);
        Json::Array out = std::move(*batch_);
        batch_.reset();
        if (!out.empty()) write(Json(std::move(out)));
    }

    void process(const Json& message) {
        if (!message.as_object() || text_of(message, "jsonrpc") != "2.0") {
            return error({}, kInvalidRequest, "expected one JSON-RPC 2.0 message per line");
        }
        const Json* method_value = message.find("method");
        const Json* id = message.find("id");
        if (!method_value) {
            if (message.find("result") || message.find("error")) return;  // we send no requests
            return error(id ? *id : Json(), kInvalidRequest, "no method");
        }
        if (!id) return;  // notifications need no answer
        if (!id->as_int64() && !id->as_uint64() && (!id->as_string() || id->as_string()->size() > 256)) {
            return error({}, kInvalidRequest, "id must be an integer or a short string");
        }
        const std::string method = text_of(message, "method");
        const Json empty = Json::make_object();
        const Json* params_value = message.find("params");
        const Json& params = params_value ? *params_value : empty;
        if (!params.as_object()) return error(*id, kInvalidParams, "params must be an object");

        if (method == "initialize") return initialize(*id, params);
        const Json* meta = params.find("_meta");
        const Json* version = meta ? meta->find("io.modelcontextprotocol/protocolVersion") : nullptr;
        const bool modern = version != nullptr;
        // Ping is legacy only, where _meta may carry things such as a progress token.
        if (method == "ping" && !modern && (legacy_ || !meta)) return respond(*id, Json::make_object());
        if (modern) {
            if (!version->as_string() || *version->as_string() != kProtocolVersion) {
                Json supported = Json::make_array();
                supported.push(kProtocolVersion);
                for (const std::string_view v : kLegacyVersions) supported.push(v);
                return error(*id, kUnsupportedVersion, "Unsupported protocol version",
                             Json(Json::Object{{"supported", std::move(supported)},
                                                    {"requested", summarize(*version)}}));
            }
            const Json* capabilities = meta->find("io.modelcontextprotocol/clientCapabilities");
            if (!capabilities || !capabilities->as_object()) {
                return error(*id, kInvalidParams, "_meta io.modelcontextprotocol/clientCapabilities is required");
            }
            if (const Json* info = meta->find("io.modelcontextprotocol/clientInfo")) note_client(*info);
        } else if (!legacy_) {
            return error(*id, kInvalidParams,
                         std::format("_meta io.modelcontextprotocol/protocolVersion is required (this server speaks {}, "
                                     "or initialize for {} and older)",
                                     kProtocolVersion, kLegacyVersions[0]));
        }

        Json result = Json::make_object();
        if (method == "server/discover" && modern) {
            result.set("supportedVersions", Json(Json::Array{kProtocolVersion}));
            result.set("capabilities", Json(Json::Object{{"tools", Json::make_object()}}));
            result.set("instructions", kInstructions);
            result.set("ttlMs", 3'600'000).set("cacheScope", "public");
        } else if (method == "tools/list") {
            if (params.find("cursor")) return error(*id, kInvalidParams, "unknown cursor");
            result.set("tools", tools_);
            if (modern) result.set("ttlMs", 3'600'000).set("cacheScope", "public");
        } else if (method == "tools/call") {
            const std::string name = text_of(params, "name");
            const Json* arguments = params.find("arguments");
            if (arguments && !arguments->as_object()) return error(*id, kInvalidParams, "arguments must be an object");
            bool known = false;
            for (const Json& t : *tools_.as_array()) known = known || text_of(t, "name") == name;
            if (!known) return error(*id, kInvalidParams, "Unknown tool: " + name.substr(0, 100));
            current_id_ = *id;
            cancel_current_ = false;
            auto outcome = call_tool(name, arguments ? *arguments : empty);
            current_id_.reset();
            if (cancel_current_) return;  // the client no longer wants an answer
            const Json body = outcome.second;
            Json content = Json::make_array();
            Json shown = body;
            if (!notices_.empty()) {
                // In words and first, so that a model cannot miss that its work may be gone.
                std::string text;
                for (const Json& notice : notices_) text += "WARNING: " + text_of(notice, "message") + "\n";
                content.push(Json(Json::Object{{"type", "text"}, {"text", std::move(text)}}));
                Json warnings = Json::make_array();
                for (Json& notice : notices_) warnings.push(std::move(notice));
                if (const Json* rest = body.find("warnings"); rest && rest->as_array()) {
                    for (const Json& each : *rest->as_array()) warnings.push(each);
                }
                shown.set("warnings", std::move(warnings));
                notices_.clear();
            }
            // Pictures go to the client as images, not as text.
            Json::Array pictures = take_pictures(shown);
            content.push(Json(Json::Object{{"type", "text"}, {"text", write_json(shown)}}));
            for (Json& picture : pictures) content.push(std::move(picture));
            result.set("content", std::move(content));
            result.set("structuredContent", std::move(shown));
            result.set("isError", !outcome.first);
        } else {
            return error(*id, kMethodNotFound, "Method not found: " + method.substr(0, 100));
        }
        if (modern) {
            result.set("resultType", "complete");
            result.set("_meta", Json(Json::Object{{"io.modelcontextprotocol/serverInfo", server_info()}}));
        }
        respond(*id, std::move(result));
    }

    // Moves result.images[].inline out of an answer, as MCP image blocks.
    static Json::Array take_pictures(Json& body) {
        Json::Array pictures;
        const Json* result = body.find("result");
        const Json* images = result ? result->find("images") : nullptr;
        if (!images || !images->as_array()) return pictures;
        Json rest = Json::make_array();
        for (const Json& image : *images->as_array()) {
            const Json* data = image.find("inline");
            if (!data || !image.as_object()) {
                rest.push(image);
                continue;
            }
            pictures.push_back(Json(Json::Object{{"type", "image"}, {"data", text_of(*data, "base64")},
                                                 {"mimeType", text_of(*data, "mime_type")}}));
            Json bare = Json::make_object();
            for (const auto& [key, value] : *image.as_object()) {
                if (key != "inline") bare.set(key, value);
            }
            rest.push(std::move(bare));
        }
        Json changed = *result;
        changed.set("images", std::move(rest));
        body.set("result", std::move(changed));
        return pictures;
    }

    void initialize(const Json& id, const Json& params) {
        legacy_ = true;
        const std::string wanted = text_of(params, "protocolVersion");
        std::string_view agreed = kLegacyVersions[0];
        for (const std::string_view v : kLegacyVersions) {
            if (v == wanted) agreed = v;
        }
        batches_ = agreed == "2025-03-26";
        agreed_ = agreed;
        if (const Json* info = params.find("clientInfo")) note_client(*info);
        Json result = Json::make_object();
        result.set("protocolVersion", agreed);
        result.set("capabilities", Json(Json::Object{{"tools", Json::make_object()}}));
        result.set("serverInfo", server_info()).set("instructions", kInstructions);
        respond(id, std::move(result));
    }

    void note_client(const Json& info) {
        const std::string name = text_of(info, "name");
        if (name.empty() || !client_name_.empty()) return;
        std::size_t end = std::min<std::size_t>(name.size(), 64);
        // Never through the middle of a UTF-8 character, which would make the session name invalid.
        while (end < name.size() && end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) --end;
        client_name_ = name.substr(0, end);
    }

    // ---- engine ----

    std::optional<std::string> spawn_engine() {
        if (options_.executable.empty()) return "there is no engine to start";
        if (auto ok = nexus::prepare_socket_directory(options_.socket); !ok) return ok.error().front().message;
        const std::string log = options_.socket.string() + ".log";
        posix_spawn_file_actions_t files;
        posix_spawnattr_t attributes;
        posix_spawn_file_actions_init(&files);
        posix_spawnattr_init(&attributes);
        posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&files, 1, log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        posix_spawn_file_actions_adddup2(&files, 1, 2);
        // Its own session, so that it outlives the bridge and its terminal, with none of our fds.
        sigset_t all;
        sigfillset(&all);
        posix_spawnattr_setsigdefault(&attributes, &all);
        posix_spawnattr_setflags(&attributes,
                                 POSIX_SPAWN_SETSID | POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGDEF);
        std::vector<std::string> words{options_.executable.string(), "run",     "--headless",
                                       "--socket",                   options_.socket.string(),
                                       "--project",                  options_.project.string()};
        if (options_.empty) words.emplace_back("--empty");
        std::vector<char*> argv;
        for (std::string& word : words) argv.push_back(word.data());
        argv.push_back(nullptr);
        pid_t pid = 0;
        const int code = posix_spawn(&pid, words.front().c_str(), &files, &attributes, argv.data(), environ);
        posix_spawn_file_actions_destroy(&files);
        posix_spawnattr_destroy(&attributes);
        if (code != 0) return std::format("cannot start {}: error {}", words.front(), code);
        return std::nullopt;
    }

    // Empty on success, otherwise why there is no connection.
    std::string connect() {
        const auto deadline = Clock::now() + options_.start_timeout;
        for (;;) {
            std::string problem = connect_once();
            // An engine that is being killed can still take a connection, which then drops. Look for the next one.
            if (problem.empty() || !dropped_ || Clock::now() >= deadline) return problem;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    std::string connect_once() {
        refused_.clear();
        dropped_ = false;
        if (engine_ && engine_->alive()) return {};
        engine_.reset();
        while (::waitpid(-1, nullptr, WNOHANG) > 0) {
        }
        auto client = nexus::Client::connect(options_.socket);
        if (!client) {
            if (options_.executable.empty()) return client.error().front().message;
            if (auto problem = spawn_engine()) return *problem;
            const auto deadline = Clock::now() + options_.start_timeout;
            while (!(client = nexus::Client::connect(options_.socket)) && Clock::now() < deadline) {
                // Ours gave up because an engine on another socket has the project: waiting is no use.
                if (::waitpid(-1, nullptr, WNOHANG) > 0) {
                    const auto holder = nexus::project_holder(options_.project);
                    if (holder && !holder->socket.empty() && holder->socket != options_.socket.string()) {
                        refused_ = std::format("another engine (pid {}) has this project open on socket {}; use "
                                               "--socket {} or stop it",
                                               holder->pid, holder->socket, holder->socket);
                        return refused_;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (!client) {
                return std::format("started the engine but cannot connect; see {}.log", options_.socket.string());
            }
        }
        engine_.emplace(std::move(*client));
        const std::string session = !options_.session.empty()
                                        ? options_.session
                                        : std::format("{}-{}", client_name_.empty() ? "mcp" : client_name_, ::getpid());
        Json args = Json::make_object();
        args.set("name", session);
        std::error_code ignored;
        args.set("project", std::filesystem::absolute(options_.project, ignored).string());
        if (!options_.scopes.empty()) {
            Json scopes = Json::make_array();
            for (const std::string& s : options_.scopes) scopes.push(s);
            args.set("scopes", std::move(scopes));
        }
        const std::int64_t id = next_request_++;
        // The engine answers a change of instance with the restart warning.
        if (!instance_.empty()) args.set("previous_instance", instance_);
        const Json open(Json::Object{{"id", id}, {"cmd", "session.open"}, {"args", std::move(args)}});
        std::string problem = "the engine did not accept the session";
        if (auto sent = engine_->send(write_json(open), options_.start_timeout); !sent) {
            dropped_ = sent.error().front().code != ErrorCode::timeout;
        } else {
            if (auto frame = engine_->receive(options_.start_timeout); !frame) {
                dropped_ = frame.error().front().code != ErrorCode::timeout;
            } else {
                if (const auto response = parse_json(*frame)) {
                    const Json* ok = response->find("ok");
                    const Json* result = response->find("result");
                    if (ok && ok->as_bool().value_or(false) && result) {
                        instance_ = text_of(*result, "instance");
                        return {};
                    }
                    // Going on would be without the session and scopes this bridge was started with.
                    const Json* errors = response->find("error");
                    refused_ = errors ? write_json(*errors) : "refused";
                    problem = "the engine refused the session, so nothing was run: " + refused_;
                }
            }
        }
        engine_.reset();
        return problem;
    }

    static std::pair<bool, Json> tool_error(std::string_view code, std::string message, bool retryable) {
        return {false, Json(Json::Object{{"error", Json(Json::Object{{"code", code},
                                                                    {"message", std::move(message)},
                                                                    {"retryable", retryable}})}})};
    }

    // Not to be repeated blindly. The key makes a repeat safe while the same engine is running.
    static std::pair<bool, Json> uncertain(std::string_view code, std::string message, const Json& envelope) {
        const std::string key = text_of(envelope, "request_key");
        message += ". Check with aether_status or aether_query, or repeat the call with request_key \"" + key +
                   "\" to get the original result instead of applying it twice (not after an engine restart)";
        return tool_error(code, std::move(message), false);
    }

    // Sends one command and waits, still serving cancellations and pings from the client.
    std::pair<bool, Json> run_command(Json envelope, bool safe_to_repeat) {
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (const std::string problem = connect(); !problem.empty()) {
                if (!refused_.empty()) return tool_error("permission_denied", problem, false);
                return tool_error("internal", "no engine: " + problem, true);
            }
            const std::int64_t id = next_request_++;
            envelope.set("id", id);
            const auto deadline = Clock::now() + options_.call_timeout;
            const auto serve_client = [&] {
                pollfd entry{ended_ ? -1 : in_, POLLIN, 0};
                if (::poll(&entry, 1, 0) > 0) read_input();
            };
            if (auto sent = engine_->send(write_json(envelope), options_.call_timeout, serve_client); !sent) {
                engine_.reset();
                // The engine runs only whole requests.
                if (sent.error().front().code == ErrorCode::timeout) {
                    return tool_error("timeout", "the engine did not take the request in time; nothing was applied", true);
                }
                // A request the engine never got whole is safe to send again.
                if (sent.error().front().code == ErrorCode::limit_exceeded) {
                    return tool_error("limit_exceeded", sent.error().front().message, false);
                }
                continue;
            }
            bool cancel_sent = false;
            for (;;) {
                if (cancel_current_ && !cancel_sent) {
                    cancel_sent = true;
                    const Json cancel(Json::Object{{"id", "c"}, {"cmd", "cancel"},
                                                   {"args", Json(Json::Object{{"id", id}})}});
                    (void)engine_->send(write_json(cancel), std::chrono::seconds(1));
                }
                std::array<pollfd, 2> fds{pollfd{engine_->fd(), POLLIN, 0}, pollfd{ended_ ? -1 : in_, POLLIN, 0}};
                ::poll(fds.data(), 2, 50);
                if (fds[1].revents) read_input();
                auto frame = engine_->receive(std::chrono::milliseconds(0));
                if (frame) {
                    auto response = parse_json(*frame, {.max_bytes = nexus::kMaxResponseBytes, .max_depth = 68});
                    if (!response) return tool_error("internal", "the engine sent malformed JSON", false);
                    const Json* got = response->find("id");
                    if (!got || !(*got == Json(id))) continue;  // the answer to a cancel
                    const Json* ok = response->find("ok");
                    Json body = Json::make_object();
                    for (const auto& [key, value] : *response->as_object()) {
                        if (key == "id" || key == "ok") continue;
                        if (key == "warnings" && value.as_array()) {
                            // The engine sends a notice once: keep it until a result reaches the client.
                            Json rest = Json::make_array();
                            for (const Json& each : *value.as_array()) {
                                if (each.find("code")) notices_.push_back(each);
                                else rest.push(each);
                            }
                            if (!rest.as_array()->empty()) body.set(key, std::move(rest));
                            continue;
                        }
                        // A long ID list is noise to a model; affected_total says how many.
                        if (key == "affected" && value.as_array() && std::ssize(*value.as_array()) > kMaxAffected) {
                            body.set(key, Json(Json::Array(value.as_array()->begin(),
                                                           value.as_array()->begin() + kMaxAffected)));
                            continue;
                        }
                        body.set(key, value);
                    }
                    return {ok && ok->as_bool().value_or(false), std::move(body)};
                }
                if (frame.error().front().code == ErrorCode::timeout) {
                    if (Clock::now() < deadline) continue;
                    engine_.reset();
                    if (safe_to_repeat) return tool_error("timeout", "the engine did not answer in time", true);
                    return uncertain("timeout", "the engine did not answer in time; the change may have been applied",
                                     envelope);
                }
                break;  // the connection is gone
            }
            engine_.reset();
            if (!safe_to_repeat) {
                return uncertain("internal",
                                 "the engine connection was lost while running this; the change may have been "
                                 "applied. A restarted engine has only what was saved and recovered",
                                 envelope);
            }
        }
        return tool_error("internal", "cannot reach the engine", true);
    }

    std::pair<bool, Json> call_tool(const std::string& name, const Json& arguments) {
        Json envelope = Json::make_object();
        std::string command;
        Json args = Json::make_object();
        const auto lift = [&](const Json& source, bool keep_rest) {
            for (const auto& [key, value] : *source.as_object()) {
                if (key == "txn" || key == "dry_run" || key == "request_key") envelope.set(key, value);
                else if (keep_rest) args.set(key, value);
            }
        };
        if (name == "aether_status") command = "status", lift(arguments, true);
        else if (name == "aether_describe") command = "describe", lift(arguments, true);
        else if (name == "aether_query") command = "scene.query", lift(arguments, true);
        else if (name == "aether_apply") command = "scene.apply", lift(arguments, true);
        else if (name == "aether_capture") {
            command = "capture", lift(arguments, true);
            if (!args.find("inline_size")) args.set("inline_size", 1024);
        }
        else if (name == "aether_txn" || name == "aether_sim") {
            const std::vector<ActionRoute>& routes = name == "aether_txn" ? txn_actions() : sim_actions();
            const std::string action = text_of(arguments, "action");
            for (const ActionRoute& route : routes) {
                if (route.action == action) command = route.command;
            }
            if (command.empty()) {
                return tool_error("invalid_value", "action is missing or unknown; see the tool's schema", false);
            }
            for (const auto& [key, value] : *arguments.as_object()) {
                if (key == "request_key") envelope.set(key, value);
                else if (key != "action") args.set(key, value);
            }
        } else {
            command = text_of(arguments, "command");
            if (command.empty()) return tool_error("invalid_value", "command is required", false);
            for (const auto& [key, value] : *arguments.as_object()) {
                if (key == "args") args = value;
                else if (key == "txn" || key == "dry_run" || key == "request_key") envelope.set(key, value);
                else if (key != "command") return tool_error("invalid_value", "unknown key: " + key.substr(0, 64), false);
            }
        }
        const nexus::CommandSpec* spec = nexus::builtin_registry().find(command);
        envelope.set("cmd", command).set("args", std::move(args));
        if (spec && spec->kind != nexus::CommandKind::query && !envelope.find("request_key")) {
            envelope.set("request_key", std::format("{}-{}", key_prefix_, next_request_));
        }
        return run_command(std::move(envelope), spec && spec->kind == nexus::CommandKind::query);
    }

    BridgeOptions options_;
    int in_;
    int out_;
    Json tools_;
    std::string line_;
    bool skipping_ = false;
    bool ended_ = false;
    bool broken_ = false;
    bool legacy_ = false;
    bool batches_ = false;
    std::string_view agreed_;  // the legacy revision, if initialized
    std::optional<Json::Array> batch_;  // responses being collected
    std::string key_prefix_;
    std::string refused_;  // why the engine would not open our session
    bool dropped_ = false;  // the connection ended during the handshake
    std::deque<Json> queue_;
    std::optional<Json> current_id_;
    bool cancel_current_ = false;
    std::string client_name_;
    std::string instance_;       // of the engine last connected to
    std::vector<Json> notices_;  // not yet shown to the client
    std::optional<nexus::Client> engine_;
    std::int64_t next_request_ = 1;
};

}  // namespace

int run_bridge(BridgeOptions options, int input, int output) {
    ::signal(SIGPIPE, SIG_IGN);
    return Bridge(std::move(options), input, output).run();
}

}  // namespace aether::mcp
