#include "aether/script/toolchain.h"

#ifndef AETHER_SHIPPED
#include <quickjs.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <optional>

#include "aether/core/json.h"
#ifndef AETHER_SHIPPED
#include "aether/platform/files.h"
#endif
#include "aether/platform/process.h"

namespace aether::script {
namespace {

namespace fs = std::filesystem;
#ifndef AETHER_SHIPPED
constexpr std::size_t kMaxSource = std::size_t{1} << 20;
// A sanitizer's frames are many times as large, and the compiler recurses deeply.
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define AETHER_DEEP_FRAMES
#endif
#endif
#ifdef AETHER_DEEP_FRAMES
constexpr std::size_t kStackScale = 12;
#else
constexpr std::size_t kStackScale = 1;
#endif

// What the compiler asked for of the project, and what it got. Nothing: there was no such file.
using Reads = std::map<std::string, std::optional<std::string>>;

std::optional<std::string> project_text(const fs::path& project, std::string_view within) {
    if (!within.ends_with(".ts") && !within.ends_with(".js")) return std::nullopt;
    const auto path = platform::resolve_within(project, within);
    std::error_code error;
    if (!path || !fs::is_regular_file(*path, error)) return std::nullopt;
    auto text = platform::read_file(*path, kMaxSource);
    if (!text) return std::nullopt;
    return std::move(*text);
}

#endif

struct Job {
    fs::path project;
    std::string entry, types;
    std::function<void(Compiled)> done;  // none: compile_ahead()
};

Compiled broken(const std::string& entry, std::string why) { return {.entry = entry, .errors = {{.file = entry, .message = std::move(why)}}}; }

#ifndef AETHER_SHIPPED
std::string text_of(JSContext* c, JSValueConst v) {
    std::size_t length = 0;
    const char* text = JS_ToCStringLen(c, &length, v);
    if (!text) return {};
    std::string out(text, length);
    JS_FreeCString(c, text);
    return out;
}

// The compiler in its own runtime. Lives on the worker thread only.
class Compiler {
public:
    // Once `stopping` is set, what the compiler is doing is ended and nothing is made of it.
    Compiler(CheckLimits limits, const std::atomic<bool>& stopping) : limits_(limits), stopping_(stopping) {}
    ~Compiler() { close(); }

    bool running() const { return context_ != nullptr; }

    Compiled run(const Job& job) {
        const auto key = std::pair(job.project, job.entry);
        if (const auto found = kept_.find(key); found != kept_.end() && found->second.types == job.types &&
                                                std::ranges::all_of(found->second.reads, [&](const auto& read) { return project_text(job.project, read.first) == read.second; }))
            return found->second.answer;
        kept_.erase(key);
        reads_.clear();
        if (!context_ && !start()) return broken(job.entry, "the TypeScript compiler did not start: " + why_);
        project_ = job.project;
        JSContext* c = context_;
        JSValue global = JS_GetGlobalObject(c);
        JSValue function = JS_GetPropertyStr(c, global, "compile");
        JSValue args[]{JS_NewStringLen(c, job.entry.data(), job.entry.size()), JS_NewStringLen(c, job.types.data(), job.types.size())};
        // Of this thread's processor time, which a computer that stalls does not use up.
        used_from_ = platform::thread_processor_time();
        look_at_ = after(limits_.seconds);
        timed_out_ = false;
        JSValue result = JS_Call(c, function, JS_UNDEFINED, 2, args);
        look_at_ = std::chrono::steady_clock::time_point::max();
        bool spent = false;
        Compiled out{.entry = job.entry};
        if (JS_IsException(result)) {
            const std::string why = exception();
            // With no memory left for an error object, what is thrown is null.
            spent = timed_out_ || why.starts_with("null") || why.find("out of memory") != std::string::npos;
            out = broken(job.entry, timed_out_ ? std::format("checking took more than {} s of processor time and was stopped (types that multiply?)", limits_.seconds)
                                    : spent ? std::format("checking needed more than {} MB and was stopped (types that multiply?)", limits_.memory >> 20)
                                            : "the TypeScript compiler failed: " + why);
        } else {
            JSValue text = JS_JSONStringify(c, result, JS_UNDEFINED, JS_UNDEFINED);
            const auto json = parse_json(text_of(c, text));
            JS_FreeValue(c, text);
            if (!json) out = broken(job.entry, "the TypeScript compiler gave no answer");
            else {
                read(*json, out);
                // An answer about an import that was not found is not kept: the compiler may carry that one over
                // without asking for the file again, and then the list of what to watch is not whole.
                const bool lost = std::ranges::any_of(out.errors, [](const Diagnostic& d) { return d.code == 2307 || d.code == 2792; });
                if (!lost) kept_[key] = {job.types, std::move(reads_), out};
            }
        }
        JS_FreeValue(c, result);
        JS_FreeValue(c, args[0]);
        JS_FreeValue(c, args[1]);
        JS_FreeValue(c, function);
        JS_FreeValue(c, global);
        if (spent) close();  // what it was in the middle of cannot be trusted
        return out;
    }

private:
    void close() {
        if (context_) JS_FreeContext(context_);
        if (runtime_) JS_FreeRuntime(runtime_);
        context_ = nullptr;
        runtime_ = nullptr;
    }

