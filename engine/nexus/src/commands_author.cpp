// Scripts by others than the game's makers, locked in: see author_system.h.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <tuple>
#include <unordered_map>

#include "aether/platform/files.h"
#include "aether/platform/process.h"
#include "aether/ui/ui.h"
#include "author_system.h"
#include "input_system.h"
#include "net_system.h"

namespace aether::nexus {

using scene::ComponentType;

namespace {

constexpr std::size_t kMemory = std::size_t{8} << 20;                          // of one author
constexpr std::size_t kSource = std::size_t{64} << 10, kSources = std::size_t{256} << 10;  // bytes of a file, of an author's files
constexpr std::size_t kAuthors = 64, kScripts = 16, kFiles = 32;
constexpr std::size_t kMailed = 50, kWaiting = 200;                            // messages to an author's scripts: in a tick, in all
constexpr std::size_t kSentWaiting = 100, kHanded = 50;                        // and from them: kept, given to the game in a tick
constexpr std::size_t kEvents = 50;                                            // on their screens
constexpr std::size_t kName = 64, kData = 4096;                                // bytes of a name; of a message as JSON
constexpr std::size_t kAsked = 800;                                            // between two turns
constexpr std::uint64_t kLoadSteps = 5'000, kHandlerSteps = 5'000;
constexpr double kTurnMs = 20, kLoadMs = 50;                                   // of processor time
// What the steps do not see is owed: over the first of these an author waits, over the second all do.
constexpr double kSaveMs = 320;                                                 // for reading what all keep, once: what one leaves is for the rest
constexpr double kMsPerStep = 0.004, kOwed = 4, kAllOwed = 8, kForgotten = 1, kAllForgotten = 2.5;
constexpr double kAllLoadsMs = 1'000;                                           // reading scripts is owed apart: over kLoadMs by an author, over this by all
constexpr float kFar = 10'000, kSmall = 0.001f, kLarge = 100;                   // of a Transform, and of where that puts things
constexpr std::size_t kMoved = 4'096;                                          // entities in a tick, with what is below them
constexpr std::size_t kBodies = 32;                                            // that physics moves, below an author's entities: a heap costs the square
constexpr std::size_t kElements = 200, kText = 8192;                           // of a screen
constexpr double kLargestFont = 64;
constexpr int kLines = 10;                                                     // in the log, a second
constexpr std::string_view kByHost = "switched off by the host";
constexpr std::string_view kByGuard = "off until the game is started anew, because it crashed";
constexpr std::string_view kLateLoad = "took more than 50 ms of processor time to read; the author's scripts are off until the game loads one again";
constexpr std::string_view kTooLarge = "needed more than the 8 MB of memory that all scripts of an author have together; they are off until the game loads one again";
constexpr std::string_view kTooDeep = "called functions within functions more deeply than there is room for (without an end?); the author's scripts are off until the game loads one again";
// In a replay the record says whom the clock ended. This is for a record that somebody has altered: what took less than 50 ms
// in the run takes less than this on any computer.
constexpr double kReplayMs = 2'000;
constexpr std::size_t kReplayMemory = std::size_t{12} << 20;                   // likewise: another computer counts the same things a little differently
constexpr std::size_t kStack = std::size_t{256} << 10, kReplayStack = std::size_t{1} << 20;  // likewise: a call takes more of it in one build than in another
constexpr std::size_t kEvent = std::size_t{64} << 10;                          // bytes of one on a screen, in a saved game

// Why somebody was ended: in a record, and for people. `late` is what the clock says.
using Ended = script::Runtime::Ended;
const char* word_for(Ended why) { return why == Ended::by_memory ? "memory" : why == Ended::by_depth ? "depth" : "time"; }
Ended ended_for(std::string_view word) { return word == "memory" ? Ended::by_memory : word == "depth" ? Ended::by_depth : Ended::by_clock; }
std::string off_for(Ended why, std::string_view late) { return std::string(why == Ended::by_memory ? kTooLarge : why == Ended::by_depth ? kTooDeep : late); }

// Processor time of this thread since then. Windows counts it in steps of about 16 ms, so never more than has passed.
struct Spent {
    std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now();
    std::chrono::nanoseconds used = platform::thread_processor_time();
    double ms() const {
        const std::chrono::duration<double, std::milli> passed = std::chrono::steady_clock::now() - at, ours = platform::thread_processor_time() - used;
        return std::min(passed, ours).count();
    }
};

// One character of UTF-8 from `at`, which moves on; nothing if it is none.
std::optional<char32_t> character(std::string_view text, std::size_t& at) {
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
    const unsigned char first = byte(at);
    const std::size_t length = first < 0x80 ? 1 : first >> 5 == 6 ? 2 : first >> 4 == 14 ? 3 : first >> 3 == 30 ? 4 : 0;
    if (length == 0 || at + length > text.size()) return ++at, std::nullopt;
    char32_t out = length == 1 ? first : first & (0x7fu >> length);
    for (std::size_t i = 1; i < length; ++i) {
        if (byte(at + i) >> 6 != 2) return ++at, std::nullopt;
        out = out << 6 | (byte(at + i) & 0x3f);
    }
    constexpr char32_t kLeast[]{0, 0, 0x80, 0x800, 0x10000};
    at += length;
    if (out < kLeast[length] || out > 0x10ffff || (out >= 0xd800 && out < 0xe000)) return std::nullopt;
    return out;
}
// Ends a line, moves the cursor, turns the direction of writing, is not seen, is a space other than the usual one, or has no
// look of its own that everybody knows: it could make a text look like another.
bool deceives(char32_t c) {
    constexpr std::pair<char32_t, char32_t> kThese[]{
        {0, 0x1f},         {0x7f, 0xa0},      {0xad, 0xad},     {0x34f, 0x34f},   {0x61c, 0x61c},   {0x115f, 0x1160}, {0x1680, 0x1680},   {0x17b4, 0x17b5},
        {0x180b, 0x180f},  {0x2000, 0x200f},  {0x2028, 0x202f}, {0x205f, 0x206f}, {0x2800, 0x2800}, {0x3000, 0x3000}, {0x3164, 0x3164},   {0xe000, 0xf8ff},
        {0xfe00, 0xfe0f},  {0xfeff, 0xfeff},  {0xffa0, 0xffa0}, {0xfff0, 0xffff}, {0x13430, 0x1345f}, {0x1bca0, 0x1bca3}, {0x1d159, 0x1d159}, {0x1d173, 0x1d17a},
        {0xe0000, 0x10ffff}};
    return std::ranges::any_of(kThese, [&](const auto& range) { return c >= range.first && c <= range.second; });
}
// Is written over the one before it.
bool rides(char32_t c) {
    return (c >= 0x300 && c <= 0x36f) || (c >= 0x483 && c <= 0x489) || (c >= 0x1ab0 && c <= 0x1aff) || (c >= 0x1dc0 && c <= 0x1dff) || (c >= 0x20d0 && c <= 0x20ff) ||
           (c >= 0x302a && c <= 0x302f) || c == 0x3099 || c == 0x309a || (c >= 0xfe20 && c <= 0xfe2f);
}
bool fit_name(std::string_view name) {
    if (name.empty() || name.size() > kName || name.front() == ' ' || name.back() == ' ') return false;
    int riding = 2;  // so that none is first
    for (std::size_t at = 0; at < name.size();) {
        const auto c = character(name, at);
        if (!c || deceives(*c)) return false;
        riding = rides(*c) ? riding + 1 : *c == ' ' ? 2 : 0;
        if (riding > 2) return false;
    }
    return true;
}
// For a line of the log.
std::string plain(std::string_view text) {
    std::string out;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t from = at;
        const auto c = character(text, at);
        if (c && !deceives(*c)) out += text.substr(from, at - from);
        else if (!out.ends_with(' ')) out += ' ';
    }
    return out;
}
bool fit_file(std::string_view name) {
    if (name.empty() || name.size() > kName || name.front() == '/' || name.back() == '/' || name.contains("..") || name.contains("//") || name.starts_with("script-")) return false;
    return name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-./") == std::string_view::npos;
}

const std::string& text_in(const Json& what, std::string_view key) {
    static const std::string kNone;
    const Json* v = what.find(key);
    return v && v->as_string() ? *v->as_string() : kNone;
}
std::uint64_t count_in(const Json& what, std::string_view key) {
    const Json* v = what.find(key);
    return v ? v->as_uint().value_or(0) : 0;
}
EntityId entity_in(const Json& what) { return EntityId{count_in(what, "entity")}; }

// A tree of ui() within what an author may show. The rest is seen to by ui::parse.
std::string tidy(Json& node, std::size_t& elements, std::size_t& text, int depth = 0) {
    if (!node.as_object() || depth > 40) return {};
    if (++elements > kElements) return std::format("ui(): more than {} elements", kElements);
    if (const Json* kind = node.find("kind"); kind && kind->as_string() && *kind->as_string() == "image") return "ui(): an image is not for an author's script";
    for (const char* key : {"modal", "autofocus", "secret", "src", "drag", "drop"})
        if (node.find(key)) return std::format("ui(): `{}` is not for an author's script", key);
    for (const char* key : {"text", "placeholder", "name"})
        if (const Json* v = node.find(key); v && v->as_string()) text += v->as_string()->size();
    if (text > kText) return std::format("ui(): more than {} bytes of text", kText);
    if (const Json* style = node.find("style"); style && style->as_object()) {
        if (style->find("font")) return "ui(): `font` is not for an author's script";
        if (const Json* size = style->find("fontSize"); size && size->as_number().value_or(0) > kLargestFont) {
            Json smaller = *style;
            smaller.set("fontSize", kLargestFont);
            node.set("style", std::move(smaller));
        }
    }
    if (const Json* children = node.find("children"); children && children->as_array()) {
        Json::Array inside = *children->as_array();
        for (Json& child : inside)
            if (std::string wrong = tidy(child, elements, text, depth + 1); !wrong.empty()) return wrong;
        node.set("children", Json(std::move(inside)));
    }
    return {};
}

// What an author's script may change of a component, by the names of the fields; none: it does not see the component at all,
// or only looks at it.
bool hidden(ComponentType type) { return type == ComponentType::camera || type == ComponentType::script || type == ComponentType::audio_listener; }
bool may_write(ComponentType type, std::string_view field) {
    switch (type) {
        case ComponentType::transform: return true;
        case ComponentType::mesh_renderer: return field == "visible";
        case ComponentType::point_light:
        case ComponentType::spot_light: return field == "color" || field == "lumens";
        case ComponentType::rect_light: return field == "color" || field == "nits";
        default: return false;
    }
}

}  // namespace

