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
    const auto add = [&](const animation::Playing& p, int layer, float weight) {
        ClipState one{.clip = p.clip, .seconds = p.seconds, .loop = p.loop, .speed = p.speed, .weight = weight, .layer = layer, .from = p.from, .additive = p.additive};
        for (const animation::Pose& on : figure->poses) {
            if (p.clip.empty()) break;
            const auto& found = animation->library.clip(p.clip, on.rig);
            if (!found.clip) continue;
            one.length = static_cast<double>(found.clip->seconds());
            if (p.loop && one.length > 0) one.seconds -= std::floor(one.seconds / one.length) * one.length;
            one.seconds = std::clamp(one.seconds, 0.0, one.length);
            one.ended = !p.loop && (p.speed < 0 ? one.seconds <= 0 : one.seconds >= one.length);
            // Of a slot: how much of the pose it has just now, which the fade at its end takes away.
            if (layer >= 0) one.weight *= p.left(one.length);
            break;
        }
        out.push_back(std::move(one));
    };
    for (const animation::Playing& p : player.playing(*sim.world, animator)) add(p, -1, p.weight());
    const animation::Slots slots = player.slots(*sim.world, animator);
    for (std::size_t k = 0; k < slots.size(); ++k) {
        std::vector<float> weights(slots[k].size());
        float uncovered = 1;
        for (std::size_t i = slots[k].size(); i-- > 0;) {
            const float cover = uncovered * slots[k][i].weight();
            uncovered -= cover;
            weights[i] = slots[k][i].clip.empty() ? 0.0f : cover * slots[k][i].share;
        }
        for (std::size_t i = 0; i < slots[k].size(); ++i) add(slots[k][i], static_cast<int>(k), weights[i]);
    }
    return out;
}

Result<scene::Animator> Engine::Impl::played(const World& world, EntityId animator, const Play& what) const {
    const auto* now = world.get<scene::Animator>(animator);
    if (now == nullptr) return fail(ErrorCode::not_found, "the entity has no Animator", "entity");
    if (what.clip.empty() && !what.layer) return fail(ErrorCode::invalid_value, "name a clip", "clip");
    if (what.layer && *what.layer >= scene::kAnimatorLayers)
        return fail(ErrorCode::invalid_value, std::format("there is no layer {}: an Animator has layers 0 to {}", *what.layer, scene::kAnimatorLayers - 1), "layer");
    if (!what.layer && (what.from || what.weight || what.blend_out || what.additive || what.reference))
        return fail(ErrorCode::invalid_value, "from, weight, additive, reference and blend_out are of a layer: name one, 0 to 3", "layer");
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
    // The whole reference of a clip given by its name or by a whole reference. `before`: what was named there last.
    const auto resolve = [&](const std::string& name, const std::string& before, std::string_view path) -> Result<std::string> {
        std::vector<std::string> references;
        if (name.contains('#')) {
            references = {name};
        } else {
            for (const std::string& file : {before.substr(0, before.find('#')), now->clip.substr(0, now->clip.find('#')), of_meshes})
                if (!file.empty()) references.push_back(file + "#animation/" + name);
            if (references.empty())
                return fail({.code = ErrorCode::not_found, .message = std::format("there is no mesh with joints below the entity whose file could have a clip '{}'", name),
                             .path = std::string(path), .hint = "Give the whole reference, such as models/knight.glb#animation/Idle"});
        }
        std::string problem;
        for (const std::string& reference : references) {
            const auto on = rig ? rig : library.rig(reference);
            const animation::Library::ClipFound found = on ? library.clip(reference, on) : animation::Library::ClipFound{};
            if (!found.clip && !found.problem.empty()) {
                problem = found.problem;
                continue;
            }
            return reference;  // it is there, or its file is still being imported and will show it then
        }
        return fail(ErrorCode::not_found, problem, std::string(path));
    };
    scene::Animator out = *now;
    const auto next = [](float restart) { return restart >= 1e6f ? 0.0f : std::floor(restart) + 1; };
    if (!what.layer) {
        auto reference = resolve(what.clip, {}, "clip");
        if (!reference) return fail(std::move(reference.error()));
        out.clip = std::move(*reference);
        out.blend_time = what.blend.value_or(out.blend_time);
        out.speed = what.speed.value_or(out.speed);
        out.time = what.time.value_or(out.time);
        out.loop = what.loop.value_or(out.loop);
        out.restart = next(out.restart);
        return out;
    }
    const std::size_t k = *what.layer;
    Json::Array slots = out.layers.as_array() ? *out.layers.as_array() : Json::Array{};
    while (slots.size() <= k) slots.push_back(Json::make_object());
    const scene::AnimatorLayer old = scene::animator_layer(*now, k);
    Json& slot = slots[k];
    const auto set = [&](std::string_view key, const auto& value) {
        if (value) slot.set(std::string(key), static_cast<double>(*value));
    };
    if (what.clip.empty()) {
        slot.set("clip", "");
        if (what.blend) slot.set("blend_out", static_cast<double>(*what.blend));
        set("blend_out", what.blend_out);
    } else {
        auto reference = resolve(what.clip, old.clip, "clip");
        if (!reference) return fail(std::move(reference.error()));
        slot.set("clip", std::move(*reference));
        if (what.from) slot.set("from", *what.from);
        if (what.from && !what.from->empty() && rig && !rig->find(*what.from)) {
            std::string list;
            for (std::size_t j = 0; j < std::min<std::size_t>(rig->size(), 60); ++j) list += (j == 0 ? "" : ", ") + std::string(rig->name(j));
            return fail(ErrorCode::not_found, std::format("the figure has no joint '{}'. It has {}", *what.from, list), "from");
        }
        set("weight", what.weight);
        set("speed", what.speed);
        set("time", what.time);
        set("blend_in", what.blend);
        set("blend_out", what.blend_out);
        if (what.loop) slot.set("loop", *what.loop);
        if (what.additive) slot.set("additive", *what.additive);
        if (what.reference) {
            auto pose = resolve(what.reference->first, old.reference.empty() ? old.clip : old.reference, "reference");
            if (!pose) return fail(std::move(pose.error()));
            slot.set("reference", Json(Json::Object{{"clip", std::move(*pose)}, {"time", static_cast<double>(what.reference->second)}}));
        }
        const Json* additive = slot.find("additive");
        if (additive && additive->as_bool() && *additive->as_bool() && !slot.find("reference"))
            return fail(ErrorCode::invalid_value, "an additive layer names its reference pose: reference {clip, time}", "reference");
        slot.set("restart", static_cast<double>(next(old.restart)));
    }
    out.layers = Json(std::move(slots));
    return out;
}