    static std::chrono::steady_clock::time_point after(double seconds) {
        return std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
    }

    static int interrupt(JSContext*, void* opaque) {
        Compiler& self = *static_cast<Compiler*>(opaque);
        if (self.stopping_) return 1;
        if (std::chrono::steady_clock::now() < self.look_at_) return 0;
        // The thread cannot have used more than the clock has passed, so its time is asked only now.
        const double left = self.limits_.seconds - std::chrono::duration<double>(platform::thread_processor_time() - self.used_from_).count();
        if (left > 0) {
            self.look_at_ = after(std::max(left, 0.001));
            return 0;
        }
        self.timed_out_ = true;
        return 1;
    }

    static void read(const Json& json, Compiled& out) {
        const auto text = [](const Json& o, std::string_view key) {
            const Json* v = o.find(key);
            return v && v->as_string() ? *v->as_string() : std::string();
        };
        const auto number = [](const Json& o, std::string_view key) {
            const Json* v = o.find(key);
            return v ? static_cast<int>(v->as_number().value_or(0)) : 0;
        };
        if (const Json* errors = json.find("errors"); errors && errors->as_array())
            for (const Json& e : *errors->as_array())
                out.errors.push_back({.file = text(e, "file"), .line = number(e, "line"), .column = number(e, "column"), .code = number(e, "code"),
                                      .message = text(e, "message"), .expected = text(e, "expected"), .found = text(e, "found")});
        if (const Json* warnings = json.find("warnings"); warnings && warnings->as_array())
            for (const Json& e : *warnings->as_array())
                out.warnings.push_back({.file = text(e, "file"), .line = number(e, "line"), .column = number(e, "column"), .message = text(e, "message")});
        if (const Json* files = json.find("files"); files && files->as_array())
            for (const Json& f : *files->as_array()) out.files.push_back({text(f, "path"), text(f, "code")});
        if (const Json* params = json.find("params")) out.params = *params;
    }

    std::string exception() {
        JSValue thrown = JS_GetException(context_);
        std::string out = text_of(context_, thrown);
        JSValue stack = JS_GetPropertyStr(context_, thrown, "stack");
        if (JS_IsString(stack)) out += "\n" + text_of(context_, stack).substr(0, 600);
        JS_FreeValue(context_, stack);
        JS_FreeValue(context_, thrown);
        return out;
    }

    // "/project/..." within the project, "/lib/lib.*.d.ts" of TypeScript.
    static JSValue host_read(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        Compiler& self = *static_cast<Compiler*>(JS_GetContextOpaque(c));
        const std::string name = text_of(c, argv[0]);
        if (name.starts_with("/project/")) {
            const std::string within = name.substr(9);
            // One answer to one name for as long as a script is checked, also when the file is saved meanwhile.
            auto found = self.reads_.find(within);
            if (found == self.reads_.end()) found = self.reads_.emplace(within, project_text(self.project_, within)).first;
            const auto& text = found->second;
            return text ? JS_NewStringLen(c, text->data(), text->size()) : JS_UNDEFINED;
        }
        if (!name.starts_with("/lib/lib.") || !name.ends_with(".d.ts") || name.find('/', 5) != std::string::npos) return JS_UNDEFINED;
        const fs::path path = fs::path(AETHER_TYPESCRIPT_DIR) / name.substr(5);
        std::error_code error;
        if (!fs::is_regular_file(path, error)) return JS_UNDEFINED;
        const auto text = platform::read_file(path, std::size_t{8} << 20);
        return text ? JS_NewStringLen(c, text->data(), text->size()) : JS_UNDEFINED;
    }