// What one author's scripts reach: their own entity as the runtime names it, and what is below.
struct AuthorSystem::Author final : script::Host {
    Author(AuthorSystem& system, std::string id) : system_(system), name(std::move(id)), shown_as(name) {}

    AuthorSystem& system_;
    const std::string name;  // who it is: a player's `who`, and everything is kept under it
    std::string called;      // what they call themselves, which proves nothing: only ever shown, behind the beginning of who it is
    std::string shown_as;
    void call(const std::string& given) {
        called = given;
        // First what they did not choose: behind the name it could be imitated by one, or pushed out of the picture. Twelve
        // characters of a player's `who`, because a key that begins like another's by six is found in half a minute.
        std::string sign;
        const bool key = name.size() == 32 && name.find_first_not_of("0123456789abcdef") == std::string::npos;
        std::size_t at = 0;
        for (int i = 0; i < 12 && at < name.size(); ++i) {
            const std::size_t from = at;
            static_cast<void>(character(name, at));
            if (key && i > 0 && i % 4 == 0) sign += ' ';
            sign += name.substr(from, at - from);
        }
        shown_as = called.empty() ? name : sign + " " + called;
        for (auto& [on, text] : shown) text.clear();  // their screens are written anew, with it
    }
    Files files;
    std::map<EntityId, Script> scripts;
    std::unique_ptr<script::Runtime> runtime;
    std::optional<std::array<float, 4>> area;
    std::deque<Mail> mail;
    std::deque<std::pair<EntityId, Json>> events;
    std::deque<script::Runtime::Sent> sent;
    bool off = false;     // by the host
    std::string late;     // why the clock has switched it off; empty: it has not
    EntityId next{};      // of the scripts, who had no turn
    double spent = 0, ms = 0;  // of processor time: in this tick, and a tick as a rule
    std::uint64_t errors = 0;
    std::string unsaved;       // why the state of a script is not in saved games
    Json kept;                 // what the last saved game has of them, without the scripts that are others now; null: nothing
    bool whole = false;        // `kept` was not cut
    std::map<EntityId, std::string> shown;

    bool runs() const { return !off && late.empty() && !scripts.empty(); }

    // ---- what is written in a turn, until it is over
    std::map<std::pair<EntityId, ComponentType>, scene::ComponentValue> written;
    std::vector<std::pair<EntityId, ComponentType>> order;
    std::unordered_map<std::uint64_t, bool> near;  // whether an entity is `near_to` or below it: no parent changes in a turn
    EntityId near_to{};
    void clear() {
        written.clear();
        order.clear();
        near.clear();
        near_to = {};
    }

    const World& world() const { return *system_.engine_.sim.world; }
    EntityId own() const { return runtime ? runtime->acting() : EntityId{}; }
    bool reaches(EntityId id) {
        const EntityId from = own();
        if (from.value == 0 || id.value == 0) return false;
        if (!(from == near_to)) near.clear(), near_to = from;
        const auto [known, fresh] = near.try_emplace(id.value, false);
        if (fresh && world().alive(id)) {
            EntityId at = id;
            for (std::size_t depth = 0; at.value != 0 && !(at == from) && depth <= scene::kMaxHierarchyDepth; ++depth) at = world().parent(at);
            known->second = at == from;
        }
        return known->second;
    }

    // A path from its own entity; "." is that.
    std::optional<EntityId> find(std::string_view reference) override {
        const EntityId from = own();
        if (from.value == 0 || reference.empty() || reference.starts_with('/')) return std::nullopt;
        if (reference == ".") return from;
        if (const auto path = world().path(from))
            if (const auto id = world().resolve(*path + "/" + std::string(reference)); id && reaches(*id)) return *id;
        const auto id = parse_entity_id(reference);
        return id && reaches(*id) ? id : std::nullopt;
    }
    bool alive(EntityId id) override { return reaches(id); }
    std::string describe(EntityId id) override {
        if (!reaches(id)) return to_string(id);
        const std::string from = world().path(own()).value_or(""), path = world().path(id).value_or("");
        return path.size() > from.size() + 1 ? path.substr(from.size() + 1) : ".";
    }
    bool has(EntityId id, ComponentType type) override { return !hidden(type) && reaches(id) && world().component(id, type).has_value(); }
    std::optional<scene::FieldValue> read(EntityId id, ComponentType type, std::size_t field) override {
        if (hidden(type) || !reaches(id)) return std::nullopt;
        const scene::FieldSchema& f = scene::schema_of(type).fields[field];
        const auto changed = written.find({id, type});
        const auto value = changed != written.end() ? std::optional(changed->second) : world().component(id, type);
        if (!value) return std::nullopt;
        // The names of the project's files are not an author's to know.
        if (f.type == scene::FieldType::asset || f.type == scene::FieldType::json || f.type == scene::FieldType::list) return scene::FieldValue(std::string());
        return f.get(*value);
    }
    Result<void> write(EntityId id, ComponentType type, std::size_t field, const scene::FieldValue& given) override {
        const scene::ComponentSchema& schema = scene::schema_of(type);
        const scene::FieldSchema& f = schema.fields[field];
        if (hidden(type) || !reaches(id)) return fail(ErrorCode::not_found, std::format("{} has no {}", describe(id), schema.name));
        if (!may_write(type, f.name)) return fail(ErrorCode::permission_denied, std::format("{}.{} is not for an author's script to change", schema.name, f.name));
        auto at = written.find({id, type});
        std::optional<scene::ComponentValue> value = at != written.end() ? std::optional(at->second) : world().component(id, type);
        if (!value) return fail(ErrorCode::not_found, std::format("{} has no {}", describe(id), schema.name));
        f.set(*value, given);
        if (const auto* t = std::get_if<scene::Transform>(&*value)) {
            for (const float v : {t->position.x, t->position.y, t->position.z})
                if (!(std::abs(v) <= kFar)) return fail(ErrorCode::invalid_value, std::format("a position is within {} m", kFar));
            for (const float v : {t->scale.x, t->scale.y, t->scale.z})
                if (!(std::abs(v) >= kSmall && std::abs(v) <= kLarge)) return fail(ErrorCode::invalid_value, std::format("a scale is {} to {}", kSmall, kLarge));
        }
        Errors wrong;
        scene::validate_component(*value, schema.name, wrong);
        if (!wrong.empty()) return fail(std::move(wrong));
        if (at == written.end()) {
            order.emplace_back(id, type);
            written.emplace(std::pair(id, type), std::move(*value));
        } else {
            at->second = std::move(*value);
        }
        return {};
    }
    std::optional<script::Action> action(std::string_view) override { return std::nullopt; }
    Result<Json> call(std::string_view, const Json&) override { return fail(ErrorCode::permission_denied, "an author's script has no commands"); }

    // The name first, on one line, so that nobody takes it for the engine's; and not too many.
    Clock::time_point second{};
    int lines = 0;
    void log(LogLevel level, std::string_view message) override {
        const auto now = Clock::now();
        if (now - second >= std::chrono::seconds(1)) second = now, lines = 0;
        if (++lines > kLines + 1) return;
        std::string text = plain(message);
        // The file that the game handed over has no name of its own.
        for (std::size_t at = 0; (at = text.find("script-", at)) != std::string::npos;) {
            const std::size_t end = text.find(".js", at);
            if (end == at + 23) text.replace(at, 26, "script.js");
            at += 7;
        }
        system_.engine_.logger.log(level, "author", lines > kLines ? std::format("{}: more than {} lines in one second; the rest are left out", shown_as, kLines)
                                                                   : std::format("{}: {}", shown_as, text));
    }
};

AuthorSystem::AuthorSystem(Engine::Impl& engine) : engine_(engine), each_(engine.options.author_steps), all_(engine.options.authors_steps) {}
AuthorSystem::~AuthorSystem() = default;

double AuthorSystem::seconds() const { return static_cast<double>(engine_.sim.tick - engine_.sim.still) / engine_.options.tick_hz; }
bool AuthorSystem::replaying() const { return engine_.input->replaying_authors(); }

// ---- the host's switch

namespace {
std::filesystem::path off_file(const Engine::Impl& engine) { return data_directory(engine.options) / ".aether" / "authors_off.json"; }
}  // namespace

void AuthorSystem::read_off() {
    if (std::exchange(off_read_, true)) return;
    std::error_code error;
    if (!std::filesystem::exists(off_file(engine_), error) && !error) return;
    const auto text = platform::read_file(off_file(engine_), std::size_t{16} << 20);
    const auto list = text ? parse_json(*text) : Result<Json>(fail(text.error()));
    if (list && list->as_array() && std::ranges::all_of(*list->as_array(), [](const Json& one) { return one.as_string() != nullptr; })) {
        for (const Json& one : *list->as_array()) off_.insert(*one.as_string());
        return;
    }
    // Whom the host had switched off is not known: then nobody runs until it is said again.
    off_broken_ = true;
    engine_.logger.log(LogLevel::error, "author", "the list of authors who are switched off (.aether/authors_off.json) cannot be read: all are off until author.off says otherwise");
}

