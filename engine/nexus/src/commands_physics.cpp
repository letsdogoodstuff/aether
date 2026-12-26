// Physics in the simulation, and the commands that ask it.

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>

#include "aether/core/jobs.h"
#include "aether/assets/database.h"
#include "aether/physics/physics.h"
#include "aether/scene/schema.h"
#include "internal.h"
#ifdef AETHER_RENDER
#include "aether/render/mesh.h"
#endif

#define AETHER_CHECK(expression) \
    if (auto checked = (expression); !checked) return fail(std::move(checked.error()))

namespace aether::nexus {

constexpr std::size_t kColliderAim = 200'000;  // triangles
constexpr float kColliderError = 0.01f;       // metres

class PhysicsSystem final : public SimSystem {
public:
    explicit PhysicsSystem(Engine::Impl& engine) : engine_(engine) {}
    std::string_view name() const override { return "physics"; }
    void reset() override {
        world_.reset();
        told_.clear();
        cooking_.clear();
        shown_.clear();
        settled_ = false;
    }
    bool game_time() const override { return true; }
    void tick(SimContext& context) override {
        take_cooked(context.tick());
        const auto moved = world().step(context.world(), static_cast<float>(context.dt()));
        for (const physics::Moved& m : moved)
            if (auto set = context.set(m.id, m.transform); !set) engine_.logger.log(LogLevel::warn, "physics", set.error().front().message);
        for (const std::string& error : world_->take_errors()) engine_.logger.log(LogLevel::error, "physics", error);
        for (const auto& [id, problem] : world_->problems())
            if (told_[id] != problem) {
                told_[id] = problem;
                const std::string where = context.world().path(id).value_or(to_string(id));
                engine_.logger.log(LogLevel::warn, "physics", where + ": " + problem);
            }
        settled_ = true;
    }

    // ---- Large meshes that come into a run that is under way
    //
    // What a run starts with is solid from its first tick. A large mesh that comes later is made ready on a worker and is
    // solid from a tick that follows from its number of triangles, the same in every run that does the same.

    // Which of them are solid, and which are due when; null while there is none.
    Json save_cooking() const {
        if (shown_.empty() && cooking_.empty()) return Json();
        Json::Array shown, waiting;
        for (const auto& [reference, one] : shown_) shown.push_back(reference);
        for (const auto& [reference, one] : cooking_) waiting.push_back(Json(Json::Array{reference, one.due}));
        return Json(Json::Object{{"shown", Json(std::move(shown))}, {"waiting", Json(std::move(waiting))}});
    }

    // Before the bodies of a saved run are made, in a system that has been reset.
    void load_cooking(const Json& saved) {
        const Json *shown = saved.find("shown"), *waiting = saved.find("waiting");
        if (shown && shown->as_array())
            for (const Json& one : *shown->as_array())
                if (one.as_string()) (void)geometry(*one.as_string());
        if (!waiting || !waiting->as_array()) return;
        settled_ = true;
        for (const Json& one : *waiting->as_array()) {
            const Json::Array* row = one.as_array();
            if (!row || row->size() != 2 || !(*row)[0].as_string() || !(*row)[1].as_uint()) continue;
            const std::string& reference = *(*row)[0].as_string();
            (void)geometry(reference);
            if (const auto it = cooking_.find(reference); it != cooking_.end())
                it->second.due = std::min(*(*row)[1].as_uint(), engine_.sim.tick + kMostDelay);
        }
    }
    void loaded() { settled_ = true; }

    // What touches an entity now, and what came and went again within the last step.
    std::vector<EntityId> touching(EntityId entity) const {
        std::vector<EntityId> out;
        if (world_)
            for (const physics::Contact& c : world_->contacts(entity)) out.push_back(c.a == entity ? c.b : c.a);
        std::ranges::sort(out);
        return out;
    }
    std::vector<EntityId> passed(EntityId entity) const {
        std::vector<EntityId> began, out;
        if (!world_) return out;
        for (const physics::ContactEvent& e : world_->events()) {
            if (e.a != entity && e.b != entity) continue;
            const EntityId other = e.a == entity ? e.b : e.a;
            if (e.begin) began.push_back(other);
            else if (std::ranges::find(began, other) != began.end()) out.push_back(other);
        }
        return out;
    }

    // The full-detail triangles of a built-in mesh or a mesh asset.
    std::shared_ptr<const physics::Geometry> shape(std::string_view reference) { return geometry(reference); }