Result<Engine::Impl::Play> Engine::Impl::play_of(const Json& args) {
    Play what{.clip = *args.find("clip")->as_string()};
    if (const Json* layer = args.find("layer")) {
        // Not checked by the shape, so that the answer can name the number.
        const double n = *layer->as_number();
        if (n < 0 || n != std::floor(n) || n >= static_cast<double>(scene::kAnimatorLayers))
            return fail(ErrorCode::invalid_value, std::format("there is no layer {}: an Animator has layers 0 to {}", write_json(*layer), scene::kAnimatorLayers - 1), "layer");
        what.layer = static_cast<std::size_t>(n);
    }
    const auto number = [&](std::string_view key) -> std::optional<float> {
        const Json* given = args.find(key);
        return given ? std::optional(static_cast<float>(*given->as_number())) : std::nullopt;
    };
    what.blend = number("blend");
    what.speed = number("speed");
    what.time = number("time");
    what.weight = number("weight");
    what.blend_out = number("blend_out");
    if (const Json* loop = args.find("loop")) what.loop = *loop->as_bool();
    if (const Json* from = args.find("from")) what.from = *from->as_string();
    if (const Json* additive = args.find("additive")) what.additive = *additive->as_bool();
    if (const Json* r = args.find("reference")) {
        const Json *clip = r->find("clip"), *time = r->find("time");
        if (!clip || !clip->as_string() || clip->as_string()->empty() || (time && !(time->as_number() && *time->as_number() >= 0 && *time->as_number() <= 1e5)))
            return fail(ErrorCode::invalid_value, "reference is {clip, time}: the pose that an additive clip is measured from", "reference");
        what.reference = std::pair{*clip->as_string(), time ? static_cast<float>(*time->as_number()) : 0.0f};
    }
    return what;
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
    Json list = Json::make_array(), layers = Json::make_array();
    for (const Engine::Impl::ClipState& s : engine.clip_states(*id)) {
        Json one = Json::make_object();
        one.set("clip", s.clip).set("weight", static_cast<double>(s.weight)).set("loop", s.loop).set("speed", static_cast<double>(s.speed)).set("seconds", s.seconds);
        if (s.length > 0) one.set("length", s.length).set("ended", s.ended);
        if (s.layer < 0) {
            list.push(std::move(one));
            continue;
        }
        one.set("layer", s.layer).set("from", s.from).set("additive", s.additive);
        layers.push(std::move(one));
    }
    Reply reply;
    reply.result.set("playing", std::move(list));
    reply.result.set("layers", std::move(layers));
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
        auto read = Engine::Impl::play_of(call.args);
        if (!read) return fail(std::move(read.error()));
        const Engine::Impl::Play& what = *read;
        auto next = call.engine.played(editor.world(), *id, what);
        if (!next) return fail(std::move(next.error()));
        reply.result.set("clip", what.layer ? scene::animator_layer(*next, *what.layer).clip : next->clip);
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
                         "counts Animator.restart. A running simulation goes over to it from what it shows, unless a script sets that Animator there. "
                         "With layer it writes that slot of Animator.layers instead, which moves a part of the body over the clip: from a joint downwards, "
                         "or added to it. There an empty clip stops it.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entity", string("ID or /path of the entity with the Animator"), true},
                                  {"clip", string("Its name, such as Attack, for one in the file of the clip before or of the meshes; or a whole reference. With layer, empty: stop it"), true},
                                  {"layer", number("0 to 3: a slot of Animator.layers, applied in ascending order over the clip"), },
                                  {"from", string("Of a layer: the joint from which downwards it moves the body, such as spine; empty: all")},
                                  {"weight", number("Of a layer: how far it covers what lies below. Default: as before, at first 1", 0, 1)},
                                  {"additive", boolean("Of a layer: add what the clip does beyond the reference pose, such as breathing or a flinch")},
                                  {"reference", map("Of an additive layer: {clip, time}, the pose that the clip is measured from")},
                                  {"blend_out", number("Of a layer: seconds until it is gone when it stops or, with loop false, ends. Default: as before, at first 0.2", 0, 60)},
                                  {"blend", number("Seconds from what is shown to this clip (a layer's blend_in; when stopping it, blend_out). Default: as before", 0, 60)},
                                  {"loop", boolean("false: once; then the clip stays at its end, and a layer fades out. Default: as before, at first true")},
                                  {"speed", number("Default: as before", -100, 100)}, {"time", number("Seconds into the clip where it starts. Default: as before", 0, 1e5)}}),
                  .result = object({{"clip", string("Reference")}, {"entry", integer("Journal entry, for txn.undo")}}),
                  .permission = "scene.write", .undoable = true, .dry_run = true, .in_txn = true, .handler = &animator_play});
    registry.add({.name = "sim.animation", .game = true,
                  .doc = "Which clips an Animator is in, in the running world, and how far. The last of playing is what its component names; those before it are being left. "
                         "layers has the same for the slots of Animator.layers: a slot that never had a clip is not there, one whose clip ran once and ended says ended with weight 0, "
                         "and weight is what it has of the pose just now. animator.play plays something; assets.inspect of a model lists its clips.",
                  .kind = CommandKind::query,
                  .args = object({{"entity", string("ID or /path of the entity with the Animator"), true}}),
                  .result = object({{"playing", array(object({{"clip", string("Reference; empty: the pose in the file")}, {"seconds", number("Into the clip")}, {"length", number("s; missing while the file is not imported")},
                                                              {"ended", boolean("It does not loop and has come to its end")}, {"loop", boolean("")}, {"speed", number("")},
                                                              {"weight", number("How much it covers those before it")}}), "")},
                                     {"layers", array(object({{"layer", integer("0 to 3")}, {"clip", string("Reference; empty: it is stopping")}, {"seconds", number("Into the clip")},
                                                              {"length", number("s")}, {"ended", boolean("")}, {"loop", boolean("")}, {"speed", number("")},
                                                              {"weight", number("What it has of the pose")}, {"from", string("Joint")}, {"additive", boolean("")}}), "")}}),
                  .handler = &animation_state});
}

}  // namespace aether::nexus
