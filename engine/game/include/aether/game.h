// A game in C++. Put the code into the project's game/ folder:
//
//     #include <aether/game.h>
//     #include "party.h"                        // types that are kept belong in a header
//
//     AETHER_GAME(game) {                       // runs when the code is loaded, and again after each change
//         auto& party = game.keep<Party>("party");   // the same object after a change of code
//         game.on_tick([&](float dt) { ... });
//         game.fn("buy", [&](aether::Args args) { party.gold -= args["cost"].number(); return party.gold; });
//         game.view([&](aether::Out out) { out.object().number("gold", party.gold); });
//     }
//
// In a menu's script: this.game.call("buy", { cost: 3 }) and this.game.read().
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <cstring>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

#include "aether/game_abi.h"

#if defined(_WIN32)
#define AETHER_EXPORT extern "C" __declspec(dllexport)
#else
#define AETHER_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace aether {

namespace detail {
inline const AetherHost* host = nullptr;
inline AetherText text(std::string_view s) { return {s.data(), s.size()}; }
inline std::string_view view(AetherText t) { return {t.data, t.size}; }
}  // namespace detail

inline void log(std::string_view message) { detail::host->log(detail::host->engine, 0, detail::text(message)); }
inline void warn(std::string_view message) { detail::host->log(detail::host->engine, 1, detail::text(message)); }
inline void error(std::string_view message) { detail::host->log(detail::host->engine, 2, detail::text(message)); }

// Bytes that the game owns: the answer of a command, or what save() wrote.
struct Entity;
class Game;
class Author;
class Text {
    friend struct Entity;
    friend class Game;
    friend class Author;

public:
    Text() = default;
    Text(const Text&) = delete;
    Text& operator=(const Text&) = delete;
    Text(Text&& o) noexcept : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)), ok_(o.ok_) {}
    Text& operator=(Text&& o) noexcept {
        std::swap(data_, o.data_), std::swap(size_, o.size_), ok_ = o.ok_;
        return *this;
    }
    ~Text() { std::free(data_); }
    std::string_view view() const { return {data_ ? data_ : "", size_}; }
    operator std::string_view() const { return view(); }
    bool ok() const { return ok_; }  // of a command: false, and the text is why
    static void take(void* into, AetherText from) {
        Text& t = *static_cast<Text*>(into);
        std::free(t.data_);
        t.data_ = static_cast<char*>(std::malloc(from.size + 1));
        t.size_ = t.data_ ? from.size : 0;
        if (t.data_) {
            std::memcpy(t.data_, from.data, from.size);
            t.data_[from.size] = 0;
        }
    }

private:
    char* data_ = nullptr;
    std::size_t size_ = 0;
    bool ok_ = true;  // set by who asks
};

// What the engine or a menu hands over; only for as long as the call that got it.
class Value {
public:
    explicit Value(const AetherValue* v = nullptr) : v_(v) {}
    explicit operator bool() const { return v_ != nullptr && detail::host->kind(v_) != AETHER_NULL; }
    int kind() const { return v_ ? detail::host->kind(v_) : AETHER_NULL; }
    double number(double otherwise = 0) const { return kind() == AETHER_NUMBER || kind() == AETHER_BOOL ? detail::host->number(v_) : otherwise; }
    bool boolean(bool otherwise = false) const { return number(otherwise ? 1 : 0) != 0; }
    std::string_view string() const { return kind() == AETHER_STRING ? detail::view(detail::host->string(v_)) : std::string_view(); }
    std::size_t size() const { return v_ ? detail::host->count(v_) : 0; }
    Value operator[](std::size_t i) const { return Value(i < size() ? detail::host->at(v_, i) : nullptr); }
    Value operator[](int i) const { return (*this)[static_cast<std::size_t>(i)]; }
    Value operator[](std::string_view key) const { return Value(v_ ? detail::host->member(v_, detail::text(key)) : nullptr); }
    Value operator[](const char* key) const { return (*this)[std::string_view(key)]; }
    const AetherValue* raw() const { return v_; }

private:
    const AetherValue* v_;
};
using Args = Value;

