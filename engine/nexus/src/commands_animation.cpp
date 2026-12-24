// Animators in the simulation, the poses that pictures show, and the command that asks how far a clip is.

#include <algorithm>
#include <cmath>
#include <format>
#include <map>

#include "aether/animation/player.h"
#include "aether/assets/database.h"
#include "internal.h"

namespace aether::nexus {

// The poses of both worlds, and the rigs and clips they share. The authored world is never moved on, so its Animators show
// what their components say.
struct AnimationState {
    explicit AnimationState(const Engine::Impl& engine) : library([&engine] { return engine.asset_database(); }) {}
    animation::Library library;
    animation::Player authored{library}, running{library};
};

animation::Library& Engine::Impl::clips() const {
    animation->library.refresh(assets_version);
    return animation->library;
}

animation::Player& Engine::Impl::poses(bool running) const {
    clips();
    return running ? animation->running : animation->authored;
}

std::vector<Engine::Impl::ClipState> Engine::Impl::clip_states(EntityId animator) const {
    std::vector<ClipState> out;
    if (!sim.world || !sim.world->alive(animator) || sim.world->get<scene::Animator>(animator) == nullptr) return out;
    animation::Player& player = poses(true);
    if (player.find(animator) == nullptr) player.look(*sim.world);
    const animation::Figure* figure = player.find(animator);
    for (const animation::Playing& p : player.playing(*sim.world, animator)) {
        ClipState one{.clip = p.clip, .seconds = p.seconds, .loop = p.loop, .speed = p.speed, .weight = p.weight()};
        for (const animation::Pose& on : figure->poses) {
            if (p.clip.empty()) break;
            const auto& found = animation->library.clip(p.clip, on.rig);
            if (!found.clip) continue;
            one.length = static_cast<double>(found.clip->seconds());
            if (p.loop && one.length > 0) one.seconds -= std::floor(one.seconds / one.length) * one.length;
            one.seconds = std::clamp(one.seconds, 0.0, one.length);
            one.ended = !p.loop && (p.speed < 0 ? one.seconds <= 0 : one.seconds >= one.length);
            break;
        }
        out.push_back(std::move(one));
    }
    return out;
}

Result<scene::Animator> Engine::Impl::played(const World& world, EntityId animator, const Play& what) const {
    const auto* now = world.get<scene::Animator>(animator);
    if (now == nullptr) return fail(ErrorCode::not_found, "the entity has no Animator", "entity");
    if (what.clip.empty()) return fail(ErrorCode::invalid_value, "name a clip", "clip");
    animation::Library& library = clips();
    std::shared_ptr<const animation::Rig> rig;
    std::string of_meshes;
    std::vector<EntityId> open{animator};
    while (!open.empty() && !rig) {
        const EntityId e = open.back();
        open.pop_back();
        if (e != animator && world.get<scene::Animator>(e) != nullptr) continue;
        if (const auto* m = world.get<scene::MeshRenderer>(e); m != nullptr && (rig = library.rig(m->mesh))) of_meshes = m->mesh.substr(0, m->mesh.find('#'));
        const std::vector<EntityId> below = world.children(e);
        open.insert(open.end(), below.rbegin(), below.rend());
    }
    std::vector<std::string> references;
    if (what.clip.contains('#')) {
        references = {what.clip};
    } else {
        for (const std::string& file : {now->clip.substr(0, now->clip.find('#')), of_meshes})
            if (!file.empty()) references.push_back(file + "#animation/" + what.clip);
        if (references.empty())
            return fail({.code = ErrorCode::not_found, .message = std::format("there is no mesh with joints below the entity whose file could have a clip '{}'", what.clip),
                         .path = "clip", .hint = "Give the whole reference, such as models/knight.glb#animation/Idle"});
    }
    scene::Animator out = *now;
    std::string problem;
    for (const std::string& reference : references) {
        const auto on = rig ? rig : library.rig(reference);
        const animation::Library::ClipFound found = on ? library.clip(reference, on) : animation::Library::ClipFound{};
        if (!found.clip && !found.problem.empty()) {
            problem = found.problem;
            continue;
        }
        // It is there, or its file is still being imported and will show it then.
        out.clip = reference;
        out.blend_time = what.blend.value_or(out.blend_time);
        out.speed = what.speed.value_or(out.speed);
        out.time = what.time.value_or(out.time);
        out.loop = what.loop.value_or(out.loop);
        out.restart = out.restart >= 1e6f ? 0.0f : std::floor(out.restart) + 1;
        return out;
    }
    return fail(ErrorCode::not_found, problem, "clip");
}

namespace {

class AnimationSystem final : public SimSystem {
public:
    explicit AnimationSystem(Engine::Impl& engine) : engine_(engine) {}
    std::string_view name() const override { return "animation"; }
    void reset() override {
        engine_.poses(true).forget();
        told_.clear();
    }
    bool game_time() const override { return true; }
    void tick(SimContext& context) override {
        const scene::World& world = context.world();
        animation::Player& player = engine_.poses(true);
        player.advance(world, context.dt());
        player.look(world);
        for (const animation::SocketPlace& s : player.sockets()) {
            const scene::Transform there = animation::socket_transform(world, s);
            if (const auto* now = world.get<scene::Transform>(s.entity); now != nullptr && *now == there) continue;
            if (auto set = context.set(s.entity, there); !set) tell(world, s.entity, set.error().front().message);
        }
        for (const animation::Player::Problem& p : player.problems()) tell(world, p.entity, p.message);
        // Heard in the tick in which the clip passes them, with the sockets in place.
        script_events(engine_, context, player.fired());
    }

private:
    void tell(const scene::World& world, EntityId id, const std::string& problem) {
        std::string& told = told_[id];
        if (told == problem) return;
        told = problem;
        engine_.logger.log(LogLevel::warn, "animation", world.path(id).value_or(to_string(id)) + ": " + problem);
    }

