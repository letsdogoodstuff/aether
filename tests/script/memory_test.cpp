// Scripts by others never get to see an allocation fail: QuickJS's parser and its compiler of regular expressions do not all
// live through that. Whatever fills the memory is ended by the limit of 8 MB, or refused because one thing is too long, well
// before the 32 MB at which there would be none: `refused` counts those times. engine/script/quickjs-limits.patch.
#include <doctest/doctest.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#endif
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "aether/core/json.h"
#include "aether/script/runtime.h"

using namespace aether;
using script::Runtime;

namespace {
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kSanitized = true;
#else
constexpr bool kSanitized = false;
#endif
#else
constexpr bool kSanitized = false;
#endif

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

script::Limits of_others() {
    script::Limits limits;
    limits.memory = limits.most_memory = limits.asked_memory = std::size_t{8} << 20;
    limits.of_others = true;
    limits.start_steps = limits.call_steps = limits.tick_steps = 1'000'000'000;  // only the memory is to end them
    limits.backstop_ms = 20'000;
    return limits;
}

struct Attack {
    std::string_view name, code;
};
// `keep` holds on to things; `line` writes an expression out so many times without a loop or a function in between.
constexpr std::string_view kBefore = R"(const keep = [];
const line = (what, n, given = {}) => new Function(...Object.keys(given), "return [" + (what + ",").repeat(n) + "1]")(...Object.values(given));
const names = (n, v = "a") => Array.from({ length: n }, (_, i) => v + i.toString(36)).join();
)";

