// A project's C++ (game/): the system that runs it, what it may ask of the engine, and the game.* commands.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <future>
#include <map>
#include <set>

#include "aether/platform/process.h"
#include "aether/core/jobs.h"
#include "aether/core/json.h"
#include "aether/gamecode.h"
#include "aether/nexus/guard.h"
#include "aether/physics/physics.h"
#include "aether/platform/files.h"
#include "aether/platform/guard.h"
#include "internal.h"
#include "author_system.h"
#include "packing.h"
#include "input_system.h"
#include "net_system.h"

struct AetherValue;
struct AetherBytes : std::vector<std::uint8_t> {};
// What the game writes: the arrays and objects still open, and the value once they are closed.
struct AetherOut {
    std::vector<std::pair<std::string, aether::Json>> open;
    std::optional<aether::Json> value;
    void add(std::string key, aether::Json v) {
        if (open.empty()) value = std::move(v);
        else if (open.back().second.as_array()) open.back().second.push(std::move(v));
        else open.back().second.set(key, std::move(v));
    }
    aether::Json take() {
        while (!open.empty()) end();
        return value ? std::move(*value) : aether::Json();
    }
    void end() {
        if (open.empty()) return;
        auto [key, v] = std::move(open.back());
        open.pop_back();
        add(std::move(key), std::move(v));
    }
};

namespace aether::nexus {
namespace {

std::string_view sv(AetherText t) { return {t.data ? t.data : "", t.data ? t.size : 0}; }
AetherText text_of(std::string_view s) { return {s.data(), s.size()}; }
const Json* json_of_value(const AetherValue* v) { return reinterpret_cast<const Json*>(v); }
const AetherValue* value_of(const Json* v) { return reinterpret_cast<const AetherValue*>(v); }

}  // namespace

// This thread is running work of game.later, beside the game.
thread_local bool t_beside = false;
constexpr std::string_view kBeside = "is not for work of game.later, which runs beside the game: give it copies of what it needs";

// The game's code is on the stack: for the hang clock, and for what has to wait until it has returned.
struct Running {
    explicit Running(Engine::Impl& engine) : depth(engine.game_code) { ++depth; }
    ~Running() { --depth; }
    Running(const Running&) = delete;
    Running& operator=(const Running&) = delete;
    platform::guard::InGameCode hang_clock{};
    std::atomic<int>& depth;
};

class GameSystem final : public SimSystem {
public:
    explicit GameSystem(Engine::Impl& engine) : engine_(engine) { fill_table(); }
    ~GameSystem() override {
        if (pending_.valid()) pending_.wait();
        finish_work(false);
        retire();
        drop_kept();
    }

    std::string_view name() const override { return "game"; }
    // Runs while the game is paused too, for what arrives over the network and for a change of code; on_tick stands.
    bool game_time() const override { return false; }

    void tick(SimContext& context) override {
        if (!present()) return;
        if (!allowed()) {
            if (!std::exchange(said_refused_, true)) engine_.logger.log(LogLevel::warn, "game", refusal());
            return;
        }
        ready();
        if (!pending_.valid() && !engine_.filming.on && ++since_look_ >= 15) {
            since_look_ = 0;
            if (changed()) start();
        }
        take(false);
        // At a table on_net comes first, and the script system hands it out: it calls run() then.
        // Decided here alone: on_tick or on_net may open a table or leave one, and the tick still runs exactly once.
        waits_ = engine_.net->at_a_table() || !engine_.net->events().empty();
        if (!waits_) run(context.dt());
    }
    bool waits() const { return waits_; }
    void run_waiting(double dt) {
        if (std::exchange(waits_, false)) run(dt);
    }
    void run(double dt) {
        if (engine_.sim.frozen || !module_.game) return;
        ++game_ticks_;
        deliver(game_ticks_);
        if (module_.tick) {
            const Running inside{engine_};
            module_.tick(module_.game, static_cast<float>(dt));
        }
    }

    // A saved game holds nothing that the C++ keeps yet: said once, when it matters.
    void saving() {
        if (kept_.empty() || std::exchange(said_unsaved_, true)) return;
        std::string names;
        for (const auto& [name, k] : kept_) names += std::format("{}\"{}\"", names.empty() ? "" : ", ", name);
        engine_.logger.log(LogLevel::warn, "game",
                           std::format("this saved game does not hold what the C++ keeps ({}): saved games do not yet, and loading one starts it fresh", names));
    }

    // ---- snapshots

    // What is kept, for a snapshot: fields by name, or what save() writes. A type with neither is left out and said once.
    Json snapshot() {
        Json out = Json::make_array();
        for (auto& [name, k] : kept_) {
            Json one(Json::Object{{"name", name}, {"type", k.type_name}});
            if (k.type.fields) {
                Json fields = Json::make_array();
                for (std::size_t i = 0; i < k.type.field_count; ++i) {
                    const AetherField& f = k.type.fields[i];
                    fields.push(Json(Json::Object{{"name", f.name}, {"type", std::format("{:x}", f.type)},
                                                  {"data", base64_of({static_cast<const char*>(k.object) + f.offset, f.size})}}));
                }
                one.set("fields", std::move(fields));
            } else if (k.type.save && k.type.load) {
                AetherBytes bytes;
                {
                    const Running inside{engine_};
                    k.type.save(k.object, &bytes);
                }
                one.set("bytes", base64_of({reinterpret_cast<const char*>(bytes.data()), bytes.size()}));
            } else {
                note(std::format("keep: \"{}\" ({}) is not in snapshots and starts fresh after a crash: give it AETHER_FIELDS, or save() and load()", name,
                                 k.type_name));
                continue;
            }
            out.push(std::move(one));
        }
        return out;
    }

    // After the run has been put back. Each object is filled when keep() first asks for it: what registers itself does so
    // here; on_restore is called after that.
    void restore(const Json& kept) {
        finish_work(false);
        retire();
        drop_kept();
        registered_ = false;
        view_at_.reset();
        restoring_.clear();
        if (const Json::Array* list = kept.as_array())
            for (const Json& one : *list)
                if (const Json* name = one.find("name"); name && name->as_string()) restoring_.emplace(*name->as_string(), one);
        if (!present() || !allowed()) return;
        ready();
        if (module_.restored) {
            const Running inside{engine_};
            module_.restored(module_.game);
        }
    }

    // A new run: what was kept belongs to the one before. The code registers anew in the next tick or call.
    void reset() override {
        finish_work(false);
        game_ticks_ = 0;
        waits_ = false;
        engine_.code_swaps.clear();
        texts_.clear();
        retire();
        drop_kept();
        restoring_.clear();
        registered_ = false;
        view_at_.reset();
    }

    double heard(const Json& recorded, std::uint32_t of) {
        if (!module_.net) return 0;
        const net::Event e = event_of(recorded);
        const AetherNetEvent event{static_cast<std::int32_t>(e.type), e.bytes, e.peer, text_of(e.name), text_of(e.reason), text_of(e.data),
                                   text_of(e.who), text_of(e.table)};
        cause_ = of;
        waited_ms_ = 0;
        {
            const Running inside{engine_};
            module_.net(module_.game, &event);
        }
        cause_ = 0;
        return waited_ms_;
    }
    void author(std::string_view who, std::string_view name, EntityId from, const Json& data) {
        if (!module_.author) return;
        const AetherAuthorMessage message{text_of(who), text_of(name), from.value, value_of(&data)};
        module_.author(module_.game, &message);
    }
    bool holds(std::uint32_t player) const {
        return std::ranges::count(work_, player, &Work::cause) >= kWorkOfAPlayer;
    }