    static char* normalize(JSContext* c, const char* base, const char* name, void*) {
        const std::string_view wanted(name), from(base);
        if (wanted == "typescript" || !wanted.starts_with("./")) return js_strdup(c, name);
        const std::size_t slash = from.rfind('/');
        return js_strdup(c, (std::string(from.substr(0, slash + 1)) + std::string(wanted.substr(2))).c_str());
    }
    static JSModuleDef* load(JSContext* c, const char* name, void*) {
        const std::string_view module(name);
        std::string code;
        if (module == "typescript") {
            code = "export default globalThis.ts;";
        } else if (module.starts_with("blank-space/")) {
            auto text = platform::read_file(fs::path(AETHER_BLANK_SPACE_DIR) / module.substr(12), kMaxSource);
            if (!text) {
                JS_ThrowPlainError(c, "cannot read %s", name);
                return nullptr;
            }
            code = std::move(*text);
        }
        JSValue made = JS_Eval(c, code.c_str(), code.size(), name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(made)) return nullptr;
        auto* out = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(made));
        JS_FreeValue(c, made);
        return out;
    }

    bool evaluate(const fs::path& file, const char* name, int flags) {
        const auto code = platform::read_file(file, std::size_t{32} << 20);
        if (!code) {
            why_ = "cannot read " + file.string();
            return false;
        }
        JSValue result = JS_Eval(context_, code->c_str(), code->size(), name, flags);
        bool good = !JS_IsException(result);
        for (JSContext* ran = nullptr; good && JS_ExecutePendingJob(runtime_, &ran) > 0;) {}
        if (good && JS_PromiseState(context_, result) == JS_PROMISE_REJECTED) {
            JS_Throw(context_, JS_PromiseResult(context_, result));
            good = false;
        }
        if (!good) why_ = exception();
        JS_FreeValue(context_, result);
        return good;
    }

    bool start() {
        runtime_ = JS_NewRuntime();
        JS_SetMaxStackSize(runtime_, (std::size_t{12} << 20) * kStackScale);
        JS_SetMemoryLimit(runtime_, limits_.memory);
        JS_SetInterruptHandler(runtime_, &interrupt, this);
        JS_SetModuleLoaderFunc(runtime_, &normalize, &load, nullptr);
        context_ = JS_NewContext(runtime_);
        JS_SetContextOpaque(context_, this);
        JSValue global = JS_GetGlobalObject(context_);
        JSValue host = JS_NewObject(context_);
        JS_SetPropertyStr(context_, host, "read", JS_NewCFunction(context_, &host_read, "read", 1));
        JS_SetPropertyStr(context_, global, "host", host);
        JS_FreeValue(context_, global);
        const bool good = !stopping_ && evaluate(fs::path(AETHER_TYPESCRIPT_DIR) / "typescript.js", "typescript.js", JS_EVAL_TYPE_GLOBAL) && !stopping_ &&
                          evaluate(AETHER_TOOLCHAIN_JS, "toolchain.js", JS_EVAL_TYPE_MODULE);
        if (!good) close();
        return good;
    }

    JSRuntime* runtime_ = nullptr;  // owned
    JSContext* context_ = nullptr;
    fs::path project_;
    Reads reads_;  // of the job at hand
    struct Kept {
        std::string types;
        Reads reads;
        Compiled answer;
    };
    std::map<std::pair<fs::path, std::string>, Kept> kept_;  // by project and entry
    std::string why_;
    CheckLimits limits_;
    const std::atomic<bool>& stopping_;
    std::chrono::steady_clock::time_point look_at_ = std::chrono::steady_clock::time_point::max();  // when the time used is next asked for
    std::chrono::nanoseconds used_from_{};
    bool timed_out_ = false;
};

#endif

}  // namespace