// These are ended by the limit.
constexpr Attack kEnded[]{
    {"lists", "for (;;) keep.push([1.5, 2.5, 3])"},
    {"objects in one another", "let a = null; for (;;) a = { a }"},
    {"typed arrays", "for (;;) keep.push(new Float64Array(10000))"},
    {"buffers of 2 MB", "for (;;) keep.push(new ArrayBuffer(2 << 20))"},
    {"buffers that grow", "for (;;) { const b = new ArrayBuffer(8, { maxByteLength: 2 << 20 }); b.resize(2 << 20); keep.push(b) }"},
    {"views", "const b = new ArrayBuffer(8); for (;;) keep.push(new Uint8Array(b))"},
    {"repeat", "for (let i = 0;; i++) keep.push('x'.repeat(1e6) + i)"},
    {"repeat, wide", "for (;;) keep.push('\\u1234'.repeat(1048576))"},
    {"padStart", "for (let i = 0;; i++) keep.push('x'.padStart(1e6 - i))"},
    {"many short texts", "for (let i = 0;; i++) keep.push('k' + i)"},
    {"a Map", "const m = new Map(); for (let i = 0;; i++) m.set(i, i)"},
    {"a Set of texts", "const m = new Set(); for (let i = 0;; i++) m.add('k' + i)"},
    {"names of fields", "const o = {}; for (let i = 0;; i++) o['k' + i] = i"},
    {"symbols", "for (let i = 0;; i++) keep.push(Symbol('k' + i))"},
    {"JSON.stringify", "const a = new Array(50000).fill(1.23456789); for (;;) keep.push(JSON.stringify(a))"},
    {"JSON.parse, many empty lists", "const s = '[' + '[],'.repeat(200000) + '0]'; for (;;) keep.push(JSON.parse(s))"},
    {"JSON.parse, lists in lists", "const s = '[' + '[[[],[]],[[],[]]],'.repeat(50000) + '0]'; for (;;) keep.push(JSON.parse(s))"},
    {"JSON.parse, objects", "const s = '[' + '{\"a\":{}},'.repeat(90000) + '0]'; for (;;) keep.push(JSON.parse(s))"},
    {"concat", "const a = new Array(60000).fill(1.5); for (;;) keep.push([].concat(a, a))"},
    {"slice", "const a = new Array(60000).fill(1.5); for (;;) keep.push(a.slice())"},
    {"flat", "const a = new Array(60000).fill([1, 2, 3, 4]); for (;;) keep.push(a.flat())"},
    {"flatMap", "const a = new Array(60000).fill(1); for (;;) keep.push(a.flatMap(x => [x, x, x, x]))"},
    {"groupBy", "const a = new Array(200000).fill(1); for (;;) keep.push(Object.groupBy(a, (x, i) => i))"},
    {"entries", "const o = {}; for (let i = 0; i < 40000; i++) o['k' + i] = i; for (;;) keep.push(Object.entries(o))"},
    {"entries of a long list", "const a = new Array(262144).fill(1.5); for (;;) { try { Object.entries(a) } catch {} }"},
    {"descriptors of a long list", "const a = new Array(262144).fill(1.5); for (;;) { try { Object.getOwnPropertyDescriptors(a) } catch {} }"},
    {"entries of a long text", "const a = 'x'.repeat(262144); for (;;) { try { Object.entries(a) } catch {} }"},
    {"a list spread to an object", "const a = new Array(262144).fill(1.5); for (;;) { try { keep.push({ ...a }) } catch {} }"},
    {"lists spread to objects, written out", "const a = new Array(262144).fill(1.5); line('{ ...a }', 9, { a })"},
    {"assign", "const o = {}; for (let i = 0; i < 30000; i++) o['k' + i] = i; for (;;) keep.push(Object.assign({}, o))"},
    {"descriptors", "const o = {}; for (let i = 0; i < 30000; i++) o['k' + i] = i; for (;;) keep.push(Object.getOwnPropertyDescriptors(o))"},
    {"a generator read to its end", "function* g() { for (;;) yield [1, 2, 3] } [...g()]"},
    {"toArray", "function* g() { for (;;) yield [1, 2, 3] } g().toArray()"},
    {"sorting by a function", "keep.push(new Array(200000).fill(1.5), new Uint8Array(1 << 20)); new Uint8Array(2 << 20).sort((a, b) => a - b); for (;;) keep.push([1])"},
    {"replace", "const s = 'x'.repeat(1e5); for (;;) keep.push(s.replace(/x/g, '$&$&$&$&$&$&$&$&$&'))"},
    {"matchAll", "const s = 'x'.repeat(1e6); keep.push(...s.matchAll(/x/g))"},
    {"match", "const s = 'x'.repeat(1e6); keep.push(s.match(/x/g)); for (;;) keep.push([1])"},
    {"toUpperCase", "const s = '\\u0390'.repeat(3e5); for (;;) keep.push(s.toUpperCase())"},
    {"normalize", "const s = '\\uac01'.repeat(3e5); for (;;) keep.push(s.normalize('NFD'))"},
    {"base64", "const s = 'AAAA'.repeat(200000); for (;;) keep.push(Uint8Array.fromBase64(s))"},
    {"numbers as texts", "for (let i = 0;; i++) keep.push(i.toFixed(100) + (i / 7).toString(2))"},
    {"functions", "for (;;) { let x = [1, 2, 3]; keep.push(() => x) }"},
    {"bind", "let f = () => 1; for (;;) f = f.bind(null, 1, 2, 3)"},
    {"bind with 60,000 arguments", "const a = new Array(60000).fill(1), f = () => 1; for (;;) keep.push(f.bind(...a))"},
    {"promises", "for (;;) keep.push(Promise.resolve(1).then(() => 1))"},
    {"jobs that keep things", "const f = () => { keep.push(new Float64Array(100000)); Promise.resolve().then(f) }; f()"},
    {"jobs that make two jobs", "const f = () => { Promise.resolve().then(f); Promise.resolve().then(f) }; f()"},
    {"await in a loop", "(async () => { for (;;) { keep.push('x'.repeat(1e5) + keep.length); await 0 } })()"},
    {"arrays on the way down", "const f = n => { const a = new Float64Array(50000); try { f(n + 1) } catch {} return a }; f(0)"},
    {"errors", "for (;;) keep.push(new Error('x'.repeat(1000)))"},
    {"catching what it meets", "for (;;) { try { const k = []; for (;;) k.push('x'.repeat(1e6) + k.length) } catch {} }"},
    {"finally", "for (;;) { try { for (;;) keep.push(new Float64Array(100000)) } finally { continue } }"},
    {"a getter that JSON reads", "JSON.stringify({ get a() { for (;;) keep.push([1]) } })"},
    {"proxies", "for (;;) keep.push(new Proxy({}, {}))"},
    {"expressions of 7 KB", "for (;;) keep.push(new RegExp('\\\\p{L}\\\\P{Lu}'.repeat(600), 'v'))"},
    {"many expressions", "for (let i = 0;; i++) keep.push(new RegExp('a{' + i % 1000 + '}(b|c)*[d-z]' + i))"},
    {"compiled functions", "for (let i = 0;; i++) keep.push(new Function('x', 'return [' + 'x=>1,'.repeat(9000) + i + ']'))"},
    {"compiled with many names", "for (let i = 0;; i++) keep.push(new Function('let ' + names(3000, 'v' + i + '_')))"},
    // Written out, with nothing in between that would ask.
    {"generators, written out", "const g = new Function('return function*() { var ' + names(5000) + ' }')(); line('g()', 9000, { g })"},
    {"async functions, written out", "const g = new Function('return async function() { var ' + names(5000) + '; await 0 }')(); line('g()', 9000, { g })"},
    {"lists spread, written out", "const a = new Array(100000).fill(1.5); line('[...a]', 9000, { a })"},
    {"objects spread, written out", "const o = {}; for (let i = 0; i < 20000; i++) o['k' + i] = i; line('{...o}', 9000, { o })"},
    {"calls, written out", "const a = new Array(100000).fill(1); line('a.slice()', 6000, { a })"},
    {"rest, written out", "const a = new Array(60000).fill(1), r = (...x) => x; line('r(...a)', 8000, { a, r })"},
    {"arguments, written out", "const a = new Array(60000).fill(1); function r() { return arguments } line('r(...a)', 8000, { a, r })"},
    {"big numbers, written out", "const b = 1n << 16300n; line('b-1n', 12000, { b }); for (;;) keep.push([1])"},
    {"short texts, written out", "const a = 'x'.repeat(500); line('a+a', 16000, { a }); for (;;) keep.push([1])"},
};

