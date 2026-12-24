// Navigation in the simulation: the walkable mesh from what physics has as solid, and characters walked along it.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

#include "aether/navigation/navigation.h"
#include "aether/physics/physics.h"
#include "aether/script/runtime.h"
#include "internal.h"

#define AETHER_CHECK(expression) \
    if (auto checked = (expression); !checked) return fail(std::move(checked.error()))

namespace aether::nexus {
namespace {

constexpr std::uint32_t kKinematicRest = 15, kLooseRest = 60;  // ticks without moving before a body is built into the mesh
constexpr float kFollowArrive = 1.2f, kFollowClosest = 0.6f, kArrive = 0.25f;  // m; under 0.6 a follower would wait at where its target was
constexpr std::size_t kMeshes = 4;  // sizes of characters at once

struct Key {
    navigation::Size size;
    std::string layer, mask;
    friend auto operator<=>(const Key&, const Key&) = default;
};

Key key_of(const scene::CharacterController& c) {
    return {navigation::rounded({c.radius, c.height, c.step_height, c.max_slope}), c.layer, c.mask};
}

Vec3 position_of(const Mat4& m) { return {m.m[12], m.m[13], m.m[14]}; }

// Where it stands: a character's feet, anything else where it is.
std::optional<Vec3> stands_at(const scene::World& world, EntityId id) {
    const auto m = world.world_transform(id);
    if (!m) return std::nullopt;
    Vec3 at = position_of(*m);
    if (const auto* c = world.get<scene::CharacterController>(id)) at.y -= c->height / 2;
    return at;
}

std::uint64_t mixed(std::uint64_t hash, const void* bytes, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) hash = (hash ^ static_cast<const unsigned char*>(bytes)[i]) * 1099511628211u;
    return hash;
}

// What the run has seen of one collider.
struct Track {
    Mat4 anchor;  // where it was when it last moved
    std::uint32_t still = kLooseRest;  // ticks since; what has not been seen to move is at rest
    std::uint64_t signature = 0;
    navigation::Piece piece;
};

bool moved(const Mat4& a, const Mat4& b) {
    for (std::size_t i = 0; i < 16; ++i)
        if (std::abs(a.m[i] - b.m[i]) > 0.005f) return true;
    return false;
}

struct Entry {
    navigation::Piece piece;
    std::string layer, mask;
};

}  // namespace

class NavSystem final : public SimSystem {
public:
    explicit NavSystem(Engine::Impl& engine) : engine_(engine) {}
    std::string_view name() const override { return "navigation"; }

    void reset() override {
        walkers_ = std::make_unique<navigation::Walkers>();
        follows_.clear();
        events_.clear();
        run_.clear();
        asked_.clear();
        tracks_.clear();
        pieces_.clear();
    }

    void tick(SimContext& context) override {
        events_.clear();
        if (walkers_->empty() && run_.empty()) return;
        const scene::World& world = context.world();
        const std::vector<Entry> solid = gather(world, tracks_, true);
        for (auto& [key, mesh] : run_) mesh->update(pieces_for(key, solid), context.tick());
        if (walkers_->empty()) return;

        for (const auto& [agent, target] : follows_) {
            if (const auto at = world.alive(target) ? stands_at(world, target) : std::nullopt) walkers_->retarget(agent, *at);
            else walkers_->lose(agent);
        }
        physics::World& physics = physics_world(engine_);
        std::vector<EntityId> agents;
        for (const navigation::Status& s : walkers_->states()) agents.push_back(s.id);
        const scene::ComponentType type = scene::ComponentType::character_controller;
        std::vector<EntityId> characters = world.query({&type, 1});
        std::ranges::sort(characters);
        std::vector<navigation::Body> bodies;
        for (const EntityId id : characters) {
            const scene::CharacterController& c = *world.get<scene::CharacterController>(id);
            const auto motion = physics.motion(id);
            navigation::Body body{.id = id, .feet = *stands_at(world, id), .velocity = motion ? motion->velocity : Vec3{},
                                  .radius = c.radius, .height = c.height, .speed = c.speed};
            if (std::ranges::binary_search(agents, id)) body.mesh = run_mesh(key_of(c), solid, context.tick());
            bodies.push_back(body);
        }
        std::vector<navigation::Event> events;
        for (const navigation::Steer& steer : walkers_->update(bodies, context.tick(), events)) (void)physics.move(steer.id, steer.velocity, false);
        for (const navigation::Event& e : events) {
            script::NavEvent out{.arrived = e.arrived, .at = e.at, .reason = std::string(navigation::to_string(e.reason)), .blocked_by = e.blocked_by};
            events_[e.id].push_back(std::move(out));
        }
        std::erase_if(follows_, [&](const auto& f) { return !std::ranges::binary_search(characters, f.first); });
    }