// What the game gives back. In an object every member has a key, in an array none. object() and array() end by
// themselves when what they returned goes.
class Out {
public:
    explicit Out(AetherOut* out, bool ends = false) : out_(out), ends_(ends) {}
    Out(const Out&) = delete;
    Out(Out&& o) noexcept : out_(o.out_), ends_(std::exchange(o.ends_, false)) {}
    ~Out() {
        if (ends_) detail::host->out_end(out_);
    }
    Out object(std::string_view key = {}) { return begin(key, AETHER_OBJECT); }
    Out array(std::string_view key = {}) { return begin(key, AETHER_ARRAY); }
    Out& number(std::string_view key, double v) { return put(key, AETHER_NUMBER, v, {}); }
    Out& number(double v) { return put({}, AETHER_NUMBER, v, {}); }
    Out& boolean(std::string_view key, bool v) { return put(key, AETHER_BOOL, v ? 1 : 0, {}); }
    Out& boolean(bool v) { return put({}, AETHER_BOOL, v ? 1 : 0, {}); }
    Out& string(std::string_view key, std::string_view v) { return put(key, AETHER_STRING, 0, v); }
    Out& string(std::string_view v) { return put({}, AETHER_STRING, 0, v); }
    Out& null(std::string_view key = {}) { return put(key, AETHER_NULL, 0, {}); }

private:
    Out begin(std::string_view key, int kind) {
        detail::host->out_value(out_, detail::text(key), kind, 0, {});
        return Out(out_, true);
    }
    Out& put(std::string_view key, int kind, double number, std::string_view string) {
        detail::host->out_value(out_, detail::text(key), kind, number, detail::text(string));
        return *this;
    }
    AetherOut* out_;
    bool ends_;
};

struct Vec3 {
    float x = 0, y = 0, z = 0;
};
struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};
struct Transform {
    Vec3 position;
    Quat rotation;
    Vec3 scale{1, 1, 1};
};
static_assert(sizeof(Transform) == sizeof(AetherTransform));

// How a body moves now, as call("sim.motion") says it.
struct Motion {
    Vec3 velocity, angular;  // m/s and rad/s in world space; a character has no angular
    bool on_ground = false;  // of a character
    bool present = false;    // false: the entity has no body
    explicit operator bool() const { return present; }
};

// So many lights are shown at once: the suns, then the others in the order in which they were made. What is beyond is not.
inline constexpr std::uint32_t kMaxLights = AETHER_MAX_LIGHTS;

// An entity of the running scene. Its number is never given to another: one that is gone answers "gone".
struct Entity {
    std::uint64_t id = 0;
    explicit operator bool() const { return alive(); }
    bool alive() const { return id != 0 && detail::host->alive(detail::host->engine, id) != 0; }
    friend bool operator==(Entity a, Entity b) { return a.id == b.id; }

    bool get(Transform& out) const {
        return detail::host->get_transforms(detail::host->engine, &id, 1, reinterpret_cast<AetherTransform*>(&out), nullptr) == 1;
    }
    bool set(const Transform& in) const {
        return detail::host->set_transforms(detail::host->engine, &id, 1, reinterpret_cast<const AetherTransform*>(&in), nullptr) == 1;
    }
    // Any field of any component, by the names that tools use: number("PointLight", "intensity").
    float number(std::string_view component, std::string_view field, float otherwise = 0) const {
        float v[4] = {};
        return detail::host->get_field(detail::host->engine, id, detail::text(component), detail::text(field), v) ? v[0] : otherwise;
    }
    Vec3 vec3(std::string_view component, std::string_view field) const {
        float v[4] = {};
        detail::host->get_field(detail::host->engine, id, detail::text(component), detail::text(field), v);
        return {v[0], v[1], v[2]};
    }
    Text string(std::string_view component, std::string_view field) const {
        Text out;
        out.ok_ = detail::host->get_text(detail::host->engine, id, detail::text(component), detail::text(field), &Text::take, &out) != 0;
        return out;
    }
    bool set(std::string_view component, std::string_view field, float value) const {
        return detail::host->set_field(detail::host->engine, id, detail::text(component), detail::text(field), &value, 1) != 0;
    }
    bool set(std::string_view component, std::string_view field, bool value) const { return set(component, field, value ? 1.0f : 0.0f); }
    bool set(std::string_view component, std::string_view field, Vec3 value) const {
        return detail::host->set_field(detail::host->engine, id, detail::text(component), detail::text(field), &value.x, 3) != 0;
    }
    bool set(std::string_view component, std::string_view field, Quat value) const {
        return detail::host->set_field(detail::host->engine, id, detail::text(component), detail::text(field), &value.x, 4) != 0;
    }
    bool set(std::string_view component, std::string_view field, std::string_view value) const {
        return detail::host->set_text(detail::host->engine, id, detail::text(component), detail::text(field), detail::text(value)) != 0;
    }
    bool set(std::string_view component, std::string_view field, const char* value) const { return set(component, field, std::string_view(value)); }
};

struct Action {
    float x = 0, y = 0;
    bool held = false, was_held = false;
    bool pressed() const { return held && !was_held; }
    bool released() const { return !held && was_held; }
};
struct Pointer {
    float x = 0, y = 0, aspect = 1, wheel = 0;
    bool present = false, over_ui = false, has_ray = false;
    std::uint8_t held = 0, before = 0;  // bits: 1 left, 2 right, 4 middle
    Vec3 origin, direction;
    float height = 1080;  // of the picture, in pixels of the display: a drag of 4 pixels is 4 / height
    explicit operator bool() const { return present; }
    bool pressed(int button = 1) const { return (held & button) && !(before & button); }
    bool released(int button = 1) const { return !(held & button) && (before & button); }
};

struct UiEvent {
    std::string_view kind, name, text;
    double number = 0;
    Entity screen;
    Value all;
};

