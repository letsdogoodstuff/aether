// The clock that holds a script to its time is looked at inside QuickJS's own loops too, not only between the script's:
// engine/script/quickjs-limits.patch. What is measured is processor time, so that a busy computer does not fail it.
#include <quickjs.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <doctest/doctest.h>
#include <format>
#include <string>
#include <string_view>
#include <thread>

#include "aether/platform/process.h"
#include "aether/script/runtime.h"

using namespace aether;

namespace {

// Without optimization, and more so with the sanitizers, everything takes several times as long.
#if defined(__SANITIZE_ADDRESS__)
constexpr double kSlow = 20;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr double kSlow = 20;
#else
constexpr double kSlow = 1;
#endif
#else
constexpr double kSlow = 1;
#endif
#ifdef NDEBUG
constexpr double kScale = kSlow;
#else
constexpr double kScale = std::max(kSlow, 8.0);
#endif
constexpr double kMostMs = 20 * kScale;  // that may pass without a question
constexpr double kStopMs = 5 * kScale;   // the answer is no from here on

double now_ms() { return std::chrono::duration<double, std::milli>(platform::thread_processor_time()).count(); }

struct Call {
    std::string_view name, before, body;
};
constexpr Call kLong[]{
#define AETHER_ONE_LONG_CALL
#include "loops_calls.inc"
#undef AETHER_ONE_LONG_CALL
};
constexpr Call kRepeated[]{
#include "loops_calls.inc"
};

// A call that nothing stops would keep the test from saying which one it was.
class Watch {
public:
    explicit Watch(std::string_view name) : thread_([name](std::stop_token stop) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(20 * kScale);
        while (!stop.stop_requested()) {
            if (std::chrono::steady_clock::now() > end) {
                std::fprintf(stderr, "nothing stops %.*s\n", static_cast<int>(name.size()), name.data());
                std::_Exit(1);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }) {}

private:
    std::jthread thread_;
};

struct Clock {
    bool armed = false;
    double from = 0, last = 0, gap = 0;
    void look(double now) {
        gap = std::max(gap, now - last);
        last = now;
    }
    static int asked(JSContext*, void* opaque) {
        Clock& c = *static_cast<Clock*>(opaque);
        if (!c.armed) return 0;
        c.look(now_ms());
        return c.last - c.from >= kStopMs;
    }
};

std::string error_of(JSContext* c) {
    const JSValue thrown = JS_GetException(c);
    const char* text = JS_ToCString(c, thrown);
    std::string out = text ? text : "?";
    JS_FreeCString(c, text);
    JS_FreeValue(c, thrown);
    return out;
}

// The longest time without a question while `body` runs; `wrong` says when it could not be tried.
double longest(const Call& call, const std::string& body, std::string& wrong) {
    Clock clock;
    JSRuntime* const runtime = JS_NewRuntime();
    JS_SetMemoryLimit(runtime, std::size_t{16} << 20);  // what a script file has
    JS_SetMaxStackSize(runtime, 256 * 1024 * (kSlow > 1 ? 12 : 1));  // a sanitizer's frames are many times as large
    JS_SetInterruptHandler(runtime, &Clock::asked, &clock);
    JSContext* const c = JS_NewContext(runtime);
    const auto run = [&](std::string_view text) {
        const std::string code(text);  // ends with a zero
        const JSValue made = JS_Eval(c, code.c_str(), code.size(), "test", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(made)) wrong = error_of(c);
        JS_FreeValue(c, made);
    };
    run(call.before);
    if (wrong.empty()) run("globalThis.go = function () {" + body + "}");
    if (wrong.empty()) {
        const JSValue global = JS_GetGlobalObject(c), go = JS_GetPropertyStr(c, global, "go");
        clock.from = clock.last = now_ms();
        clock.armed = true;
        const JSValue out = JS_Call(c, go, JS_UNDEFINED, 0, nullptr);
        clock.look(now_ms());
        clock.armed = false;
        if (JS_IsException(out)) error_of(c);  // stopped, or an error of its own: both have ended
        JS_FreeValue(c, out);
        JS_FreeValue(c, go);
        JS_FreeValue(c, global);
    }
    JS_FreeContext(c);
    JS_FreeRuntime(runtime);
    return clock.gap;
}

template <class Body>
void hold(std::span<const Call> calls, Body body) {
    double most = 0;
    std::string_view which;
    for (const Call& call : calls) {
        const Watch watch(call.name);
        double gap = 0;
        // Three times, of which one has to do: on a busy computer the caches are not this test's alone.
        for (int again = 0; again < 3 && (again == 0 || gap > kMostMs); ++again) {
            std::string wrong;
            const double found = longest(call, body(call), wrong);
            REQUIRE_MESSAGE(wrong.empty(), call.name << ": " << wrong);
            gap = again == 0 ? found : std::min(gap, found);
        }
        CHECK_MESSAGE(gap <= kMostMs, call.name << " ran for " << gap << " ms without asking whether its time is up");
        if (gap > most) most = gap, which = call.name;
    }
    MESSAGE("the longest without a question: ", most, " ms, ", which);
}

}  // namespace

TEST_CASE("no loop inside a built-in runs for long without asking whether the time is up") {
    hold(kLong, [](const Call& call) { return std::string(call.body); });
}

TEST_CASE("nor do built-ins and operators that are called over and over") {
    hold(kRepeated, [](const Call& call) { return std::format("let x; for (let i = 0; i < 1e7; i++) x = {}; return typeof x", call.body); });
}

TEST_CASE("nor do they when they are written out one after the other, without a loop") {
    hold(kRepeated, [](const Call& call) {
        std::string body = "let x; for (let i = 0; i < 1e7; i++) {";
        for (int n = 0; n < 2000; ++n) body.append("x = ").append(call.body).append(";");
        return body + "} return typeof x";
    });
}

namespace {
struct Alone final : script::Host {
    std::optional<script::Action> action(std::string_view) override { return std::nullopt; }
    Result<Json> call(std::string_view, const Json&) override { return Json::make_object(); }
    std::optional<EntityId> find(std::string_view) override { return std::nullopt; }
    bool alive(EntityId) override { return true; }
    std::string describe(EntityId) override { return "/a"; }
    bool has(EntityId, scene::ComponentType) override { return false; }
    std::optional<scene::FieldValue> read(EntityId, scene::ComponentType, std::size_t) override { return std::nullopt; }
    Result<void> write(EntityId, scene::ComponentType, std::size_t, const scene::FieldValue&) override { return {}; }
    void log(LogLevel, std::string_view) override {}
};
}  // namespace

TEST_CASE("a script's quarter of a second holds inside a sort, a search and JSON.stringify") {
    // Each of them ran for more than a second, most for as long as anybody waited.
    const std::pair<std::string_view, std::string_view> cases[]{
        {"sort", "const p = 'a'.repeat(1e6), x = p + 'b', y = p + 'c'; x.at(0); y.at(0); Array.from({ length: 50000 }, (_, i) => i % 2 ? x : y).sort()"},
        {"indexOf", "const p = 'a'.repeat(1e6), x = p + 'b', y = p + 'c'; x.at(0); y.at(0); Array(50000).fill(x).indexOf(y)"},
        {"JSON.stringify", "const o = {}; for (let i = 0; i < 20000; i++) o['k' + i] = undefined; JSON.stringify(Array(20000).fill(o))"},
        {"flat", "let a = []; for (let i = 0; i < 30; i++) a = [a, a]; a.flat(Infinity)"},
        {"new RegExp", "new RegExp('a|'.repeat(300000))"},
    };
    for (const auto& [what, body] : cases) {
        const Watch watch(what);
        Alone host;
        script::Limits limits;
        limits.call_steps = 1'000'000'000;  // so that only the clock can stop it
        script::Runtime runtime(host, limits);
        REQUIRE_FALSE(runtime.load("a.js", {{"a.js", std::format("export default script({{ update() {{ {} }} }})", body)}}));
        runtime.attach(EntityId{1}, "a.js", Json::make_object());
        runtime.begin_tick(1.0);
        const double from = now_ms();
        runtime.tick(EntityId{1}, {}, 1.0 / 60);
        const double took = now_ms() - from;
        CHECK_MESSAGE(took < limits.backstop_ms + 100 * kScale, what << " took " << took << " ms");
        CHECK_MESSAGE(std::string(runtime.stopped(EntityId{1})).find("ms of processor time") != std::string::npos, what << ": " << runtime.stopped(EntityId{1}));
    }
}

TEST_CASE("a project's own file is read to its end, however long that takes, and a text that a script compiles is not") {
    Alone host;
    script::Limits limits;
    limits.backstop_ms = kSlow > 1 ? 250 : kScale;  // the engine's own start has to fit in
    limits.memory = std::size_t{kSlow > 1 ? 192 : 64} << 20;
    script::Runtime runtime(host, limits);
    std::string text = "function never(a) {";
    for (int i = 0; i < (kSlow > 1 ? 900'000 : 300'000); ++i) text += "a=1;";
    const double from = now_ms();
    const auto problem = runtime.load("a.js", {{"a.js", text + "}\nexport default script({ update() {} })"}});
    REQUIRE_MESSAGE(!problem, problem->message);
    CHECK(now_ms() - from > limits.backstop_ms + 44);  // it is first looked at after 20 ms, and then again: enough to have stopped this
    REQUIRE_FALSE(runtime.load("b.js", {{"b.js", "const text = 'a=1;'.repeat(600000);\nexport default script({ update() { new Function('a', text) } })"}}));
    runtime.attach(EntityId{1}, "b.js", Json::make_object());
    runtime.begin_tick(1.0);
    runtime.tick(EntityId{1}, {}, 1.0 / 60);
    CHECK_MESSAGE(std::string(runtime.stopped(EntityId{1})).find("ms of processor time") != std::string::npos, runtime.stopped(EntityId{1}));
}