    // A later sim.move that walks has the last word.
    void release(EntityId id) {
        walkers_->stop(id);
        follows_.erase(id);
    }

    bool busy() const { return !walkers_->empty(); }
    std::vector<script::NavEvent> take(EntityId id) {
        const auto it = events_.find(id);
        if (it == events_.end()) return {};
        std::vector<script::NavEvent> out = std::move(it->second);
        events_.erase(it);
        return out;
    }

    // The mesh of the run for a size, built now if there is none. Null if there are too many sizes.
    navigation::Mesh* run_mesh(const Key& key, const std::vector<Entry>& solid, std::uint64_t tick) {
        auto it = run_.find(key);
        if (it != run_.end()) return it->second.get();
        if (run_.size() >= kMeshes) return nullptr;
        it = run_.emplace(key, std::make_unique<navigation::Mesh>(key.size, jobs_)).first;
        it->second->update(pieces_for(key, solid), tick);
        if (it->second->overflowed()) engine_.logger.log(LogLevel::warn, "navigation", "the ground is larger than 4096 tiles; a part has no paths");
        return it->second.get();
    }

    // For a question about `world`: the run's mesh if it is about the run and there is one, else one of its own, which
    // the run does not see.
    navigation::Mesh& asked(const Key& key, const scene::World& world, bool running) {
        if (running)
            if (const auto it = run_.find(key); it != run_.end()) return *it->second;
        std::map<EntityId, Track> tracks;
        if (running) tracks = tracks_;
        if (!asked_.contains(key) && asked_.size() >= kMeshes) asked_.clear();
        auto& mesh = asked_[key];
        if (!mesh) mesh = std::make_unique<navigation::Mesh>(key.size, jobs_);
        mesh->set(filtered(key, gather(world, tracks, false)));
        return *mesh;
    }

    // What is solid now and at rest. `advance`: this is a tick of the run, which counts how long things have been still.
    std::vector<Entry> gather(const scene::World& world, std::map<EntityId, Track>& tracks, bool advance) {
        std::vector<Entry> out;
        const auto meshes = [this](std::string_view reference) { return collision_geometry(engine_, reference); };
        for (physics::Solid& s : physics::solids(world, meshes)) {
            const auto [it, first] = tracks.try_emplace(s.entity);
            Track& track = it->second;
            if (first) track.anchor = s.transform;
            else if (advance && moved(track.anchor, s.transform)) {
                track.anchor = s.transform;
                track.still = 0;
            } else if (advance && track.still < kLooseRest) {
                ++track.still;
            }
            const bool loose = s.moves == physics::Solid::Moves::dynamic;
            if (s.moves != physics::Solid::Moves::never && track.still < (loose ? kLooseRest : kKinematicRest)) continue;
            s.transform = track.anchor;
            const scene::Collider& c = s.collider;
            std::uint64_t signature = mixed(14695981039346656037u, s.transform.m.data(), sizeof s.transform.m);
            const float shape[]{static_cast<float>(c.shape), c.size.x, c.size.y, c.size.z, c.radius, c.height, c.offset.x, c.offset.y, c.offset.z,
                                static_cast<float>(s.moves)};
            signature = mixed(signature, shape, sizeof shape);
            const physics::Geometry* geometry = s.geometry.get();
            signature = mixed(signature, &geometry, sizeof geometry);
            if (!track.piece.triangles || track.signature != signature) {
                auto made = std::make_shared<navigation::Triangles>();
                physics::triangles(s, made->positions, made->indices);
                if (made->indices.empty()) continue;
                Vec3 low = made->positions.front(), high = low;
                for (const Vec3& p : made->positions) {
                    low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
                    high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
                }
                track.signature = signature;
                track.piece = {.id = s.entity, .signature = signature, .min = low, .max = high, .triangles = std::move(made),
                               .convex = c.shape != scene::ColliderShape::mesh, .movable = s.moves != physics::Solid::Moves::never, .loose = loose};
            }
            out.push_back({track.piece, c.layer, c.mask});
        }
        return out;
    }