    void ui(EntityId screen, const Json& data) {
        if (!present() || !allowed()) return;
        ready();
        if (!module_.ui) return;
        const auto word = [&](const char* key) {
            const Json* v = data.find(key);
            return v && v->as_string() ? std::string_view(*v->as_string()) : std::string_view();
        };
        const Json* value = data.find("value");
        AetherUiEvent event{.kind = text_of(word("kind")), .name = text_of(word("name")),
                            .value_text = text_of(value && value->as_string() ? std::string_view(*value->as_string()) : std::string_view()),
                            .value_number = value ? value->as_number().value_or(value->as_bool().value_or(false) ? 1 : 0) : 0,
                            .entity = screen.value, .all = value_of(&data)};
        const Running inside{engine_};
        module_.ui(module_.game, &event);
    }

    Result<Json> call_function(std::string_view function, const Json& args) {
        Result<Json> out = called_function(function, args);
        settle();
        return out;
    }
    // After the outermost call from outside a tick: what the code asked for while it ran.
    void settle() {
        if (!engine_.must_wait()) engine_.do_asked();
    }
    Result<Json> called_function(std::string_view function, const Json& args) {
        if (!present()) return fail(ErrorCode::not_found, "the project has no game/ folder with C++");
        if (!allowed()) return fail(ErrorCode::permission_denied, refusal());
        ready();
        take(false);
        if (!module_.call) return fail(ErrorCode::conflict, "the C++ code of the game is not loaded: " + first_error());
        AetherOut out;
        view_at_.reset();
        int called = 0;
        {
            const Running inside{engine_};
            called = module_.call(module_.game, text_of(function), value_of(&args), &out);
        }
        if (called < 0) {
            const Json why = out.take();
            return fail(ErrorCode::internal, std::format("game function \"{}\" threw: {}. It rests until the code is changed.", function,
                                                         why.as_string() ? *why.as_string() : std::string()), "name");
        }
        if (called == 0) {
            AetherOut names;
            names.open.emplace_back("", Json::make_array());
            module_.names(module_.game, &names);
            const Json list = names.take();
            std::string there;
            for (const Json& n : *list.as_array()) there += std::format("{}\"{}\"", there.empty() ? "" : ", ", *n.as_string());
            return fail(ErrorCode::not_found, std::format("there is no game function \"{}\"; {}", function,
                                                          there.empty() ? "there is none" : "there are " + there), "name");
        }
        return Json(Json::Object{{"value", out.take()}});
    }

    // What menus may see, asked of the game at most once a tick.
    Result<Json> view() {
        Result<Json> out = seen();
        settle();
        return out;
    }
    Result<Json> seen() {
        if (!present()) return fail(ErrorCode::not_found, "the project has no game/ folder with C++");
        if (!allowed()) return fail(ErrorCode::permission_denied, refusal());
        ready();
        take(false);
        const std::uint64_t now = engine_.sim.tick;
        if (view_at_ != now) {
            AetherOut out;
            const Running inside{engine_};
            view_ = module_.view && module_.view(module_.game, &out) ? out.take() : Json();
            view_at_ = now;
        }
        return Json(Json::Object{{"value", view_}});
    }

    // game.build: now, and applied at once.
    Json build_now() {
        allowed_.reset();  // it may have been allowed since
        if (present() && !allowed()) return said();
        if (pending_.valid()) take(true);
        start();
        take(true);
        ready_to_call();
        Json out = said();
        settle();
        return out;
    }

    Json status() {
        take(false);
        Json out = said();
        settle();
        return out;
    }
    Json said() {
        Json errors = Json::make_array(), warnings = Json::make_array(), notes = Json::make_array();
        for (const gamecode::Diagnostic& d : last_.diagnostics)
            (d.error ? errors : warnings).push(Json(Json::Object{{"file", d.file}, {"line", std::int64_t{d.line}}, {"column", std::int64_t{d.column}}, {"text", d.text}}));
        const bool may = !present() || allowed();
        if (!may) errors.push(Json(Json::Object{{"file", "game"}, {"line", std::int64_t{0}}, {"column", std::int64_t{0}}, {"text", refusal()}}));
        for (const std::string& n : notes_) notes.push(n);
        Json functions = Json::make_array();
        if (module_.names) {
            AetherOut out;
            out.open.emplace_back("", Json::make_array());
            module_.names(module_.game, &out);
            functions = out.take();
        }
        return Json(Json::Object{{"code", present()}, {"allowed", may}, {"loaded", current_.load != nullptr}, {"swaps", swaps_}, {"building", pending_.valid()},
                                 {"compiled", std::int64_t{last_.compiled}}, {"seconds", last_.seconds}, {"load_ms", last_.load_seconds * 1000},
                                 {"errors", std::move(errors)}, {"warnings", std::move(warnings)}, {"notes", std::move(notes)},
                                 {"functions", std::move(functions)}});
    }

private:
    bool present() const {
#ifdef AETHER_SHIPPED
        return !engine_.options.game_library.empty();  // it came with the program
#else
        return gamecode::has_code(engine_.options.project);
#endif
    }
    bool allowed() {
#ifdef AETHER_SHIPPED
        return true;  // whoever starts the program has allowed what is part of it
#endif
        if (!allowed_) {
            const auto& o = engine_.options;
            if (o.trust_code) {
                if (auto done = gamecode::trust(o.user_folder, o.project); !done) engine_.logger.log(LogLevel::warn, "game", done.error().front().message);
                allowed_ = true;
            } else {
                allowed_ = gamecode::trusted(o.user_folder, o.project);
            }
        }
        return *allowed_;
    }
    std::string refusal() const {
        return std::format("this project's C++ (game/) has not been allowed on this computer and is not built. It can do anything here that you can: "
                           "if you trust where the project is from, the person at the computer starts the engine with --trust-code once "
                           "(aether run --project '{}' --trust-code)",
                           engine_.options.project.string());
    }
    std::filesystem::path build_folder() const { return data_directory(engine_.options) / ".aether" / "game"; }
    std::string first_error() const {
        for (const gamecode::Diagnostic& d : last_.diagnostics)
            if (d.error) return std::format("{}:{}: {} (game.status)", d.file, d.line, d.text);
        return "see game.status";
    }