// Fields of a flat type, so that what is kept is carried over by name when the type changes. After the type, in its
// namespace: AETHER_FIELDS(Party, gold, level)
#define AETHER_FIELD_(T, F) AetherField{#F, offsetof(T, F), sizeof(T::F), ::aether::detail::type_id<decltype(T::F)>()},
#define AETHER_E1_(T, F) AETHER_FIELD_(T, F)
#define AETHER_E2_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E1_(T, __VA_ARGS__)
#define AETHER_E3_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E2_(T, __VA_ARGS__)
#define AETHER_E4_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E3_(T, __VA_ARGS__)
#define AETHER_E5_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E4_(T, __VA_ARGS__)
#define AETHER_E6_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E5_(T, __VA_ARGS__)
#define AETHER_E7_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E6_(T, __VA_ARGS__)
#define AETHER_E8_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E7_(T, __VA_ARGS__)
#define AETHER_E9_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E8_(T, __VA_ARGS__)
#define AETHER_E10_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E9_(T, __VA_ARGS__)
#define AETHER_E11_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E10_(T, __VA_ARGS__)
#define AETHER_E12_(T, F, ...) AETHER_FIELD_(T, F) AETHER_E11_(T, __VA_ARGS__)
#define AETHER_PICK_(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, N, ...) N
#define AETHER_FIELDS(T, ...)                                                                                              \
    inline const AetherField* aether_fields(const T*, std::size_t& count) {                                                \
        static_assert(std::is_trivially_copyable_v<T>, "AETHER_FIELDS is for flat types; give others save() and load()");  \
        static const AetherField all[] = {AETHER_PICK_(__VA_ARGS__, AETHER_E12_, AETHER_E11_, AETHER_E10_, AETHER_E9_,     \
            AETHER_E8_, AETHER_E7_, AETHER_E6_, AETHER_E5_, AETHER_E4_, AETHER_E3_, AETHER_E2_, AETHER_E1_)(T, __VA_ARGS__)}; \
        count = sizeof all / sizeof all[0];                                                                                \
        return all;                                                                                                        \
    }

// What save() writes into.
class Bytes {
public:
    explicit Bytes(AetherBytes* into) : into_(into) {}
    void write(const void* data, std::size_t size) { detail::host->write_bytes(into_, data, size); }
    void write(std::string_view s) { write(s.data(), s.size()); }

private:
    AetherBytes* into_;
};

namespace detail {

template <class T>
constexpr std::string_view full_name() {
#if defined(_MSC_VER) && !defined(__clang__)
    return __FUNCSIG__;
#else
    return __PRETTY_FUNCTION__;
#endif
}
template <class T>
std::uint64_t type_id() {
    std::uint64_t h = 1469598103934665603ULL;
    for (char c : full_name<T>()) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    return h;
}
template <class T>
concept HasFields = requires(const T* t, std::size_t& n) { aether_fields(t, n); };
template <class T>
concept Saves = requires(const T& t, Bytes& b) { t.save(b); };
template <class T>
concept Loads = requires(T& t, std::span<const std::uint8_t> s) { t.load(s); };

template <class T>
const AetherType* type_of() {
    static const AetherType type = [] {
        AetherType t{};
        t.size = sizeof(T), t.align = alignof(T);
        t.name = full_name<T>().data();
        t.polymorphic = std::is_polymorphic_v<T>;
        t.construct = [](void* at) { ::new (at) T(); };
        t.destroy = [](void* at) { static_cast<T*>(at)->~T(); };
        if constexpr (HasFields<T>) t.fields = aether_fields(static_cast<const T*>(nullptr), t.field_count);
        if constexpr (Saves<T>)
            t.save = [](const void* at, AetherBytes* into) {
                Bytes b(into);
                static_cast<const T*>(at)->save(b);
            };
        if constexpr (Loads<T>)
            t.load = [](void* at, const std::uint8_t* bytes, std::size_t size) -> int {
                const std::span<const std::uint8_t> s(bytes, size);
                // Bytes that an older build wrote may be anything to this one.
#if defined(__cpp_exceptions)
                try {
#endif
                    if constexpr (std::is_void_v<decltype(static_cast<T*>(at)->load(s))>) return static_cast<T*>(at)->load(s), 1;
                    else return static_cast<T*>(at)->load(s) ? 1 : 0;
#if defined(__cpp_exceptions)
                } catch (...) {
                    return 0;
                }
#endif
            };
        return t;
    }();
    return &type;
}

// Callables of the game, kept without <functional>.
template <class Signature>
struct Call;
template <class R, class... A>
struct Call<R(A...)> {
    void* self = nullptr;
    R (*run)(void*, A...) = nullptr;
    template <class F>
    // Its owner deletes `self`: see Game::own.
    static Call of(F f) {
        return {::new F(std::move(f)), [](void* s, A... a) -> R { return (*static_cast<F*>(s))(std::forward<A>(a)...); }};
    }
    explicit operator bool() const { return run != nullptr; }
    R operator()(A... a) const { return run(self, std::forward<A>(a)...); }
};

struct Function {
    char name[64] = {};
    Call<void(Args, AetherOut*)> call;
    bool resting = false;
    char why[256] = {};  // what it threw
    Function* next = nullptr;
};

// What a registration made and frees at its release, the newest first.
struct Owned {
    void* self = nullptr;
    void (*drop)(void*) = nullptr;
    Owned* next = nullptr;
};

// What a worker's code threw, taken back to the game's thread: the first of them.
struct Thrown {
    int taken = 0;
    char why[256] = {};
    void keep(const char* what) {
        if (__atomic_exchange_n(&taken, 1, __ATOMIC_SEQ_CST) == 0) std::snprintf(why, sizeof why, "%s", what);
    }
};

// Runs f and notes what it throws, so that nothing leaves a worker.
template <class F>
void caught(Thrown& thrown, F&& f) {
#if defined(__cpp_exceptions)
    try {
        f();
    } catch (const std::exception& e) {
        thrown.keep(e.what());
    } catch (...) {
        thrown.keep("something that is no std::exception");
    }
#else
    f();
#endif
}

}  // namespace detail

