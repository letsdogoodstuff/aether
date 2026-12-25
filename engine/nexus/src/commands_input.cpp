// What the player does, one Frame of actions per tick, and the commands that act and remember.

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>

#include "input_system.h"

namespace aether::nexus {
namespace {

constexpr std::uint64_t kMostTicks = 36'000;
constexpr std::size_t kMostRuns = 100'000, kPage = 2'000;

bool is_ui_event(const Json& e) {
    const Json::Object* fields = e.as_object();
    if (!fields) return false;
    int kinds = 0;
    for (const auto& [key, value] : *fields) {
        if (key == "click" || key == "change" || key == "submit") kinds += value.as_string() ? 1 : 2;
        else if (key == "back" || key == "pause") kinds += value.as_bool() ? 1 : 2;
        else if (key == "drag" || key == "hover") kinds += value.as_string() ? 1 : 2;
        else if (key == "phase" || key == "over") kinds += value.as_string() ? 0 : 2;
        else if (key == "x" || key == "y" || key == "dx" || key == "dy") kinds += value.as_number() ? 0 : 2;
        else if (key == "over_ui" || key == "cancelled") kinds += value.as_bool() ? 0 : 2;
        else if (!(key == "value" && (value.as_number() || value.as_string())) && !(key == "entity" && value.as_string())) return false;
    }
    return kinds == 1 && (!(e.find("change") || e.find("submit")) || e.find("value"));
}

// {"at":[0.5,0.5],"buttons":["left"],"wheel":1,"aspect":1.78}
Result<input::Pointer> pointer_from(const Json& json, const std::string& path) {
    const auto wrong = [&](const char* at, const char* message) { return fail(ErrorCode::invalid_value, message, path + at); };
    const Json::Object* fields = json.as_object();
    if (!fields) return wrong("", "a pointer is {at: [x, y], buttons?, wheel?, aspect?}");
    input::Pointer out;
    for (const auto& [key, value] : *fields) {
        if (key == "at") continue;
        if (key == "buttons" && value.as_array()) {
            for (const Json& b : *value.as_array()) {
                const std::string name = b.as_string() ? *b.as_string() : std::string();
                if (name == "left") out.buttons |= input::Pointer::kLeft;
                else if (name == "right") out.buttons |= input::Pointer::kRight;
                else if (name == "middle") out.buttons |= input::Pointer::kMiddle;
                else return wrong(".buttons", "a button is \"left\", \"right\" or \"middle\"");
            }
        } else if (key == "wheel" && value.as_number() && std::abs(*value.as_number()) <= 100) {
            out.wheel = static_cast<float>(*value.as_number());
        } else if (key == "aspect" && value.as_number() && *value.as_number() >= 0.1 && *value.as_number() <= 10) {
            out.aspect = static_cast<float>(*value.as_number());
        } else if (key == "height" && value.as_number() && *value.as_number() >= 16 && *value.as_number() <= 32768) {
            out.height = static_cast<float>(*value.as_number());
        } else {
            return wrong(("." + key).c_str(), "a pointer has at [x, y], buttons, wheel (-100 to 100 notches in a tick), aspect (0.1 to 10) and height (16 to 32768 pixels)");
        }
    }
    const Json* at = json.find("at");
    const Json::Array* xy = at ? at->as_array() : nullptr;
    const auto part = [&](std::size_t i) { return (*xy)[i].as_number(); };
    if (!xy || xy->size() != 2 || !part(0) || !part(1) || !(*part(0) >= 0 && *part(0) <= 1) || !(*part(1) >= 0 && *part(1) <= 1))
        return wrong(".at", "where it is in the picture: [x, y] from [0, 0] at the top left to [1, 1] at the bottom right");
    out.x = static_cast<float>(*part(0));
    out.y = static_cast<float>(*part(1));
    return out;
}

Json json_of(const input::Pointer& p) {
    Json buttons = Json::make_array();
    if (p.buttons & input::Pointer::kLeft) buttons.push("left");
    if (p.buttons & input::Pointer::kRight) buttons.push("right");
    if (p.buttons & input::Pointer::kMiddle) buttons.push("middle");
    Json out = Json::make_object();
    out.set("at", Json(Json::Array{p.x, p.y})).set("aspect", p.aspect);
    if (p.buttons) out.set("buttons", std::move(buttons));
    if (p.wheel != 0) out.set("wheel", p.wheel);
    if (p.height != 1080) out.set("height", p.height);
    return out;
}

bool is_net_event(const Json& event) {
    const Json::Object* fields = event.as_object();
    const Json* type = event.find("type");
    if (!fields || !type || !type->as_string()) return false;
    constexpr std::string_view kTypes[]{"open", "hosting", "joined", "join", "leave", "message", "lost", "failed", "back", "debt"};
    if (std::ranges::find(kTypes, *type->as_string()) == std::end(kTypes)) return false;
    return std::ranges::all_of(*fields, [](const auto& field) {
        const auto& [key, value] = field;
        if (key == "peer" || key == "steps" || key == "after") return value.as_uint().has_value();
        return (key == "type" || key == "name" || key == "data" || key == "bytes" || key == "reason" || key == "who" || key == "table") && value.as_string();
    });
}

Result<Reply> game_cursor(Call& call) {
    Engine::Impl& engine = call.engine;
    if (!engine.sim.world) return fail({.code = ErrorCode::invalid_value, .message = "simulation is stopped", .hint = "sim.play or sim.step starts a run"});
    engine.input->free_cursor(*call.args.find("free")->as_bool());
    Reply reply;
    reply.result.set("free", engine.input->cursor_free());
    return reply;
}

Result<Reply> input(Call& call) {
    Engine::Impl& engine = call.engine;
    InputSystem& system = *engine.input;
    const Json* actions = call.args.find("actions");
    const Json* runs = call.args.find("runs");
    const Json* ui = call.args.find("ui");
    const Json* pointer = call.args.find("pointer");
    const Json* net = call.args.find("net");
    const Json* authors = call.args.find("authors");
    if ((actions != nullptr || ui != nullptr || pointer != nullptr || net != nullptr || authors != nullptr) == (runs != nullptr))
        return fail(ErrorCode::invalid_value, "give either actions, pointer, ui, net and authors, or runs", "actions");
    if (const Json* swapped = call.args.find("code_swapped"); swapped && swapped->as_array() && !swapped->as_array()->empty())
        return fail(ErrorCode::conflict, std::format("the C++ of the game was swapped while this was recorded, at tick {}: a replay would not be the same run",
                                                     (*swapped->as_array())[0].as_uint().value_or(0)),
                    "code_swapped");
    if (const Json* player = call.args.find("player"); player && player->as_number().value_or(0) != 0)
        return fail(ErrorCode::invalid_value, "there is one player so far: 0", "player");
    const input::Map& map = system.map();
    std::vector<InputSystem::Run> wanted;
    const auto add = [&](const Json& from, const Json* done, const Json* heard, const Json* others, const Json* point, const Json* at, const Json* ticks, const std::string& path) -> Result<void> {
        auto frame = input::frame_from_json(map, from);
        if (!frame) {
            if (!path.empty()) frame.error().front().path = path + "." + frame.error().front().path;
            return fail(std::move(frame.error()));
        }
        InputSystem::Run run{.at = at ? at->as_uint().value_or(0) : engine.sim.tick + 1,
                             .ticks = ticks ? ticks->as_uint().value_or(0) : 1, .frame = std::move(*frame)};
        if (run.at == 0 || run.ticks == 0 || run.ticks > kMostTicks)
            return fail(ErrorCode::invalid_value, std::format("at counts ticks from 1; ticks is 1 to {}", kMostTicks), path.empty() ? "ticks" : path);
        if (done) {
            const std::string where = path.empty() ? "ui" : path + ".ui";
            const Json::Array* list = done->as_array();
            if (!list || list->size() > 100) return fail(ErrorCode::invalid_value, "a list of at most 100 events", where);
            for (std::size_t i = 0; i < list->size(); ++i) {
                if (!is_ui_event((*list)[i]))
                    return fail(ErrorCode::invalid_value, "an event is {click: name}, {change: name, value: number or text}, {submit: name, value: text}, {back: true} or {pause: bool}, with `entity` if names repeat", index_path(where, i));
                run.ui.push_back((*list)[i]);
            }
        }
        if (heard) {
            const std::string where = path.empty() ? "net" : path + ".net";
            const Json::Array* list = heard->as_array();
            if (!list || list->size() > 200) return fail(ErrorCode::invalid_value, "a list of at most 200 events", where);
            for (std::size_t i = 0; i < list->size(); ++i) {
                if (!is_net_event((*list)[i]))
                    return fail(ErrorCode::invalid_value, "a network event is {type, peer?, name?, who?, table?, data? or bytes? (base64), reason?}, as sim.recording returns it", index_path(where, i));
                run.net.push_back((*list)[i]);
            }
        }
        if (others) {
            const std::string where = path.empty() ? "authors" : path + ".authors";
            const Json::Array* list = others->as_array();
            if (!list || list->size() > 1000) return fail(ErrorCode::invalid_value, "a list of at most 1000 entries", where);
            for (std::size_t i = 0; i < list->size(); ++i) {
                if (!is_author_entry((*list)[i])) return fail(ErrorCode::invalid_value, "an entry is {do, author, ...}, as sim.recording returns it", index_path(where, i));
                run.authors.push_back((*list)[i]);
            }
        }
        if (point) {
            auto read = pointer_from(*point, path.empty() ? "pointer" : path + ".pointer");
            if (!read) return fail(std::move(read.error()));
            run.pointer = *read;
        }
        wanted.push_back(std::move(run));
        return {};
    };
    if (!runs) {
        const Json none = Json::make_object();
        if (auto r = add(actions ? *actions : none, ui, net, authors, pointer, call.args.find("at"), call.args.find("ticks"), ""); !r) return fail(std::move(r.error()));
    } else {
        const Json::Array& list = *runs->as_array();
        for (std::size_t i = 0; i < list.size(); ++i) {
            const Json* a = list[i].find("actions");
            if (!a) return fail(ErrorCode::invalid_value, "a run is {at, ticks, actions}", index_path("runs", i));
            if (auto r = add(*a, list[i].find("ui"), list[i].find("net"), list[i].find("authors"), list[i].find("pointer"), list[i].find("at"), list[i].find("ticks"), index_path("runs", i)); !r) return fail(std::move(r.error()));
        }
    }
    if (auto ok = system.queue(wanted, runs != nullptr); !ok) return fail(std::move(ok.error()));
    Reply reply;
    reply.result.set("at", wanted.empty() ? engine.sim.tick + 1 : wanted.front().at).set("tick", engine.sim.tick);
    return reply;
}

Result<Reply> recording(Call& call) {
    Engine::Impl& engine = call.engine;
    const Json* from = call.args.find("from");
    const std::uint64_t first = from ? from->as_uint().value_or(1) : 1;
    Json list = Json::make_array();
    std::size_t listed = 0;
    std::uint64_t more = 0;
    for (const InputSystem::Run& run : engine.input->record()) {
        if (run.at + run.ticks <= first) continue;
        const std::uint64_t at = std::max(run.at, first);
        if (listed == kPage) {
            more = at;
            break;
        }
        Json one = Json::make_object();
        one.set("at", at).set("ticks", run.at + run.ticks - at).set("actions", input::to_json(engine.input->map(), run.frame));
        if (!run.ui.empty()) one.set("ui", Json(run.ui));
        if (!run.net.empty()) one.set("net", Json(run.net));
        if (!run.authors.empty()) one.set("authors", Json(run.authors));
        if (run.pointer) one.set("pointer", json_of(*run.pointer));
        list.push(std::move(one));
        ++listed;
    }
    Reply reply;
    reply.result.set("runs", std::move(list)).set("tick", engine.sim.tick);
    if (engine.input->record_cut()) reply.warnings.emplace_back("more than 256 MiB arrived over the network or in authors' scripts: the record stops short of all of it");
    if (!engine.code_swaps.empty()) {
        Json ticks = Json::make_array();
        for (const std::uint64_t tick : engine.code_swaps) ticks.push(tick);
        reply.result.set("code_swapped", std::move(ticks));
        reply.warnings.emplace_back("the C++ of the game was swapped during this run: it cannot be replayed as it was");
    }
    if (more) reply.result.set("more_from", more);
    if (!engine.sim.without.empty()) {
        Json files = Json::make_array();
        for (const Simulation::Without& one : engine.sim.without) {
            Json entry(Json::Object{{"at", one.at}, {"file", one.file}});
            if (one.problem.empty()) entry.set("came", true);
            else entry.set("error", one.problem);
            files.push(std::move(entry));
        }
        reply.result.set("without", std::move(files));
    }
    if (engine.sim.cuts) {
        Json calls = Json::make_array();
        for (const Simulation::Cut& one : engine.sim.cut) calls.push(Json(Json::Object{{"at", one.at}, {"file", one.file}}));
        reply.result.set("cut", std::move(calls));
        reply.warnings.emplace_back(std::format("the clock cut {} call(s) of scripts short (\"cut\"): these inputs may not give the same run again, or on another computer", engine.sim.cuts));
    }
    return reply;
}

}  // namespace

std::filesystem::file_time_type InputSystem::written() const {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(engine_.options.project / "input.json", error);
    return error ? std::filesystem::file_time_type{} : time;
}

bool InputSystem::changed_on_disk() {
    if (read_ && *read_ == written()) return false;
    map_.reset();
    static_cast<void>(map());
    return true;
}

const input::Map& InputSystem::map() {
    if (map_) return *map_;
    read_ = written();
    map_ = input::Map::defaults();
    std::ifstream file(engine_.options.project / "input.json", std::ios::binary);
    if (file) {
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        const auto parsed = parse_json(text);
        input::Map merged = *map_;
        const Result<void> ok = parsed ? merged.merge(*parsed) : Result<void>(fail(parsed.error()));
        if (ok) map_ = std::move(merged);
        else engine_.logger.log(LogLevel::error, "input", "input.json: " + ok.error().front().path + ": " + ok.error().front().message + "; the defaults are used");
    }
    return *map_;
}

void InputSystem::reset() {
    if (engine_.changing_level) {  // the same run: what is held, recorded and still to come stays
        controls_ = {};
        events_.clear();
        return;
    }
    // A run restarted by a key must not see that key pressed again while it is still down.
    if (!engine_.restarting) previous_.clear(), current_.clear();
    record_.clear();
    net_bytes_ = 0;
    net_.clear();
    kept_.clear();
    kept_pointer_.reset();
    hushed_.clear();
    pointer_.reset(), pointer_before_.reset();
    free_cursor(false);
    controls_ = {};
    events_.clear();
    // What was asked for before the run began is for the run that begins.
    if (!early_) queued_.clear(), queued_events_.clear(), queued_pointer_.clear(), recorded_.clear(), queued_net_.clear(), queued_authors_.clear(), replaying_ = replaying_authors_ = false;
    early_ = false;
    if (!engine_.sim.world) map_.reset();  // input.json is read again for the next run
}

Result<void> InputSystem::queue(const std::vector<Run>& runs, bool recorded) {
    std::uint64_t total = queued_.size();
    for (const Run& r : runs) total += r.ticks;
    if (total > 10 * kMostTicks) return fail(ErrorCode::limit_exceeded, "too many ticks of input are waiting", "ticks");
    if (!engine_.sim.world) early_ = true;
    for (const Run& r : runs) {
        for (std::uint64_t t = 0; t < r.ticks; ++t)
            for (const auto& [name, value] : r.frame) queued_[r.at + t][name] = value;
        if (r.pointer)
            for (std::uint64_t t = 0; t < r.ticks; ++t) {
                queued_pointer_[r.at + t] = *r.pointer;
                if (recorded) recorded_.insert(r.at + t);
                else recorded_.erase(r.at + t);
            }
        // Once, in its first tick.
        if (!r.net.empty()) {
            replaying_ = true;
            Json::Array& into = queued_net_[r.at];
            if (into.size() + r.net.size() > 1000) return fail(ErrorCode::limit_exceeded, "too many events are waiting for one tick", "net");
            into.insert(into.end(), r.net.begin(), r.net.end());
        }
        if (!r.authors.empty()) {
            replaying_authors_ = true;
            Json::Array& into = queued_authors_[r.at];
            if (into.size() + r.authors.size() > 10'000) return fail(ErrorCode::limit_exceeded, "too much is waiting for one tick", "authors");
            into.insert(into.end(), r.authors.begin(), r.authors.end());
        }
        if (r.ui.empty()) continue;
        Json::Array& into = queued_events_[r.at];
        if (into.size() + r.ui.size() > 1000) return fail(ErrorCode::limit_exceeded, "too many events are waiting for one tick", "ui");
        into.insert(into.end(), r.ui.begin(), r.ui.end());
    }
    return {};
}

Result<void> InputSystem::queue_event(Json event) {
    return queue({{.at = engine_.sim.tick + 1, .ticks = 1, .frame = {}, .ui = {std::move(event)}}});
}

InputSystem::Run* InputSystem::run_of(std::uint64_t tick) {
    if (!record_.empty() && record_.back().at + record_.back().ticks > tick) {
        if (record_.back().at == tick) return &record_.back();
        // A run that goes on through this tick ends before it, so that the events are of one tick.
        --record_.back().ticks;
    }
    if (record_.size() >= kMostRuns) return nullptr;
    record_.push_back({.at = tick, .ticks = 1, .frame = current_, .pointer = pointer_});
    return &record_.back();
}

Result<void> InputSystem::queue_pointed(Json event, const input::Pointer& point, std::uint64_t after) {
    return queue({{.at = engine_.sim.tick + 1 + after, .ticks = 1, .frame = {}, .ui = {std::move(event)}, .pointer = point}});
}

void InputSystem::keep(const Json::Array& events, std::uint64_t tick) {
    if (events.empty()) return;
    if (Run* run = run_of(tick)) run->ui = events;
}

void InputSystem::keep_net(const Json::Array& events, std::uint64_t tick) {
    // What an event keeps besides its text, so that empty messages count too.
    constexpr std::size_t kEach = 256;
    net_bytes_ += events.size() * kEach;
    for (const Json& e : events)
        for (const char* key : {"data", "bytes", "name"})
            if (const Json* v = e.find(key); v && v->as_string()) net_bytes_ += v->as_string()->size();
    if (record_cut()) return;
    if (Run* run = run_of(tick)) run->net = events;
}

Json::Array InputSystem::take_authors(std::uint64_t tick) {
    Json::Array out;
    while (!queued_authors_.empty() && queued_authors_.begin()->first <= tick) {
        std::ranges::move(queued_authors_.begin()->second, std::back_inserter(out));
        queued_authors_.erase(queued_authors_.begin());
    }
    return out;
}

void InputSystem::keep_authors(const Json::Array& done, std::uint64_t tick) {
    if (done.empty()) return;
    for (const Json& one : done) net_bytes_ += write_json(one).size();
    if (record_cut()) return;
    if (Run* run = run_of(tick)) std::ranges::copy(done, std::back_inserter(run->authors));
}

void InputSystem::keep_debt(Json event, std::uint64_t tick) {
    if (record_cut()) return;
    if (Run* run = run_of(tick)) run->net.push_back(std::move(event));
}

void InputSystem::tick(SimContext& context) {
    const input::Map& m = map();
    std::optional<input::Pointer> point = engine_.devices->pointing();  // first: sample() forgets what was tapped
    input::Frame now = engine_.devices->sample(m, static_cast<float>(context.dt()));
    if (const auto it = queued_pointer_.find(context.tick()); it != queued_pointer_.end()) point = it->second;
    queued_pointer_.erase(queued_pointer_.begin(), queued_pointer_.upper_bound(context.tick()));
    // A click on the guard's notice closes it, no more. A recorded press was the game's, and stays it.
    if (!recorded_.contains(context.tick())) guard_pointer(engine_, point);
    recorded_.erase(recorded_.begin(), recorded_.upper_bound(context.tick()));
    pointer_before_ = pointer_;
    pointer_ = point;
    if (const auto kept = std::exchange(kept_pointer_, {}); kept && pointer_)
        pointer_before_ = input::Pointer{.buttons = static_cast<std::uint8_t>(kept->buttons & pointer_->buttons)};
    if (const auto it = queued_.find(context.tick()); it != queued_.end()) {
        for (const auto& [name, value] : it->second) {
            if (value.held) now[name] = value;
            else now.erase(name);
        }
    }
    queued_.erase(queued_.begin(), queued_.upper_bound(context.tick()));
    // While a field of a screen has the keyboard the game gets no actions, and none of what was held then until it is let
    // go. So what is recorded has nothing of what was typed.
    if (const bool typing = ui_typing(engine_); typing || !hushed_.empty()) {
        std::set<std::string, std::less<>> still;
        for (auto it = now.begin(); it != now.end();) {
            if (typing || hushed_.contains(it->first)) still.emplace(it->first), it = now.erase(it);
            else ++it;
        }
        hushed_ = std::move(still);
    }
    controls_ = engine_.devices->menu();
    events_.clear();
    if (const auto it = queued_events_.find(context.tick()); it != queued_events_.end()) events_ = std::move(it->second);
    queued_events_.erase(queued_events_.begin(), queued_events_.upper_bound(context.tick()));
    net_.clear();
    if (const auto it = queued_net_.find(context.tick()); it != queued_net_.end()) net_ = std::move(it->second);
    queued_net_.erase(queued_net_.begin(), queued_net_.upper_bound(context.tick()));
    previous_ = std::move(current_);
    for (const auto& [name, value] : std::exchange(kept_, {}))
        if (now.contains(name)) previous_.emplace(name, value);
    current_ = now;
    if (now.empty() && !pointer_) return;
    if (!record_.empty() && record_.back().at + record_.back().ticks == context.tick() && record_.back().frame == now && record_.back().ui.empty() &&
        record_.back().net.empty() && record_.back().authors.empty() && record_.back().pointer == pointer_) {
        ++record_.back().ticks;
    } else if (record_.size() < kMostRuns) {
        record_.push_back({.at = context.tick(), .ticks = 1, .frame = std::move(now), .pointer = pointer_});
    }
}

void InputSystem::free_cursor(bool free) {
    cursor_free_ = free;
    engine_.devices->set_cursor_free(free);
}

InputSystem::State InputSystem::action(std::string_view name) const {
    State out;
    if (const auto it = current_.find(name); it != current_.end()) out.x = it->second.x, out.y = it->second.y, out.held = it->second.held;
    if (const auto it = previous_.find(name); it != previous_.end()) out.was_held = it->second.held;
    return out;
}

void add_input(Engine::Impl& engine) {
    auto system = std::make_unique<InputSystem>(engine);
    engine.input = system.get();
    engine.systems.push_back(std::move(system));
}

Result<input::Frame> actions_of(Engine::Impl& engine, const Json& actions) {
    auto frame = input::frame_from_json(engine.input->map(), actions);
    if (!frame && !frame.error().front().path.empty()) frame.error().front().path = "actions." + frame.error().front().path;
    return frame;
}

Result<void> queue_actions(Engine::Impl& engine, input::Frame frame, std::uint64_t ticks) {
    return engine.input->queue({{.at = engine.sim.tick + 1, .ticks = ticks, .frame = std::move(frame)}});
}

void register_input_commands(Registry& registry) {
    using namespace shape;
    registry.add({.name = "sim.input", .game = true,
                  .doc = "Play without a window: set actions (input.json; defaults: move and look [x, y], jump, attack, interact, run) for some ticks of a run. "
                         "Actions not named stay with the devices, or at rest. Then sim.step.",
                  .kind = CommandKind::mutation,
                  .args = object({{"actions", any("{\"move\":[0,1],\"jump\":true}; look is degrees per tick")},
                                  {"ui", array(any("{click: name} | {change: name, value} | {submit: name, value} | {back: true} | {pause: bool}"), "Done on the screens of ui() in the first of these ticks, without a pointer; see ui.tree for names", 1, 100)},
                                  {"net", array(any("{type, peer?, name?, who?, table?, data? | bytes?, reason?}"), "What arrived over the network in the first of these ticks, as sim.recording returns it; a run that is given any opens no table", 1, 200)},
                                  {"authors", array(any("{do, author, ...}"), "What was done with authors' scripts in the first of these ticks, as sim.recording returns it, the sources with it; a run that is given any takes no other ones", 1, 1000)},
                                  {"pointer", any("{at: [x, y] in the picture, 0 to 1 from the top left, buttons?: [\"left\"], wheel?: notches, aspect?, height?: pixels of the picture}; scripts read it as input.pointer")},
                                  {"ticks", integer("For how many ticks; default 1", 1, static_cast<double>(kMostTicks))},
                                  {"at", integer("The first of them, counted from 1; default the next tick")},
                                  {"runs", array(any("{at, ticks, actions}"), "Instead of the three above: as sim.recording returns them", 1, kPage)},
                                  {"player", integer("Only 0 so far", 0, 0)},
                                  {"code_swapped", array(integer(""), "As sim.recording returns it: a recording with one is refused")}}),
                  .result = object({{"at", integer("")}, {"tick", integer("The last tick that ran")}}),
                  .permission = "sim.control", .handler = &input});
    registry.add({.name = "game.cursor", .game = true,
                  .doc = "Free the mouse cursor, for a game that is played by pointing (input.pointer), or hold it again, which is how a run begins: "
                         "a held mouse only turns (input.look).",
                  .kind = CommandKind::mutation,
                  .args = object({{"free", boolean(""), true}}),
                  .result = object({{"free", boolean("")}}),
                  .permission = "sim.control", .handler = &game_cursor});
    registry.add({.name = "sim.recording",
                  .doc = "What the actions were at each tick of the run. After sim.reset, sim.input takes the runs back: the same inputs, the same run.",
                  .kind = CommandKind::query,
                  .args = object({{"from", integer("Tick; default 1", 1)}}),
                  .result = object({{"runs", array(any("{at, ticks, actions}"), "Ticks at rest are left out")}, {"tick", integer("")},
                                    {"more_from", integer("There is more: ask again from here")},
                                    {"without", array(object({{"at", integer("The first tick for which it is so")}, {"file", string("")}, {"error", string("Why the run went on without it")},
                                                              {"came", boolean("It has come after all")}}),
                                                      "Files that the simulation reads and did not have, if any: with the same inputs the run is the same only where they are missing too")},
                                    {"cut", array(object({{"at", integer("The tick")}, {"file", string("")}}),
                                                  "Calls of scripts that ran past the processor time of one call and were cut short, if any (the first 100): from the first of them on, a replay may differ")},
                                    {"code_swapped", array(integer(""), "Ticks at which the C++ was swapped; such a run cannot be replayed")}}),
                  .handler = &recording});
}

}  // namespace aether::nexus