    // Those of them that a character of this kind meets.
    static std::shared_ptr<navigation::Pieces> filtered(const Key& key, const std::vector<Entry>& solid) {
        auto made = std::make_shared<navigation::Pieces>();
        for (const Entry& e : solid)
            if (physics::layers_meet(key.layer, key.mask, e.layer, e.mask)) made->push_back(e.piece);
        return made;
    }
    // The same object as before while nothing has changed.
    std::shared_ptr<const navigation::Pieces> pieces_for(const Key& key, const std::vector<Entry>& solid) {
        auto made = filtered(key, solid);
        auto& last = pieces_[key];
        if (!last || !std::ranges::equal(*last, *made, {}, &navigation::Piece::signature, &navigation::Piece::signature)) last = std::move(made);
        return last;
    }

    Engine::Impl& engine_;
    JobSystem jobs_{3};  // before the meshes, which wait for their jobs when destroyed
    std::unique_ptr<navigation::Walkers> walkers_ = std::make_unique<navigation::Walkers>();
    std::map<EntityId, EntityId> follows_;
    std::map<EntityId, std::vector<script::NavEvent>> events_;
    std::map<Key, std::unique_ptr<navigation::Mesh>> run_, asked_;
    std::map<EntityId, Track> tracks_;
    std::map<Key, std::shared_ptr<const navigation::Pieces>> pieces_;
};