    MadeShapes made_shapes() {
        MadeShapes out;
        if (!engine_.sim.world) return out;
        const scene::World& world = *engine_.sim.world;
        for (const EntityId id : world.query(std::array{scene::ComponentType::collider})) {
            const scene::Collider& c = *world.get<scene::Collider>(id);
            if (c.shape != scene::ColliderShape::mesh) continue;
            const std::string_view mesh = mesh_of(world, id, c);
            if (mesh.starts_with(kMadePrefix) && !out.contains(mesh)) out.emplace(mesh, geometry(mesh));
        }
        return out;
    }

    physics::World* made() { return world_.get(); }  // null until something needed it
    physics::World& unused() { return world(); }       // after reset(), for a saved game

    // Of the running world, which there must be, brought up to date. That moves nothing the next step would move.
    physics::World& asked() {
        physics::World& w = world();
        w.sync(*engine_.sim.world);
        return w;
    }

private:
    physics::World& world() {
        if (!world_) {
            world_ = std::make_unique<physics::World>([this](std::string_view reference) { return geometry(reference); }, layers());
            world_->set_terrain([this](const scene::World& world, EntityId id) { return terrain_shapes(engine_, world, id); });
        }
        // After an import a mesh may have other triangles, also one that rests.
        else if (seen_assets_ != engine_.assets_version) world_->meshes_changed();
        seen_assets_ = engine_.assets_version;
        return *world_;
    }

    // <project>/physics.json: {"layers": ["default", "player", ...]}; without it, any name is a layer.
    std::vector<std::string> layers() {
        std::vector<std::string> names;
        std::ifstream file(engine_.options.project / "physics.json", std::ios::binary);
        if (!file) return names;
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        const auto parsed = parse_json(text);
        const Json* list = parsed ? parsed->find("layers") : nullptr;
        const Json::Array* array = list ? list->as_array() : nullptr;
        if (array)
            for (const Json& one : *array)
                if (const std::string* name = one.as_string()) names.push_back(*name);
        if (names.empty() || names.size() > 31)
            engine_.logger.log(LogLevel::warn, "physics", "physics.json: \"layers\" must list 1 to 31 names");
        return names;
    }

    static constexpr std::size_t kAtOnce = 10'000;  // triangles: up to here the game's thread makes the shape itself
    static constexpr std::uint64_t kMostDelay = 600;

    // Which triangles: one detail level of a mesh of a model, or none of any.
    struct Source {
        std::shared_ptr<const assets::Model> model;
        std::uint32_t index = 0, level = 0;
        friend bool operator==(const Source&, const Source&) = default;
    };
    struct Made {
        std::shared_ptr<const physics::Geometry> geometry;
        Source source;
        std::uint64_t version = 0;  // of the assets, when `source` was last looked up
    };
    struct Cooking {
        std::shared_ptr<Made> out;
        JobSystem::Handle job;
        std::uint64_t due = 0;  // the tick at whose start it is solid
    };

    static std::size_t triangles(const Source& source) {
        if (!source.model) return 0;
        std::size_t out = 0;
        for (const assets::Submesh& s : source.model->meshes[source.index].submeshes) out += s.lods[std::min<std::size_t>(source.level, s.lods.size() - 1)].index_count / 3;
        return out;
    }

    // On any thread. `before` is kept if the triangles are the same.
    static std::shared_ptr<const physics::Geometry> make(const Source& source, const std::shared_ptr<const physics::Geometry>& before, bool hull) {
        const assets::MeshData& mesh = source.model->meshes[source.index];
        auto made = std::make_shared<physics::Geometry>();
        for (const assets::Submesh& s : mesh.submeshes) {
            const assets::Lod& lod = s.lods[std::min<std::size_t>(source.level, s.lods.size() - 1)];
            made->indices.insert(made->indices.end(), mesh.indices.begin() + lod.index_offset, mesh.indices.begin() + lod.index_offset + lod.index_count);
        }
        if (source.level == 0) {
            made->positions.assign(mesh.positions.begin(), mesh.positions.end());
        } else {  // only the vertices the level uses
            std::vector<std::uint32_t> now(mesh.positions.size(), ~0u);
            for (std::uint32_t& i : made->indices) {
                if (now[i] == ~0u) {
                    now[i] = static_cast<std::uint32_t>(made->positions.size());
                    made->positions.push_back(mesh.positions[i]);
                }
                i = now[i];
            }
        }
        if (made->indices.empty()) return nullptr;
        const bool large = made->indices.size() / 3 > kAtOnce;
        if (before && before->positions == made->positions && before->indices == made->indices && (!large || (hull ? before->hull : before->cooked))) return before;
        if (large) physics::cook(*made, hull);
        return made;
    }