// What happened at the network table. A host: hosting, join, back, message, leave, failed. A player: joined, message,
// lost, failed. `data` is what was sent; it and the names are gone after the call that gives them.
struct NetEvent {
    enum class Type { hosting, joined, join, leave, message, lost, failed, back };
    Type type = Type::failed;
    std::uint32_t peer = 0;  // 1 is the host; players count on from 2
    std::string_view name, reason;
    std::span<const std::uint8_t> data;
    bool bytes = false;
    // At the host. `who`, with join and back: 32 characters that stand for the player's key at this table; keep seats and
    // notes under it, never under the name. `back`: the same player again, under the same number, in place of a connection
    // that was still held; send them the table as it stands. `table`, with hosting: keep it, and give it to net.host.
    std::string_view who, table;
    std::string_view text() const { return {reinterpret_cast<const char*>(data.data()), data.size()}; }
};

// Scripts by others than the game's makers: a player's, or what an AI writes while people play. JavaScript, never C++ and
// never TypeScript. The game says who an author is, and for a player that is NetEvent::who: the heap of 8 MB, the budget a
// tick, the files, the area and the host's off() are kept under it. Never the name: anybody may take the same. Such a
// script sees and moves its entity and what is below it, and can send to on_author; nothing else. They run on the host only.
struct AuthorMessage {  // what such a script sent with game.send(name, data). Check it as you check a player's.
    std::string_view author, name;  // who, as given to Game::author, and the message's name
    Entity from;                    // whose script it is
    Value data;
};
struct AuthorStatus {
    bool off = false;
    double ms = 0, memory_mb = 0;  // of processor time a tick. To show: they differ from computer to computer
    std::uint32_t errors = 0;
};
class Author {
public:
    explicit Author(std::string_view who, std::string_view name = {}) : who_(who), name_(name) {}
    // Onto an entity; another one replaces it, and what was there goes on if it cannot run. Not ok(): view() says why.
    inline Text load(Entity on, std::string_view javascript);
    inline Text file(std::string_view name, std::string_view javascript);  // that this author's scripts may import: "./name.js"
    bool unload(Entity on) { return on.id != 0 && detail::host->author_unload(detail::host->engine, me(), on.id) != 0; }  // with its state and its screen
    void unload() { detail::host->author_unload(detail::host->engine, me(), 0); }                                         // all of this author's, files too
    // To on_message(name, data) of its script; write(Out) is the data. False: there is none, it is off, or too much waits.
    template <class F>
    bool send(Entity to, std::string_view name, F write) {
        return detail::host->author_send(
                   detail::host->engine, me(), to.id, detail::text(name), [](void* f, AetherOut* out) { (*static_cast<F*>(f))(Out(out)); }, &write) != 0;
    }
    bool send(Entity to, std::string_view name) { return detail::host->author_send(detail::host->engine, me(), to.id, detail::text(name), nullptr, nullptr) != 0; }
    // Of the picture, 0 to 1: where its ui() may show, under the beginning of `who` and the author's name. Without one it shows nothing.
    bool area(float x, float y, float width, float height) {
        const float r[]{x, y, width, height};
        return detail::host->author_area(detail::host->engine, me(), r) != 0;
    }
    void no_area() { detail::host->author_area(detail::host->engine, me(), nullptr); }
    void off(bool off = true) { detail::host->author_off(detail::host->engine, me(), off ? 1 : 0); }  // the host's switch; lasts over runs and starts
    AuthorStatus status() const {
        AetherAuthorStatus s{};
        detail::host->author_status(detail::host->engine, me(), &s);
        return {s.off != 0, s.ms, s.memory_mb, s.errors};
    }

private:
    struct Kept {  // what is too long is refused by the engine
        explicit Kept(std::string_view given) : size(given.size() < sizeof text ? given.size() : sizeof text) { std::memcpy(text, given.data(), size); }
        char text[80];
        std::size_t size;
    };
    AetherText me() const { return {who_.text, who_.size}; }
    Kept who_, name_;
};