namespace {

Json triple(Vec3 v) { return Json(Json::Array{v.x, v.y, v.z}); }

Result<void> need_run(const Engine::Impl& engine) {
    if (engine.sim.world) return {};
    return fail({.code = ErrorCode::invalid_value, .message = "simulation is stopped", .hint = "sim.play or sim.step starts a run"});
}

Result<EntityId> entity_in(const scene::World& world, const Json& reference, std::string_view key) {
    const auto id = reference.as_string() ? world.resolve(*reference.as_string()) : Result<EntityId>(fail(ErrorCode::invalid_value, "expected an ID or /path"));
    if (!id || !world.alive(*id)) return fail(ErrorCode::not_found, "there is no such entity", std::string(key));
    return *id;
}

void name_entity(Json& out, const scene::World& world, EntityId id) {
    out.set("entity", to_string(id));
    if (auto path = world.path(id)) out.set("path", *path);
}
Json named(const scene::World& world, const std::vector<EntityId>& ids) {
    Json::Array out;
    for (const EntityId id : ids) {
        Json one = Json::make_object();
        name_entity(one, world, id);
        out.push_back(std::move(one));
    }
    return Json(std::move(out));
}

Result<Vec3> point_of(const Json& value, std::string_view key) {
    const Json::Array* a = value.as_array();
    if (!a || a->size() != 3 || !(*a)[0].as_number() || !(*a)[1].as_number() || !(*a)[2].as_number())
        return fail(ErrorCode::invalid_value, "expected a point [x, y, z] or an entity", std::string(key));
    return Vec3{static_cast<float>(*(*a)[0].as_number()), static_cast<float>(*(*a)[1].as_number()), static_cast<float>(*(*a)[2].as_number())};
}

Result<Reply> go(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    const scene::World& world = *engine.sim.world;
    const Json& args = call.args;
    const auto id = entity_in(world, *args.find("entity"), "entity");
    if (!id) return fail(id.error());
    const auto* character = world.get<scene::CharacterController>(*id);
    if (!character) return fail({.code = ErrorCode::invalid_value, .message = "only an entity with a CharacterController walks", .path = "entity"});
    const Json* to = args.find("to");
    const Json* follow = args.find("follow");
    if (!to == !follow) return fail(ErrorCode::invalid_value, "give either to or follow", "to");
    navigation::Goal goal;
    EntityId target{};
    if (follow) {
        const auto other = entity_in(world, *follow, "follow");
        if (!other) return fail(other.error());
        if (*other == *id) return fail(ErrorCode::invalid_value, "it cannot follow itself", "follow");
        target = *other;
        goal = {.point = *stands_at(world, target), .follows = true, .arrive = kFollowArrive};
    } else {
        const auto point = point_of(*to, "to");
        if (!point) return fail(point.error());
        goal = {.point = *point, .arrive = kArrive};
    }
    if (const Json* v = args.find("speed")) goal.speed = static_cast<float>(*v->as_number());
    if (const Json* v = args.find("arrive")) goal.arrive = static_cast<float>(*v->as_number());

    if (goal.follows) goal.arrive = std::max(goal.arrive, kFollowClosest);
    NavSystem& nav = *engine.nav;
    navigation::Mesh* mesh = nav.run_mesh(key_of(*character), nav.gather(world, nav.tracks_, false), engine.sim.tick);
    if (!mesh) return fail(ErrorCode::limit_exceeded, "characters of four sizes are under way already", "entity");
    const navigation::Path path = mesh->path(*stands_at(world, *id), goal.point);
    nav.walkers_->go(*id, goal);
    nav.follows_.erase(*id);
    if (target) nav.follows_[*id] = target;
    Reply reply;
    reply.result.set("state", "on_way").set("length", path.length).set("reaches", path.found);
    return reply;
}

Result<Reply> stop(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    NavSystem& nav = *engine.nav;
    std::vector<EntityId> ids;
    if (const Json* one = call.args.find("entity")) {
        const auto id = entity_in(*engine.sim.world, *one, "entity");
        if (!id) return fail(id.error());
        ids = {*id};
    } else {
        for (const navigation::Status& s : nav.walkers_->states()) ids.push_back(s.id);
    }
    std::size_t stopped = 0;
    for (const EntityId id : ids) {
        if (!nav.walkers_->stop(id)) continue;
        nav.follows_.erase(id);
        (void)physics_world(engine).move(id, {}, false);
        ++stopped;
    }
    Reply reply;
    reply.result.set("stopped", stopped);
    return reply;
}

Result<Reply> state(Call& call) {
    Engine::Impl& engine = call.engine;
    Reply reply;
    Json::Array agents;
    std::size_t total = 0;
    if (engine.sim.world) {
        const scene::World& world = *engine.sim.world;
        EntityId only{};
        if (const Json* one = call.args.find("entity")) {
            const auto id = entity_in(world, *one, "entity");
            if (!id) return fail(id.error());
            only = *id;
        }
        NavSystem& nav = *engine.nav;
        for (const navigation::Status& s : nav.walkers_->states()) {
            if (only && s.id != only) continue;
            if (++total > engine.options.max_page) continue;
            Json out = Json::make_object();
            name_entity(out, world, s.id);
            out.set("state", navigation::to_string(s.state)).set("target", triple(s.goal.point)).set("remaining_m", s.remaining);
            if (const auto it = nav.follows_.find(s.id); it != nav.follows_.end()) out.set("follow", named(world, {it->second}).as_array()->front());
            if (s.reason != navigation::Reason::none) out.set("reason", navigation::to_string(s.reason));
            if (s.nearest) out.set("nearest", triple(*s.nearest));
            if (!s.blocked_by.empty()) out.set("blocked_by", named(world, s.blocked_by));
            agents.push_back(std::move(out));
        }
    }
    reply.result.set("agents", Json(std::move(agents))).set("total", total);
    return reply;
}

Result<Reply> path(Call& call) {
    Engine::Impl& engine = call.engine;
    const bool running = engine.sim.world.has_value();
    const scene::World& world = running ? *engine.sim.world : engine.authored;
    const Json& args = call.args;
    scene::CharacterController size;
    Vec3 ends[2];
    for (int i = 0; i < 2; ++i) {
        const std::string_view key = i ? "to" : "from";
        const Json& value = *args.find(key);
        if (value.as_string()) {
            const auto id = entity_in(world, value, key);
            if (!id) return fail(id.error());
            ends[i] = *stands_at(world, *id);
            // Asked from a character: for its size.
            if (const auto* c = world.get<scene::CharacterController>(*id); c && i == 0) size = *c;
        } else {
            const auto point = point_of(value, key);
            if (!point) return fail(point.error());
            ends[i] = *point;
        }
    }
    const auto number = [&](std::string_view key, float& into) {
        if (const Json* v = args.find(key)) into = static_cast<float>(*v->as_number());
    };
    number("radius", size.radius);
    number("height", size.height);
    number("step_height", size.step_height);
    number("max_slope", size.max_slope);
    navigation::Mesh& mesh = engine.nav->asked(key_of(size), world, running);
    const navigation::Path found = mesh.path(ends[0], ends[1]);
    Reply reply;
    Json::Array points;
    for (const Vec3 p : found.points) {
        if (points.size() == engine.options.max_page) break;
        points.push_back(triple(p));
    }
    reply.result.set("found", found.found).set("length", found.length).set("points", Json(std::move(points)));
    if (found.nearest) reply.result.set("nearest", triple(*found.nearest));
    if (found.reason != navigation::Reason::none) reply.result.set("reason", navigation::to_string(found.reason));
    if (!found.blocked_by.empty()) reply.result.set("blocked_by", named(world, found.blocked_by));
    reply.result.set("tiles", mesh.tiles()).set("size", Json(Json::Object{{"radius", mesh.size().radius}, {"height", mesh.size().height},
                                                                          {"step_height", mesh.size().step}, {"max_slope", mesh.size().slope}}));
    return reply;
}

}  // namespace

