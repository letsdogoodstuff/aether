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

Result<Reply> input(Call& call) {
    Engine::Impl& engine = call.engine;
    InputSystem& system = *engine.input;
    const Json* actions = call.args.find("actions");
    const Json* runs = call.args.find("runs");
    if ((actions != nullptr) == (runs != nullptr)) return fail(ErrorCode::invalid_value, "give either actions or runs", "actions");
    if (const Json* player = call.args.find("player"); player && player->as_number().value_or(0) != 0)
        return fail(ErrorCode::invalid_value, "there is one player so far: 0", "player");
    const input::Map& map = system.map();
    std::vector<InputSystem::Run> wanted;
    const auto add = [&](const Json& from, const Json* at, const Json* ticks, const std::string& path) -> Result<void> {
        auto frame = input::frame_from_json(map, from);
        if (!frame) {
            if (!path.empty()) frame.error().front().path = path + "." + frame.error().front().path;
            return fail(std::move(frame.error()));
        }
        InputSystem::Run run{.at = at ? at->as_uint().value_or(0) : engine.sim.tick + 1,
                             .ticks = ticks ? ticks->as_uint().value_or(0) : 1, .frame = std::move(*frame)};
        if (run.at == 0 || run.ticks == 0 || run.ticks > kMostTicks)
            return fail(ErrorCode::invalid_value, std::format("at counts ticks from 1; ticks is 1 to {}", kMostTicks), path.empty() ? "ticks" : path);
        wanted.push_back(std::move(run));
        return {};
    };
    if (actions) {
        if (auto r = add(*actions, call.args.find("at"), call.args.find("ticks"), ""); !r) return fail(std::move(r.error()));
    } else {
        const Json::Array& list = *runs->as_array();
        for (std::size_t i = 0; i < list.size(); ++i) {
            const Json* a = list[i].find("actions");
            if (!a) return fail(ErrorCode::invalid_value, "a run is {at, ticks, actions}", index_path("runs", i));
            if (auto r = add(*a, list[i].find("at"), list[i].find("ticks"), index_path("runs", i)); !r) return fail(std::move(r.error()));
        }
    }
    if (auto ok = system.queue(wanted); !ok) return fail(std::move(ok.error()));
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
        list.push(std::move(one));
        ++listed;
    }
    Reply reply;
    reply.result.set("runs", std::move(list)).set("tick", engine.sim.tick);
    if (more) reply.result.set("more_from", more);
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
    // A run restarted by a key must not see that key pressed again while it is still down.
    if (!engine_.restarting) previous_.clear(), current_.clear();
    record_.clear();
    kept_.clear();
    // What was asked for before the run began is for the run that begins.
    if (!early_) queued_.clear();
    early_ = false;
    if (!engine_.sim.world) map_.reset();  // input.json is read again for the next run
}

Result<void> InputSystem::queue(const std::vector<Run>& runs) {
    std::uint64_t total = queued_.size();
    for (const Run& r : runs) total += r.ticks;
    if (total > 10 * kMostTicks) return fail(ErrorCode::limit_exceeded, "too many ticks of input are waiting", "ticks");
    if (!engine_.sim.world) early_ = true;
    for (const Run& r : runs)
        for (std::uint64_t t = 0; t < r.ticks; ++t)
            for (const auto& [name, value] : r.frame) queued_[r.at + t][name] = value;
    return {};
}

void InputSystem::tick(SimContext& context) {
    const input::Map& m = map();
    input::Frame now = engine_.devices->sample(m, static_cast<float>(context.dt()));
    if (const auto it = queued_.find(context.tick()); it != queued_.end()) {
        for (const auto& [name, value] : it->second) {
            if (value.held) now[name] = value;
            else now.erase(name);
        }
    }
    queued_.erase(queued_.begin(), queued_.upper_bound(context.tick()));
    previous_ = std::move(current_);
    for (const auto& [name, value] : std::exchange(kept_, {}))
        if (now.contains(name)) previous_.emplace(name, value);
    current_ = now;
    if (now.empty()) return;
    if (!record_.empty() && record_.back().at + record_.back().ticks == context.tick() && record_.back().frame == now) {
        ++record_.back().ticks;
    } else if (record_.size() < kMostRuns) {
        record_.push_back({.at = context.tick(), .ticks = 1, .frame = std::move(now)});
    }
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

void register_input_commands(Registry& registry) {
    using namespace shape;
    registry.add({.name = "sim.input", .game = true,
                  .doc = "Play without a window: set actions (input.json; defaults: move and look [x, y], jump, attack, interact, run) for some ticks of a run. "
                         "Actions not named stay with the devices, or at rest. Then sim.step.",
                  .kind = CommandKind::mutation,
                  .args = object({{"actions", any("{\"move\":[0,1],\"jump\":true}; look is degrees per tick")},
                                  {"ticks", integer("For how many ticks; default 1", 1, static_cast<double>(kMostTicks))},
                                  {"at", integer("The first of them, counted from 1; default the next tick")},
                                  {"runs", array(any("{at, ticks, actions}"), "Instead of the three above: as sim.recording returns them", 1, kPage)},
                                  {"player", integer("Only 0 so far", 0, 0)}}),
                  .result = object({{"at", integer("")}, {"tick", integer("The last tick that ran")}}),
                  .permission = "sim.control", .handler = &input});
    registry.add({.name = "sim.recording",
                  .doc = "What the actions were at each tick of the run. After sim.reset, sim.input takes the runs back: the same inputs, the same run.",
                  .kind = CommandKind::query,
                  .args = object({{"from", integer("Tick; default 1", 1)}}),
                  .result = object({{"runs", array(any("{at, ticks, actions}"), "Ticks at rest are left out")}, {"tick", integer("")},
                                    {"more_from", integer("There is more: ask again from here")}}),
                  .handler = &recording});
}

}  // namespace aether::nexus