    static std::string_view mesh_of(const scene::World& world, EntityId id, const scene::Collider& c) {
        if (!c.mesh.empty()) return c.mesh;
        const auto* renderer = world.get<scene::MeshRenderer>(id);
        return renderer ? std::string_view(renderer->mesh) : std::string_view{};
    }

    // How the run's colliders use a mesh: whether one moves, which wants the hull, and the largest scale.
    struct Use {
        bool moving = false;
        float scale = 0;
    };
    Use use_of(std::string_view reference) const {
        Use out;
        if (!engine_.sim.world) return {false, 1};
        const scene::World& world = *engine_.sim.world;
        for (const EntityId id : world.query(std::array{scene::ComponentType::collider})) {
            const scene::Collider& c = *world.get<scene::Collider>(id);
            if (c.shape != scene::ColliderShape::mesh) continue;
            if (mesh_of(world, id, c) != reference) continue;
            if (const auto m = world.world_transform(id))
                for (std::size_t i = 0; i < 12; i += 4) out.scale = std::max(out.scale, std::hypot(m->m[i], m->m[i + 1], m->m[i + 2]));
            for (EntityId at = id; at.value != 0; at = world.parent(at))
                if (const auto* body = world.get<scene::RigidBody>(at)) {
                    out.moving |= !body->kinematic;
                    break;
                }
        }
        if (out.scale == 0) out.scale = 1;
        return out;
    }
    bool moving(std::string_view reference) const { return use_of(reference).moving; }

    // The detail level a collider of this mesh is made of, in this run.
    std::uint32_t level_for(const Source& source, std::string_view reference) const {
        Source full = source;
        full.level = 0;
        if (!source.model || triangles(full) <= kColliderAim) return 0;
        const Use use = use_of(reference);
        return collider_level(source.model->meshes[source.index], use.scale, use.moving ? physics::kMostMovingTriangles : physics::kMostRestingTriangles).level;
    }

    // A collider that is coarser than its model is said, never made quietly.
    void tell_level(const Source& source, std::string_view reference) {
        if (source.level == 0) return;
        Source full = source;
        full.level = 0;
        float error = 0;
        for (const assets::Submesh& s : source.model->meshes[source.index].submeshes) error = std::max(error, s.lods[std::min<std::size_t>(source.level, s.lods.size() - 1)].error);
        engine_.logger.log(LogLevel::warn, "physics", std::format("{}: the collider has detail level {} of the model, {} of {} triangles, {:.1f} mm off at scale 1",
                                                                   reference, source.level, triangles(source), triangles(full), error * 1000));
    }

    void take_cooked(std::uint64_t tick) {
        bool any = false;
        for (auto it = cooking_.begin(); it != cooking_.end();) {
            if (it->second.due > tick) {
                ++it;
                continue;
            }
            (void)jobs_.wait(it->second.job);  // a late worker holds the tick; the result is the same
            Made& made = *it->second.out;
            if (made.geometry) cache_[it->first] = shown_[it->first] = made;
            it = cooking_.erase(it);
            any = true;
        }
        if (any && world_) world_->meshes_changed();
    }

