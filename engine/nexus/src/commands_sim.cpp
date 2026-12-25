#include <algorithm>
#include <format>

#include "internal.h"

namespace aether::nexus {
namespace {

Reply state_reply(const Engine::Impl& engine) {
    Reply reply;
    constexpr std::array<std::string_view, 3> kNames{"stopped", "playing", "paused"};
    reply.result.set("state", kNames[static_cast<std::size_t>(engine.sim.state)]).set("tick", engine.sim.tick);
    return reply;
}

}  // namespace

void forget_run(Engine::Impl& engine) {
    if (!engine.sim.meshes.empty()) ++engine.meshes_version;
    engine.sim = Simulation{};
    for (const auto& system : engine.systems) system->reset();
}

void fork_running(Engine::Impl& engine) {
    forget_run(engine);
    engine.sim.world = engine.authored.fork();
    engine.sim.state = Simulation::State::paused;
}

void restart_run(Engine::Impl& engine) {
    const auto state = engine.sim.state;
    const auto next = engine.sim.next_tick;
    // Out of a level into the authored scene: for the picture another world, see render_state.
    const bool another_scene = engine.sim.level && engine.sim.level_path != engine.scene_path;
    engine.restarting = true;
    fork_running(engine);
    engine.restarting = false;
    if (another_scene) ++engine.levels;
    engine.sim.state = state;
    engine.sim.next_tick = next;
}

// Like a restart, in another scene: the clock, the input and its record go on.
void change_level(Engine::Impl& engine) {
    Simulation::Level next = std::move(*engine.sim.next_level);
    const auto state = engine.sim.state;
    const auto next_tick = engine.sim.next_tick;
    const std::uint64_t tick = engine.sim.tick, still = engine.sim.still;
    auto without = std::move(engine.sim.without);
    auto cut = std::move(engine.sim.cut);
    const std::uint64_t cuts = engine.sim.cuts;
    engine.restarting = engine.changing_level = true;
    forget_run(engine);
    engine.restarting = engine.changing_level = false;
    engine.sim.state = state;
    engine.sim.next_tick = next_tick;
    engine.sim.tick = tick;
    engine.sim.still = still;
    engine.sim.without = std::move(without);
    engine.sim.cut = std::move(cut);
    engine.sim.cuts = cuts;
    engine.sim.level = std::move(next.world);
    engine.sim.level_path = std::move(next.path);
    engine.sim.carried = std::move(next.carried);
    engine.sim.world = engine.sim.level->fork();
    want_assets(engine);
    engine.level_changed = true;
    ++engine.levels;
}

// A shipped game holds still and tells its player to end it. Elsewhere there is no program to end: the run ends.
void quit_run(Engine::Impl& engine) {
#ifdef AETHER_SHIPPED
    engine.quit_asked = true;
    if (engine.sim.state != Simulation::State::stopped) engine.sim.state = Simulation::State::paused;
#else
    forget_run(engine);
    engine.logger.log(LogLevel::info, "sim", "game.quit: the run is stopped and the engine goes on; an exported game would end here");
#endif
}

namespace {

Result<Reply> quit(Call& call) {
    Engine::Impl& engine = call.engine;
    const bool later = engine.must_wait();
    if (later) engine.sim.quit = true;
    else quit_run(engine);
    Reply reply = state_reply(engine);
#ifdef AETHER_SHIPPED
    reply.result.set("note", !later ? "the game ends" : engine.ticking ? "the game ends when this tick is over" : "the game ends when its code has returned");
#else
    reply.result.set("note", later && !engine.ticking ? "the run stops when the game's code has returned; the engine goes on (an exported game would end here)"
                             : later ? "the run stops when this tick is over; the engine goes on (an exported game would end here)"
                                   : "the run is stopped and the engine goes on (an exported game would end here)");
#endif
    return reply;
}

Result<Reply> restart(Call& call) {
    Engine::Impl& engine = call.engine;
    if (engine.sim.state == Simulation::State::stopped) return fail(ErrorCode::invalid_value, "simulation is stopped");
    const bool later = engine.must_wait();
    if (later) engine.sim.restart = true, engine.sim.load.clear(), engine.sim.next_level.reset();
    else restart_run(engine);
    Reply reply = state_reply(engine);
    if (later && !engine.ticking) reply.result.set("note", "it starts again when the game's code has returned");
    return reply;
}

Result<Reply> play(Call& call) {
    Engine::Impl& engine = call.engine;
    if (engine.sim.state == Simulation::State::stopped) fork_running(engine);
    if (engine.sim.state != Simulation::State::playing) {
        engine.sim.state = Simulation::State::playing;
        engine.sim.next_tick = Clock::now();
    }
    return state_reply(engine);
}

Result<Reply> pause(Call& call) {
    Engine::Impl& engine = call.engine;
    if (engine.sim.state == Simulation::State::stopped) {
        return fail(ErrorCode::invalid_value, "simulation is stopped");
    }
    engine.sim.state = Simulation::State::paused;
    return state_reply(engine);
}

// What sim.step is asked to report from every tick.
struct Watch {
    std::string entity;
    const scene::ComponentSchema* component = nullptr;
    const scene::FieldSchema* field = nullptr;  // null: the whole component
};
constexpr std::size_t kMostValues = 10'000, kMostTimed = 3'600, kMostBytes = 4u << 20, kMostLines = 50;

Result<std::vector<Watch>> watches(const Json* given, std::uint64_t ticks) {
    std::vector<Watch> out;
    if (!given) return out;
    for (const Json& one : *given->as_array()) {
        const std::string at = index_path("watch", out.size());
        Watch w{.entity = *one.find("entity")->as_string(), .component = scene::find_component(*one.find("component")->as_string())};
        if (const Json* name = one.find("field")) {
            const auto it = std::ranges::find(w.component->fields, std::string_view(*name->as_string()), &scene::FieldSchema::name);
            if (it == w.component->fields.end()) return fail(ErrorCode::invalid_value, std::format("{} has no field {}", w.component->name, *name->as_string()), at + ".field");
            w.field = &*it;
        }
        out.push_back(std::move(w));
    }
    if (ticks * out.size() > kMostValues)
        return fail(ErrorCode::limit_exceeded, std::format("{} ticks of {} values are more than {}; step less or watch less", ticks, out.size(), kMostValues), "watch");
    return out;
}

Json watched(const World& world, const Watch& w) {
    const auto id = world.resolve(w.entity);
    if (!id || !world.alive(*id)) return Json();
    const auto value = world.component(*id, w.component->type);
    if (!value) return Json();
    Json all = scene::component_to_json(*value);
    if (!w.field) return all;
    const Json* one = all.find(w.field->name);
    return one ? *one : Json();
}

Result<Reply> step(Call& call) {
    Engine::Impl& engine = call.engine;
    std::uint64_t ticks = 1;
    if (const Json* v = call.args.find("ticks")) ticks = static_cast<std::uint64_t>(*v->as_number());
    const Json* times = call.args.find("times");
    const bool timed = times && *times->as_bool();
    if (timed && ticks > kMostTimed) return fail(ErrorCode::limit_exceeded, std::format("times are given for at most {} ticks", kMostTimed), "times");
    auto wanted = watches(call.args.find("watch"), ticks);
    if (!wanted) return fail(std::move(wanted.error()));
    std::optional<input::Frame> actions;
    if (const Json* given = call.args.find("actions")) {
        auto frame = actions_of(engine, *given);
        if (!frame) return fail(std::move(frame.error()));
        actions = std::move(*frame);
    }
    if (engine.sim.state == Simulation::State::stopped) fork_running(engine);
    engine.sim.state = Simulation::State::paused;
    Json samples = Json::make_array(), spent = Json::make_array();
    std::vector<double> took;
    std::size_t bytes = 0;
    std::uint64_t done = 0;
    if (actions)
        if (auto queued = queue_actions(engine, std::move(*actions), ticks); !queued) return fail(std::move(queued.error()));
    const auto newest = engine.logger.query({.limit = 1});
    const std::uint64_t logged_before = newest.empty() ? 0 : newest.back().sequence;
    static_cast<void>(take_broken_scripts(engine));
    Reply reply;
    for (; done < ticks; ++done) {
        if (auto live = call.checkpoint(); !live) {
            // Ticks already run stay run.
            Errors errors = std::move(live.error());
            errors.front().message = std::format("stopped after {} of {} ticks", done, ticks);
            return fail(std::move(errors));
        }
        took.clear();
        engine.run_tick(timed ? &took : nullptr);
        if (engine.quit_asked || engine.sim.state == Simulation::State::stopped) {  // game.quit: no further ticks
            ++done;
            break;
        }
        if (!wanted->empty()) {
            Json values = Json::make_array();
            for (const Watch& w : *wanted) {
                Json value = watched(*engine.sim.world, w);
                bytes += write_json(value).size();
                values.push(std::move(value));
            }
            if (bytes > kMostBytes) return fail(ErrorCode::limit_exceeded, std::format("the values are more than {} MB; stopped after {} ticks", kMostBytes >> 20, done + 1), "watch");
            samples.push(Json(Json::Object{{"tick", engine.sim.tick}, {"values", std::move(values)}}));
        }
        if (timed) {
            double all = 0;
            Json systems = Json::make_object();
            for (std::size_t i = 0; i < took.size(); ++i) {
                all += took[i];
                const std::string name(engine.systems[i]->name());
                const Json* before = systems.find(name);
                systems.set(name, took[i] + (before ? before->as_number().value_or(0) : 0));
            }
            spent.push(Json(Json::Object{{"tick", engine.sim.tick}, {"ms", all}, {"systems", std::move(systems)}}));
        }
    }
    reply = state_reply(engine);
    reply.result.set("stepped", done);
    if (!wanted->empty()) reply.result.set("samples", std::move(samples));
    if (timed) reply.result.set("times", std::move(spent));
    // What the ticks said, so that one call tells how it went.
    Json lines = Json::make_array();
    std::size_t shown = 0, left_out = 0;
    for (const LogRecord& r : engine.logger.query({.after_sequence = logged_before, .limit = 100'000, .from_oldest = true})) {
        if (r.category == "command") continue;
        if (shown == kMostLines) {
            ++left_out;
            continue;
        }
        ++shown;
        constexpr std::array<std::string_view, 5> kLevels{"trace", "debug", "info", "warn", "error"};
        std::string_view text = r.message;
        std::string cut;
        if (text.size() > 500) {
            std::size_t end = 500;
            while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;  // not within a character
            cut = std::string(text.substr(0, end)) + " …";
            text = cut;
        }
        lines.push(Json(Json::Object{{"level", std::string(kLevels[static_cast<std::size_t>(r.level)])}, {"category", r.category}, {"message", std::string(text)}}));
    }
    if (shown) reply.result.set("log", std::move(lines));
    if (left_out) reply.result.set("log_left_out", left_out);
    if (Json broke = take_broken_scripts(engine); !broke.as_array()->empty()) reply.result.set("broke", std::move(broke));
    for (Json& warning : script_warnings(engine)) reply.warnings.push_back(std::move(warning));
    return reply;
}

Result<Reply> reset(Call& call) {
    forget_run(call.engine);
    return state_reply(call.engine);
}

Result<Reply> keep(Call& call) {
    Engine::Impl& engine = call.engine;
    if (!engine.sim.world) return fail(ErrorCode::not_found, "simulation is stopped; there is nothing to keep");
    if (engine.sim.level)
        return fail(ErrorCode::invalid_value, "the run is in " + engine.sim.level_path + ", not in the authored scene: open that scene to change it");
    const Json::Array& entities = *call.args.find("entities")->as_array();
    const Json::Array& components = *call.args.find("components")->as_array();
    // Forwarding would send the values back where they came from.
    return mutate(call, "sim.keep", "keep", [&](Editor& editor, Reply& reply) -> Result<void> {
        const World& running = *engine.sim.world;
        Errors errors;
        std::size_t kept = 0;
        for (std::size_t i = 0; i < entities.size(); ++i) {
            const std::string at = index_path("entities", i);
            auto id = editor.world().resolve(*entities[i].as_string());
            if (!id || !running.alive(*id)) {
                add_error(errors, {.code = ErrorCode::not_found, .message = "not in both worlds", .path = at,
                                   .got = summarize(entities[i])});
                continue;
            }
            for (const Json& name : components) {
                const ComponentType type = scene::find_component(*name.as_string())->type;
                const auto value = running.component(*id, type);
                Result<void> done;
                if (value) done = editor.set(*id, *value, at);
                else if (editor.world().component(*id, type)) done = editor.remove(*id, type);
                else continue;
                if (!done) {
                    for (Error& e : done.error()) add_error(errors, std::move(e));
                } else {
                    ++kept;
                }
            }
        }
        if (!errors.empty()) return fail(std::move(errors));
        reply.result.set("kept", kept);
        return {};
    }, false);
}

}  // namespace

void register_sim_commands(Registry& registry) {
    using namespace shape;
    const Shape state = object({{"state", string("stopped, playing or paused")}, {"tick", integer("")}});
    const auto control = [&](std::string name, std::string doc, Shape args, Result<Reply> (*handler)(Call&), bool game = false) {
        registry.add({.name = std::move(name), .game = game, .doc = std::move(doc), .kind = CommandKind::mutation,
                      .args = std::move(args), .result = state, .permission = "sim.control", .handler = handler});
    };
    control("sim.play",
            "Run the simulation on a copy of the authored world (the running world). Edits made meanwhile are "
            "forwarded to it, except to values the simulation drives.",
            object({}), &play, true);
    control("sim.pause", "Stop the clock; the running world is kept.", object({}), &pause);
    registry.add({.name = "sim.step", .game = true,
                  .doc = "Advance exactly N fixed ticks, then stay paused. Starts a paused run if stopped. Takes the input for them, and returns what they "
                         "logged and which scripts broke; scripts that do not run are warnings. Can report values and times of every tick.",
                  .kind = CommandKind::mutation,
                  .args = object({{"ticks", integer("Default 1", 1, 36'000)},
                                  {"watch", array(object({{"entity", string("ID or /path"), true}, {"component", component_name(""), true},
                                                          {"field", string("Default: the whole component")}}),
                                                  "Values to read after every tick; ticks times these is at most 10000", 1, 64)},
                                  {"times", boolean("Report what each tick took; at most 3600 ticks")},
                                  {"actions", map("Actions held for these ticks, as sim.input takes them")}}),
                  .result = object({{"state", string("paused")}, {"tick", integer("")}, {"stepped", integer("")},
                                    {"samples", array(object({{"tick", integer("")}, {"values", array(any(""), "In the order of watch; null: no such entity or component then")}}), "With watch")},
                                    {"times", array(object({{"tick", integer("")}, {"ms", number("All systems together")}, {"systems", map("ms by system")}}), "With times")},
                                    {"log", array(object({{"level", string("")}, {"category", string("")}, {"message", string("")}}), "What was logged in these ticks, the first 50 lines")},
                                    {"log_left_out", integer("Lines beyond those")},
                                    {"broke", array(map("entity, file, message"), "Scripts switched off in these ticks")}}),
                  .permission = "sim.control", .handler = &step});
    control("game.restart",
            "The run goes back to its first tick, playing or paused as it was: the running world as authored now, the same random numbers. "
            "From a script it happens when the tick is over. The record of inputs (sim.recording) begins anew. It begins the game anew, "
            "in the first scene: to try a level again, game.load_level with the same path and value.",
            object({}), &restart, true);
    control("sim.reset", "Discard the running world. The authored world is untouched.", object({}), &reset);
    registry.add({.name = "game.quit", .game = true,
                  .doc = "End the game, as the Quit button of a menu does. In an exported game the window closes and the program ends, after "
                         "what the tick has begun (a game.save of the same tick is written). Under `aether run` the run stops and the engine goes on.",
                  .kind = CommandKind::mutation,
                  .args = object({}),
                  .result = object({{"state", string("stopped, playing or paused")}, {"tick", integer("")}, {"note", string("What happens")}}),
                  .permission = "sim.control", .handler = &quit});
    registry.add({.name = "sim.keep",
                  .doc = "Copy chosen components from the running world into the authored world, as an undoable commit.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entities", array(string("ID or /path"), "Entities to copy from", 1, 10'000), true},
                                  {"components", array(component_name(""), "Components to copy", 1), true}}),
                  .result = object({{"kept", integer("Components copied")}, {"entry", integer("Journal entry")}}),
                  .permission = "scene.write", .undoable = true, .dry_run = true, .handler = &keep});
}

}  // namespace aether::nexus