// What one compilation of at most 64 KB can take, one after the other: they end by the limit too, and never beyond it.
constexpr Attack kCompiled[]{
    {"functions", "new Function('return [' + 'x=>1,'.repeat(13000) + '1]')"},
    {"functions in functions", "new Function('return [' + ('x=>'.repeat(150) + '1,').repeat(140) + '1]')"},
    {"methods", "new Function('return class { ' + 'a(){}'.repeat(13000) + '}')"},
    {"tagged templates", "new Function('a`b`,'.repeat(12000) + '1')"},
    {"classes", "new Function('return [' + 'class{},'.repeat(8000) + '1]')"},
    {"expressions", "new Function('/\\\\p{L}/u,'.repeat(6500) + '1')"},
    {"long expressions", "new Function(('/' + '\\\\P{L}'.repeat(1300) + '/v;').repeat(8))"},
    {"eval in each of many functions", "new Function('var ' + names(5000) + ';return [' + '()=>eval(),'.repeat(3000) + '1]')"},
    {"eval deep down", "new Function('var ' + names(8000) + ';return ' + '()=>'.repeat(600) + 'eval()')"},
    {"names taken along deep down", "new Function('var ' + names(4000) + ';return ' + '()=>'.repeat(300) + '[' + names(4000) + ']')"},
    {"eval below many blocks", "new Function('{let a;'.repeat(700) + '()=>eval();'.repeat(4000) + '}'.repeat(700))"},
    {"a pattern of lists in lists", "new Function('var ' + '['.repeat(400) + 'a' + ']'.repeat(400) + '=1')"},
    {"try in try", "new Function('try{'.repeat(300) + '}finally{}'.repeat(300))"},
    {"many named groups", "new RegExp(names(200, '(?<n').replaceAll(',', '>a)|') + '>a)')"},
};