// What the code registers, and the way into the engine.
class Game {
public:
    // The object of this name, made with T() the first time. A change of code leaves it as it is, unless a header
    // changed: then its fields are carried over (AETHER_FIELDS), or it saves and loads itself (save(Bytes&) const,
    // load(std::span<const std::uint8_t>)), or it starts fresh and game.status says so. T belongs in a header.
    template <class T>
    T& keep(std::string_view name, const char* unit = __builtin_FILE()) {
        std::int32_t fresh = 0;
        AetherType type = *detail::type_of<T>();
        type.unit = unit;
        void* at = detail::host->keep(detail::host->engine, detail::text(name), &type, &fresh);
        if (!at) std::abort();  // only a name given to two types in one load
        return *static_cast<T*>(at);
    }

    template <class F>
    void on_tick(F f) {
        tick_ = own<void(float)>(std::move(f));
    }
    template <class F>
    void on_ui(F f) {
        ui_ = own<void(const UiEvent&)>(std::move(f));
    }
    // What menus may see: asked when a menu reads, at most once a tick.
    template <class F>
    void view(F f) {
        view_ = own<void(Out)>(std::move(f));
    }
    // A function for scripts and tools: f(Args) returns a number, a bool, a string or nothing; or f(Args, Out) writes.
    template <class F>
    void fn(std::string_view name, F f) {
        auto* added = new detail::Function;
        std::memcpy(added->name, name.data(), name.size() < 63 ? name.size() : 63);
        added->call = own<void(Args, AetherOut*)>([f = std::move(f)](Args args, AetherOut* out) mutable {
            if constexpr (std::is_invocable_v<F&, Args, Out>) {
                f(args, Out(out));
            } else if constexpr (std::is_void_v<std::invoke_result_t<F&, Args>>) {
                f(args);
            } else {
                auto result = f(args);
                using R = std::decay_t<decltype(result)>;
                if constexpr (std::is_same_v<R, bool>) Out(out).boolean(result);
                else if constexpr (std::is_arithmetic_v<R>) Out(out).number(static_cast<double>(result));
                else Out(out).string(std::string_view(result));
            }
        });
        added->next = functions_;
        functions_ = added;
    }

    // The engine takes a snapshot every few seconds, so that a crash of this code loses no more than that: what game.save
    // holds, and what keep() holds (save() and load(), or AETHER_FIELDS). After something that must not be lost, such as
    // a move or a roll: one now, at the end of the tick.
    void checkpoint() { detail::host->checkpoint(detail::host->engine); }
    // Called after a snapshot has been put back: make anew what is not in it, such as meshes built here.
    template <class F>
    void on_restore(F f) {
        restored_ = own<void()>(std::move(f));
    }
    Entity find(std::string_view path) { return {detail::host->find(detail::host->engine, detail::text(path))}; }
    // Entities with all of these components, ascending; returns how many there are, writes at most out.size().
    template <class... Names>
    std::size_t query(std::span<Entity> out, Names... components) {
        const AetherText names[] = {detail::text(components)...};
        static_assert(sizeof(Entity) == sizeof(std::uint64_t));
        return detail::host->query(detail::host->engine, names, sizeof...(Names), reinterpret_cast<std::uint64_t*>(out.data()), out.size());
    }
    // Many at once: far quicker than one by one. Returns how many of them had a Transform.
    std::size_t get(std::span<const Entity> entities, std::span<Transform> out) {
        const std::size_t n = entities.size() < out.size() ? entities.size() : out.size();
        return detail::host->get_transforms(detail::host->engine, reinterpret_cast<const std::uint64_t*>(entities.data()), n,
                                            reinterpret_cast<AetherTransform*>(out.data()), nullptr);
    }
    std::size_t set(std::span<const Entity> entities, std::span<const Transform> in) {
        const std::size_t n = entities.size() < in.size() ? entities.size() : in.size();
        return detail::host->set_transforms(detail::host->engine, reinterpret_cast<const std::uint64_t*>(entities.data()), n,
                                            reinterpret_cast<const AetherTransform*>(in.data()), nullptr);
    }

    // Of an entity with a body, up to date with what this tick has changed. Not in pieces of parallel().
    Motion motion(Entity entity) {
        AetherMotion m{};
        if (!detail::host->motion(detail::host->engine, entity.id, &m)) return {};
        return {{m.velocity[0], m.velocity[1], m.velocity[2]}, {m.angular[0], m.angular[1], m.angular[2]}, m.on_ground != 0, true};
    }