void AuthorSystem::write_off() {
    Json list = Json::make_array();
    for (const std::string& name : off_) list.push(name);
    std::error_code error;
    std::filesystem::create_directories(off_file(engine_).parent_path(), error);
    if (auto done = platform::write_file_atomic(off_file(engine_), write_json(list)); !done)
        engine_.logger.log(LogLevel::error, "author", "who is switched off could not be kept: " + done.error().front().message);
}

// Whether the host has switched off one who has no seat: what was said in this run, or else the list and the start. Where the
// run goes on by it, the record takes that down: another computer has another list.
bool AuthorSystem::shut(const std::string& name, bool matters) {
    if (const auto said = said_off_.find(name); said != said_off_.end()) return said->second;
    if (replaying()) {
        if (asked_.empty() && !engine_.input->authors_to_come().empty()) look_up(engine_.input->authors_to_come().begin()->first);
        const auto said_so = std::ranges::find_if(due_, [&](const Json& one) { return one.find("listed") && text_in(one, "author") == name; });
        if (said_so == due_.end()) return false;
        if (said_so->find("guard")) shut_.insert(name);
        return true;
    }
    read_off();
    const bool host = off_.contains(name) || off_broken_ || engine_.options.authors_off;
    if (!host && !engine_.options.authors_shut) return false;
    if (matters && engine_.sim.world) {
        said_off_[name] = true;
        Json entry(Json::Object{{"do", "off"}, {"author", name}, {"off", true}, {"listed", true}});
        if (!host) shut_.insert(name), entry.set("guard", true), guard_left_out(engine_);
        asked_.push_back(std::move(entry));
    }
    return true;
}

AuthorSystem::Author& AuthorSystem::author(const std::string& name) {
    auto& slot = authors_[name];
    if (slot) return *slot;
    slot = std::make_unique<Author>(*this, name);
    slot->off = shut(name, true);
    return *slot;
}

// One without a script, a file or an area needs no seat: names are easily made. Who is off stays off without one.
void AuthorSystem::free_seats() {
    std::erase_if(authors_, [](const auto& one) { return one.second->scripts.empty() && one.second->files.empty() && !one.second->area; });
}

// ---- what is asked

bool is_author_entry(const Json& entry) {
    if (!entry.as_object()) return false;
    const std::string& what = text_in(entry, "do");
    if (what == "release" || what == "budget") return true;
    constexpr std::string_view kKnown[]{"load", "file", "unload", "send", "area", "off", "held", "late"};
    return std::ranges::contains(kKnown, std::string_view(what)) && fit_name(text_in(entry, "author"));
}

Result<void> AuthorSystem::ask(Json what) {
    if (!engine_.sim.world) return fail(ErrorCode::conflict, "the game is not running: sim.play or sim.step starts a run");
    if (!is_author_entry(what)) return fail(ErrorCode::invalid_value, std::format("an author's name is 1 to {} bytes of plain text, without line breaks or hidden characters", kName), "author");
    if (!replaying()) {
        if (asked_.size() >= kAsked) return fail(ErrorCode::limit_exceeded, std::format("more than {} calls about authors in one tick", kAsked));
        Result<void> done = apply(what);
        if (!done) {
            const Error& wrong = done.error().front();
            what.set("error", Json(Json::Object{{"code", to_string(wrong.code)}, {"message", wrong.message}, {"path", wrong.path}}));
        }
        if (const Ended ended = std::exchange(ended_, Ended::no); ended != Ended::no) what.set("late", word_for(ended));
        if (std::exchange(early_, false)) what.set("early", true);
        asked_.push_back(std::move(what));
        return done;
    }
    // Everything up to this call was asked before it, so it is done before it.
    if (asked_.empty() && !engine_.input->authors_to_come().empty()) look_up(engine_.input->authors_to_come().begin()->first);
    const auto same = std::ranges::find_if(due_, [&](const Json& one) {
        return std::ranges::all_of(*what.as_object(), [&](const auto& member) {
            const Json* there = one.find(member.first);
            return there && write_json(*there) == write_json(member.second);
        });
    });
    if (same == due_.end()) return fail(ErrorCode::conflict, "this is a replay, and its record has no such call here");
    for (std::size_t left = static_cast<std::size_t>(same - due_.begin()) + 1; left > 0; --left) {
        const Json one = std::move(due_.front());
        due_.pop_front();
        const Json* error = one.find("error");
        repeat(one);
        if (left > 1 || !error) continue;
        // Word for word what the caller got then: a script may count its letters.
        Error same_again{.code = ErrorCode::conflict, .message = text_in(*error, "message"), .path = text_in(*error, "path")};
        for (const ErrorCode code : {ErrorCode::invalid_value, ErrorCode::not_found, ErrorCode::permission_denied, ErrorCode::limit_exceeded, ErrorCode::internal})
            if (text_in(*error, "code") == to_string(code)) same_again.code = code;
        return fail(std::move(same_again));
    }
    return {};
}

void AuthorSystem::repeat(const Json& what) {
    const bool wrong = what.find("error") != nullptr;
    // A file that was not there: that it is now changes nothing. And who could not be switched on then is not now.
    if (wrong && (text_in(what, "do") == "release" || text_in(what, "do") == "off")) return;
    if (what.find("early")) return;                         // it did not begin
    if (!what.find("late")) return static_cast<void>(apply(what));
    Author& a = author(text_in(what, "author"));
    ++a.errors;
    stop(a);
    a.late = off_for(ended_for(text_in(what, "late")), kLateLoad);
}

// Of a replay: what its record has up to that tick, for the next turn and for the new record.
void AuthorSystem::look_up(std::uint64_t tick) {
    due_tick_ = tick;
    for (Json& one : engine_.input->take_authors(tick)) {
        asked_.push_back(one);
        due_.push_back(std::move(one));
    }
}