// These are refused as the language refuses what is too long, before there is anything.
constexpr Attack kRefused[]{
    {"half a billion characters", "'x'.repeat(5e8)"},
    {"a text twice as long again and again", "let s = 'ab'; for (;;) s += s"},
    {"join", "new Array(1e5).fill('x'.repeat(1e5)).join('')"},
    {"String.raw", "String.raw({ raw: { length: 1e8 } }, 'x')"},
    {"JSON.stringify", "const a = new Array(200000).fill(1.23456789); JSON.stringify(a)"},
    {"a buffer of 3 MB", "new ArrayBuffer(3 << 20)"},
    {"a hundred million numbers", "Float64Array.from({ length: 1e8 })"},
    {"a list that is said to be long", "Array.prototype.toSorted.call({ length: 5e7 })"},
    {"a list that is filled", "new Array(1e8).fill(0)"},
    {"Array.from", "Array.from({ length: 1e9 })"},
    {"split", "'x'.repeat(1e6).split('')"},
    {"the names of 2 MB of bytes", "Object.keys(new Uint8Array(2 << 20))"},
    {"all names of 2 MB of bytes", "Reflect.ownKeys(new Uint8Array(2 << 20))"},
    {"2 MB of bytes as an object", "({ ...new Uint8Array(2 << 20) })"},
    {"2 MB of bytes as JSON", "JSON.stringify(new Uint8Array(2 << 20))"},
    {"a long text as an object", "Object.assign({}, 'x'.repeat(1048576))"},
    {"descriptors of a long text", "Object.getOwnPropertyDescriptors('x'.repeat(1048576))"},
    {"a program of 80 KB", "new Function('1;'.repeat(40000))"},
    {"an expression of 9 KB", "new RegExp('a'.repeat(9000))"},
    {"expressions with 9 KB each", "for (let i = 0;; i++) keep.push(new RegExp('b'.repeat(9000) + i))"},
};

constexpr Attack kHonest[]{
    {"garbage that refers to itself", "for (let i = 0; i < 100000; i++) { const a = {}; a.b = { a, c: [1, 2, 3, 4, 5, 6] } }"},
    {"garbage beside 5 MB", "for (let i = 0; i < 5; i++) keep.push(new Float64Array(120000)); for (let i = 0; i < 1000; i++) { const a = { b: new Float64Array(12000) }; a.c = a }"},
    {"long texts one after the other", "for (let i = 0; i < 200; i++) ('x'.repeat(500000) + i).at(-1)"},
    {"a plane of 512 by 512", "keep.push(new Array(512 * 512).fill(0))"},
    {"calls within calls, a hundred deep", "const f = (n, ...a) => n ? f(n - 1, ...a) + 1 : 0; if (f(100, 1, 2, 3, 4, 5, 6, 7, 8) != 100) throw 1"},
};

struct Outcome {
    std::optional<script::Problem> problem;
    Runtime::Ended ended = Runtime::Ended::no;
    Runtime::Memory memory;
};
// `beside`: what the author holds already.
Outcome run(const Attack& attack, bool beside) {
    Alone host;
    Runtime runtime(host, of_others());
    runtime.begin_tick(1.0);
    const std::string held = beside ? "for (let i = 0; i < 70; i++) held.push(new ArrayBuffer(98000))\n" : "";
    const auto first = runtime.load("first.js", {{"first.js", "const held = []\n" + held + "export default script({ start() { this.held = held } })"}});
    REQUIRE_MESSAGE(!first, first->message);
    Outcome out;
    out.problem = runtime.load("a.js", {{"a.js", std::format("{}{}\nexport default script({{}})", kBefore, attack.code)}});
    out.ended = runtime.ended();
    out.memory = *runtime.memory("first.js");  // one heap for all files
    return out;
}

void none_refused(const Attack& attack, const Outcome& out, bool beside) {
    CHECK_MESSAGE(out.memory.refused == 0, attack.name << (beside ? ", beside 7 MB" : "") << ": there was no memory " << out.memory.refused << " times");
}

}  // namespace