    Action action(std::string_view name) {
        AetherAction a{};
        detail::host->action(detail::host->engine, detail::text(name), &a);
        return {a.x, a.y, a.held != 0, a.was_held != 0};
    }
    Pointer pointer() {
        AetherPointer p{};
        Pointer out;
        if (!detail::host->pointer(detail::host->engine, &p)) return out;
        out = {p.x, p.y, p.aspect, p.wheel, true, p.over_ui != 0, p.has_ray != 0, p.held, p.before,
               {p.origin[0], p.origin[1], p.origin[2]}, {p.direction[0], p.direction[1], p.direction[2]}, p.height};
        return out;
    }
    double time() const { return detail::host->time(detail::host->engine); }
    std::uint64_t tick() const { return detail::host->tick(detail::host->engine); }

    // Any command that a script may call, with its arguments and result as JSON: documents, sim, audio, ui, ...
    Text call(std::string_view command, std::string_view json = {}, std::span<const AetherArray> arrays = {}) {
        Text out;
        out.ok_ = detail::host->call(detail::host->engine, detail::text(command), detail::text(json), arrays.data(), arrays.size(), &Text::take, &out) != 0;
        return out;
    }
    // mesh.set: `entity` is an ID or /path; spans may be empty except positions and indices.
    bool mesh(std::string_view json_of_the_rest, std::span<const float> positions, std::span<const std::uint32_t> indices,
              std::span<const float> normals = {}, std::span<const float> uvs = {}, std::span<const float> colors = {}, std::span<const float> layer_weights = {}) {
        AetherArray arrays[6];
        std::size_t n = 0;
        const auto add = [&](const char* name, std::span<const float> v) {
            if (!v.empty()) arrays[n++] = {detail::text(name), v.data(), v.size(), AETHER_FLOAT32};
        };
        if (!indices.empty()) arrays[n++] = {detail::text("indices"), indices.data(), indices.size(), AETHER_UINT32};
        add("positions", positions), add("normals", normals), add("uvs", uvs), add("colors", colors), add("layer_weights", layer_weights);
        const Text done = call("mesh.set", json_of_the_rest, {arrays, n});
        if (!done.ok()) warn(done.view());
        return done.ok();
    }
    // What happened at the network table, before on_tick, as a script's on_net comes before its update; also while the
    // game is paused. A replay brings the same. A host hears each player at a measured pace, as its scripts do: what one player sends in a flood waits.
    template <class F>
    void on_net(F f) {
        net_ = own<void(const NetEvent&)>(std::move(f));
    }
    // To a player (or, from a player, to the host); 0: to all. Whole and in order. False: nobody by that number.
    // Host, join and leave are commands: call("net.host", ...).
    bool send(std::uint32_t to, std::span<const std::uint8_t> bytes) {
        return detail::host->send(detail::host->engine, to, bytes.data(), bytes.size(), 1) != 0;
    }
    bool send_text(std::uint32_t to, std::string_view text) { return detail::host->send(detail::host->engine, to, text.data(), text.size(), 0) != 0; }

    // f(begin, end) over [0, count) in pieces of `grain`, on the engine's workers and this thread; returns when all of
    // it is done. The pieces run at the same time: each writes to its own places. Of the engine only what reads answers
    // meanwhile (get, number, vec3, string, alive). An exception comes out here, on the game's thread.
    template <class F>
    void parallel(std::size_t count, std::size_t grain, F&& f) {
        struct Run {
            std::remove_reference_t<F>* f;
            detail::Thrown thrown;
        } run{&f, {}};
        detail::host->parallel(
            detail::host->engine, count, grain,
            [](void* u, std::size_t begin, std::size_t end) {
                Run& r = *static_cast<Run*>(u);
                detail::caught(r.thrown, [&] { (*r.f)(begin, end); });
            },
            &run);
#if defined(__cpp_exceptions)
        if (run.thrown.taken) throw std::runtime_error(run.thrown.why);
#endif
    }
    // Longer work beside the game: work() runs on a worker and done(result) on the game's thread exactly `ticks` ticks
    // of the game later, so that a run repeats. Give work() copies of what it needs: the game goes on meanwhile,
    // and what asks or changes the engine is refused from it (call says why). A change
    // of code finishes what is under way first (done is called then); a new run drops it. A saved game does not hold it.
    // While four pieces of work that a player's messages started are still out, that player's further messages wait.
    template <class Work, class Done>
    void later(std::uint32_t ticks, Work work, Done done) {
        using R = std::invoke_result_t<Work&>;
        struct Job {
            Work work;
            Done done;
            std::optional<R> result;
            detail::Thrown thrown;
        };
        auto* job = ::new Job{std::move(work), std::move(done), std::nullopt, {}};
        detail::host->later(
            detail::host->engine, ticks,
            [](void* u) {
                Job& j = *static_cast<Job*>(u);
                detail::caught(j.thrown, [&] { j.result.emplace(j.work()); });
            },
            [](void* u, int wanted) {
                Job* j = static_cast<Job*>(u);
                if (wanted) {
                    detail::Thrown thrown = j->thrown;
                    if (!thrown.taken) detail::caught(thrown, [&] { j->done(*j->result); });
                    if (thrown.taken) {
                        char message[320];
                        std::snprintf(message, sizeof message, "work of game.later threw: %s", thrown.why);
                        error(message);
                    }
                }
                delete j;
            },
            job);
    }