    // The full-detail triangles of a built-in mesh or a mesh asset.
    std::shared_ptr<const physics::Geometry> geometry(std::string_view reference) {
        if (reference.starts_with(kMadePrefix)) {
            if (const auto it = engine_.sim.meshes.find(reference); it != engine_.sim.meshes.end()) return it->second.geometry;
            const auto it = engine_.sim.solids.find(reference);
            return it != engine_.sim.solids.end() ? it->second : nullptr;
        }
        const std::uint64_t version = engine_.assets_version;
        static const std::shared_ptr<const physics::Geometry> kNotYet = [] {
            auto made = std::make_shared<physics::Geometry>();
            made->pending = true;
            return made;
        }();
        // What a run that is under way has, or is getting, goes by the run.
        const auto shown = shown_.find(reference);
        const auto waiting = cooking_.find(reference);
        const auto solid = [&] { return shown != shown_.end() ? shown->second.geometry : kNotYet; };
        if (shown != shown_.end() && shown->second.version == version) return shown->second.geometry;
        if (waiting != cooking_.end() && waiting->second.out->version == version) return solid();
        const auto cached = cache_.find(reference);
        // In a run that is under way, only small meshes come straight from here.
        if (cached != cache_.end() && cached->second.version == version) {
            const bool large = triangles(cached->second.source) > kAtOnce;
            if (!large) return cached->second.geometry;
            if (!settled_ && waiting == cooking_.end() && (cached->second.geometry->hull || !moving(reference)) && cached->second.source.level == level_for(cached->second.source, reference)) {
                shown_.insert_or_assign(std::string(reference), cached->second);
                return cached->second.geometry;
            }
        }

        Source source;
#ifdef AETHER_RENDER
        if (const auto builtin = render::builtin_mesh(reference)) {
            if (cached != cache_.end()) return cached->second.geometry;
            auto made = std::make_shared<physics::Geometry>();
            made->positions = builtin->data().positions;
            made->indices = builtin->data().indices;
            return cache_.emplace(reference, Made{std::move(made), {}, version}).first->second.geometry;
        }
#endif
        if (const assets::AssetDatabase* db = engine_.asset_database()) {
            const auto handle = db->find(reference);
            const auto info = handle ? db->info(*handle) : std::nullopt;
            auto content = handle ? db->model(*handle) : nullptr;
            const auto index = handle ? db->index_of(*handle) : std::nullopt;
            if (info && info->type == assets::AssetType::mesh && content && index && *index < content->meshes.size())
                source = {std::move(content), static_cast<std::uint32_t>(*index)};
        }
        if (!source.model) return nullptr;  // perhaps not imported yet
        source.level = level_for(source, reference);

        // After an import, meshes are looked up again; one of the same model stays the same object, and so do its shapes.
        const bool large = triangles(source) > kAtOnce;
        if (shown != shown_.end() && shown->second.source == source) {
            shown->second.version = version;
            return shown->second.geometry;
        }
        if (large && (settled_ || waiting != cooking_.end())) {
            if (waiting != cooking_.end() && waiting->second.out->source == source) {
                waiting->second.out->version = version;  // the job does not look at it
                return solid();
            }
            auto out = std::make_shared<Made>(Made{nullptr, source, version});
            const std::uint64_t next = engine_.ticking ? engine_.sim.tick : engine_.sim.tick + 1;
            const std::uint64_t delay = std::min<std::uint64_t>(3 + triangles(source) / 25'000, kMostDelay);
            const bool hull = moving(reference);
            std::shared_ptr<const physics::Geometry> before = shown != shown_.end() ? shown->second.geometry : nullptr;
            tell_level(source, reference);
            auto job = jobs_.submit([out, source = std::move(source), before = std::move(before), hull] { out->geometry = make(source, before, hull); });
            cooking_.insert_or_assign(std::string(reference), Cooking{std::move(out), std::move(job), next + delay - 1});
            return solid();
        }
        const bool hull = large && moving(reference);
        Made made{nullptr, source, version};
        if (cached != cache_.end() && cached->second.source == source && (!hull || cached->second.geometry->hull)) made.geometry = cached->second.geometry;
        else {
            tell_level(source, reference);
            made.geometry = make(source, cached != cache_.end() ? cached->second.geometry : nullptr, hull);
        }
        if (!made.geometry) return nullptr;
        if (large) shown_.insert_or_assign(std::string(reference), made);
        const auto out = made.geometry;
        cache_.insert_or_assign(std::string(reference), std::move(made));
        return out;
    }

    Engine::Impl& engine_;
    std::unique_ptr<physics::World> world_;
    std::map<std::string, Made, std::less<>> cache_;  // of every run and of none
    std::map<std::string, Made, std::less<>> shown_;  // of large meshes: what the run has as solid
    std::map<std::string, Cooking, std::less<>> cooking_;
    bool settled_ = false;  // the run is under way
    std::uint64_t seen_assets_ = 0;
    std::map<EntityId, std::string> told_;
    JobSystem jobs_;  // last, so that it stops first
};

ColliderLevel collider_level(const assets::MeshData& mesh, float scale, std::size_t most) {
    std::size_t levels = 1;
    for (const assets::Submesh& s : mesh.submeshes) levels = std::max(levels, s.lods.size());
    const auto at = [&](std::size_t level) {
        ColliderLevel out{.level = static_cast<std::uint32_t>(level)};
        for (const assets::Submesh& s : mesh.submeshes) {
            const assets::Lod& lod = s.lods[std::min(level, s.lods.size() - 1)];
            out.triangles += lod.index_count / 3;
            out.error = std::max(out.error, lod.error);
        }
        return out;
    };
    if (const ColliderLevel full = at(0); full.triangles <= kColliderAim) return full;
    for (std::size_t k = 1; k < levels; ++k)
        if (const ColliderLevel l = at(k); l.triangles <= kColliderAim && l.error * scale < kColliderError) return l;
    for (std::size_t k = 0; k < levels; ++k)
        if (const ColliderLevel l = at(k); l.triangles <= most) return l;
    ColliderLevel none = at(levels - 1);
    none.fits = false;
    return none;
}

std::shared_ptr<const physics::Geometry> collision_geometry(Engine::Impl& engine, std::string_view reference) { return engine.physics->shape(reference); }
physics::World& physics_world(Engine::Impl& engine) { return engine.physics->asked(); }
void meshes_changed(Engine::Impl& engine) {
    if (physics::World* world = engine.physics->made()) world->meshes_changed();
}

MadeShapes made_shapes(Engine::Impl& engine) { return engine.physics->made_shapes(); }

std::function<Json()> save_physics(Engine::Impl& engine, std::string& exact, Result<void>* holds) {
    if (!engine.physics->made()) return [] { return Json(); };
    // What was changed since the last step, by a command or while the game was paused, reaches the bodies first: the save has the scene
    // as it is now, and what lay on a ground that is another now would not wake.
    const physics::World& world = engine.physics->asked();
    physics::StateCopy copy = world.copy_state();
    physics::State state{.bodies = {}, .exact = std::move(copy.exact)};
    if (holds) *holds = world.holds(state);  // it is the record that may not take what there is
    exact = std::move(state.exact);
    return std::move(copy.bodies);
}

Json save_cooking(Engine::Impl& engine) { return engine.physics->save_cooking(); }

Result<void> load_physics(Engine::Impl& engine, const Json& bodies, std::string_view exact, const Json& cooking) {
    engine.physics->reset();
    engine.physics->load_cooking(cooking);
    auto loaded = engine.physics->unused().load(*engine.sim.world, bodies, exact);
    if (!loaded) engine.physics->reset();
    else engine.physics->loaded();
    return loaded;
}

namespace {

Json triple(Vec3 v) { return Json(Json::Array{v.x, v.y, v.z}); }
Vec3 vec3_of(const Json& v) {
    const Json::Array& a = *v.as_array();
    return {static_cast<float>(*a[0].as_number()), static_cast<float>(*a[1].as_number()), static_cast<float>(*a[2].as_number())};
}

Result<EntityId> running_entity(const Engine::Impl& engine, const Json& args, std::string_view key) {
    const Json& reference = *args.find(key);
    auto id = engine.sim.world->resolve(*reference.as_string());
    if (!id || !engine.sim.world->alive(*id)) return fail(ErrorCode::not_found, "there is no such entity in the running world", std::string(key));
    return *id;
}

Result<void> need_run(const Engine::Impl& engine) {
    if (engine.sim.world) return {};
    return fail({.code = ErrorCode::invalid_value, .message = "simulation is stopped", .hint = "sim.play or sim.step starts a run"});
}

void name_entity(Json& out, const scene::World& world, const std::string& key, EntityId id) {
    out.set(key, to_string(id));
    if (auto path = world.path(id)) out.set(key + "_path", *path);
}

Result<Reply> raycast(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    EntityId ignore{};
    if (call.args.find("ignore")) {
        auto id = running_entity(engine, call.args, "ignore");
        if (!id) return fail(std::move(id.error()));
        ignore = *id;
    }
    const Json* distance = call.args.find("max_distance");
    const Vec3 direction = vec3_of(*call.args.find("direction"));
    if (direction.x == 0 && direction.y == 0 && direction.z == 0) return fail(ErrorCode::invalid_value, "direction has no length", "direction");
    physics::World& world = engine.physics->asked();
    const Json* layers = call.args.find("layers");
    const auto hit = world.raycast(*engine.sim.world, vec3_of(*call.args.find("origin")), direction,
                                   distance ? static_cast<float>(*distance->as_number()) : 1000.0f, ignore,
                                   layers ? std::string_view(*layers->as_string()) : std::string_view{});
    Reply reply;
    if (layers)
        if (const std::string unknown = world.unknown_layer(*layers->as_string()); !unknown.empty())
            reply.warnings.push_back(Json(Json::Object{{"code", "unknown_layer"}, {"message", unknown}}));
    reply.result.set("hit", hit.has_value());
    if (hit) {
        name_entity(reply.result, *engine.sim.world, "entity", hit->entity);
        reply.result.set("point", triple(hit->point)).set("normal", triple(hit->normal)).set("distance", hit->distance);
    }
    return reply;
}

Result<Reply> sees(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    const scene::World& world = *engine.sim.world;
    std::vector<EntityId> ignore;
    const auto entity = [&](const Json& reference, std::string_view key) -> Result<EntityId> {
        if (!reference.as_string()) return fail(ErrorCode::invalid_value, "expected an ID or /path", std::string(key));
        const auto id = world.resolve(*reference.as_string());
        if (!id || !world.alive(*id)) return fail(ErrorCode::not_found, "there is no such entity in the running world", std::string(key));
        return *id;
    };
    Vec3 ends[2];
    for (int i = 0; i < 2; ++i) {
        const std::string_view key = i ? "to" : "from";
        const Json& value = *call.args.find(key);
        if (value.as_string()) {
            const auto id = entity(value, key);
            if (!id) return fail(id.error());
            const auto at = world.world_transform(*id);
            if (!at) return fail(ErrorCode::invalid_value, "the entity is nowhere: it has no Transform", std::string(key));
            ends[i] = {at->m[12], at->m[13], at->m[14]};
            if (const Json* eyes = call.args.find("eye_height"))
                if (const auto* c = world.get<scene::CharacterController>(*id)) ends[i].y += static_cast<float>(*eyes->as_number()) - c->height / 2;
            ignore.push_back(*id);
        } else {
            const Json::Array* a = value.as_array();
            if (!a || a->size() != 3 || !(*a)[0].as_number() || !(*a)[1].as_number() || !(*a)[2].as_number())
                return fail(ErrorCode::invalid_value, "expected a point [x, y, z] or an entity", std::string(key));
            ends[i] = vec3_of(value);
            if (!(std::abs(ends[i].x) <= 1e6f && std::abs(ends[i].y) <= 1e6f && std::abs(ends[i].z) <= 1e6f))
                return fail(ErrorCode::invalid_value, "a point is at most a million metres out", std::string(key));
        }
    }
    if (const Json* given = call.args.find("ignore")) {
        const Json::Array* list = given->as_array();
        if (list && list->size() > 64) return fail(ErrorCode::limit_exceeded, "at most 64 to ignore", "ignore");
        for (const Json& one : list ? *list : Json::Array{*given}) {
            const auto id = entity(one, "ignore");
            if (!id) return fail(id.error());
            ignore.push_back(*id);
        }
    }
    const Json* radius = call.args.find("radius");
    const Json* layers = call.args.find("layers");
    physics::World& physics = engine.physics->asked();
    const auto hit = physics.sweep(world, ends[0], ends[1], radius ? static_cast<float>(*radius->as_number()) : 0.05f, ignore,
                                   layers ? std::string_view(*layers->as_string()) : std::string_view{});
    Reply reply;
    if (layers)
        if (const std::string unknown = physics.unknown_layer(*layers->as_string()); !unknown.empty())
            reply.warnings.push_back(Json(Json::Object{{"code", "unknown_layer"}, {"message", unknown}}));
    reply.result.set("sees", !hit.has_value());
    if (hit) {
        name_entity(reply.result, world, "entity", hit->entity);
        reply.result.set("point", triple(hit->point)).set("normal", triple(hit->normal)).set("distance", hit->distance);
    }
    return reply;
}

Result<Reply> impulse(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    auto id = running_entity(engine, call.args, "entity");
    if (!id) return fail(std::move(id.error()));
    const Json* point = call.args.find("point");
    AETHER_CHECK(engine.physics->asked().impulse(*id, vec3_of(*call.args.find("impulse")), point ? std::optional(vec3_of(*point)) : std::nullopt));
    return Reply{};
}

Result<Reply> move(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    auto id = running_entity(engine, call.args, "entity");
    if (!id) return fail(std::move(id.error()));
    const Json* velocity = call.args.find("velocity");
    const Json* jump = call.args.find("jump");
    const Vec3 wanted = velocity ? vec3_of(*velocity) : Vec3{};
    physics::World& world = engine.physics->asked();
    AETHER_CHECK(world.move(*id, wanted, jump && *jump->as_bool()));
    // Standing still is what idle scripts say at every tick: only a walk takes over from navigation.
    if (wanted.x != 0 || wanted.z != 0) nav_release(engine, *id);
    Reply reply;
    reply.result.set("on_ground", world.on_ground(*id));
    return reply;
}

Result<Reply> contacts(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    EntityId only{};
    if (call.args.find("entity")) {
        auto id = running_entity(engine, call.args, "entity");
        if (id) {
            only = *id;
        } else {
            // One that is gone may still be asked about while an event tells of it.
            const auto gone = parse_entity_id(*call.args.find("entity")->as_string());
            const auto& events = engine.physics->asked().events();
            if (!gone || std::ranges::none_of(events, [&](const physics::ContactEvent& e) { return e.a == *gone || e.b == *gone; }))
                return fail(std::move(id.error()));
            only = *gone;
        }
    }
    Json list = Json::make_array();
    const auto found = engine.physics->asked().contacts(only);
    const std::size_t shown = std::min<std::size_t>(found.size(), engine.options.max_page);
    for (std::size_t i = 0; i < shown; ++i) {
        const physics::Contact& c = found[i];
        Json one = Json::make_object();
        name_entity(one, *engine.sim.world, "a", c.a);
        name_entity(one, *engine.sim.world, "b", c.b);
        one.set("point", triple(c.point)).set("normal", triple(c.normal)).set("sensor", c.sensor);
        list.push(std::move(one));
    }
    Json events = Json::make_array();
    const auto& happened = engine.physics->asked().events();
    std::size_t matched = 0;
    for (const physics::ContactEvent& e : happened) {
        if (only.value != 0 && e.a != only && e.b != only) continue;
        if (++matched > engine.options.max_page) continue;
        Json one = Json::make_object();
        name_entity(one, *engine.sim.world, "a", e.a);
        name_entity(one, *engine.sim.world, "b", e.b);
        one.set("begin", e.begin).set("sensor", e.sensor);
        events.push(std::move(one));
    }
    Reply reply;
    reply.result.set("contacts", std::move(list)).set("total", found.size()).set("events", std::move(events)).set("events_total", matched);
    return reply;
}

Result<Reply> motion_reply(Engine::Impl& engine, EntityId id) {
    const auto motion = engine.physics->asked().motion(id);
    if (!motion) return fail(ErrorCode::invalid_value, "the entity has no body", "entity");
    Reply reply;
    reply.result.set("velocity", triple(motion->velocity)).set("angular", triple(motion->angular)).set("on_ground", motion->on_ground);
    return reply;
}

Result<Reply> motion(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    auto id = running_entity(engine, call.args, "entity");
    if (!id) return fail(std::move(id.error()));
    return motion_reply(engine, *id);
}

Result<Reply> velocity(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    auto id = running_entity(engine, call.args, "entity");
    if (!id) return fail(std::move(id.error()));
    const Json* linear = call.args.find("velocity");
    const Json* angular = call.args.find("angular");
    AETHER_CHECK(engine.physics->asked().set_motion(*id, linear ? std::optional(vec3_of(*linear)) : std::nullopt,
                                                    angular ? std::optional(vec3_of(*angular)) : std::nullopt));
    return motion_reply(engine, *id);
}

Result<Reply> place(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    auto id = running_entity(engine, call.args, "entity");
    if (!id) return fail(std::move(id.error()));
    const auto* current = engine.sim.world->get<scene::Transform>(*id);
    scene::Transform transform = current ? *current : scene::Transform{};
    if (const Json* position = call.args.find("position")) {
        const Vec3 p = vec3_of(*position);
        if (!(std::abs(p.x) <= 1e6f && std::abs(p.y) <= 1e6f && std::abs(p.z) <= 1e6f))
            return fail(ErrorCode::invalid_value, "a position is at most a million metres out", "position");
        transform.position = p;
    }
    if (const Json* rotation = call.args.find("rotation")) {
        // Degrees round x, y and z, as in a Transform.
        Json degrees = Json::make_object();
        degrees.set("deg", *rotation);
        Json given = Json::make_object();
        given.set("rotation", std::move(degrees));
        auto read = scene::component_from_json(scene::ComponentValue(transform), given, "rotation");
        if (!read) return fail(std::move(read.error()));
        transform.rotation = std::get<scene::Transform>(*read).rotation;
    }
    AETHER_CHECK(engine.sim.world->set(*id, scene::ComponentValue(transform)));
    engine.sim.driven.emplace(*id, scene::ComponentType::transform);
    Reply reply;
    physics::World& world = engine.physics->asked();
    // Also where it already was, a body comes to rest; what has no body or does not move has no speed to take.
    if (call.args.find("position")) static_cast<void>(world.set_motion(*id, Vec3{}, engine.sim.world->get<scene::CharacterController>(*id) ? std::nullopt : std::optional(Vec3{})));
    if (world.blocked(*id))
        reply.warnings.push_back(Json(Json::Object{{"code", "inside_something"}, {"message", "the character is inside something solid there"}}));
    return reply;
}

}  // namespace

void add_physics(Engine::Impl& engine) {
    auto system = std::make_unique<PhysicsSystem>(engine);
    engine.physics = system.get();
    engine.systems.push_back(std::move(system));
}

std::vector<EntityId> passed(Engine::Impl& engine, EntityId entity) { return engine.physics->passed(entity); }

std::vector<EntityId> touching(Engine::Impl& engine, EntityId entity) { return engine.physics->touching(entity); }

void register_physics_commands(Registry& registry) {
    using namespace shape;
    const auto three = [](std::string doc) { return array(number(""), std::move(doc), 3, 3); };
    registry.add({.name = "sim.raycast", .game = true,
                  .doc = "The first solid thing along a ray in the running world. Sensors are passed through.",
                  .kind = CommandKind::query,
                  .args = object({{"origin", three("World space, m"), true}, {"direction", three("Any length"), true},
                                  {"max_distance", number("m; default 1000", 0, 1e6)}, {"ignore", string("ID or /path not to hit, with what hangs under it")},
                                  {"layers", string("Layers that can be hit, separated by spaces; default all")}}),
                  .result = object({{"hit", boolean("")}, {"entity", string("ID")}, {"entity_path", string("")}, {"point", three("")},
                                    {"normal", three("Of the surface")}, {"distance", number("m")}}),
                  .handler = &raycast});
    registry.add({.name = "sim.sees", .game = true,
                  .doc = "Whether the way from one place to another is free in the running world, and if not, what blocks it: a sphere is swept, "
                         "so that a slit narrower than it lets nothing through. An end given as an entity is its position, and its bodies "
                         "(and what hangs under it) are not met. Sensors are passed through.",
                  .kind = CommandKind::query,
                  .args = object({{"from", any("[x, y, z] in world space, or an entity"), true}, {"to", any("[x, y, z] or an entity"), true},
                                  {"radius", number("m; default 0.05, 0: a ray", 0, 10)},
                                  {"eye_height", number("m above the feet: where an end that is a character looks from or is seen. Default: its middle", 0, 100)}, {"ignore", any("An entity or a list of them, not to be met either")},
                                  {"layers", string("Layers that can block, separated by spaces; default all")}}),
                  .result = object({{"sees", boolean("Nothing is in the way")}, {"entity", string("ID of what blocks")}, {"entity_path", string("")},
                                    {"point", three("Where the sphere touches it")}, {"normal", three("")}, {"distance", number("m from from to where the sphere stops")}}),
                  .handler = &sees});
    registry.add({.name = "sim.contacts", .game = true,
                  .doc = "What is touching (closer than 2 cm) in the running world: pairs in which one can move. a is the sensor or the mover; the normal points from b to a.",
                  .kind = CommandKind::query,
                  .args = object({{"entity", string("ID or /path; only its contacts")}}),
                  .result = object({{"contacts", array(object({{"a", string("")}, {"a_path", string("")}, {"b", string("")}, {"b_path", string("")},
                                                                {"point", three("")}, {"normal", three("")}, {"sensor", boolean("")}}), "")},
                                    {"total", integer("")},
                                    {"events_total", integer("More than listed if it is above the page limit")},
                                    {"events", array(object({{"a", string("")}, {"a_path", string("")}, {"b", string("")}, {"b_path", string("")},
                                                              {"begin", boolean("false: they parted")}, {"sensor", boolean("")}}), "What began and ended in the last tick")}}),
                  .handler = &contacts});
    registry.add({.name = "sim.impulse", .game = true,
                  .doc = "Push a dynamic body in the running world.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entity", string("ID or /path"), true}, {"impulse", three("kg m/s"), true}, {"point", three("World space; default the centre of mass")}}),
                  .permission = "sim.control", .handler = &impulse});
    registry.add({.name = "sim.move", .game = true,
                  .doc = "Tell a CharacterController where to walk, until told otherwise, and to jump once. The vertical part of velocity is ignored; gravity and jump_speed have it.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entity", string("ID or /path"), true}, {"velocity", three("m/s, world space; default standing still")}, {"jump", boolean("Jump now, if on the ground")}}),
                  .result = object({{"on_ground", boolean("Whether it stood on something at the last tick")}}),
                  .permission = "sim.control", .handler = &move});
    registry.add({.name = "sim.motion", .game = true,
                  .doc = "How fast a body of the running world moves, and whether a character stands.",
                  .kind = CommandKind::query,
                  .args = object({{"entity", string("ID or /path"), true}}),
                  .result = object({{"velocity", three("m/s")}, {"angular", three("rad/s")}, {"on_ground", boolean("Of a character")}}),
                  .handler = &motion});
    registry.add({.name = "sim.velocity", .game = true,
                  .doc = "Set the velocity of a dynamic body or a character in the running world.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entity", string("ID or /path"), true}, {"velocity", three("m/s")}, {"angular", three("rad/s; dynamic bodies")}}),
                  .result = object({{"velocity", three("m/s")}, {"angular", three("rad/s")}, {"on_ground", boolean("")}}),
                  .permission = "sim.control", .handler = &velocity});
    registry.add({.name = "sim.place", .game = true,
                  .doc = "Put an entity somewhere in the running world, a character too; what is not given stays. A body comes to rest there.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entity", string("ID or /path"), true}, {"position", three("As in its Transform: relative to the parent")},
                                  {"rotation", three("Degrees, as in its Transform")}}),
                  .permission = "sim.control", .handler = &place});
}

}  // namespace aether::nexus