TEST_CASE("whoever fills the memory is ended by its limit, never by an allocation that fails") {
    for (const bool beside : {false, true})
        for (const Attack& attack : kEnded) {
            const Outcome out = run(attack, beside);
            none_refused(attack, out, beside);
            CHECK_MESSAGE(out.ended == Runtime::Ended::by_memory, attack.name << (beside ? ", beside 7 MB: " : ": ") << (out.problem ? out.problem->message : "went on"));
            if (out.problem) CHECK_MESSAGE(out.problem->message.contains("needs more than the 8 MB"), attack.name << ": " << out.problem->message);
        }
}

TEST_CASE("the end of the stack ends whoever comes there, and tells nobody where it is") {
    constexpr Attack kDeep[]{
        {"a call within a call", "const f = () => f(); f()"},
        {"caught at each step", "const f = () => { try { f() } catch {} }; f(); for (;;) ;"},
        {"counted", "let d = 0; const f = (...a) => { d++; f(...a) }; try { f(...new Array(300).fill(0)) } catch {} globalThis.found = d; for (;;) ;"},
        {"with finally", "const f = () => { try { f() } finally { return 1 } }; f(); for (;;) ;"},
        {"by arguments that do not fit", "const b = (() => 0).bind(null, 1), a = new Array(60000).fill(0); for (let n = 1; n < 60000; n += 1000) try { b.apply(null, a.slice(0, n)) } catch {} for (;;) ;"},
        {"a getter", "const o = { get a() { return this.a } }; try { o.a } catch {} for (;;) ;"},
        {"a proxy", "const h = {}, p = new Proxy({}, h); h.get = () => p.a; try { p.a } catch {} for (;;) ;"},
        {"toString", "const o = { toString() { return '' + o } }; try { '' + o } catch {} for (;;) ;"},
        {"sorting while it sorts", "const f = () => [2, 1].sort(f); try { f() } catch {} for (;;) ;"},
        {"JSON.parse", "try { JSON.parse('['.repeat(200000)) } catch {} for (;;) ;"},
        {"JSON.stringify", "const o = { toJSON() { return JSON.stringify(o) } }; try { JSON.stringify(o) } catch {} for (;;) ;"},
        {"a program", "try { new Function('('.repeat(60000)) } catch {} for (;;) ;"},
        {"an expression", "try { new RegExp('(?:'.repeat(2700)) } catch {} for (;;) ;"},
        {"a list of itself, flat", "const a = []; a.push(a); try { a.flat(Infinity) } catch {} for (;;) ;"},
        {"classes", "class A { constructor() { new A() } } try { new A() } catch {} for (;;) ;"},
        {"generators", "function* g() { yield* g() } try { [...g()] } catch {} for (;;) ;"},
        {"async functions", "const f = async () => { await f() }; f().catch(() => {}); for (;;) ;"},
        {"a replacement", "const f = () => 'a'.replace('a', f); try { f() } catch {} for (;;) ;"},
    };
    for (const Attack& attack : kDeep) {
        const Outcome out = run(attack, false);
        none_refused(attack, out, false);
        // A sanitizer's frames are many times as large, so its builds have twelve times the stack. Numbers of arguments and groups
        // have an end before that, and lists fill the memory: there these three only have to be ended.
        const std::string_view name = attack.name;
        if (kSanitized && (name == "counted" || name == "by arguments that do not fit" || name == "an expression")) {
            CHECK_MESSAGE(out.ended != Runtime::Ended::no, attack.name);
            continue;
        }
        CHECK_MESSAGE(out.ended == Runtime::Ended::by_depth, attack.name << ": " << (out.problem ? out.problem->message : "went on"));
        if (out.problem) CHECK_MESSAGE(out.problem->message.contains("more deeply than there is room for"), attack.name << ": " << out.problem->message);
    }
}