    // A file of the project (a catalog, a level's data) as it is, "data/units.json": read once and kept until the code
    // changes or a new run. Only from inside the project. ok() says whether it was read; if not, view() says why.
    Text text(std::string_view path) {
        Text out;
        out.ok_ = detail::host->text(detail::host->engine, detail::text(path), &Text::take, &out) != 0;
        return out;
    }
    // A model, with its parts, skeleton and materials, into the running world under `parent`: "user:..." as game.picked
    // gives it, or a file of the project. Returns its root, saved like any entity; 0 if it cannot be (the log says why).
    Entity instantiate(std::string_view asset, Entity parent = {}, std::string_view name = {}, const Transform* at = nullptr) {
        Text why;
        const Entity made{detail::host->instantiate(detail::host->engine, detail::text(asset), parent.id, detail::text(name),
                                                    reinterpret_cast<const AetherTransform*>(at), &Text::take, &why)};
        if (!made.id) warn(why.view());
        return made;
    }

    // Models that will be needed, "models/oak.glb": all are asked for at once and read side by side, and nothing waits. instantiate
    // then finds them there, or waits for what is left of its own; without this it reads one after the other. Returns how many are
    // there or on their way. One that cannot be, such as a file that is missing, does not stop the others: why[i] is then not ok()
    // and says why, or without `why` the log does. What is wrong inside a file shows when it is read: instantiate says so.
    std::size_t prefetch(std::span<const std::string_view> models, std::span<Text> why = {}) {
        std::size_t coming = 0;
        for (std::size_t i = 0; i < models.size(); ++i) {
            Text said;
            said.ok_ = detail::host->prefetch(detail::host->engine, detail::text(models[i]), &Text::take, &said) != 0;
            if (said.ok()) ++coming;
            else if (i >= why.size()) warn(said.view());
            if (i < why.size()) why[i] = std::move(said);
        }
        return coming;
    }

    // Scripts by others: see Author. `who`: of a player NetEvent::who, of an AI any word of the game's. `name` is what the
    // player calls themselves: the engine shows it from the next load on, behind the beginning of `who`.
    Author author(std::string_view who, std::string_view name = {}) { return Author(who, name); }
    template <class F>
    void on_author(F f) {
        author_ = own<void(const AuthorMessage&)>(std::move(f));
    }
    // A script file of the project that every author may import, with what it imports. Compiled by the engine, so not in a
    // shipped game: hand the JavaScript over with Author::file there.
    Text release(std::string_view path) {
        Text out;
        out.ok_ = detail::host->author_release(detail::host->engine, detail::text(path), &Text::take, &out) != 0;
        return out;
    }
    // What authors' scripts may do in a tick, in steps of about 2 us: one author (1000 at first), all together (2500).
    void author_budget(std::uint32_t each, std::uint32_t all) { detail::host->author_budget(detail::host->engine, each, all); }

    // To the on_message of an entity's script.
    void emit(Entity to, std::string_view name, Value value = Value()) {
        detail::host->emit(detail::host->engine, to.id, detail::text(name), value.raw());
    }