Result<void> AuthorSystem::apply(const Json& what) {
    const std::string& kind = text_in(what, "do");
    if (kind == "budget") {
        each_ = std::clamp<std::uint64_t>(count_in(what, "each"), 1'000, 10'000);
        all_ = std::clamp<std::uint64_t>(count_in(what, "all"), each_, 15'000);
        return {};
    }
    if (kind == "release") {
        const std::string& path = text_in(what, "path");
        auto modules = script_modules(engine_, path);
        if (!modules) return fail(std::move(modules.error()));
        released_[path] = std::move(*modules);
        return {};
    }
    const std::string& name = text_in(what, "author");
    const auto there = authors_.find(name);
    if (kind == "off") {
        const Json* given = what.find("off");
        const bool off = !given || given->as_bool().value_or(true);
        // Also not by a game that goes through its own list as it starts: the crash would be back.
        if (!off && !replaying() && engine_.options.authors_shut) {
            engine_.logger.log(LogLevel::warn, "author", std::format("{} stays off: {}", name, kByGuard));
            return fail(ErrorCode::conflict, std::string(kByGuard), "off");
        }
        said_off_[name] = off;
        if (what.find("listed") && there != authors_.end() && there->second->off) return {};  // since it has a seat
        shut_.erase(name);
        if (what.find("guard")) shut_.insert(name);
        if (there != authors_.end()) {
            if (off) stop(*there->second);
            else there->second->late.clear();
            there->second->off = off;
        }
        // Of a replay the host's own list knows nothing.
        if (!replaying()) {
            read_off();
            if (off ? off_.insert(name).second : off_.erase(name) != 0) write_off();
        }
        return {};
    }
    if (kind == "load" && !replaying())
        if (std::string wait = too_early(name); !wait.empty()) return early_ = true, fail(ErrorCode::limit_exceeded, std::move(wait), "author");
    if (there == authors_.end()) {
        const Json* given = what.find("area");
        if (kind == "send" || (kind == "unload" && entity_in(what).value != 0)) return fail(ErrorCode::not_found, "no script of this author is on this entity", "entity");
        if (kind == "unload" || (kind == "area" && (!given || given->is_null()))) return {};
        if (authors_.size() >= kAuthors) free_seats();
        if (authors_.size() >= kAuthors) return fail(ErrorCode::limit_exceeded, std::format("a run has at most {} authors", kAuthors), "author");
    }
    Author& a = author(name);
    if (kind == "load") {
        // They run where the game is decided, and nowhere else.
        if (engine_.net->guest()) return fail(ErrorCode::permission_denied, "authors' scripts run on the host only");
        if (what.find("name")) {
            if (!fit_name(text_in(what, "name"))) return fail(ErrorCode::invalid_value, std::format("a name to show is 1 to {} bytes of plain text, without line breaks or hidden characters", kName), "name");
        }
        const std::string before = a.called;
        if (what.find("name")) a.call(text_in(what, "name"));
        auto done = put(a, entity_in(what), text_in(what, "source"));
        if (!done) a.call(before);
        return done;
    }
    if (kind == "file") {
        const std::string &file = text_in(what, "name"), &source = text_in(what, "source");
        if (!fit_file(file)) return fail(ErrorCode::invalid_value, std::format("a file's name is 1 to {} letters, digits and _ - . /", kName), "name");
        if (source.size() > kSource) return fail(ErrorCode::limit_exceeded, std::format("a file of an author has at most {} KB", kSource >> 10), "source");
        if (const auto now = a.files.find(file); now != a.files.end() && *now->second == source) return {};
        // What runs with an older one keeps it, and a saved game has them all.
        std::set<const std::string*> all;
        for (const auto& [other, text] : a.files)
            if (other != file) all.insert(text.get());
        for (const auto& [on, script] : a.scripts)
            if (script.with)
                for (const auto& [other, text] : *script.with) all.insert(text.get());
        std::size_t bytes = source.size();
        for (const std::string* text : all) bytes += text->size();
        if (bytes > kSources || (!a.files.contains(file) && a.files.size() >= kFiles))
            return fail(ErrorCode::limit_exceeded, std::format("an author's files are at most {}, with {} KB together, also those that a running script was loaded with", kFiles,
                                                               kSources >> 10), "source");
        a.files[file] = std::make_shared<const std::string>(source);
        return {};
    }
    if (kind == "unload") {
        if (const EntityId on = entity_in(what); on.value != 0) {
            if (!a.scripts.contains(on)) return fail(ErrorCode::not_found, "no script of this author is on this entity", "entity");
            end(a, on);
        } else {
            stop(a);
            a.scripts.clear();
            a.files.clear();
        }
        return {};
    }
    if (kind == "send") {
        const EntityId to = entity_in(what);
        const Json* data = what.find("data");
        const std::string& word = text_in(what, "name");
        if (!a.scripts.contains(to)) return fail(ErrorCode::not_found, "no script of this author is on this entity", "entity");
        if (word.empty() || word.size() > kName) return fail(ErrorCode::invalid_value, std::format("a message's name has 1 to {} bytes", kName), "name");
        if (data && write_json(*data).size() > kData) return fail(ErrorCode::limit_exceeded, std::format("a message carries at most {} bytes of JSON", kData), "data");
        if (!a.runs()) return fail(ErrorCode::conflict, "this author's scripts are off");
        if (a.mail.size() >= kWaiting) return fail(ErrorCode::limit_exceeded, std::format("{} messages wait for this author's scripts already", kWaiting));
        a.mail.push_back({to, word, data ? *data : Json()});
        return {};
    }
    if (kind == "area") {
        const Json* given = what.find("area");
        if (!given || given->is_null()) {
            a.area.reset();
            for (const auto& [on, tree] : std::exchange(a.shown, {})) (void)show_author(engine_, on, a.shown_as, Json());
            return {};
        }
        std::array<float, 4> area{};
        const Json::Array* list = given->as_array();
        bool good = list && list->size() == 4;
        for (std::size_t i = 0; good && i < 4; ++i) {
            const double v = (*list)[i].as_number().value_or(-1);
            good = v >= 0 && v <= 1;
            area[i] = static_cast<float>(v);
        }
        if (!good) return fail(ErrorCode::invalid_value, "an area is [x, y, width, height] of the picture, each 0 to 1", "area");
        a.area = area;
        a.shown.clear();
        return {};
    }
    return fail(ErrorCode::invalid_value, "not something that can be asked of an author's scripts", "do");
}

// Reading a script takes time that no step counts, and what asks for it is the game: it hears when it may again.
std::string AuthorSystem::too_early(const std::string& name) const {
    const auto owed = owed_.find(name);
    const double own = owed == owed_.end() ? 0 : owed->second.loads - kLoadMs, all = loads_ - kAllLoadsMs;
    if (own <= 0 && all <= 0) return {};
    return std::format("reading {} has taken too long of late: load again in {:.0f} ticks", own > 0 ? "this author's scripts" : "authors' scripts",
                       std::ceil(std::max(own / kForgotten, all / kAllForgotten)) + 1);
}

Result<void> AuthorSystem::put(Author& a, EntityId on, const std::string& source) {
    if (!engine_.sim.world->alive(on)) return fail(ErrorCode::not_found, "there is no such entity in the running world", "entity");
    if (source.empty() || source.size() > kSource) return fail(ErrorCode::limit_exceeded, std::format("a script has 1 byte to {} KB", kSource >> 10), "source");
    for (const auto& [name, other] : authors_)
        if (other.get() != &a && other->scripts.contains(on)) return fail(ErrorCode::conflict, "another author's script is on this entity", "entity");
    const auto old = a.scripts.find(on);
    if (old == a.scripts.end() && a.scripts.size() >= kScripts) return fail(ErrorCode::limit_exceeded, std::format("an author has at most {} scripts at once", kScripts));
    Script fresh{.source = source, .with = {}, .file = {}, .error = {}};
    if (a.off) {  // looked at when the host lets it run
        changed(a, on);
        if (old != a.scripts.end()) end(a, on);
        a.scripts[on] = std::move(fresh);
        return {};
    }
    // The clock had switched the author off: that was about what ran before.
    a.late.clear();
    // On the entity the old one is until the new one has been read to its end.
    const std::string before = old == a.scripts.end() ? std::string() : old->second.file;
    Ended ended = Ended::no;
    const Spent read;
    const std::string wrong = begin(a, on, fresh, ended);
    const double ms = read.ms();
    owed_[a.name].loads += ms, loads_ += ms, a.spent += ms;
    if (!wrong.empty() || ended != Ended::no) {
        ++a.errors;
        if (ended != Ended::no) {
            stop(a);
            a.late = off_for(ended, kLateLoad);
            if (replaying()) unlike_ = true;
            else ended_ = ended;
            return fail(ErrorCode::limit_exceeded, a.late, "source");
        }
        if (a.scripts.empty()) stop(a);
        return fail(ErrorCode::invalid_value, wrong, "source");
    }
    const std::string now = fresh.file;
    a.scripts[on] = std::move(fresh);
    changed(a, on);
    a.shown.erase(on);
    (void)show_author(engine_, on, a.shown_as, Json());
    std::erase_if(a.mail, [&](const Mail& m) { return m.to == on; });
    std::erase_if(a.events, [&](const auto& e) { return e.first == on; });
    if (!before.empty() && before != now) a.runtime->unload(before);
    return {};
}

std::vector<script::Module> AuthorSystem::modules_for(const Author& a, const Script& script) const {
    std::vector<script::Module> out;
    std::set<std::string> there;
    // The game's own come first: an author's file of the same name does not stand in for one.
    for (const auto& [path, modules] : released_)
        for (const script::Module& m : modules)
            if (there.insert(m.path).second) out.push_back(m);
    for (const auto& [name, code] : script.with ? *script.with : a.files)
        if (there.insert(name).second) out.push_back({name, *code});
    std::uint64_t hash = 14695981039346656037ull;
    const auto add = [&](std::string_view part) {
        for (const char byte : part) hash = (hash ^ static_cast<unsigned char>(byte)) * 1099511628211ull;
        hash = (hash ^ 0x100) * 1099511628211ull;
    };
    add(script.source);
    for (const script::Module& m : out) add(m.path), add(m.code);
    out.insert(out.begin(), {std::format("script-{:016x}.js", hash), script.source});
    return out;
}

std::string AuthorSystem::begin(Author& a, EntityId on, Script& script, Ended& ended) {
    const double clock = replaying() ? kReplayMs : kLoadMs;
    const std::size_t memory = replaying() ? kReplayMemory : kMemory;
    if (!a.runtime)
        a.runtime = std::make_unique<script::Runtime>(static_cast<script::Host&>(a), script::Limits{.memory = memory, .most_memory = memory, .asked_memory = memory,
                                                                                                   .call_steps = each_ / 2, .start_steps = kLoadSteps,
                                                                                                   .tick_steps = each_ - each_ / 2, .backstop_ms = clock, .stack = replaying() ? kReplayStack : kStack, .of_others = true});
    script::Runtime& runtime = *a.runtime;
    runtime.begin_tick(seconds());
    runtime.at_table(false, seconds());
    runtime.set_budget(each_ / 2, each_ - each_ / 2, clock);
    const std::vector<script::Module> modules = modules_for(a, script);
    const std::string& file = modules.front().path;
    const auto said = [&](const script::Problem& p) {
        std::string text = p.message;
        if (text.starts_with("SyntaxError")) text += " (an author's script is JavaScript, without TypeScript's types)";
        std::string where = p.file == file ? "script.js" : p.file;
        return p.line > 0 ? std::format("{}:{}:{}: {}", where, p.line, p.column, text) : std::format("{}: {}", where, text);
    };
    std::string wrong;
    if (!runtime.loaded(file))
        if (const auto problem = runtime.load(file, modules)) wrong = said(*problem);
    if (wrong.empty()) {
        if (const auto problem = runtime.exchange(on, file, {})) wrong = said(*problem);
        a.clear();
    }
    ended = runtime.ended();
    if (wrong.empty()) {
        if (!script.with) script.with = a.files;
        script.file = file;
        script.error.clear();
        return {};
    }
    runtime.unload(file);  // what was on the entity before goes on
    script.file.clear();
    script.error = wrong;
    return wrong;
}

void AuthorSystem::changed(Author& a, EntityId on) {
    const Json* all = a.kept.find("instances");
    if (!all || !all->as_array()) return void(a.kept = {});
    Json left = Json::make_array();
    for (const Json& one : *all->as_array())
        if (count_in(one, "entity") != on.value) left.push(one);
    a.kept.set("instances", std::move(left));
}

void AuthorSystem::end(Author& a, EntityId on) {
    const auto found = a.scripts.find(on);
    if (found == a.scripts.end()) return;
    const std::string file = found->second.file;
    changed(a, on);
    a.scripts.erase(found);
    a.shown.erase(on);
    (void)show_author(engine_, on, a.shown_as, Json());
    std::erase_if(a.mail, [&](const Mail& m) { return m.to == on; });
    std::erase_if(a.events, [&](const auto& e) { return e.first == on; });
    if (a.scripts.empty()) return stop(a);
    if (!a.runtime) return;
    a.runtime->detach(on);
    if (!file.empty()) a.runtime->unload(file);
}

void AuthorSystem::stop(Author& a) {
    for (auto& [on, script] : a.scripts) {
        script.file.clear();
        script.with.reset();
        script.error.clear();  // tried again when it may run again
        (void)show_author(engine_, on, a.shown_as, Json());
    }
    a.runtime.reset();
    a.kept = {};
    a.clear();
    a.shown.clear();
    a.mail.clear();
    a.events.clear();
    a.sent.clear();
    a.next = {};
}

// ---- a tick

void AuthorSystem::tick(SimContext& context) {
    const bool replay = replaying();
    debt_ = std::max(0.0, debt_ - kAllForgotten);
    loads_ = std::max(0.0, loads_ - kAllForgotten);
    std::erase_if(owed_, [](auto& one) {
        Owed& o = one.second;
        o.turns = std::max(0.0, o.turns - kForgotten), o.loads = std::max(0.0, o.loads - kForgotten);
        return o.turns == 0 && o.loads == 0;
    });
    if (authors_.empty() && asked_.empty() && !replay) return;
    context_ = &context;
    const std::uint64_t now = context.tick();
    std::set<std::string> held;
    std::map<std::string, std::pair<std::uint64_t, Ended>> late;  // after so many steps
    Json::Array clock;  // what it decided
    if (replay) {
        if (asked_.empty() || due_tick_ <= now) {
            look_up(now);
            for (const Json& one : std::exchange(due_, {})) {
                const std::string& what = text_in(one, "do");
                if (what == "held") held.insert(text_in(one, "author"));
                else if (what == "late") late[text_in(one, "author")] = {count_in(one, "steps"), ended_for(text_in(one, "why"))};
                else repeat(one);
            }
            engine_.input->keep_authors(std::exchange(asked_, {}), now);
        }
    } else {
        engine_.input->keep_authors(std::exchange(asked_, {}), now);
    }
    std::vector<std::string> order;
    for (auto& [name, a] : authors_) {
        order.push_back(name);
        std::vector<EntityId> gone;
        for (const auto& [on, script] : a->scripts)
            if (!context.world().alive(on)) gone.push_back(on);
        for (const EntityId on : gone) end(*a, on);
        if (a->runs() && engine_.net->guest()) stop(*a), a->scripts.clear();  // the host has them now
    }
    free_seats();
    std::erase_if(order, [&](const std::string& name) { return !authors_.contains(name); });
    // Whoever had no turn goes first.
    std::ranges::rotate(order, std::ranges::lower_bound(order, next_));
    next_.clear();
    std::uint64_t used = 0;
    for (const std::string& name : order) {
        Author& a = *authors_.at(name);
        if (!a.runs() || (replay && (engine_.options.authors_off || unlike_))) continue;
        const auto waits = [&] {
            if (next_.empty()) next_ = name;
        };
        if (used + each_ > all_) {
            waits();
            continue;
        }
        const auto owed = owed_.find(name);
        if (replay ? held.contains(name) : (owed != owed_.end() && owed->second.turns > kOwed) || debt_ > kAllOwed) {
            if (!replay) clock.push_back(Json(Json::Object{{"do", "held"}, {"author", name}}));
            waits();
            continue;
        }
        next_.clear();  // who waits for a reason of their own does not go before those that are behind them now
        Ended ended = Ended::no;
        std::uint64_t steps = 0;
        const auto told = late.find(name);
        if (told != late.end()) std::tie(steps, ended) = told->second;
        else steps = turn(a, ended);
        used += steps;
        if (ended == Ended::no) continue;
        if (!replay) clock.push_back(Json(Json::Object{{"do", "late"}, {"author", name}, {"steps", steps}, {"why", word_for(ended)}}));
        if (replay && told == late.end()) {
            unlike_ = true;
            engine_.logger.log(LogLevel::error, "author", "this is no record of a run that has been: an author's script needs far more than it says. No author's script runs in the rest of the replay");
        }
        ++a.errors;
        stop(a);
        a.late = off_for(ended, std::format("took more than {} ms of processor time in one tick; the author's scripts are off until the game loads one again", kTurnMs));
        a.log(LogLevel::error, a.late);
    }
    for (auto& [name, a] : authors_) a->ms += (std::exchange(a->spent, 0) - a->ms) * 0.05;
    engine_.input->keep_authors(clock, now);
    hand_out();
    context_ = nullptr;
}

std::uint64_t AuthorSystem::turn(Author& a, Ended& ended) {
    const bool replay = replaying();
    const Spent began;
    const std::uint64_t errors = a.errors;  // a turn that the clock ends is one more, as a replay counts it
    const auto owe = [&](std::uint64_t steps) {
        const double ms = began.ms(), unseen = std::max(0.0, ms - static_cast<double>(steps) * kMsPerStep);
        a.spent += ms;
        owed_[a.name].turns += unseen;
        debt_ += unseen;  // also of one who is off now: the others wait, or each of them could hold up the same tick
    };
    // After a time off, or from a saved game's list: one script a turn, each anew.
    const auto waits = [](const auto& s) { return s.second.file.empty() && s.second.error.empty(); };
    if (const auto idle = std::ranges::find_if(a.scripts, waits); idle != a.scripts.end()) {
        if (const std::string wrong = begin(a, idle->first, idle->second, ended); !wrong.empty()) ++a.errors, a.log(LogLevel::error, wrong);
        if (ended != Ended::no) {
            a.errors = errors;
            owe(0);
            return 0;
        }
    }
    if (!a.runtime) return 0;
    const Spent ready;
    script::Runtime& runtime = *a.runtime;
    const std::uint64_t most = each_ - each_ / 2;
    runtime.set_budget(each_ / 2, most, replay ? kReplayMs : kTurnMs);
    runtime.begin_tick(seconds());
    runtime.at_table(false, seconds());
    a.clear();
    const bool all_there = std::ranges::none_of(a.scripts, waits);  // else what is for the others waits
    for (std::size_t n = 0; all_there && n < kMailed && !a.mail.empty() && runtime.used() < most && runtime.ended() == Ended::no; ++n) {
        Mail m = std::move(a.mail.front());
        a.mail.pop_front();
        runtime.post(m.to, {}, std::move(m.name), std::move(m.data));
        runtime.deliver();
    }
    while (!a.events.empty() && runtime.used() < most && runtime.ended() == Ended::no) {
        runtime.ui_event(a.events.front().first, a.events.front().second);
        a.events.pop_front();
    }
    std::vector<EntityId> order = runtime.entities();
    std::ranges::rotate(order, std::ranges::lower_bound(order, a.next));
    a.next = {};
    for (const EntityId id : order)
        if (runtime.ended() == Ended::no && !runtime.tick(id, {}, context_->dt()) && a.next.value == 0) a.next = id;
    std::vector<std::pair<EntityId, std::optional<Json>>> screens;
    if (a.area)
        for (const EntityId id : order)
            if (runtime.ended() == Ended::no) screens.emplace_back(id, runtime.draw(id));
    const std::uint64_t steps = runtime.used();
    ended = runtime.ended();
    if (ended == Ended::no && !replay && ready.ms() > kTurnMs) ended = Ended::by_clock;
    if (ended != Ended::no) {
        report(a);
        a.clear();
        a.errors = errors;
        owe(steps);
        return steps;
    }
    if (const std::string wrong = settle(a); wrong.empty()) {
        for (const auto& which : a.order) static_cast<void>(context_->set(which.first, std::move(a.written.at(which))));
    } else {
        ++a.errors;
        a.log(LogLevel::error, "nothing that it changed in this tick is kept: " + wrong);
    }
    a.clear();
    for (script::Runtime::Sent& s : runtime.take_sent()) {
        if (a.sent.size() < kSentWaiting) a.sent.push_back(std::move(s));
        else ++a.errors;
    }
    for (const auto& [id, tree] : screens)
        if (tree) show(a, id, *tree);  // else it had no turn: what it showed stays
    report(a);
    owe(steps);
    return steps;
}

namespace {

// How far a matrix stretches each axis.
std::array<float, 3> stretch(const Mat4& m) {
    const auto length = [&](std::size_t i) { return std::sqrt(m.m[i] * m.m[i] + m.m[i + 1] * m.m[i + 1] + m.m[i + 2] * m.m[i + 2]); };
    return {length(0), length(4), length(8)};
}
// Whether what is turned below it keeps its shape.
bool even(const Mat4& m) {
    const auto dot = [&](std::size_t i, std::size_t k) { return m.m[i] * m.m[k] + m.m[i + 1] * m.m[k + 1] + m.m[i + 2] * m.m[k + 2]; };
    const float square = dot(0, 0), near = 2e-5f * square;
    return std::abs(dot(4, 4) - square) <= near && std::abs(dot(8, 8) - square) <= near && std::abs(dot(0, 4)) <= near && std::abs(dot(4, 8)) <= near &&
           std::abs(dot(8, 0)) <= near;
}
// Why something may not go from one place in the world to the other. Where the game itself has put it farther out, or made it
// larger or smaller, it may stay, or come back. Every turn rounds a scale anew, which is forgiven only where the author has not
// asked for a larger (or a smaller) one: else it would be walked out in steps as small as that.
std::string misplaced(const Mat4& before, const Mat4& after, bool grown, bool shrunk) {
    for (const std::size_t i : {std::size_t{12}, std::size_t{13}, std::size_t{14}})
        if (!(std::abs(after.m[i]) <= kFar) && !(std::abs(after.m[i]) <= std::abs(before.m[i]))) return std::format("would stand more than {} m from the middle of the world", kFar);
    const std::array<float, 3> was = stretch(before), is = stretch(after);
    const float up = grown ? 1 : 1.00001f, down = shrunk ? 1 : 0.99999f;
    for (std::size_t i = 0; i < 3; ++i)
        if ((!(is[i] <= kLarge * 1.00001f) && !(is[i] <= was[i] * up)) || (is[i] < kSmall * 0.99999f && is[i] < was[i] * down))
            return std::format("would have a scale of {} in the world, where {} to {} is what there is", is[i], kSmall, kLarge);
    return {};
}

}  // namespace

// Before anything of a turn is written: why it may not be, if so. Transforms multiply on the way down, so what was moved is
// looked at as it would stand in the world, with everything below it. And what physics and the walkable areas would have to
// build anew stays as it is: that is work which neither the steps nor the clock of an author see.
std::string AuthorSystem::settle(Author& a) {
    const World& world = *engine_.sim.world;
    std::erase_if(a.order, [&](const auto& which) {
        const auto at = a.written.find(which);
        if (world.component(which.first, which.second) != at->second) return false;
        a.written.erase(at);
        return true;
    });
    const auto moved = [&](EntityId id) -> const scene::Transform* {
        const auto at = a.written.find({id, ComponentType::transform});
        return at == a.written.end() ? nullptr : std::get_if<scene::Transform>(&at->second);
    };
    const auto named = [&](EntityId id) { return world.path(id).value_or(to_string(id)); };
    enum class Above { nothing, body, character };  // the nearest that physics moves: what is solid below a body is a part of it
    struct Place {
        EntityId id{};
        Mat4 before, after;
        Above above = Above::nothing;
        bool apart = false;     // moved against the body above
        bool reshaped = false;  // scaled, or turned below something of uneven scale
        bool grown = false, shrunk = false;  // along any axis, by the author
    };
    const auto carries = [&](EntityId id, Above otherwise) {
        return world.get<scene::CharacterController>(id) ? Above::character : world.get<scene::RigidBody>(id) ? Above::body : otherwise;
    };
    std::vector<Place> places;
    std::size_t seen = 0;
    bool pushes = false;  // whether something moves that physics has a body of
    for (const auto& [id, type] : a.order) {
        if (type == ComponentType::mesh_renderer) {
            const auto* solid = world.get<scene::Collider>(id);
            if (solid && solid->shape == scene::ColliderShape::mesh && solid->mesh.empty()) return named(id) + " is solid as its picture is: whether it is seen is for the game to say";
        }
        if (type != ComponentType::transform) continue;
        Place first{.id = id, .before = {}, .after = {}};
        bool below = false;
        for (EntityId at = world.parent(id); at.value != 0 && !below; at = world.parent(at)) {
            below = moved(at) != nullptr;  // then it is come to from there
            if (first.above == Above::nothing) first.above = carries(at, Above::nothing);
        }
        if (below) continue;
        first.before = first.after = world.world_transform(world.parent(id)).value_or(Mat4{});
        places.push_back(first);
        while (!places.empty()) {
            Place p = places.back();
            places.pop_back();
            if (++seen > kMoved) return std::format("it moves more than {} entities at once, with what is below them", kMoved);
            const auto* was = world.get<scene::Transform>(p.id);
            const scene::Transform* now = moved(p.id);
            if (now) {
                const bool turned = !(now->rotation == was->rotation) && !even(p.after);  // below an uneven scale: that is a scale as well
                p.reshaped = p.reshaped || !(now->scale == was->scale) || turned;
                p.grown = p.grown || turned, p.shrunk = p.shrunk || turned;
                p.apart = p.above == Above::body;
                for (const auto [to, from] : {std::pair{now->scale.x, was->scale.x}, std::pair{now->scale.y, was->scale.y}, std::pair{now->scale.z, was->scale.z}}) {
                    p.grown = p.grown || std::abs(to) > std::abs(from);
                    p.shrunk = p.shrunk || std::abs(to) < std::abs(from);
                }
            }
            if (was) p.before = p.before * compose(was->position, was->rotation, was->scale);
            if (now) p.after = p.after * compose(now->position, now->rotation, now->scale);
            else if (was) p.after = p.after * compose(was->position, was->rotation, was->scale);
            if (const std::string wrong = misplaced(p.before, p.after, p.grown, p.shrunk); !wrong.empty()) return named(p.id) + " " + wrong;
            const Above self = carries(p.id, Above::nothing);
            const auto* solid = world.get<scene::Collider>(p.id);
            if (world.get<scene::Terrain>(p.id)) return named(p.id) + " is a terrain, which stays where it is";
            if ((solid || self != Above::nothing) && p.reshaped) return named(p.id) + " is solid, so its scale stays as it is";
            if (solid && self == Above::nothing) {
                if (p.above == Above::nothing) return named(p.id) + " is solid and has no RigidBody, so it stays where it is (a kinematic one lets it be moved)";
                if (p.apart && !solid->sensor) return named(p.id) + " is a part of the solid body above it and stays where it is there";
            }
            if (self != Above::nothing) p.above = self, p.apart = false, pushes = true;
            for (const EntityId child : world.children(p.id)) {
                places.push_back(p);
                places.back().id = child;
            }
        }
    }
    if (!pushes) return {};
    std::vector<EntityId> all;
    for (const auto& [on, script] : a.scripts) all.push_back(on);
    std::ranges::sort(all);
    std::erase_if(all, [&](EntityId on) {  // below another one of them: come to from there
        for (EntityId at = world.parent(on); at.value != 0; at = world.parent(at))
            if (a.scripts.contains(at)) return true;
        return false;
    });
    std::size_t bodies = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (all.size() > kMoved) return std::format("there are more than {} entities below its own, too many to move something solid among them", kMoved);
        if (carries(all[i], Above::nothing) != Above::nothing && ++bodies > kBodies)
            return std::format("there are more than {} bodies that physics moves at and below its entities: it may move none of them", kBodies);
        std::ranges::copy(world.children(EntityId{all[i]}), std::back_inserter(all));
    }
    return {};
}