void add_nav(Engine::Impl& engine) {
    auto system = std::make_unique<NavSystem>(engine);
    engine.nav = system.get();
    engine.systems.push_back(std::move(system));
}
void nav_release(Engine::Impl& engine, EntityId id) { engine.nav->release(id); }
bool navigation_busy(Engine::Impl& engine) { return engine.nav->busy(); }
std::vector<script::NavEvent> take_nav_events(Engine::Impl& engine, EntityId id) { return engine.nav->take(id); }

void register_nav_commands(Registry& registry) {
    using namespace shape;
    const auto three = [](std::string doc) { return array(number(""), std::move(doc), 3, 3); };
    const Shape who = object({{"entity", string("ID")}, {"path", string("")}});
    registry.add({.name = "nav.go",
                  .doc = "Walk a CharacterController to a point, or after an entity, around walls, closed doors and other characters. "
                         "It goes on until it is there, nav.stop, or a sim.move of the entity with a horizontal velocity (standing still does not end it). Needs a run.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entity", string("ID or /path"), true}, {"to", three("A point on the ground; or follow")},
                                  {"follow", string("ID or /path to keep after. A new path at most every 10 ticks, once it has moved 0.5 m")},
                                  {"speed", number("m/s; default the CharacterController's", 0.01, 100)},
                                  {"arrive", number("m along the ground; default 0.25, following 1.2", 0.01, 100)}}),
                  .result = object({{"state", string("on_way")}, {"length", number("Of the path now, m")}, {"reaches", boolean("false: the goal is out of reach; it goes as near as it can")}}),
                  .permission = "sim.control", .handler = &go});
    registry.add({.name = "nav.stop",
                  .doc = "Stop one that nav.go sent, or all.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entity", string("ID or /path")}}),
                  .result = object({{"stopped", integer("")}}),
                  .permission = "sim.control", .handler = &stop});
    registry.add({.name = "nav.state",
                  .doc = "Those that nav.go sent in this run: under way, arrived, or why not and what is in the way.",
                  .kind = CommandKind::query,
                  .args = object({{"entity", string("ID or /path")}}),
                  .result = object({{"agents", array(object({{"entity", string("ID")}, {"path", string("")}, {"state", string("on_way, arrived or no_path")},
                                                              {"target", three("On the ground")}, {"follow", who}, {"remaining_m", number("Along the path")},
                                                              {"reason", string("blocked, gap, no_ground_at_from, no_ground_at_to, stuck or target_gone")},
                                                              {"nearest", three("How far it got")}, {"blocked_by", array(who, "At most three, the nearest first")}}), "")},
                                    {"total", integer("")}}),
                  .handler = &state});
    registry.add({.name = "nav.path",
                  .doc = "The way on foot between two places, in the running world or else the authored one, or why there is none.",
                  .kind = CommandKind::query,
                  .args = object({{"from", any("[x, y, z] on the ground, or an entity; a character's size is then the default"), true},
                                  {"to", any("[x, y, z] or an entity"), true}, {"radius", number("m; default 0.3", 0.05, 10)},
                                  {"height", number("m; default 1.8", 0.1, 20)}, {"step_height", number("m; default 0.3", 0, 2)},
                                  {"max_slope", number("rad; default 0.87", 0, 1.5)}}),
                  .result = object({{"found", boolean("")}, {"length", number("m")}, {"points", array(three(""), "On the ground; if not found, to nearest")},
                                    {"nearest", three("What can be reached, nearest to the goal")},
                                    {"reason", string("blocked, gap, no_ground_at_from or no_ground_at_to")},
                                    {"blocked_by", array(who, "At most three, the nearest first")}, {"tiles", integer("Of the mesh")},
                                    {"size", object({{"radius", number("")}, {"height", number("")}, {"step_height", number("")}, {"max_slope", number("")}},
                                                    "As rounded: radius and height up, step and slope down")}}),
                  .handler = &path});
}

}  // namespace aether::nexus