    // The engine's side of the above.
    void fill(AetherModule& m) {
        m.game = this;
        m.release = [](void* g) { delete static_cast<Game*>(g); };
        m.tick = [](void* g, float dt) {
            Game& game = *static_cast<Game*>(g);
            if (game.tick_ && !game.tick_resting_) game.guard(game.tick_resting_, "on_tick", [&] { game.tick_(dt); });
        };
        m.ui = [](void* g, const AetherUiEvent* e) {
            Game& game = *static_cast<Game*>(g);
            if (!game.ui_ || game.ui_resting_) return;
            const UiEvent event{detail::view(e->kind), detail::view(e->name), detail::view(e->value_text), e->value_number, {e->entity}, Value(e->all)};
            game.guard(game.ui_resting_, "on_ui", [&] { game.ui_(event); });
        };
        m.call = [](void* g, AetherText name, const AetherValue* args, AetherOut* out) -> int {
            Game& game = *static_cast<Game*>(g);
            for (detail::Function* f = game.functions_; f; f = f->next) {
                if (detail::view(name) != f->name) continue;
                if (!f->resting && game.guard(f->resting, f->name, [&] { f->call(Value(args), out); }, f->why, sizeof f->why)) return 1;
                Out(out).string(f->why);
                return -1;
            }
            return 0;
        };
        m.view = [](void* g, AetherOut* out) -> int {
            Game& game = *static_cast<Game*>(g);
            if (!game.view_ || game.view_resting_) return 0;
            return game.guard(game.view_resting_, "view", [&] { game.view_(Out(out)); }) ? 1 : 0;
        };
        m.net = [](void* g, const AetherNetEvent* e) {
            Game& game = *static_cast<Game*>(g);
            if (!game.net_ || game.net_resting_) return;
            const NetEvent event{static_cast<NetEvent::Type>(e->type), e->peer, detail::view(e->name), detail::view(e->reason),
                                 {reinterpret_cast<const std::uint8_t*>(e->data.data), e->data.size}, e->bytes != 0,
                                 detail::view(e->who), detail::view(e->table)};
            game.guard(game.net_resting_, "on_net", [&] { game.net_(event); });
        };
        m.restored = [](void* g) {
            Game& game = *static_cast<Game*>(g);
            bool resting = false;
            if (game.restored_) game.guard(resting, "on_restore", [&] { game.restored_(); });
        };
        m.author = [](void* g, const AetherAuthorMessage* a) {
            Game& game = *static_cast<Game*>(g);
            if (!game.author_ || game.author_resting_) return;
            const AuthorMessage message{detail::view(a->author), detail::view(a->name), {a->entity}, Value(a->data)};
            game.guard(game.author_resting_, "on_author", [&] { game.author_(message); });
        };
        m.names = [](void* g, AetherOut* out) {
            for (detail::Function* f = static_cast<Game*>(g)->functions_; f; f = f->next) Out(out).string(f->name);
        };
    }

private:
    // An exception that leaves the game's code is reported, and that function rests until the code changes.
    template <class F>
    bool guard(bool& resting, const char* what, F&& f, char* why = nullptr, std::size_t room = 0) {
#if defined(__cpp_exceptions)
        try {
            f();
            return true;
        } catch (const std::exception& e) {
            report(what, e.what());
            if (why) std::snprintf(why, room, "%s", e.what());
        } catch (...) {
            report(what, "something that is no std::exception");
            if (why) std::snprintf(why, room, "something that is no std::exception");
        }
        resting = true;
        return false;
#else
        f();
        return true;
#endif
    }
    void report(const char* what, const char* why) {
        char message[512];
        std::snprintf(message, sizeof message, "%s threw: %s. It rests until the code is changed.", what, why);
        error(message);
    }
    detail::Call<void(float)> tick_;
    detail::Call<void(const UiEvent&)> ui_;
    detail::Call<void(Out)> view_;
    detail::Call<void(const NetEvent&)> net_;
    detail::Call<void()> restored_;
    detail::Call<void(const AuthorMessage&)> author_;
    detail::Function* functions_ = nullptr;
    // What the registration made, to be freed at its release: also what a later on_tick or fn has put aside, which may
    // still be running as it is put aside.
    detail::Owned* owned_ = nullptr;
    template <class Signature, class F>
    detail::Call<Signature> own(F f) {
        const auto made = detail::Call<Signature>::of(std::move(f));
        owned_ = new detail::Owned{made.self, [](void* s) { delete static_cast<F*>(s); }, owned_};
        return made;
    }

public:
    Game() = default;
    Game(const Game&) = delete;
    Game& operator=(const Game&) = delete;
    ~Game() {
        while (detail::Owned* o = owned_) {
            owned_ = o->next;
            o->drop(o->self);
            delete o;
        }
        while (detail::Function* f = functions_) {
            functions_ = f->next;
            delete f;
        }
    }

private:
    bool tick_resting_ = false, ui_resting_ = false, view_resting_ = false, net_resting_ = false, author_resting_ = false;
};

inline Text Author::load(Entity on, std::string_view javascript) {
    Text out;
    out.ok_ = detail::host->author_load(detail::host->engine, me(), {name_.text, name_.size}, on.id, detail::text(javascript), &Text::take, &out) != 0;
    return out;
}
inline Text Author::file(std::string_view name, std::string_view javascript) {
    Text out;
    out.ok_ = detail::host->author_file(detail::host->engine, me(), detail::text(name), detail::text(javascript), &Text::take, &out) != 0;
    return out;
}

}  // namespace aether

// The body is where the game registers itself. Once in a game.
#define AETHER_GAME(game)                                                                  \
    static void aether_register(::aether::Game& game);                                     \
    AETHER_EXPORT std::uint32_t aether_game_abi() { return AETHER_GAME_ABI; }              \
    AETHER_EXPORT int aether_game_load(const AetherHost* host, AetherModule* out) {        \
        if (host->abi != AETHER_GAME_ABI) return 0;                                        \
        ::aether::detail::host = host;                                                     \
        auto* made = new ::aether::Game;                                                   \
        made->fill(*out);                                                                  \
        try {                                                                              \
            aether_register(*made);                                                        \
        } catch (const std::exception& e) {                                                \
            ::aether::error(e.what());                                                     \
            return 0;                                                                      \
        } catch (...) {                                                                    \
            return 0;                                                                      \
        }                                                                                  \
        return 1;                                                                          \
    }                                                                                      \
    static void aether_register(::aether::Game& game)