// Inside the game's area, under the author's name.
void AuthorSystem::show(Author& a, EntityId on, const Json& given) {
    if (given.is_null() || given.as_bool() == false) {
        if (a.shown.erase(on) != 0) (void)show_author(engine_, on, a.shown_as, Json());
        return;
    }
    std::string text = write_json(given);
    std::string& before = a.shown[on];
    if (before == text) return;
    before = std::move(text);
    Json tree = given;
    std::size_t elements = 0, bytes = 0;
    std::string wrong = tidy(tree, elements, bytes);
    if (wrong.empty()) {
        const auto share = [](float v) { return std::format("{:.3f}%", static_cast<double>(v) * 100); };
        Json inside(Json::Object{{"kind", "box"}, {"style", Json(Json::Object{{"flexGrow", 1}, {"flexShrink", 1}, {"flexBasis", 0}, {"minHeight", 0}, {"overflow", "hidden"}})},
                                 {"children", Json(Json::Array{std::move(tree)})}});
        const std::array<float, 4>& r = *a.area;
        Json frame(Json::Object{{"kind", "box"},
                                {"style", Json(Json::Object{{"position", "absolute"}, {"left", share(r[0])}, {"top", share(r[1])}, {"width", share(r[2])},
                                                            {"height", share(r[3])}, {"overflow", "hidden"}, {"flexDirection", "column"}})},
                                {"children", Json(Json::Array{ui::marked(a.shown_as, false), std::move(inside)})}});
        wrong = show_author(engine_, on, a.shown_as, Json(Json::Object{{"kind", "box"}, {"modal", false}, {"children", Json(Json::Array{std::move(frame)})}}));
    }
    if (wrong.empty()) return;
    (void)show_author(engine_, on, a.shown_as, Json());
    ++a.errors;
    a.log(LogLevel::error, wrong);
}