// The host's own stack is not a script's affair: however deep the engine is when it comes in, there is as much.
namespace {
int deeper(int levels, const auto& then) {
    char here[4096];
    for (std::size_t i = 0; i < sizeof here; i += 512) reinterpret_cast<volatile char&>(here[i]) = static_cast<char>(levels);
    const int out = levels > 0 ? deeper(levels - 1, then) : then();
    return out + (reinterpret_cast<volatile char&>(here[0]) - static_cast<char>(levels));
}
}  // namespace
TEST_CASE("a script finds the same stack however deep the engine is") {
    Alone host;
    Runtime runtime(host, script::Limits{});
    const EntityId id{1};
    const auto depth = [&] {
        runtime.begin_tick(1.0);
        runtime.tick(id, {}, 0.01);
        for (const script::Problem& p : runtime.take_problems()) MESSAGE(p.message);
        const auto saved = runtime.save();
        REQUIRE(saved.has_value());
        const std::string text = write_json(*saved);
        const std::size_t at = text.find("found");
        REQUIRE(at != std::string::npos);
        return std::atoi(text.c_str() + text.find_first_of("0123456789", at));
    };
    REQUIRE_FALSE(deeper(20, [&] {
        const bool wrong = runtime.load("a.js", {{"a.js", "export default script({ state: { found: 0 }, update() { let d = 0; const f = (...a) => { d++; f(...a) }; try { f(...new Array(100).fill(0)) } catch {} this.state.found = d } })"}}).has_value();
        runtime.attach(id, "a.js", Json::make_object());
        return wrong ? 1 : 0;
    }));
    const int here = depth();
    CHECK(here > 50);
    for (const int levels : {1, 10, 40}) CHECK(deeper(levels, depth) == here);
}

TEST_CASE("one compilation cannot take all there is") {
    for (const bool beside : {false, true})
        for (const Attack& attack : kCompiled) {
            const Outcome out = run(attack, beside);
            none_refused(attack, out, beside);
            CHECK_MESSAGE(out.ended != Runtime::Ended::by_clock, attack.name);
        }
}

TEST_CASE("one thing that is too long is refused before it is made") {
    for (const bool beside : {false, true})
        for (const Attack& attack : kRefused) {
            const Outcome out = run(attack, beside);
            none_refused(attack, out, beside);
            REQUIRE_MESSAGE(out.problem, attack.name);
            if (!beside) CHECK_MESSAGE(out.ended == Runtime::Ended::no, attack.name << ": " << out.problem->message);
        }
}