    Engine::Impl& engine_;
    std::map<EntityId, std::string> told_;
};

Result<Reply> animation_state(Call& call) {
    Engine::Impl& engine = call.engine;
    if (!engine.sim.world) return fail({.code = ErrorCode::invalid_value, .message = "simulation is stopped", .hint = "sim.play or sim.step starts a run"});
    const World& world = *engine.sim.world;
    const std::string& reference = *call.args.find("entity")->as_string();
    const auto id = world.resolve(reference);
    if (!id || !world.alive(*id)) return fail(ErrorCode::not_found, "there is no such entity in the running world", "entity");
    if (world.get<scene::Animator>(*id) == nullptr) return fail(ErrorCode::not_found, "the entity has no Animator", "entity");
    animation::Player& player = engine.poses(true);
    player.look(world);
    Json list = Json::make_array();
    for (const Engine::Impl::ClipState& s : engine.clip_states(*id)) {
        Json one = Json::make_object();
        one.set("clip", s.clip).set("weight", static_cast<double>(s.weight)).set("loop", s.loop).set("speed", static_cast<double>(s.speed)).set("seconds", s.seconds);
        if (s.length > 0) one.set("length", s.length).set("ended", s.ended);
        list.push(std::move(one));
    }
    Reply reply;
    reply.result.set("playing", std::move(list));
    for (const animation::Player::Problem& p : player.problems())
        if (p.entity == *id) reply.warnings.push_back(p.message);
    return reply;
}

Result<Reply> animator_play(Call& call) {
    return mutate(call, "animator.play", "commit", [&](Editor& editor, Reply& reply) -> Result<void> {
        const std::string& reference = *call.args.find("entity")->as_string();
        const auto id = editor.world().resolve(reference);
        if (!id || !editor.world().alive(*id)) return fail(ErrorCode::not_found, "there is no such entity", "entity");
        editor.note_read(*id, bit(scene::ComponentType::animator));  // it changes only a part of it
        Engine::Impl::Play what{.clip = *call.args.find("clip")->as_string()};
        const auto number = [&](std::string_view key) -> std::optional<float> {
            const Json* given = call.args.find(key);
            return given ? std::optional(static_cast<float>(*given->as_number())) : std::nullopt;
        };
        what.blend = number("blend");
        what.speed = number("speed");
        what.time = number("time");
        if (const Json* loop = call.args.find("loop")) what.loop = *loop->as_bool();
        auto next = call.engine.played(editor.world(), *id, what);
        if (!next) return fail(std::move(next.error()));
        reply.result.set("clip", next->clip);
        return editor.set(*id, std::move(*next), "");
    });
}

}  // namespace

void add_animation(Engine::Impl& engine) {
    engine.animation = std::make_shared<AnimationState>(engine);
    engine.systems.push_back(std::make_unique<AnimationSystem>(engine));
}

void register_animation_commands(Registry& registry) {
    using namespace shape;
    registry.add({.name = "animator.play", .game = true,
                  .doc = "Play a clip from its start on an entity with an Animator, also the one that it is in already. It sets Animator.clip and what else is given, and "
                         "counts Animator.restart. A running simulation goes over to it from what it shows, unless a script sets that Animator there.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entity", string("ID or /path of the entity with the Animator"), true},
                                  {"clip", string("Its name, such as Attack, for one in the file of the clip before or of the meshes; or a whole reference"), true},
                                  {"blend", number("Seconds from what is shown to this clip. Default: as before", 0, 60)}, {"loop", boolean("false: once, then it stays at the end. Default: as before")},
                                  {"speed", number("Default: as before", -100, 100)}, {"time", number("Seconds into the clip where it starts. Default: as before", 0, 1e5)}}),
                  .result = object({{"clip", string("Reference")}, {"entry", integer("Journal entry, for txn.undo")}}),
                  .permission = "scene.write", .undoable = true, .dry_run = true, .in_txn = true, .handler = &animator_play});
    registry.add({.name = "sim.animation", .game = true,
                  .doc = "Which clips an Animator is in, in the running world, and how far. The last is what its component names; those before it are being left. "
                         "animator.play plays something; assets.inspect of a model lists its clips.",
                  .kind = CommandKind::query,
                  .args = object({{"entity", string("ID or /path of the entity with the Animator"), true}}),
                  .result = object({{"playing", array(object({{"clip", string("Reference; empty: the pose in the file")}, {"seconds", number("Into the clip")}, {"length", number("s; missing while the file is not imported")},
                                                              {"ended", boolean("It does not loop and has come to its end")}, {"loop", boolean("")}, {"speed", number("")},
                                                              {"weight", number("How much it covers those before it")}}), "")}}),
                  .handler = &animation_state});
}

}  // namespace aether::nexus