void AuthorSystem::report(Author& a) {
    for (const script::Problem& p : a.runtime->take_problems()) {
        ++a.errors;
        a.log(LogLevel::error, std::format("{}: {}; {}", p.line > 0 ? std::format("{}:{}:{}", p.file, p.line, p.column) : p.file, p.message,
                                           p.rests ? "this call rests for 1 s" : "this call was skipped"));
    }
}

// What they sent, to the game's C++ and scripts: one of each in turn.
void AuthorSystem::hand_out() {
    std::vector<std::string> names;
    for (const auto& [name, a] : authors_)
        if (!a->sent.empty()) names.push_back(name);
    if (names.empty()) return;
    std::ranges::rotate(names, std::ranges::upper_bound(names, handed_));
    std::uint64_t steps = 0;
    std::size_t handed = 0;
    for (bool more = true; more && handed < kHanded && steps < kHandlerSteps;) {
        more = false;
        for (const std::string& name : names) {
            // Who hears one may unload its author.
            const auto a = authors_.find(name);
            if (a == authors_.end() || a->second->sent.empty()) continue;
            const script::Runtime::Sent s = std::move(a->second->sent.front());
            a->second->sent.pop_front();
            handed_ = name;
            game_author(engine_, name, s.name, s.from, s.data);
            steps += author_said(engine_, *context_, Json(Json::Object{{"author", name}, {"name", s.name}, {"data", s.data}}), s.from);
            more = true;
            if (++handed >= kHanded || steps >= kHandlerSteps) break;
        }
    }
}

void AuthorSystem::reset() {
    const bool level = engine_.changing_level;  // the same run: who they are, what they may import and who is off stays
    for (auto& [name, a] : authors_) {
        a->runtime.reset();
        a->kept = {};
        a->clear();
        a->scripts.clear();
        a->shown.clear();
        a->mail.clear();
        a->events.clear();
        a->sent.clear();
        a->next = {};
    }
    next_.clear();
    handed_.clear();
    if (level) return;
    authors_.clear();
    said_off_.clear();
    shut_.clear();
    released_.clear();
    asked_.clear();
    due_.clear();
    owed_.clear();
    debt_ = loads_ = 0;
    unlike_ = false;
    each_ = engine_.options.author_steps;
    all_ = engine_.options.authors_steps;
}

void AuthorSystem::screen_event(EntityId on, const Json& event) {
    for (const auto& [name, a] : authors_)
        if (a->scripts.contains(on) && a->runs() && a->events.size() < kEvents) a->events.emplace_back(on, event);
}

// ---- what the host sees