struct Toolchain::Impl {
    std::mutex mutex;
    std::map<std::string, Compiled> shipped;  // by entry, see keep()
    std::condition_variable ready;
    std::deque<Job> jobs;
    std::atomic<bool> stopping = false;  // also looked at while the compiler works
    bool started = false;
    platform::DeepThread thread;
    CheckLimits limits;

#ifndef AETHER_SHIPPED
    void work() {
        Impl& s = *this;
        Compiler compiler(s.limits, s.stopping);
        for (;;) {
            Job job;
            {
                std::unique_lock guard(s.mutex);
                s.ready.wait(guard, [&] { return s.stopping || !s.jobs.empty(); });
                // Starting takes a while and cannot be cut short: not for an answer that nobody waits for yet.
                if (!compiler.running() && !s.jobs.empty() && !s.jobs.front().done)
                    s.ready.wait_for(guard, std::chrono::milliseconds(250),
                                     [&] { return s.stopping || std::ranges::any_of(s.jobs, [](const Job& j) { return static_cast<bool>(j.done); }); });
                if (s.stopping) return;
                job = std::move(s.jobs.front());
                s.jobs.pop_front();
            }
            const Compiled answer = compiler.run(job);
            if (s.stopping) return;  // cut short, or nobody is left to hear it
            if (job.done) job.done(answer);
        }
    }
#endif
};

Toolchain::Toolchain(CheckLimits limits) : impl_(std::make_unique<Impl>()) { impl_->limits = limits; }

Toolchain::~Toolchain() {
    {
        const std::lock_guard guard(impl_->mutex);
        impl_->stopping = true;
    }
    impl_->ready.notify_all();
    if (impl_->started) impl_->thread.join();
}

void Toolchain::keep(Compiled answer) {
    const std::lock_guard guard(impl_->mutex);
    std::string entry = answer.entry;
    impl_->shipped.insert_or_assign(std::move(entry), std::move(answer));
}

bool Toolchain::kept(const std::string& entry) const {
    const std::lock_guard guard(impl_->mutex);
    return impl_->shipped.contains(entry);
}

void Toolchain::compile(fs::path project, std::string entry, std::string types, std::function<void(Compiled)> done) {
    std::optional<Compiled> kept;
    {
        const std::lock_guard guard(impl_->mutex);
        if (const auto found = impl_->shipped.find(entry); found != impl_->shipped.end()) kept = found->second;
    }
    if (kept) {
        if (done) done(std::move(*kept));
        return;
    }
#ifdef AETHER_SHIPPED
    static_cast<void>(project), static_cast<void>(types);
    if (done) done(broken(entry, "this game has no compiled form of this script"));
#else
    // What the compiler says of these names nothing that helps.
    std::error_code error;
    const auto found = platform::resolve_within(project, entry);
    if (!found || !fs::is_regular_file(*found, error))
        return done(broken(entry, "there is no such file in the project; write it, or point Script.file at one that is there"));
    if (!entry.ends_with(".ts") && !entry.ends_with(".js")) return done(broken(entry, "a script is a .ts or .js file"));
    {
        const std::lock_guard guard(impl_->mutex);
        if (!impl_->started) {
            // The compiler recurses deeply; a thread's usual stack is too small for it.
            auto thread = platform::DeepThread::start((std::size_t{16} << 20) * kStackScale, [impl = impl_.get()] { impl->work(); });
            impl_->started = thread.has_value();
            if (thread) impl_->thread = std::move(*thread);
        }
        if (impl_->started) {
            impl_->jobs.push_back({std::move(project), std::move(entry), std::move(types), std::move(done)});
            impl_->ready.notify_all();
            return;
        }
    }
    if (done) done(broken(entry, "no thread for the TypeScript compiler"));
#endif
}

void Toolchain::compile_ahead(fs::path project, std::string entry, std::string types) {
    compile(std::move(project), std::move(entry), std::move(types), nullptr);
}

}  // namespace aether::script
