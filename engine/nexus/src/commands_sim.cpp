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

void forget_run(Engine::Impl& engine) {
    engine.sim = Simulation{};
    for (const auto& system : engine.systems) system->reset();
}

}  // namespace

void fork_running(Engine::Impl& engine) {
    forget_run(engine);
    engine.sim.world = engine.authored.fork();
    engine.sim.state = Simulation::State::paused;
}

namespace {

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

Result<Reply> step(Call& call) {
    Engine::Impl& engine = call.engine;
    std::uint64_t ticks = 1;
    if (const Json* v = call.args.find("ticks")) ticks = static_cast<std::uint64_t>(*v->as_number());
    if (engine.sim.state == Simulation::State::stopped) fork_running(engine);
    engine.sim.state = Simulation::State::paused;
    std::uint64_t done = 0;
    Reply reply;
    for (; done < ticks; ++done) {
        if (auto live = call.checkpoint(); !live) {
            // Ticks already run stay run.
            Errors errors = std::move(live.error());
            errors.front().message = std::format("stopped after {} of {} ticks", done, ticks);
            return fail(std::move(errors));
        }
        engine.run_tick();
    }
    reply = state_reply(engine);
    reply.result.set("stepped", done);
    return reply;
}

Result<Reply> reset(Call& call) {
    forget_run(call.engine);
    return state_reply(call.engine);
}

Result<Reply> keep(Call& call) {
    Engine::Impl& engine = call.engine;
    if (!engine.sim.world) return fail(ErrorCode::not_found, "simulation is stopped; there is nothing to keep");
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
    const auto control = [&](std::string name, std::string doc, Shape args, Result<Reply> (*handler)(Call&)) {
        registry.add({.name = std::move(name), .doc = std::move(doc), .kind = CommandKind::mutation,
                      .args = std::move(args), .result = state, .permission = "sim.control", .handler = handler});
    };
    control("sim.play",
            "Run the simulation on a copy of the authored world (the running world). Edits made meanwhile are "
            "forwarded to it, except to values the simulation drives.",
            object({}), &play);
    control("sim.pause", "Stop the clock; the running world is kept.", object({}), &pause);
    control("sim.step", "Advance exactly N fixed ticks, then stay paused. Starts a paused run if stopped.",
            object({{"ticks", integer("Default 1", 1, 36'000)}}), &step);
    control("sim.reset", "Discard the running world. The authored world is untouched.", object({}), &reset);
    registry.add({.name = "sim.keep",
                  .doc = "Copy chosen components from the running world into the authored world, as an undoable commit.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entities", array(string("ID or /path"), "Entities to copy from", 1, 10'000), true},
                                  {"components", array(component_name(""), "Components to copy", 1), true}}),
                  .result = object({{"kept", integer("Components copied")}, {"entry", integer("Journal entry")}}),
                  .permission = "scene.write", .undoable = true, .dry_run = true, .handler = &keep});
}

}  // namespace aether::nexus