Json AuthorSystem::status(const std::string& name, bool times) const {
    Json out(Json::Object{{"author", name}});
    const auto found = authors_.find(name);
    if (found == authors_.end()) {
        const bool off = const_cast<AuthorSystem*>(this)->shut(name, !times);
        out.set("off", off).set("errors", 0).set("scripts", Json::make_array());
        if (off) out.set("why", shut_.contains(name) || (times && !said_off_.contains(name) && !off_.contains(name) && engine_.options.authors_shut) ? kByGuard : kByHost);
        if (times) {
            out.set("ms", 0).set("memory_mb", 0);
            if (std::string early = too_early(name); !off && !early.empty()) out.set("why", std::move(early));
        }
        return out;
    }
    const Author& a = *found->second;
    if (!a.called.empty()) out.set("name", a.called);
    out.set("off", a.off || !a.late.empty());
    if (a.off) out.set("why", shut_.contains(name) ? kByGuard : kByHost);
    else if (!a.late.empty()) out.set("why", a.late);
    out.set("errors", a.errors);
    Json scripts = Json::make_array();
    std::size_t memory = 0;
    for (const auto& [on, script] : a.scripts) {
        Json one(Json::Object{{"entity", to_string(on)}, {"running", a.runs() && !script.file.empty()}});
        if (engine_.sim.world)
            if (auto path = engine_.sim.world->path(on)) one.set("entity_path", *path);
        if (!script.error.empty()) one.set("error", script.error);
        if (a.runtime && !script.file.empty()) {
            if (const auto held = a.runtime->memory(script.file)) memory = held->used;
            if (const std::string stopped = a.runtime->stopped(on); !stopped.empty()) one.set("error", plain(stopped));
            if (const std::string rests = a.runtime->resting(on); !rests.empty()) one.set("resting", plain(rests));
        }
        scripts.push(std::move(one));
    }
    out.set("scripts", std::move(scripts));
    // Another on every computer and in every run: to be shown, never to be decided by.
    if (std::string early = times ? too_early(name) : std::string(); !early.empty() && !out.find("why")) out.set("why", std::move(early));
    if (times) out.set("ms", std::round(a.ms * 1000) / 1000).set("memory_mb", std::round(static_cast<double>(memory) / (1 << 20) * 100) / 100);
    return out;
}
Json AuthorSystem::status(bool times) const {
    Json out = Json::make_array();
    for (const auto& [name, a] : authors_) out.push(status(name, times));
    return out;
}

// ---- saved games

// `snapshot`: while the game goes on. After a crash the guard has these scripts out, so nothing is read for one; it takes along
// what the last saved game has of them.
Json AuthorSystem::save(bool snapshot) {
    if (authors_.empty() && released_.empty()) return {};
    Json authors = Json::make_array(), released = Json::make_array();
    for (const auto& [path, modules] : released_) released.push(path);
    double taken = 0;
    std::size_t waiting = authors_.size();
    for (const auto& [name, a] : authors_) {
        const double share = (kSaveMs - taken) / static_cast<double>(waiting--);
        Json files = Json::make_array(), scripts = Json::make_array(), mail = Json::make_array(), events = Json::make_array(), sent = Json::make_array();
        for (const auto& [file, source] : a->files) files.push(Json(Json::Array{file, *source}));
        // A script that runs with older files has them with it: [name, which of `older`] each.
        Json older = Json::make_array();
        std::map<const std::string*, std::int64_t> which;
        for (const auto& [on, script] : a->scripts) {
            Json::Array entry{on.value, script.source};
            const auto same = [](const auto& one, const auto& other) { return one.first == other.first && (one.second == other.second || *one.second == *other.second); };
            if (script.with && !std::ranges::equal(*script.with, a->files, same)) {
                Json with = Json::make_array();
                for (const auto& [file, source] : *script.with) {
                    const auto [at, fresh] = which.try_emplace(source.get(), static_cast<std::int64_t>(which.size()));
                    if (fresh) older.push(*source);
                    with.push(Json(Json::Array{file, at->second}));
                }
                entry.push_back(std::move(with));
            }
            scripts.push(Json(std::move(entry)));
        }
        for (const Mail& m : a->mail) mail.push(Json(Json::Array{m.to.value, m.name, m.data}));
        for (const auto& [on, event] : a->events) events.push(Json(Json::Array{on.value, event}));
        for (const script::Runtime::Sent& s : a->sent) sent.push(Json(Json::Array{s.from.value, s.name, s.data}));
        const bool as_it_was = a->off && shut_.contains(name);
        Json one(Json::Object{{"author", name}, {"off", a->off && !as_it_was}, {"late", a->late}, {"errors", a->errors}, {"next", a->next.value}, {"files", std::move(files)},
                              {"scripts", std::move(scripts)}, {"mail", std::move(mail)}, {"events", std::move(events)}, {"sent", std::move(sent)}});
        if (!which.empty()) one.set("older", std::move(older));
        if (!a->called.empty()) one.set("name", a->called);
        if (a->area) one.set("area", Json(Json::Array{(*a->area)[0], (*a->area)[1], (*a->area)[2], (*a->area)[3]}));
        if (snapshot || as_it_was) {
            if (!a->kept.is_null()) one.set("runtime", a->kept);
        } else if (a->runtime) {
            const Spent began;
            a->runtime->set_budget(each_ / 2, each_ - each_ / 2, std::clamp(share, 1.0, kLoadMs));
            bool earlier = false, late = false;  // `kept` was read whole, which is worth more than what the clock has cut
            if (auto state = a->runtime->save()) {
                const bool cut = a->runtime->ended() != Ended::no;
                late = a->runtime->ended() == Ended::by_clock;
                earlier = cut && a->whole && !a->kept.is_null();
                if (!earlier) a->kept = std::move(*state), a->whole = !cut;
                one.set("runtime", a->kept);
            }
            std::string unsaved;
            for (const script::Problem& p : a->runtime->take_problems()) unsaved += std::format("{}{}: {}", unsaved.empty() ? "" : "; ", p.file, p.message);
            // Every save has another share, and that is no news.
            if (late) unsaved = std::format("reading it took longer than the {:.0f} ms for one author, or than its part of the {:.0f} ms for all", kLoadMs, kSaveMs);
            if (unsaved != a->unsaved && !unsaved.empty())
                a->log(LogLevel::warn, (earlier ? "a saved game has this script as it was at an earlier one: " : "a saved game has this script without its state, and there it begins anew: ") + unsaved);
            a->unsaved = std::move(unsaved);
            a->clear();
            const double ms = began.ms();
            taken += ms, a->spent += ms, owed_[name].turns += ms, debt_ += ms;
        }
        authors.push(std::move(one));
    }
    return Json(Json::Object{{"authors", std::move(authors)}, {"released", std::move(released)}, {"each", each_}, {"all", all_}, {"next", next_}, {"handed", handed_}});
}

Result<void> AuthorSystem::load(const Json& saved) {
    const auto unfit = [] { return fail(ErrorCode::invalid_value, "the saved scripts of authors do not fit: not as written", "authors"); };
    const Json *authors = saved.find("authors"), *released = saved.find("released");
    if (!authors || !authors->as_array() || !released || !released->as_array() || authors->as_array()->size() > kAuthors) return unfit();
    static_cast<void>(apply(Json(Json::Object{{"do", "budget"}, {"each", count_in(saved, "each")}, {"all", count_in(saved, "all")}})));
    for (const Json& path : *released->as_array()) {
        if (!path.as_string()) return unfit();
        if (auto done = apply(Json(Json::Object{{"do", "release"}, {"path", *path.as_string()}})); !done)
            engine_.logger.log(LogLevel::error, "author", *path.as_string() + ": " + done.error().front().message);
    }
    const auto list = [](const Json& one, const char* key) -> const Json::Array& {
        static const Json::Array kNone;
        const Json* v = one.find(key);
        return v && v->as_array() ? *v->as_array() : kNone;
    };
    const Spent began;  // as much as a replay gives, for all: a saved game that somebody has altered may not hold up the program for long either
    const auto end_all = [&](Author& a, Ended why) {
        stop(a);
        a.late = off_for(why, kLateLoad);
    };
    for (const Json& one : *authors->as_array()) {
        const std::string& name = text_in(one, "author");
        if (!fit_name(name)) return unfit();
        Author& a = author(name);
        if (one.find("name")) {
            if (!fit_name(text_in(one, "name"))) return unfit();
            a.call(text_in(one, "name"));
        }
        a.late = plain(text_in(one, "late").substr(0, 200));
        a.errors = count_in(one, "errors");
        a.next = EntityId{count_in(one, "next")};
        // Who was off when it was saved is, and who is by the host's list now is as well.
        if (const Json* off = one.find("off"); off && off->as_bool().value_or(true)) a.off = true, shut_.erase(name);
        if (const Json* area = one.find("area")) static_cast<void>(apply(Json(Json::Object{{"do", "area"}, {"author", name}, {"area", *area}})));
        for (const Json& f : list(one, "files")) {
            const Json::Array* two = f.as_array();
            if (!two || two->size() != 2 || !(*two)[0].as_string() || !(*two)[1].as_string()) return unfit();
            if (auto done = apply(Json(Json::Object{{"do", "file"}, {"author", name}, {"name", (*two)[0]}, {"source", (*two)[1]}})); !done) return done;
        }
        std::vector<std::shared_ptr<const std::string>> older;
        std::size_t bytes = 0;
        for (const Json& f : list(one, "older")) {
            if (!f.as_string() || (bytes += f.as_string()->size()) > kSources + kSource || older.size() >= kFiles * kScripts) return unfit();
            older.push_back(std::make_shared<const std::string>(*f.as_string()));
        }
        for (const Json& s : list(one, "scripts")) {
            const Json::Array* two = s.as_array();
            if (!two || (two->size() != 2 && two->size() != 3) || !(*two)[0].as_uint() || !(*two)[1].as_string() || (*two)[1].as_string()->size() > kSource ||
                a.scripts.size() >= kScripts)
                return unfit();
            std::optional<Files> with;
            if (two->size() == 3) {
                if (!(*two)[2].as_array() || (*two)[2].as_array()->size() > kFiles) return unfit();
                with.emplace();
                for (const Json& f : *(*two)[2].as_array()) {
                    const Json::Array* pair = f.as_array();
                    if (!pair || pair->size() != 2 || !(*pair)[0].as_string() || !fit_file(*(*pair)[0].as_string()) || !(*pair)[1].as_uint() || *(*pair)[1].as_uint() >= older.size())
                        return unfit();
                    const auto now = a.files.find(*(*pair)[0].as_string());
                    const auto& text = older[*(*pair)[1].as_uint()];
                    (*with)[*(*pair)[0].as_string()] = now != a.files.end() && *now->second == *text ? now->second : text;
                }
            }
            const EntityId on{*(*two)[0].as_uint()};
            for (const auto& [other, theirs] : authors_)
                if (other != name && theirs->scripts.contains(on)) return unfit();
            if (!engine_.sim.world->alive(on)) continue;
            if (!with && shut_.contains(name)) with = a.files;  // as it ran: a file that comes while it is out is not in it
            Script& script = a.scripts[on] = Script{.source = *(*two)[1].as_string(), .with = std::move(with), .file = {}, .error = {}};
            Ended ended = Ended::no;
            if (a.runs()) static_cast<void>(begin(a, on, script, ended));
            if (ended == Ended::no && a.runs() && began.ms() > kReplayMs) ended = Ended::by_clock;
            if (ended != Ended::no) end_all(a, ended);
        }
        if (const Json* runtime = one.find("runtime"); runtime && a.runtime) {
            a.runtime->set_budget(each_ / 2, each_ - each_ / 2, kLoadMs);
            if (auto done = a.runtime->restore(*runtime); !done) return done;
            for (const script::Problem& p : a.runtime->take_problems()) a.log(LogLevel::warn, p.message);
            if (const Ended ended = a.runtime->ended(); ended != Ended::no) end_all(a, ended);
            else a.kept = *runtime, a.whole = true;
        } else if (runtime && shut_.contains(name)) {
            a.kept = *runtime;  // for the next saved game, and for the run that has them back
        }
        a.clear();
        // What waits is held to the limits that it came in under.
        bool fits = true;
        const auto waiting = [&](const char* key, std::size_t most, const auto& take) {
            const Json::Array& all = list(one, key);
            fits = fits && all.size() <= most;
            for (const Json& m : all) {
                const Json::Array* p = fits ? m.as_array() : nullptr;
                fits = p && !p->empty() && (*p)[0].as_uint() && take(EntityId{*(*p)[0].as_uint()}, *p);
                if (!fits) return;
            }
        };
        const auto message = [](const Json::Array& p) {
            return p.size() == 3 && p[1].as_string() && !p[1].as_string()->empty() && p[1].as_string()->size() <= kName && write_json(p[2]).size() <= kData;
        };
        waiting("mail", kWaiting, [&](EntityId on, const Json::Array& p) {
            if (!message(p)) return false;
            if (a.runs() && a.scripts.contains(on)) a.mail.push_back({on, *p[1].as_string(), p[2]});  // else what it was for has gone since
            return true;
        });
        waiting("events", kEvents, [&](EntityId on, const Json::Array& p) {
            if (p.size() != 2 || !p[1].as_object() || write_json(p[1]).size() > kEvent) return false;
            if (a.runs() && a.scripts.contains(on)) a.events.emplace_back(on, p[1]);
            return true;
        });
        waiting("sent", kSentWaiting, [&](EntityId on, const Json::Array& p) {
            if (!message(p)) return false;
            if (!a.off) a.sent.push_back({on, *p[1].as_string(), p[2]});  // of one who is off the game hears nothing, also not what was on its way
            return true;
        });
        if (!fits) return unfit();
    }
    next_ = text_in(saved, "next");
    handed_ = text_in(saved, "handed");
    return {};
}