    void start() {
#ifdef AETHER_SHIPPED
        pending_ = std::async(std::launch::deferred, [library = engine_.options.game_library] { return gamecode::load(library); });
        return;
#endif
        auto project = engine_.options.project;
        auto into = build_folder();
        last_.diagnostics.clear();  // what game.status says is of the newest build, or nothing while it runs
        pending_ = std::async(std::launch::async, [project, into] { return gamecode::build(project, into); });
    }
    // The first time: before the first tick or call, so that a run has its code from the start.
    void ready() {
        if (!tried_) {
            tried_ = true;
            start();
            take(true);
        }
        ready_to_call();
    }
    void ready_to_call() {
        if (!registered_ && current_.load) enter();
    }
    void take(bool wait) {
        if (!pending_.valid() || (!wait && pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) return;
        if (asking_) return;  // the next tick takes it
        if (engine_.filming.on && !wait && current_.load) return;  // after the film
        gamecode::Built built = pending_.get();
        tried_ = true;
        last_ = built;
        for (const gamecode::Diagnostic& d : built.diagnostics)
            if (d.error) engine_.logger.log(LogLevel::error, "game", std::format("{}:{}: {}", d.file, d.line, d.text));
        if (!built.ok) return;  // the old code goes on
        finish_work(true);      // the old code ends what it began, before the new code takes over what is kept
        // From here on the run is of two programs: its record says so.
        if (current_.load && engine_.sim.world && engine_.sim.tick && engine_.code_swaps.size() < 1000) engine_.code_swaps.push_back(engine_.sim.tick);
        current_ = built;
        ++swaps_;
        registered_ = false;
        if (engine_.sim.world) enter();
    }
    // Lets the loaded library register itself.
    void enter() {
        registered_ = true;
        ++generation_;
        notes_.clear();
        view_at_.reset();
        texts_.clear();
        AetherModule module{};
        platform::guard::note_image(current_.library.string(), reinterpret_cast<const void*>(current_.load));
        const auto kept_before = kept_;
        const std::size_t work_before = work_.size();
        // What kept_before holds and kept_ no longer does.
        const auto drop_replaced = [&] {
            for (const auto& [name, was] : kept_before)
                if (const auto now = kept_.find(name); now == kept_.end() || now->second.object != was.object) {
                    Kept gone = was;
                    destroy(gone);
                }
        };
        bool started = false;
        {
            const Running inside{engine_};
            registering_ = true;
            started = current_.load(&table_, &module) != 0;
            registering_ = false;
        }
        if (!started) {
            engine_.logger.log(LogLevel::error, "game", "the game's code did not start: its registration failed");
            // Work it asked for is thrown away, before what that may write into.
            const std::vector<Work> its(work_.begin() + static_cast<std::ptrdiff_t>(work_before), work_.end());
            work_.resize(work_before);
            for (const Work& w : its) {
                const Running inside{engine_};
                static_cast<void>(jobs().wait(w.job));
                w.done(w.user, 0);
            }
            if (module.release) {
                const Running inside{engine_};
                module.release(module.game);
            }
            if (!module_.game) return drop_replaced();
            // The code before goes on, with its own objects as they were.
            for (auto& [name, now] : kept_)
                if (const auto was = kept_before.find(name); was == kept_before.end() || was->second.object != now.object) destroy(now);
            kept_ = kept_before;
            --generation_;
            return;
        }
        retire(module);  // the registration before has run for the last time
        drop_replaced();
        engine_.logger.log(LogLevel::info, "game", std::format("code {} loaded: {} files compiled in {:.2f} s", swaps_, current_.compiled, current_.seconds));
    }
    bool changed() const {
        for (const auto& [file, time] : current_.load ? current_.watched : last_.watched) {
            std::error_code ec;
            const auto now = std::filesystem::last_write_time(file, ec);
            if ((ec ? std::filesystem::file_time_type{} : now) != time) return true;
        }
        // A file that failed to build is watched by the last build's list.
        if (current_.load)
            for (const auto& [file, time] : last_.watched) {
                std::error_code ec;
                const auto now = std::filesystem::last_write_time(file, ec);
                if ((ec ? std::filesystem::file_time_type{} : now) != time) return true;
            }
        return false;
    }

    // ---- work beside the game

    struct Work {
        JobSystem::Handle job;
        std::uint64_t due = 0;
        void (*done)(void*, int) = nullptr;
        void* user = nullptr;
        std::uint32_t cause = 0;  // the player for whose message it was asked for, also by another piece's done()
    };
    static constexpr std::ptrdiff_t kWorkOfAPlayer = 4;
    JobSystem& jobs() {
        if (!jobs_) jobs_.emplace();
        return *jobs_;
    }
    // In the order in which they were asked for; one that is asked for by done() waits for its own tick.
    void deliver(std::uint64_t now) {
        std::vector<Work> ready;
        std::erase_if(work_, [&](const Work& w) {
            if (w.due <= now) ready.push_back(w);
            return w.due <= now;
        });
        for (const Work& w : ready) {
            const Running inside{engine_};  // work that never ends is a hang too
            static_cast<void>(jobs().wait(w.job));
            cause_ = w.cause;
            w.done(w.user, 1);
            cause_ = 0;
        }
    }
    void finish_work(bool wanted) {
        // done() may ask for more: that is finished too, but not without end.
        for (int round = 0; round < 8 && !work_.empty(); ++round) {
            for (const Work& w : std::exchange(work_, {})) {
                const Running inside{engine_};  // work that never ends is a hang too
                static_cast<void>(jobs().wait(w.job));
                w.done(w.user, wanted ? 1 : 0);
            }
        }
        for (const Work& w : std::exchange(work_, {})) {
            const Running inside{engine_};  // work that never ends is a hang too
            static_cast<void>(jobs().wait(w.job));
            w.done(w.user, 0);
        }
    }
    // While pieces of parallel() run, what changes the engine is refused: said once.
    // The same for work of game.later, which runs while the game does.
    bool busy(const char* what) {
        if (t_beside) {
            if (!said_beside_.exchange(true)) engine_.logger.log(LogLevel::error, "game", std::format("{} {}: it did nothing", what, kBeside));
            return true;
        }
        if (!parallel_.load()) return false;
        if (!said_busy_.exchange(true))
            engine_.logger.log(LogLevel::error, "game", std::format("{} is not for the pieces of game.parallel, which only read: it did nothing", what));
        return true;
    }

    // ---- kept objects

    struct Kept {
        void* object = nullptr;
        AetherType type{};
        std::string type_name;
        std::uint64_t headers = 0;
        std::uint64_t generation = 0;  // the load that last asked for it
    };
    std::uint64_t headers_of(const char* unit) const {
        const auto found = current_.units.find(unit ? unit : "");
        return found == current_.units.end() ? current_.headers : found->second;
    }
    static void* make(const AetherType& type) {
        void* at = ::operator new(type.size, std::align_val_t(type.align));
        type.construct(at);
        return at;
    }
    static void destroy(Kept& k) {
        if (!k.object) return;
        k.type.destroy(k.object);
        ::operator delete(k.object, std::align_val_t(k.type.align));
        k.object = nullptr;
    }
    // Takes `next` for what runs, and lets the one before free what it made. Before drop_kept: what is freed there may
    // look at what is kept.
    void retire(const AetherModule& next = {}) {
        const AetherModule old = std::exchange(module_, next);
        if (!old.release) return;
        const Running inside{engine_};
        old.release(old.game);
    }
    void drop_kept() {
        for (auto& [name, k] : kept_) destroy(k);
        kept_.clear();
    }
    // "[T = party::Party]" of the compiler's name of the function.
    static std::string short_name(const char* full) {
        std::string_view all = full ? full : "";
        const std::size_t from = all.find("T = ");
        if (from == std::string_view::npos) return std::string(all);
        all.remove_prefix(from + 4);
        if (const std::size_t to = all.rfind(']'); to != std::string_view::npos) all = all.substr(0, to);
        return std::string(all);
    }
    // A type that is defined in a .cpp: a change of it is not seen by looking at headers. Found by text, so roughly.
    void look_for_definition(const std::string& type) {
        std::string word = type.substr(0, type.find('<'));
        if (const std::size_t colon = word.rfind(':'); colon != std::string::npos) word = word.substr(colon + 1);
        if (word.empty() || word.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos) return;
        for (const auto& [file, time] : current_.watched) {
            if (file.extension() != ".cpp" && file.extension() != ".cc") continue;
            std::ifstream in(file, std::ios::binary);
            const std::string content{std::istreambuf_iterator<char>(in), {}};
            // "struct Name {" or "class Name : Base {". Not a regular expression: this runs on the game's thread.
            const auto defines = [&](std::string_view key) {
                const std::string start = std::string(key) + " " + word;
                for (std::size_t at = content.find(start); at != std::string::npos; at = content.find(start, at + 1)) {
                    std::size_t i = at + start.size();
                    if (i < content.size() && (std::isalnum(static_cast<unsigned char>(content[i])) || content[i] == '_')) continue;
                    while (i < content.size() && std::string_view(";(){}=").find(content[i]) == std::string_view::npos) ++i;
                    if (i < content.size() && content[i] == '{') return true;
                }
                return false;
            };
            if (defines("struct") || defines("class"))
                note(std::format("keep: {} is defined in {}: move it into a header, or a change of its layout is not noticed", type, file.filename().string()));
        }
    }
    void note(std::string what) {
        if (std::ranges::find(notes_, what) != notes_.end()) return;
        engine_.logger.log(LogLevel::warn, "game", what);
        notes_.push_back(std::move(what));
    }

    void* keep(std::string_view name, const AetherType* type, std::int32_t* fresh) {
        *fresh = 0;
        const std::string type_name = short_name(type->name);
        const std::uint64_t headers = headers_of(type->unit);
        const auto found = kept_.find(name);
        if (found == kept_.end()) {
            *fresh = 1;
            Kept k{make(*type), *type, type_name, headers, generation_};
            look_for_definition(type_name);
            if (fill_from_snapshot(name, k)) *fresh = 0;
            return kept_.emplace(std::string(name), std::move(k)).first->second.object;
        }
        Kept& k = found->second;
        const bool same_name = k.type_name == type_name;
        if (k.generation == generation_) {
            if (same_name && k.type.size == type->size) return k.object;
            engine_.logger.log(LogLevel::error, "game", std::format("keep(\"{}\") is asked for two types, {} and {}", name, k.type_name, type_name));
            return nullptr;
        }
        k.generation = generation_;
        look_for_definition(type_name);
        if (same_name && k.type.size == type->size && k.type.align == type->align && k.headers == headers) {
            if (type->polymorphic) note(std::format("keep: \"{}\" has virtual functions, which still run the code it was made with", name));
            k.type = *type;
            return k.object;
        }
        void* made = make(*type);
        std::string how;
        if (same_name && k.type.fields && type->fields) {
            std::size_t carried = 0;
            for (std::size_t i = 0; i < type->field_count; ++i)
                for (std::size_t j = 0; j < k.type.field_count; ++j) {
                    const AetherField& now = type->fields[i];
                    const AetherField& was = k.type.fields[j];
                    if (std::strcmp(now.name, was.name) != 0 || now.size != was.size || now.type != was.type) continue;
                    std::memcpy(static_cast<std::byte*>(made) + now.offset, static_cast<const std::byte*>(k.object) + was.offset, now.size);
                    ++carried;
                }
            how = std::format("{} of {} fields carried over", carried, type->field_count);
        } else if (same_name && k.type.save && type->load) {
            AetherBytes bytes;
            k.type.save(k.object, &bytes);
            if (type->load(made, bytes.data(), bytes.size())) how = std::format("saved and loaded, {} bytes", bytes.size());
            else {
                type->destroy(made);
                type->construct(made);
                how = "load() refused what save() wrote: started fresh";
                *fresh = 1;
            }
        } else {
            how = "started fresh (no AETHER_FIELDS, or save() and load())";
            *fresh = 1;
        }
        note(std::format("keep: \"{}\" ({}) changed: {}", name, type_name, how));
        if (!registering_) destroy(k);  // during a registration the old one lives until that has succeeded (enter)
        k.object = made, k.type = *type, k.type_name = type_name, k.headers = headers;
        return made;
    }

    // False if there is nothing for this name, or it does not fit this type: then it is as fresh as it was made.
    bool fill_from_snapshot(std::string_view name, Kept& k) {
        const auto found = restoring_.find(name);
        if (found == restoring_.end()) return false;
        const Json one = std::move(found->second);
        restoring_.erase(found);
        const auto text = [](const Json* v) { return v && v->as_string() ? *v->as_string() : std::string(); };
        const Json *fields = one.find("fields"), *bytes = one.find("bytes");
        const bool same = text(one.find("type")) == k.type_name;
        if (same && k.type.fields && fields && fields->as_array()) {
            std::size_t carried = 0;
            for (std::size_t i = 0; i < k.type.field_count; ++i) {
                const AetherField& now = k.type.fields[i];
                for (const Json& was : *fields->as_array()) {
                    if (text(was.find("name")) != now.name || text(was.find("type")) != std::format("{:x}", now.type)) continue;
                    const auto data = bytes_of(text(was.find("data")));
                    if (!data || data->size() != now.size) continue;
                    std::memcpy(static_cast<std::byte*>(k.object) + now.offset, data->data(), now.size);
                    ++carried;
                }
            }
            if (carried != k.type.field_count)
                note(std::format("restore: \"{}\" ({}): {} of its {} fields are in the snapshot, the others are fresh", name, k.type_name, carried,
                                 k.type.field_count));
            return true;
        }
        if (same && !k.type.fields && k.type.load && bytes) {
            if (const auto data = bytes_of(text(bytes))) {
                const Running inside{engine_};
                if (k.type.load(k.object, reinterpret_cast<const std::uint8_t*>(data->data()), data->size())) return true;
                k.type.destroy(k.object);
                k.type.construct(k.object);
            }
        }
        note(std::format("restore: \"{}\" ({}) does not fit what the snapshot has for it: it starts fresh", name, k.type_name));
        return false;
    }

    // ---- what the library may ask

    // ---- what the export would miss

    // The code asks for a file by name. In a run from the project: said once if an export would not take it along, so that
    // it shows while the game is made. In an exported game: said once if the file is not there.
    void asked(std::string_view text, bool failed) {
        const std::string_view name = file_name_in(text);
        if (name.empty() || asked_.contains(name)) return;
        asked_.emplace(name);
#ifdef AETHER_SHIPPED
        if (failed) engine_.logger.log(LogLevel::warn, "game", std::format("the C++ asks for \"{}\", which is not in this game", name));
#else
        (void)failed;
        std::error_code ec;
        const std::string file(name);
        if (!std::filesystem::is_regular_file(engine_.options.project / file, ec) || packed(file)) return;
        engine_.logger.log(LogLevel::warn, "game",
                           std::format("the C++ asks for \"{}\", which an export would not take along: add it to \"files\" in game/build.json", file));
#endif
    }
#ifndef AETHER_SHIPPED
    bool packed(const std::string& name) {
        const gamecode::Packing packing = gamecode::packing_of(engine_.options.project);
        if (name.ends_with(".scene") || set_aside(packing.not_packed, name) || set_aside(packing.files, name)) return true;
        for (const std::string_view settings : {"project.json", "input.json", "physics.json", "audio.json", "network.json"})
            if (name == settings) return true;
        if (!named_) {
            // What scenes, scripts and the export's settings name: the export takes that along anyway.
            named_.emplace();
            std::error_code ec;
            for (std::filesystem::recursive_directory_iterator it(engine_.options.project, ec), end; !ec && it != end && named_->size() < (std::size_t{64} << 20);
                 it.increment(ec)) {
                if (it->is_directory() && it->path().filename().string().starts_with('.')) it.disable_recursion_pending();
                const std::string file = it->path().filename().string();
                if (!it->is_regular_file() || !(file.ends_with(".scene") || file.ends_with(".ts") || file == "project.json" || file == "export.json")) continue;
                if (file.ends_with(".d.ts")) continue;
                if (const auto text = platform::read_file(it->path(), std::size_t{16} << 20)) *named_ += *text;
            }
        }
        return named_->contains(name);
    }
#endif

    static GameSystem& of(void* engine) { return *static_cast<GameSystem*>(engine); }
    scene::World* world() { return engine_.sim.world ? &*engine_.sim.world : nullptr; }
    bool write(EntityId id, scene::ComponentValue value) {
        return world() && engine_.set_in_run(id, std::move(value));
    }
    int author_asked(Json::Object what, void (*answer)(void*, AetherText) = nullptr, void* user = nullptr) {
        if (busy("author")) return 0;
        const auto done = engine_.authors->ask(Json(std::move(what)));
        if (!done && answer) answer(user, text_of(done.error().front().message));
        return done ? 1 : 0;
    }
    const scene::FieldSchema* field_of(AetherText component, AetherText field, const scene::ComponentSchema*& schema) {
        schema = scene::find_component(sv(component));
        if (!schema) return nullptr;
        for (const scene::FieldSchema& f : schema->fields)
            if (f.name == sv(field)) return &f;
        return nullptr;
    }

    void fill_table() {
        table_ = {};
        table_.abi = AETHER_GAME_ABI;
        table_.size = sizeof(AetherHost);
        table_.engine = this;
        table_.log = [](void* e, int level, AetherText message) {
            of(e).engine_.logger.log(level >= 2 ? LogLevel::error : level == 1 ? LogLevel::warn : LogLevel::info, "game", std::string(sv(message)));
        };
        table_.find = [](void* e, AetherText reference) -> std::uint64_t {
            if (of(e).busy("find")) return 0;
            scene::World* w = of(e).world();
            if (!w) return 0;
            const auto id = w->resolve(sv(reference));
            return id && w->alive(*id) ? id->value : 0;
        };
        table_.alive = [](void* e, std::uint64_t id) -> int {
            scene::World* w = of(e).world();
            return w && w->alive(EntityId{id}) ? 1 : 0;
        };
        table_.query = [](void* e, const AetherText* components, std::size_t count, std::uint64_t* out, std::size_t capacity) -> std::size_t {
            if (of(e).busy("query")) return 0;
            scene::World* w = of(e).world();
            if (!w) return 0;
            std::vector<scene::ComponentType> types;
            for (std::size_t i = 0; i < count; ++i) {
                const scene::ComponentSchema* s = scene::find_component(sv(components[i]));
                if (!s) {
                    of(e).engine_.logger.log(LogLevel::error, "game", std::format("there is no component \"{}\"", sv(components[i])));
                    return 0;
                }
                types.push_back(s->type);
            }
            const std::vector<EntityId> ids = w->query(types);
            for (std::size_t i = 0; i < ids.size() && i < capacity; ++i) out[i] = ids[i].value;
            return ids.size();
        };
        table_.get_transforms = [](void* e, const std::uint64_t* ids, std::size_t count, AetherTransform* out, std::uint8_t* done) -> std::size_t {
            scene::World* w = of(e).world();
            std::size_t had = 0;
            for (std::size_t i = 0; i < count; ++i) {
                const scene::Transform* t = w ? w->get<scene::Transform>(EntityId{ids[i]}) : nullptr;
                if (done) done[i] = t != nullptr;
                if (!t) continue;
                out[i] = {{t->position.x, t->position.y, t->position.z}, {t->rotation.x, t->rotation.y, t->rotation.z, t->rotation.w},
                          {t->scale.x, t->scale.y, t->scale.z}};
                ++had;
            }
            return had;
        };
        table_.set_transforms = [](void* e, const std::uint64_t* ids, std::size_t count, const AetherTransform* in, std::uint8_t* done) -> std::size_t {
            if (of(e).busy("set")) return 0;
            GameSystem& self = of(e);
            scene::World* w = self.world();
            if (!w) return 0;
            static_assert(sizeof(EntityId) == sizeof(std::uint64_t));
            static_assert(sizeof(scene::Transform) == sizeof(AetherTransform) && offsetof(scene::Transform, rotation) == offsetof(AetherTransform, rotation) &&
                          offsetof(scene::Transform, scale) == offsetof(AetherTransform, scale));
            std::vector<std::uint8_t> took(count);
            const std::size_t n = w->set_transforms({reinterpret_cast<const EntityId*>(ids), count}, {reinterpret_cast<const scene::Transform*>(in), count}, took.data());
            for (std::size_t i = 0; i < count; ++i) {
                if (done) done[i] = took[i];
                // What simulation moves is noted once; most are noted already.
                if (took[i] && !self.engine_.sim.driven.contains({EntityId{ids[i]}, scene::ComponentType::transform}))
                    self.engine_.sim.driven.emplace(EntityId{ids[i]}, scene::ComponentType::transform);
            }
            return n;
        };
        table_.get_field = [](void* e, std::uint64_t id, AetherText component, AetherText field, float out[4]) -> int {
            GameSystem& self = of(e);
            const scene::ComponentSchema* schema = nullptr;
            const scene::FieldSchema* f = self.field_of(component, field, schema);
            scene::World* w = self.world();
            if (!f || !w) return 0;
            const auto value = w->component(EntityId{id}, schema->type);
            if (!value) return 0;
            const scene::FieldValue v = f->get(*value);
            if (const bool* b = std::get_if<bool>(&v)) out[0] = *b ? 1.0f : 0.0f;
            else if (const float* n = std::get_if<float>(&v)) out[0] = *n;
            else if (const Vec3* three = std::get_if<Vec3>(&v)) out[0] = three->x, out[1] = three->y, out[2] = three->z;
            else if (const Quat* four = std::get_if<Quat>(&v)) out[0] = four->x, out[1] = four->y, out[2] = four->z, out[3] = four->w;
            else return 0;
            return 1;
        };
        table_.set_field = [](void* e, std::uint64_t id, AetherText component, AetherText field, const float* v, std::size_t count) -> int {
            if (of(e).busy("set")) return 0;
            GameSystem& self = of(e);
            const scene::ComponentSchema* schema = nullptr;
            const scene::FieldSchema* f = self.field_of(component, field, schema);
            scene::World* w = self.world();
            if (!f || !w) return 0;
            auto value = w->component(EntityId{id}, schema->type);
            if (!value) return 0;
            const scene::FieldValue was = f->get(*value);
            if (std::holds_alternative<bool>(was) && count == 1) f->set(*value, scene::FieldValue(v[0] != 0));
            else if (std::holds_alternative<float>(was) && count == 1) f->set(*value, scene::FieldValue(v[0]));
            else if (std::holds_alternative<Vec3>(was) && count == 3) f->set(*value, scene::FieldValue(Vec3{v[0], v[1], v[2]}));
            else if (std::holds_alternative<Quat>(was) && count == 4) f->set(*value, scene::FieldValue(Quat{v[0], v[1], v[2], v[3]}));
            else return 0;
            return self.write(EntityId{id}, std::move(*value)) ? 1 : 0;
        };
        table_.get_text = [](void* e, std::uint64_t id, AetherText component, AetherText field, void (*answer)(void*, AetherText), void* user) -> int {
            GameSystem& self = of(e);
            const scene::ComponentSchema* schema = nullptr;
            const scene::FieldSchema* f = self.field_of(component, field, schema);
            scene::World* w = self.world();
            if (!f || !w) return 0;
            const auto value = w->component(EntityId{id}, schema->type);
            if (!value) return 0;
            const scene::FieldValue v = f->get(*value);
            const std::string* s = std::get_if<std::string>(&v);
            if (!s) return 0;
            answer(user, text_of(*s));
            return 1;
        };
        table_.set_text = [](void* e, std::uint64_t id, AetherText component, AetherText field, AetherText given) -> int {
            if (of(e).busy("set")) return 0;
            GameSystem& self = of(e);
            const scene::ComponentSchema* schema = nullptr;
            const scene::FieldSchema* f = self.field_of(component, field, schema);
            scene::World* w = self.world();
            if (!f || !w) return 0;
            auto value = w->component(EntityId{id}, schema->type);
            if (!value || !std::holds_alternative<std::string>(f->get(*value))) return 0;
            f->set(*value, scene::FieldValue(std::string(sv(given))));
            return self.write(EntityId{id}, std::move(*value)) ? 1 : 0;
        };
        table_.call = [](void* e, AetherText command, AetherText json, const AetherArray* arrays, std::size_t count, void (*answer)(void*, AetherText),
                         void* user) -> int {
            if (of(e).busy("call")) {
                if (t_beside) answer(user, text_of(std::format("{} {}", sv(command), kBeside)));
                return 0;
            }
            const platform::guard::OutsideGameCode outside;
            GameSystem& self = of(e);
            // Until this returns the code that asked is on the stack: what it asks for must not swap it away.
            struct Asking {
                int& depth;
                explicit Asking(int& d) : depth(d) { ++depth; }
                ~Asking() { --depth; }
            } const asking{self.asking_};
            const auto refuse = [&](const std::string& why) {
                answer(user, text_of(why));
                return 0;
            };
            if (!self.world()) return refuse("the game is not running");
            Json args = Json::make_object();
            if (json.size) {
                auto parsed = parse_json(sv(json), JsonLimits{.max_bytes = std::size_t{64} << 20});
                if (!parsed) return refuse(std::string(sv(command)) + ": the arguments are not JSON");
                args = std::move(*parsed);
            }
            std::vector<script::Numbers> numbers;
            for (std::size_t i = 0; i < count; ++i) {
                const AetherArray& a = arrays[i];
                numbers.push_back({std::string(sv(a.name)), {}});
                // The check of the arguments wants the key: the numbers stand in for it, as a script's typed array does.
                if (!args.find(sv(a.name))) args.set(std::string(sv(a.name)), Json::make_array());
                if (a.type == AETHER_UINT32) {
                    const auto* v = static_cast<const std::uint32_t*>(a.values);
                    numbers.back().values.assign(v, v + a.count);
                } else {
                    const auto* v = static_cast<const float*>(a.values);
                    numbers.back().values.assign(v, v + a.count);
                }
            }
            auto done = call_as_game(self.engine_, sv(command), args, numbers);
            // What the code names in a command, as a sound to play or a picture of a screen.
            const auto names = [&](const auto& again, const Json& value, int depth) -> void {
                if (const std::string* text = value.as_string()) self.asked(*text, false);
                if (depth > 8) return;
                if (const Json::Array* list = value.as_array())
                    for (const Json& one : *list) again(again, one, depth + 1);
                if (const Json::Object* object = value.as_object())
                    for (const auto& [key, one] : *object) again(again, one, depth + 1);
            };
            if (done) names(names, args, 0);
            if (!done) {
                const Error& why = done.error().front();
                return refuse(std::string(sv(command)) + ": " + why.message + (why.path.empty() ? "" : " (" + why.path + ")"));
            }
            const std::string said = write_json(*done);
            answer(user, text_of(said));
            return 1;
        };
        table_.motion = [](void* e, std::uint64_t id, AetherMotion* out) -> int {
            GameSystem& self = of(e);
            if (self.busy("motion") || !self.world()) return 0;
            const auto m = physics_world(self.engine_).motion(EntityId{id});
            if (!m) return 0;
            *out = {{m->velocity.x, m->velocity.y, m->velocity.z}, {m->angular.x, m->angular.y, m->angular.z}, m->on_ground};
            return 1;
        };
        table_.action = [](void* e, AetherText name, AetherAction* out) -> int {
            if (of(e).busy("action")) return 0;
            const auto a = game_action(of(e).engine_, sv(name));
            if (!a) return 0;
            *out = {a->x, a->y, a->held, a->was_held};
            return 1;
        };
        table_.pointer = [](void* e, AetherPointer* out) -> int {
            if (of(e).busy("pointer")) return 0;
            const auto p = game_pointer(of(e).engine_);
            if (!p) return 0;
            *out = {p->x, p->y, p->aspect, p->wheel, p->height, p->held, p->before, p->over_ui, p->has_ray,
                    {p->origin.x, p->origin.y, p->origin.z}, {p->direction.x, p->direction.y, p->direction.z}};
            return 1;
        };
        table_.checkpoint = [](void* e) {
            if (!of(e).busy("checkpoint")) of(e).engine_.guard.checkpoint = true;
        };
        table_.tick = [](void* e) -> std::uint64_t { return of(e).engine_.sim.tick; };
        table_.time = [](void* e) -> double {
            const Engine::Impl& engine = of(e).engine_;
            return static_cast<double>(engine.sim.tick - engine.sim.still) / engine.options.tick_hz;
        };
        table_.keep = [](void* e, AetherText name, const AetherType* type, std::int32_t* fresh) -> void* {
            *fresh = 0;
            if (of(e).busy("keep")) return nullptr;
            return of(e).keep(sv(name), type, fresh);
        };
        table_.write_bytes = [](AetherBytes* into, const void* data, std::size_t size) {
            const auto* from = static_cast<const std::uint8_t*>(data);
            into->insert(into->end(), from, from + size);
        };
        table_.kind = [](const AetherValue* v) -> int {
            const Json& j = *json_of_value(v);
            if (j.as_bool()) return AETHER_BOOL;
            if (j.as_number()) return AETHER_NUMBER;
            if (j.as_string()) return AETHER_STRING;
            if (j.as_array()) return AETHER_ARRAY;
            if (j.as_object()) return AETHER_OBJECT;
            return AETHER_NULL;
        };
        table_.number = [](const AetherValue* v) {
            const Json& j = *json_of_value(v);
            if (const auto b = j.as_bool()) return *b ? 1.0 : 0.0;
            return j.as_number().value_or(0);
        };
        table_.string = [](const AetherValue* v) {
            const std::string* s = json_of_value(v)->as_string();
            return s ? text_of(*s) : AetherText{"", 0};
        };
        table_.count = [](const AetherValue* v) -> std::size_t {
            const Json& j = *json_of_value(v);
            if (j.as_array()) return j.as_array()->size();
            return j.as_object() ? j.as_object()->size() : 0;
        };
        table_.at = [](const AetherValue* v, std::size_t i) -> const AetherValue* {
            const Json& j = *json_of_value(v);
            if (j.as_array()) return i < j.as_array()->size() ? value_of(&(*j.as_array())[i]) : nullptr;
            return j.as_object() && i < j.as_object()->size() ? value_of(&(*j.as_object())[i].second) : nullptr;
        };
        table_.member = [](const AetherValue* v, AetherText key) -> const AetherValue* {
            const Json* found = json_of_value(v)->find(sv(key));
            return found ? value_of(found) : nullptr;
        };
        table_.out_value = [](AetherOut* out, AetherText key, int kind, double number, AetherText string) {
            const std::string name(sv(key));
            if (kind == AETHER_OBJECT) out->open.emplace_back(name, Json::make_object());
            else if (kind == AETHER_ARRAY) out->open.emplace_back(name, Json::make_array());
            else if (kind == AETHER_BOOL) out->add(name, Json(number != 0));
            else if (kind == AETHER_NUMBER) out->add(name, Json(number));
            else if (kind == AETHER_STRING) out->add(name, Json(std::string(sv(string))));
            else out->add(name, Json());
        };
        table_.out_end = [](AetherOut* out) { out->end(); };
        table_.emit = [](void* e, std::uint64_t to, AetherText name, const AetherValue* value) {
            if (of(e).busy("emit")) return;
            game_emit(of(e).engine_, EntityId{to}, std::string(sv(name)), value ? *json_of_value(value) : Json());
        };
        table_.text = [](void* e, AetherText given, void (*answer)(void*, AetherText), void* user) -> int {
            GameSystem& self = of(e);
            if (self.busy("text")) return 0;
            const std::string path(sv(given));
            auto found = self.texts_.find(path);
            if (found == self.texts_.end()) {
                const auto refuse = [&](const std::string& why) {
                    answer(user, text_of(why));
                    return 0;
                };
                const auto inside = platform::resolve_within(self.engine_.options.project, std::filesystem::path(std::u8string(path.begin(), path.end())));
                if (path.empty() || path.contains('\0') || !inside) return refuse("text(\"" + path + "\"): give a file inside the project");
                auto read = platform::read_file(*inside, std::size_t{64} << 20, platform::Links::follow);
                self.asked(path, !read);
                if (!read) return refuse("text(\"" + path + "\"): " + read.error().front().message);
                found = self.texts_.emplace(path, std::move(*read)).first;
            }
            answer(user, text_of(found->second));
            return 1;
        };
        table_.instantiate = [](void* e, AetherText asset, std::uint64_t parent, AetherText name, const AetherTransform* at, void (*answer)(void*, AetherText),
                                void* user) -> std::uint64_t {
            GameSystem& self = of(e);
            if (self.busy("instantiate") || !self.world()) return 0;
            const platform::guard::OutsideGameCode outside;  // an import may take long
            Json args(Json::Object{{"asset", std::string(sv(asset))}});
            if (parent) args.set("parent", to_string(EntityId{parent}));
            if (name.size) args.set("name", std::string(sv(name)));
            if (at) {
                args.set("position", Json(Json::Array{at->position[0], at->position[1], at->position[2]}));
                args.set("rotation", Json(Json::Array{at->rotation[0], at->rotation[1], at->rotation[2], at->rotation[3]}));
                args.set("scale", Json(Json::Array{at->scale[0], at->scale[1], at->scale[2]}));
            }
            auto done = call_as_game(self.engine_, "assets.instantiate", args, {});
            self.asked(sv(asset), !done);
            if (!done) {
                const std::string why = "instantiate " + std::string(sv(asset)) + ": " + done.error().front().message;
                answer(user, text_of(why));
                return 0;
            }
            const Json* made = done->find("entity");
            const auto id = made && made->as_string() ? parse_entity_id(*made->as_string()) : std::nullopt;
            return id ? id->value : 0;
        };
        table_.prefetch = [](void* e, AetherText given, void (*answer)(void*, AetherText), void* user) -> int {
            GameSystem& self = of(e);
            const auto refuse = [&](const std::string& why) {
                answer(user, text_of(why));
                return 0;
            };
            if (self.busy("prefetch")) return refuse(t_beside ? std::format("prefetch {}", kBeside) : "prefetch is not for the pieces of game.parallel");
            const auto file = want_file(self.engine_, std::string(sv(given)));
            const std::string why = file ? import_problem(self.engine_, *file) : file.error().front().message;
            self.asked(sv(given), !why.empty());
            return why.empty() ? 1 : refuse(std::format("prefetch {}: {}", sv(given), why));
        };
        table_.author_load = [](void* e, AetherText author, AetherText name, std::uint64_t entity, AetherText source, void (*answer)(void*, AetherText), void* user) -> int {
            Json::Object what{{"do", "load"}, {"author", std::string(sv(author))}, {"entity", entity}, {"source", std::string(sv(source))}};
            if (name.size) what.emplace_back("name", std::string(sv(name)));
            return of(e).author_asked(std::move(what), answer, user);
        };
        table_.author_file = [](void* e, AetherText author, AetherText name, AetherText source, void (*answer)(void*, AetherText), void* user) -> int {
            return of(e).author_asked({{"do", "file"}, {"author", std::string(sv(author))}, {"name", std::string(sv(name))}, {"source", std::string(sv(source))}}, answer, user);
        };
        table_.author_unload = [](void* e, AetherText author, std::uint64_t entity) -> int {
            Json::Object what{{"do", "unload"}, {"author", std::string(sv(author))}};
            if (entity) what.emplace_back("entity", entity);
            return of(e).author_asked(std::move(what));
        };
        table_.author_send = [](void* e, AetherText author, std::uint64_t entity, AetherText name, void (*write)(void*, AetherOut*), void* user) -> int {
            AetherOut out;
            if (write) write(user, &out);
            return of(e).author_asked({{"do", "send"}, {"author", std::string(sv(author))}, {"entity", entity}, {"name", std::string(sv(name))}, {"data", out.take()}});
        };
        table_.author_area = [](void* e, AetherText author, const float* area) -> int {
            Json given;
            if (area) given = Json(Json::Array{area[0], area[1], area[2], area[3]});
            return of(e).author_asked({{"do", "area"}, {"author", std::string(sv(author))}, {"area", std::move(given)}});
        };
        table_.author_off = [](void* e, AetherText author, int off) -> int {
            return of(e).author_asked({{"do", "off"}, {"author", std::string(sv(author))}, {"off", off != 0}});
        };
        table_.author_status = [](void* e, AetherText author, AetherAuthorStatus* out) {
            if (of(e).busy("author")) return;
            const Json s = of(e).engine_.authors->status(std::string(sv(author)), true);
            out->off = s.find("off")->as_bool().value_or(false) ? 1 : 0;
            out->errors = static_cast<std::uint32_t>(std::min<std::uint64_t>(s.find("errors")->as_uint().value_or(0), UINT32_MAX));
            out->ms = s.find("ms")->as_number().value_or(0);
            out->memory_mb = s.find("memory_mb")->as_number().value_or(0);
        };
        table_.author_release = [](void* e, AetherText path, void (*answer)(void*, AetherText), void* user) -> int {
            return of(e).author_asked({{"do", "release"}, {"path", std::string(sv(path))}}, answer, user);
        };
        table_.author_budget = [](void* e, std::uint32_t each, std::uint32_t all) -> int {
            return of(e).author_asked({{"do", "budget"}, {"each", std::uint64_t{each}}, {"all", std::uint64_t{all}}});
        };
        table_.send = [](void* e, std::uint32_t to, const void* data, std::size_t size, int bytes) -> int {
            GameSystem& self = of(e);
            if (self.busy("send")) return 0;
            if (size > net::kMostMessage) {
                self.engine_.logger.log(LogLevel::error, "game", "send: a message may be 4 MiB");
                return 0;
            }
            return self.engine_.net->send(to, std::string_view(static_cast<const char*>(data), size), bytes != 0) ? 1 : 0;
        };
        table_.parallel = [](void* e, std::size_t count, std::size_t grain, void (*run)(void*, std::size_t, std::size_t), void* user) {
            GameSystem& self = of(e);
            if (!count) return;
            if (t_beside) return run(user, 0, count);  // the workers are the game's
            // One inside another runs where it is: the workers are at work already.
            if (self.parallel_.exchange(true)) return run(user, 0, count);
            // For a player's message: how long the game waited beyond the processor time this thread used for it.
            const auto began = self.cause_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            const auto used = self.cause_ ? platform::thread_processor_time() : std::chrono::nanoseconds{};
            static_cast<void>(self.jobs().parallel_for(count, std::max<std::size_t>(grain, 1), [&](std::size_t begin, std::size_t end) {
                platform::guard::ready_thread();  // a stack that runs out there is reported too
                run(user, begin, end);
            }));
            if (self.cause_) {
                const std::chrono::duration<double, std::milli> waited = (std::chrono::steady_clock::now() - began) - (platform::thread_processor_time() - used);
                self.waited_ms_ += std::max(0.0, waited.count());
            }
            self.parallel_ = false;
        };
        table_.later = [](void* e, std::uint32_t ticks, void (*work)(void*), void (*done)(void*, int), void* user) {
            GameSystem& self = of(e);
            if (self.busy("later")) return done(user, 0);
            self.work_.push_back({self.jobs().submit([work, user] {
                                      platform::guard::ready_thread();
                                      // Restored: the game's thread runs it itself where it waits for it.
                                      const bool before = std::exchange(t_beside, true);
                                      work(user);
                                      t_beside = before;
                                  }), self.game_ticks_ + std::max<std::uint32_t>(ticks, 1), done, user, self.cause_});
        };
    }

    Engine::Impl& engine_;
    AetherHost table_{};
    AetherModule module_{};
    gamecode::Built current_, last_;  // the library in use; and the last build, which may have failed
    std::future<gamecode::Built> pending_;
    bool tried_ = false, registered_ = false;
    int asking_ = 0;  // commands of the game's code that are under way
    bool registering_ = false;
    std::int64_t swaps_ = 0;
    std::uint64_t generation_ = 0;
    int since_look_ = 0;
    std::map<std::string, Kept, std::less<>> kept_;
    std::set<std::string, std::less<>> asked_;  // names of files that asked() has seen
    std::optional<std::string> named_;
    std::map<std::string, Json, std::less<>> restoring_;  // of a snapshot, until keep() asks
    std::vector<std::string> notes_;
    std::optional<std::uint64_t> view_at_;
    Json view_;
    std::optional<bool> allowed_;
    std::map<std::string, std::string> texts_;  // files of the project that the code has read
    bool said_refused_ = false, said_unsaved_ = false;
    std::atomic<bool> parallel_ = false, said_busy_ = false, said_beside_ = false;
    std::uint64_t game_ticks_ = 0;  // of the game: not those of a pause
    bool waits_ = false;            // for on_net of this tick, before on_tick
    std::uint32_t cause_ = 0;       // the player whose message, or whose piece of work, the code is called for
    double waited_ms_ = 0;
    std::vector<Work> work_;
    std::optional<JobSystem> jobs_;  // made when the game first asks for work
};

void add_game(Engine::Impl& engine) {
    auto system = std::make_unique<GameSystem>(engine);
    engine.game = system.get();
    engine.systems.push_back(std::move(system));
}

double game_heard(Engine::Impl& engine, const Json& event, std::uint32_t of) { return engine.game ? engine.game->heard(event, of) : 0; }
bool game_holds(Engine::Impl& engine, std::uint32_t player) { return engine.game && engine.game->holds(player); }
bool game_waits(Engine::Impl& engine) { return engine.game && engine.game->waits(); }
void game_run(Engine::Impl& engine, double dt) {
    if (engine.game) engine.game->run_waiting(dt);
}
void game_author(Engine::Impl& engine, std::string_view author, std::string_view name, EntityId from, const Json& data) { engine.game->author(author, name, from, data); }
void game_ui(Engine::Impl& engine, EntityId screen, const Json& event) { engine.game->ui(screen, event); }
void game_saving(Engine::Impl& engine) { engine.game->saving(); }
Json game_snapshot(Engine::Impl& engine) { return engine.game->snapshot(); }
void game_restore(Engine::Impl& engine, const Json& kept) { engine.game->restore(kept); }

namespace {

#ifndef AETHER_SHIPPED
Result<Reply> game_build(Call& call) {
    Reply reply;
    reply.result = call.engine.game->build_now();
    return reply;
}
Result<Reply> game_status(Call& call) {
    Reply reply;
    reply.result = call.engine.game->status();
    if (auto crash = crash_report(call.engine.options.guard.empty() ? data_directory(call.engine.options) : call.engine.options.guard)) reply.result.set("crash", std::move(*crash));
    return reply;
}
#endif
Result<Reply> game_call(Call& call) {
    const Json* args = call.args.find("args");
    auto done = call.engine.game->call_function(*call.args.find("name")->as_string(), args ? *args : Json::make_object());
    if (!done) return fail(std::move(done.error()));
    Reply reply;
    reply.result = std::move(*done);
    return reply;
}
Result<Reply> game_read(Call& call) {
    auto done = call.engine.game->view();
    if (!done) return fail(std::move(done.error()));
    Reply reply;
    reply.result = std::move(*done);
    return reply;
}

}  // namespace

void register_game_commands(Registry& registry) {
    using namespace shape;
    registry.add({.name = "game.call", .game = true, .doc = "Call a function that the game's C++ registered with game.fn; scripts have it as game.call.",
                  .kind = CommandKind::mutation,
                  .args = object({{"name", string("The function", 63), true}, {"args", any("What it gets")}}),
                  .result = object({{"value", any("What it returned")}}), .permission = "sim.control", .handler = &game_call});
    registry.add({.name = "game.read", .game = true, .doc = "What the game's C++ shows to menus (game.view), asked of it at most once a tick.",
                  .kind = CommandKind::query, .result = object({{"value", any("null if it shows nothing")}}), .handler = &game_read});
#ifndef AETHER_SHIPPED
    registry.add({.name = "game.build",
                  .doc = "Compile the project's C++ (game/) and take it into use. Changed files are built anyway while the game runs; this waits and says "
                         "how it went. The code of a project has full access to the computer.",
                  .kind = CommandKind::mutation, .result = object({}), .permission = "code", .handler = &game_build});
    registry.add({.name = "game.status",
                  .doc = "The project's C++: whether it is loaded, compile errors with file and line, what became of kept objects, the functions.",
                  .kind = CommandKind::query, .result = object({}), .handler = &game_status});
#endif
}

}  // namespace aether::nexus