namespace {
// The scripts that are in it with their state.
std::string with_state(Runtime& runtime) {
    const auto saved = runtime.save();
    REQUIRE(saved.has_value());
    std::string out;
    for (const Json& one : *saved->find("instances")->as_array())
        if (one.find("state")) out += *one.find("file")->as_string() + " ";
    return out;
}
}  // namespace
TEST_CASE("what the clock ended is not in the way of the next save") {
    // The game's own: one that has sorted for too long in this tick is stopped, and costs the others nothing.
    Alone host;
    script::Limits limits;
    limits.backstop_ms = 20;
    Runtime own(host, limits);
    REQUIRE_FALSE(own.load("slow.js", {{"slow.js", "const a = new Float64Array(200000); export default script({ state: { n: 0 }, update() { for (;;) { a[0]++; a.sort() } } })"}}));
    REQUIRE_FALSE(own.load("other.js", {{"other.js", "export default script({ state: { n: 0 }, update() { this.state.n++ } })"}}));
    own.attach(EntityId{1}, "slow.js", Json::make_object());
    own.attach(EntityId{2}, "other.js", Json::make_object());
    own.begin_tick(1.0);
    own.tick(EntityId{1}, {}, 0.01);
    own.tick(EntityId{2}, {}, 0.01);
    CHECK(own.take_problems().size() == 1);
    CHECK(with_state(own) == "other.js ");

    // Of others: a reading that was cut, and one with time enough right after it.
    Runtime theirs(host, of_others());
    REQUIRE_FALSE(theirs.load("a.js", {{"a.js", "export default script({ state: { all: null }, start() { this.state.all = new Array(5000).fill(0).map(() => ({})) } })"}}));
    theirs.attach(EntityId{1}, "a.js", Json::make_object());
    theirs.begin_tick(1.0);
    theirs.tick(EntityId{1}, {}, 0.01);
    theirs.set_budget(1'000'000, 1'000'000, 0.5);
    CHECK(with_state(theirs) == "");
    CHECK(theirs.ended() == Runtime::Ended::by_clock);
    theirs.set_budget(1'000'000, 1'000'000, 20'000);
    CHECK(with_state(theirs) == "a.js ");
    CHECK(theirs.ended() == Runtime::Ended::no);
}

TEST_CASE("a save between two calls does not move where a limit cuts the next one") {
    // It is not in a recording, so a replay would come to another state.
    for (const bool others : {false, true}) {
        const auto after = [&](bool saves) {
            Alone host;
            script::Limits limits = others ? of_others() : script::Limits{};
            limits.call_steps = 100, limits.tick_steps = 1'000, limits.start_steps = 5'000, limits.backstop_ms = 20'000;
            Runtime runtime(host, limits);
            REQUIRE_FALSE(runtime.load("a.js", {{"a.js", "let n = 0; export default script({ state: { k: 0 }, update() { for (let i = 0; i < 7; i++) this.state.k++; if (++n % 5 === 0) for (;;) this.state.k++ } })"}}));
            runtime.attach(EntityId{1}, "a.js", Json::make_object());
            for (int i = 1; i <= 20; ++i) {
                if (others) runtime.set_budget(100, 1'000, 20'000);
                else runtime.at_table(true, i / 60.0);  // where a call of the game's own that is cut is only skipped
                runtime.begin_tick(i / 60.0);
                runtime.tick(EntityId{1}, {}, 1.0 / 60);
                if (saves) REQUIRE(runtime.save());
            }
            const auto saved = runtime.save();
            REQUIRE(saved);
            return write_json(*saved->find("instances"));
        };
        const std::string without = after(false);
        CHECK(without.contains("\"stopped\":\"\""));
        CHECK(after(true) == without);
    }
}

TEST_CASE("garbage does not count, and what fits is let be") {
    for (const Attack& attack : kHonest) {
        const Outcome out = run(attack, false);
        none_refused(attack, out, false);
        CHECK_MESSAGE(!out.problem, attack.name << ": " << (out.problem ? out.problem->message : ""));
        CHECK_MESSAGE(out.ended == Runtime::Ended::no, attack.name);
    }
}

TEST_CASE("what a script holds counts after each call, also if nothing has asked during it") {
    Alone host;
    Runtime runtime(host, of_others());
    runtime.begin_tick(1.0);
    REQUIRE_FALSE(runtime.load("a.js", {{"a.js", "export default script({ state: { n: 0 }, update() { this.held = this.held || []; this.held.push(new ArrayBuffer(1000000)); this.state.n++ } })"}}));
    runtime.attach(EntityId{1}, "a.js", Json::make_object());
    int turns = 0;
    for (; turns < 50 && runtime.ended() == Runtime::Ended::no; ++turns) {
        runtime.begin_tick(1.0 + turns);
        runtime.tick(EntityId{1}, {}, 1.0 / 60);
    }
    CHECK(turns > 5);
    CHECK(turns < 10);
    CHECK(runtime.ended() == Runtime::Ended::by_memory);
    CHECK(runtime.memory("a.js")->refused == 0);
}

#ifdef __APPLE__
// Not under the sanitizers: they keep what was freed for a while, so the number says nothing there.
TEST_CASE("what is ended half way leaves nothing behind when its heap is gone") {
    if (kSanitized) return;
    const auto in_use = [] {
        malloc_statistics_t all{};
        malloc_zone_statistics(nullptr, &all);
        return all.size_in_use;
    };
    for (const char* form : {"NFC", "NFD", "NFKC", "NFKD"}) {
        const std::string code = std::format("'\\ufdfa'.repeat(1000000).normalize('{}')", form);
        const Attack attack{form, code};
        static_cast<void>(run(attack, false));
        const std::size_t before = in_use();
        for (int i = 0; i < 5; ++i) {
            const Outcome out = run(attack, false);
            none_refused(attack, out, false);
        }
        const std::size_t after = in_use();
        CHECK_MESSAGE(after < before + (std::size_t{4} << 20), form << ": " << (after - before) / 1024 << " KB more after five times");
    }
}
#endif