void add_authors(Engine::Impl& engine) {
    auto system = std::make_unique<AuthorSystem>(engine);
    engine.authors = system.get();
    engine.systems.push_back(std::move(system));
}
bool any_authors(const Engine::Impl& engine) { return engine.authors->any(); }
Json save_authors(Engine::Impl& engine, bool snapshot) { return engine.authors->save(snapshot); }
Result<void> load_authors(Engine::Impl& engine, const Json& saved) { return engine.authors->load(saved); }
void author_ui(Engine::Impl& engine, EntityId on, const Json& event) { engine.authors->screen_event(on, event); }

// ---- commands

namespace {

// From what a command was given to what is asked, with the entity by its number.
template <std::size_t N>
Result<Reply> asked(Call& call, std::string_view what, const char* const (&keys)[N]) {
    Json wanted(Json::Object{{"do", std::string(what)}});
    for (const char* key : keys) {
        const Json* given = call.args.find(key);
        if (!given) continue;
        if (std::string_view(key) != "entity") {
            wanted.set(key, *given);
            continue;
        }
        if (!call.engine.sim.world) return fail(ErrorCode::conflict, "the game is not running: sim.play or sim.step starts a run");
        const auto id = call.engine.sim.world->resolve(*given->as_string());
        if (!id) return fail(id.error());
        wanted.set(key, id->value);
    }
    if (auto done = call.engine.authors->ask(std::move(wanted)); !done) return fail(std::move(done.error()));
    return Reply{};
}
Result<Reply> author_load(Call& call) { return asked(call, "load", {"author", "name", "entity", "source"}); }
Result<Reply> author_file(Call& call) { return asked(call, "file", {"author", "name", "source"}); }
Result<Reply> author_unload(Call& call) { return asked(call, "unload", {"author", "entity"}); }
Result<Reply> author_send(Call& call) { return asked(call, "send", {"author", "entity", "name", "data"}); }
Result<Reply> author_area(Call& call) { return asked(call, "area", {"author", "area"}); }
Result<Reply> author_off(Call& call) { return asked(call, "off", {"author", "off"}); }
Result<Reply> author_release(Call& call) { return asked(call, "release", {"path"}); }
Result<Reply> author_budget(Call& call) { return asked(call, "budget", {"each", "all"}); }
Result<Reply> author_status(Call& call) {
    const Json* name = call.args.find("author");
    // A script may show the clock's numbers, not act on them: the run would not repeat.
    const bool times = !call.script || scripts_drawing(call.engine);
    Reply reply;
    if (name) reply.result.set("authors", Json(Json::Array{call.engine.authors->status(*name->as_string(), times)}));
    else reply.result.set("authors", call.engine.authors->status(times));
    return reply;
}

}  // namespace

void register_author_commands(Registry& registry) {
    using namespace shape;
    const auto who = string("Who wrote it: a player's `who` of on_net, never the name they give, which proves nothing; for what an AI writes any word of the game's", kName);
    const auto where = string("Entity ID or /path");
    registry.add({.name = "author.load", .game = true,
                  .doc = "Run a script by somebody else than the game's makers (a player, an AI) on an entity of the running game: JavaScript, `export default "
                         "script({state, start, update, on_message, ui, on_ui})`. It sees and moves that entity and what is below it, and can send to the game "
                         "(game.send, on_author there); nothing else. Another one replaces it. Each author has a heap of 8 MB and a budget a tick after the game's own scripts.",
                  .kind = CommandKind::mutation,
                  .args = object({{"author", who, true}, {"name", string("What to show for them, behind the beginning of `author`", kName)}, {"entity", where, true}, {"source", string("JavaScript, up to 64 KB", kSource), true}}),
                  .result = object({}), .permission = "sim.control", .handler = &author_load});
    registry.add({.name = "author.file", .game = true, .doc = "A file that this author's scripts may import (import {x} from './name.js'), for those loaded after it.",
                  .kind = CommandKind::mutation,
                  .args = object({{"author", who, true}, {"name", string("Such as helper.js", kName), true}, {"source", string("JavaScript, up to 64 KB; 256 KB for all of an author", kSource), true}}),
                  .result = object({}), .permission = "sim.control", .handler = &author_file});
    registry.add({.name = "author.unload", .game = true, .doc = "Take an author's script off an entity, with its state and its screen; without `entity` all of the author's scripts and files.",
                  .kind = CommandKind::mutation, .args = object({{"author", who, true}, {"entity", where}}),
                  .result = object({}), .permission = "sim.control", .handler = &author_unload});
    registry.add({.name = "author.send", .game = true, .doc = "A message to on_message(name, data) of an author's script. At most 50 reach an author's scripts in a tick; the rest wait.",
                  .kind = CommandKind::mutation,
                  .args = object({{"author", who, true}, {"entity", where, true}, {"name", string("", kName), true}, {"data", any("Up to 4096 bytes of JSON")}}),
                  .result = object({}), .permission = "sim.control", .handler = &author_send});
    registry.add({.name = "author.area", .game = true, .doc = "Where in the picture ui() of an author's scripts may show, under the author's name. Without an area it shows nothing.",
                  .kind = CommandKind::mutation, .args = object({{"author", who, true}, {"area", any("[x, y, width, height], each 0 to 1 of the picture; none: nowhere")}}),
                  .result = object({}), .permission = "sim.control", .handler = &author_area});
    registry.add({.name = "author.status", .game = true,
                  .doc = "How an author's scripts are doing: off and why, errors, and for tools and menus ms of processor time a tick and memory_mb. Those two differ "
                         "from computer to computer: show them, decide nothing by them.",
                  .kind = CommandKind::query, .args = object({{"author", string("One only", kName)}}),
                  .result = object({{"authors", array(any("{author, name?, off, why?, errors, ms, memory_mb, scripts: [{entity, running, error?}]}"), "")}}), .handler = &author_status});
    // For tools. A shipped game says these in its C++ (aether/game.h) and has no command for them that a script could reach.
    registry.add({.name = "author.off",
                  .doc = "The host's switch: none of this author's scripts runs, in later runs and after a restart too, until off is false. Scripts cannot use it.",
                  .kind = CommandKind::mutation, .args = object({{"author", who, true}, {"off", boolean("Default true")}}),
                  .result = object({}), .permission = "sim.control", .handler = &author_off});
    registry.add({.name = "author.release", .doc = "Let every author's scripts import a script file of the project, with what it imports.",
                  .kind = CommandKind::mutation, .args = object({{"path", string("Such as shared/steering.ts"), true}}),
                  .result = object({}), .permission = "sim.control", .handler = &author_release});
    registry.add({.name = "author.budget", .doc = "What authors' scripts may do in a tick, in steps (about 2 us each): one author, and all together. As the engine starts: 1000 and 2500.",
                  .kind = CommandKind::mutation, .args = object({{"each", integer("", 1'000, 10'000), true}, {"all", integer("", 1'000, 15'000), true}}),
                  .result = object({}), .permission = "sim.control", .handler = &author_budget});
}

}  // namespace aether::nexus
