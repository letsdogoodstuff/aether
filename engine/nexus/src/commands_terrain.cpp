// Terrain components in the engine, and terrain.add, terrain.remove, terrain.query and terrain.status on them.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>

#include "aether/script/runtime.h"
#include "terrain_system.h"

#define AETHER_CHECK(expression) \
    if (auto checked = (expression); !checked) return fail(std::move(checked.error()))

namespace aether::nexus {
namespace {

// Ticks from the one that sees a change until it is solid and seen: three for the usual stroke, more for what has many
// samples to compute. From the lists of strokes alone, so the same on every machine.
constexpr std::uint64_t kMostDelay = 600;
std::uint64_t delay_of(std::uint64_t samples) { return std::min<std::uint64_t>(3 + samples / 200'000, kMostDelay); }

std::vector<terrain::Material> materials_of(const scene::Terrain& t) {
    std::vector<terrain::Material> out;
    if (const Json::Array* a = t.materials.as_array())
        for (const Json& one : *a)
            if (auto made = terrain::parse_material(one, "materials")) out.push_back(std::move(*made));
    if (out.empty()) out.push_back({.name = "ground"});
    return out;
}

double since(Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); }

// `base` null: from nothing.
void build(TerrainBuilt& out, const TerrainBuilt* base, const terrain::Settings& settings, const std::vector<terrain::Material>& materials,
           std::vector<terrain::Stroke> strokes, std::uint64_t serial, JobSystem& jobs) {
    auto from = Clock::now();
    if (base && base->field) {
        out.field = base->field->clone();
        out.pieces = base->pieces;
    } else if (auto made = terrain::Field::create(settings, materials)) {
        out.field = std::move(*made);
    } else {
        return;  // the component's check has refused such bounds
    }
    const std::vector<std::uint32_t> dirty = out.field->set(std::move(strokes), &jobs);
    out.field_ms = since(from);
    out.rebuilt = static_cast<std::uint32_t>(dirty.size());
    from = Clock::now();
    std::vector<TerrainPiece> made(dirty.size());
    const auto one = [&](std::size_t a, std::size_t b) {
        for (std::size_t i = a; i < b; ++i) {
            terrain::Piece piece = out.field->mesh(dirty[i]);
            if (piece.indices.empty()) continue;
            auto shape = std::make_shared<physics::Geometry>();
            shape->positions = piece.positions;
            shape->indices = piece.indices;
            physics::cook(*shape);
            for (const terrain::Piece::Group& g : piece.groups) made[i].materials.push_back(g.material);
            made[i].layers = piece.layers;
#ifdef AETHER_RENDER
            render::MeshData data;
            data.positions = std::move(piece.positions);
            data.normals = std::move(piece.normals);
            data.colors = std::move(piece.colors);
            data.layer_weights = std::move(piece.weights);
            data.weighted_layers = static_cast<std::uint32_t>(made[i].layers.size());
            data.indices = std::move(piece.indices);
            for (const terrain::Piece::Group& g : piece.groups) data.parts.push_back({g.first, g.count});
            if (auto mesh = render::Mesh::create(std::format("terrain:{}/{}", serial, dirty[i]), std::move(data))) made[i].mesh = std::move(*mesh);
#endif
            made[i].shape = std::move(shape);
        }
    };
    static_cast<void>(jobs.parallel_for(dirty.size(), 1, one));  // only running out of memory would fail it
    for (std::size_t i = 0; i < dirty.size(); ++i) {
        if (made[i].shape) out.pieces.insert_or_assign(dirty[i], std::move(made[i]));
        else out.pieces.erase(dirty[i]);
    }
    out.pieces_ms = since(from);
}

}  // namespace

void TerrainSystem::changed() {
    ++engine_.meshes_version;
    meshes_changed(engine_);
}

void TerrainSystem::take(TerrainState& state, EntityId id, const scene::Terrain& component, std::uint64_t tick) {
    const bool anew = !state.now && state.pending.empty();
    const bool made_of_other = anew || component.min != state.seen.min || component.max != state.seen.max || component.cell != state.seen.cell ||
                               component.seed != state.seen.seed || !(component.materials == state.seen.materials);
    if (!made_of_other && component.strokes == state.seen.strokes) {
        state.seen = component;  // collide or layer, which physics reads itself
        return;
    }
    const terrain::Settings settings{.min = component.min, .max = component.max, .cell = component.cell, .seed = static_cast<std::uint32_t>(component.seed)};
    const std::vector<terrain::Material> materials = materials_of(component);
    const Json::Array none;
    const Json::Array& given = component.strokes.as_array() ? *component.strokes.as_array() : none;
    const Json::Array& before = state.seen.strokes.as_array() ? *state.seen.strokes.as_array() : none;
    std::vector<terrain::Stroke> strokes;
    strokes.reserve(given.size());
    state.problem.clear();
    for (std::size_t i = 0; i < given.size(); ++i) {
        if (!made_of_other && i < before.size() && i < state.strokes.size() && given[i] == before[i]) {
            strokes.push_back(state.strokes[i]);
            continue;
        }
        auto made = terrain::parse_stroke(given[i], materials, settings.seed, std::format("strokes[{}]", i));
        if (made) strokes.push_back(std::move(*made));
        else state.problem = made.error().front().path + ": " + made.error().front().message;
    }

    // What the change is made to: the last that is still being built, or what there is.
    std::shared_ptr<const TerrainBuilt> base = state.pending.empty() ? state.now : state.pending.back().built;
    const JobSystem::Handle after = state.pending.empty() ? nullptr : state.pending.back().job;
    if (made_of_other) base = nullptr;
    const bool later = tick != 0 && !anew;
    std::uint64_t samples = 0;
    if (later) {
        const auto probe = terrain::Field::create(settings, materials);
        if (probe) samples = probe->work(made_of_other ? std::span<const terrain::Stroke>() : std::span<const terrain::Stroke>(state.strokes), strokes);
    }
    state.seen = component;
    state.strokes = strokes;
    const std::uint64_t serial = ++serial_ * 1000 + id.value % 1000;
    auto built = std::make_shared<TerrainBuilt>();
    if (!later) {
        if (after) static_cast<void>(jobs_.wait(after));
        build(*built, base.get(), settings, materials, std::move(strokes), serial, jobs_);
        state.pending.clear();
        state.now = std::move(built);
        state.shown = component.strokes;
        state.delay = 0;
        ++state.revision;
        return;
    }
    state.delay = delay_of(samples);
    // In the order of the changes.
    const std::uint64_t due = std::max(tick + state.delay - 1, state.pending.empty() ? 0 : state.pending.back().due);
    JobSystem::Handle job = jobs_.submit([this, built, base, after, settings, materials, serial, strokes = std::move(strokes)]() mutable {
        if (after) static_cast<void>(jobs_.wait(after));
        build(*built, base.get(), settings, materials, std::move(strokes), serial, jobs_);
    });
    state.pending.push_back({.due = due, .strokes = component.strokes, .built = std::move(built), .job = std::move(job)});
}

void TerrainSystem::finish(TerrainState& state, std::uint64_t tick) {
    bool any = false;
    while (!state.pending.empty() && state.pending.front().due <= tick) {
        static_cast<void>(jobs_.wait(state.pending.front().job));  // late workers hold the tick; the result is the same
        state.now = std::move(state.pending.front().built);
        state.shown = std::move(state.pending.front().strokes);
        state.pending.pop_front();
        ++state.revision;
        any = true;
    }
    if (any) changed();
}

TerrainState* TerrainSystem::of(const scene::World& world, EntityId id) {
    const scene::Terrain* component = world.get<scene::Terrain>(id);
    const std::pair key(world.lineage(), id);
    if (!component) {
        states_.erase(key);
        return nullptr;
    }
    auto [slot, fresh] = states_.try_emplace(key);
    TerrainState& state = slot->second;
    if (fresh) {
        // A run starts with what its authored world has built.
        for (const auto& [other, one] : states_)
            if (other != key && one.now && one.pending.empty() && one.seen == *component) {
                state.seen = one.seen;
                state.strokes = one.strokes;
                state.now = one.now;
                state.shown = one.shown;
                state.revision = 1;
                state.world_revision = world.revision();
                return &state;
            }
    } else if (running(world) || state.world_revision == world.revision()) {
        return &state;
    }
    state.world_revision = world.revision();
    if (fresh || !(state.seen == *component)) take(state, id, *component, 0);
    return &state;
}

Json TerrainSystem::save(const scene::World& world) const {
    Json::Array out;
    for (const auto& [key, state] : states_) {
        if (key.first != world.lineage() || state.pending.empty()) continue;
        Json::Array pending;
        for (const TerrainState::Pending& one : state.pending) pending.push_back(Json(Json::Array{one.due, one.strokes}));
        out.push_back(Json(Json::Object{{"id", key.second.value}, {"shown", state.shown}, {"pending", Json(std::move(pending))}}));
    }
    return out.empty() ? Json() : Json(std::move(out));
}

Result<void> TerrainSystem::load(const scene::World& world, const Json& saved, std::uint64_t tick) {
    const auto unfit = [] { return fail(ErrorCode::invalid_value, "the saved terrain is not as written", "terrain"); };
    if (saved.is_null()) return {};
    if (!saved.as_array()) return unfit();
    for (const Json& one : *saved.as_array()) {
        const Json *id = one.find("id"), *shown = one.find("shown"), *pending = one.find("pending");
        if (!id || !id->as_uint() || !shown || !shown->as_array() || !pending || !pending->as_array()) return unfit();
        const EntityId entity{*id->as_uint()};
        const scene::Terrain* now = world.alive(entity) ? world.get<scene::Terrain>(entity) : nullptr;
        if (!now) continue;
        scene::Terrain component = *now;
        component.strokes = *shown;
        TerrainState& state = states_[{world.lineage(), entity}];
        state = {};
        state.world_revision = world.revision();
        take(state, entity, component, 0);
        for (const Json& waiting : *pending->as_array()) {
            const Json::Array* row = waiting.as_array();
            if (!row || row->size() != 2 || !(*row)[0].as_uint() || !(*row)[1].as_array() || *(*row)[0].as_uint() > tick + kMostDelay) return unfit();
            component.strokes = (*row)[1];
            take(state, entity, component, std::max<std::uint64_t>(tick, 1));
            if (!state.pending.empty()) state.pending.back().due = *(*row)[0].as_uint();
        }
    }
    return {};
}

void TerrainSystem::tick(SimContext& context) {
    const scene::World& world = context.world();
    for (auto& [key, state] : states_)
        if (key.first == world.lineage()) finish(state, context.tick());
    const std::vector<EntityId> ids = world.query(std::array{scene::ComponentType::terrain});
    for (const EntityId id : ids) {
        const scene::Terrain& component = *world.get<scene::Terrain>(id);
        const bool known = states_.contains({world.lineage(), id});
        TerrainState* state = of(world, id);  // the first time: at once, so that a scene starts with its ground
        if (!state || !known || state->world_revision == world.revision()) continue;
        state->world_revision = world.revision();
        if (!(state->seen == component)) take(*state, id, component, context.tick());
    }
    const bool gone = std::erase_if(states_, [&](const auto& one) { return one.first.first == world.lineage() && !std::ranges::binary_search(ids, one.first.second); }) != 0;
    if (gone) changed();
}

void TerrainSystem::reset() {
    std::erase_if(states_, [&](const auto& one) { return one.first.first != engine_.authored.lineage(); });
}

std::vector<physics::TerrainShape> terrain_shapes(Engine::Impl& engine, const scene::World& world, EntityId id) {
    std::vector<physics::TerrainShape> out;
    if (const TerrainState* state = engine.terrain->of(world, id); state && state->now)
        for (const auto& [number, piece] : state->now->pieces) out.push_back({static_cast<std::uint32_t>(number) + 1, piece.shape});
    return out;
}

Json save_terrain(Engine::Impl& engine) { return engine.terrain->save(*engine.sim.world); }
Result<void> load_terrain(Engine::Impl& engine, const Json& saved) { return engine.terrain->load(*engine.sim.world, saved, engine.sim.tick); }

void add_terrain(Engine::Impl& engine) {
    auto system = std::make_unique<TerrainSystem>(engine);
    engine.terrain = system.get();
    engine.systems.push_back(std::move(system));
}

namespace {

// The entity of the argument `terrain`, with its component.
Result<std::pair<EntityId, const scene::Terrain*>> ground_of(const scene::World& world, const Json& args) {
    const auto id = world.resolve(*args.find("terrain")->as_string());
    if (!id || !world.alive(*id)) return fail(ErrorCode::not_found, "there is no such entity", "terrain");
    const scene::Terrain* t = world.get<scene::Terrain>(*id);
    if (!t) return fail(ErrorCode::not_found, "the entity has no Terrain", "terrain");
    return std::pair{*id, t};
}

Result<Reply> add(Call& call) {
    return mutate(call, "terrain.add", "commit", [&](Editor& editor, Reply& reply) -> Result<void> {
        const auto found = ground_of(editor.world(), call.args);
        if (!found) return fail(found.error());
        const auto [id, was] = *found;
        editor.note_read(id, bit(scene::ComponentType::terrain));
        const Json::Array& given = *call.args.find("strokes")->as_array();
        scene::Terrain next = *was;
        Json::Array strokes = next.strokes.as_array() ? *next.strokes.as_array() : Json::Array{};
        const std::size_t first = strokes.size();
        if (given.size() > terrain::kMostStrokes - std::min(first, terrain::kMostStrokes))
            return fail(ErrorCode::limit_exceeded, "a terrain has at most 4096 strokes", "strokes");
        const std::vector<terrain::Material> materials = materials_of(next);
        for (std::size_t i = 0; i < given.size(); ++i) {
            if (auto made = terrain::parse_stroke(given[i], materials, 0, index_path("strokes", i)); !made) return fail(std::move(made.error()));
            strokes.push_back(given[i]);
        }
        next.strokes = Json(std::move(strokes));
        reply.result.set("first", std::uint64_t{first}).set("count", std::uint64_t{given.size()});
        return editor.set(id, std::move(next), "");
    });
}

Result<Reply> remove(Call& call) {
    return mutate(call, "terrain.remove", "commit", [&](Editor& editor, Reply& reply) -> Result<void> {
        const auto found = ground_of(editor.world(), call.args);
        if (!found) return fail(found.error());
        const auto [id, was] = *found;
        editor.note_read(id, bit(scene::ComponentType::terrain));
        scene::Terrain next = *was;
        Json::Array strokes = next.strokes.as_array() ? *next.strokes.as_array() : Json::Array{};
        const std::uint64_t from = *call.args.find("from")->as_uint();
        const std::size_t removed = from < strokes.size() ? strokes.size() - static_cast<std::size_t>(from) : 0;
        strokes.resize(strokes.size() - removed);
        next.strokes = Json(std::move(strokes));
        reply.result.set("removed", std::uint64_t{removed});
        return editor.set(id, std::move(next), "");
    });
}

// The world that the questions are about: the running one while there is a run.
Result<std::pair<const scene::World*, TerrainState*>> asked(Call& call, Vec3* origin) {
    Engine::Impl& engine = call.engine;
    const scene::World& world = engine.sim.world ? *engine.sim.world : engine.authored;
    const auto found = ground_of(world, call.args);
    if (!found) return fail(found.error());
    TerrainState* state = engine.terrain->of(world, found->first);
    if (!state || !state->now || !state->now->field) return fail(ErrorCode::invalid_value, "the terrain cannot be built", "terrain");
    if (origin) {
        const auto at = world.world_transform(found->first);
        *origin = {at->m[12], at->m[13], at->m[14]};
    }
    return std::pair{&world, state};
}

Result<Reply> status(Call& call) {
    const auto found = asked(call, nullptr);
    if (!found) return fail(found.error());
    const TerrainState& state = *found->second;
    std::uint64_t vertices = 0, triangles = 0;
    for (const auto& [number, piece] : state.now->pieces) vertices += piece.shape->positions.size(), triangles += piece.shape->indices.size() / 3;
    Reply reply;
    reply.result.set("strokes", std::uint64_t{state.strokes.size()}).set("revision", state.revision).set("pending", std::uint64_t{state.pending.size()})
        .set("delay_ticks", state.delay).set("pieces", std::uint64_t{state.now->pieces.size()}).set("vertices", vertices).set("triangles", triangles)
        .set("rebuilt_pieces", std::uint64_t{state.now->rebuilt}).set("field_ms", state.now->field_ms).set("pieces_ms", state.now->pieces_ms);
    if (!state.problem.empty()) reply.result.set("problem", state.problem);
    return reply;
}

Result<Reply> query(Call& call) {
    Vec3 origin{};
    const auto found = asked(call, &origin);
    if (!found) return fail(found.error());
    const terrain::Field& field = *found->second->now->field;
    std::vector<double> storage;
    std::span<const double> numbers;
    if (call.numbers)
        for (const script::Numbers& one : *call.numbers)
            if (one.name == "points") numbers = one.values;
    if (numbers.empty()) {
        for (const Json& v : *call.args.find("points")->as_array()) {
            const auto n = v.as_number();
            if (!n) return fail(ErrorCode::invalid_value, "points are numbers, one after another", "points");
            storage.push_back(*n);
        }
        numbers = storage;
    }
    const std::string& ask = *call.args.find("ask")->as_string();
    const std::size_t each = ask == "surfaces" ? 2 : ask == "ray" ? 6 : 3;
    if (numbers.size() % each != 0) return fail(ErrorCode::invalid_value, std::format("\"{}\" takes {} numbers for each point", ask, each), "points");
    const std::size_t count = numbers.size() / each;
    if (count > 100'000) return fail(ErrorCode::limit_exceeded, "at most 100000 points in one call", "points");
    const auto at = [&](std::size_t i) { return static_cast<float>(numbers[i]); };
    const auto point = [&](std::size_t i) { return Vec3{at(i * each) - origin.x, at(i * each + 1) - origin.y, at(i * each + 2) - origin.z}; };
    constexpr float kNone = std::numeric_limits<float>::quiet_NaN();
    std::vector<TypedResult> typed;
    if (ask == "height") {
        std::vector<float> heights(count);
        for (std::size_t i = 0; i < count; ++i) heights[i] = field.height_below(point(i)).value_or(kNone) + origin.y;
        typed.push_back({"heights", std::move(heights)});
    } else if (ask == "solid") {
        std::vector<std::uint8_t> solid(count);
        for (std::size_t i = 0; i < count; ++i) solid[i] = field.solid(point(i)) ? 1 : 0;
        typed.push_back({"solid", std::move(solid)});
    } else if (ask == "material") {
        std::vector<std::int32_t> materials(count);
        for (std::size_t i = 0; i < count; ++i) materials[i] = field.material_at(point(i));
        typed.push_back({"materials", std::move(materials)});
    } else if (ask == "surfaces") {
        std::vector<std::int32_t> counts(count);
        std::vector<float> heights;
        for (std::size_t i = 0; i < count; ++i) {
            const std::vector<float> floors = field.surfaces(at(i * 2) - origin.x, at(i * 2 + 1) - origin.z);
            counts[i] = static_cast<std::int32_t>(floors.size());
            for (const float h : floors) heights.push_back(h + origin.y);
        }
        typed.push_back({"counts", std::move(counts)});
        typed.push_back({"heights", std::move(heights)});
    } else {
        std::vector<float> distances(count, kNone), normals(count * 3, kNone);
        std::vector<std::int32_t> materials(count, -1);
        for (std::size_t i = 0; i < count; ++i) {
            const auto hit = field.ray(point(i), {at(i * 6 + 3), at(i * 6 + 4), at(i * 6 + 5)}, 10'000);
            if (!hit) continue;
            distances[i] = hit->distance;
            normals[i * 3] = hit->normal.x, normals[i * 3 + 1] = hit->normal.y, normals[i * 3 + 2] = hit->normal.z;
            materials[i] = hit->material;
        }
        typed.push_back({"distances", std::move(distances)});
        typed.push_back({"normals", std::move(normals)});
        typed.push_back({"materials", std::move(materials)});
    }
    Reply reply;
    reply.result.set("count", std::uint64_t{count});
    if (call.script) {
        reply.typed = std::move(typed);
        return reply;
    }
    for (const TypedResult& one : typed) {
        Json::Array out;
        std::visit(
            [&](const auto& values) {
                for (const auto v : values) {
                    if constexpr (std::is_same_v<std::decay_t<decltype(v)>, float>) out.push_back(std::isfinite(v) ? Json(v) : Json());
                    else out.push_back(Json(static_cast<std::int64_t>(v)));
                }
            },
            one.values);
        reply.result.set(one.name, Json(std::move(out)));
    }
    return reply;
}

}  // namespace

void register_terrain_commands(Registry& registry) {
    using namespace shape;
    const Field which{"terrain", string("ID or /path of the entity with the Terrain"), true};
    registry.add({.name = "terrain.add", .game = true,
                  .doc = "Add strokes to a Terrain: dig, build, smooth, paint, flatten or erase. The strokes are what is saved; "
                         "only the pieces they touch are built again. In a run they are solid and seen a few ticks later (terrain.status).",
                  .kind = CommandKind::mutation,
                  .args = object({which, {"strokes", array(any(""), "[{op, shape, material?, blend?, rough?, seed?, strength?, tag?}], as in Terrain.strokes", 1, 4096), true}}),
                  .result = object({{"first", integer("Where the first of them is in the list")}, {"count", integer("")}, {"entry", integer("Journal entry, for txn.undo")}}),
                  .permission = "scene.write", .undoable = true, .dry_run = true, .in_txn = true, .handler = &add});
    registry.add({.name = "terrain.remove", .game = true,
                  .doc = "Take strokes off the end of a Terrain's list, from the given place on: the usual undo while sculpting.",
                  .kind = CommandKind::mutation,
                  .args = object({which, {"from", integer("Strokes that stay", 0), true}}),
                  .result = object({{"removed", integer("")}, {"entry", integer("Journal entry, for txn.undo")}}),
                  .permission = "scene.write", .undoable = true, .dry_run = true, .in_txn = true, .handler = &remove});
    registry.add({.name = "terrain.query", .game = true,
                  .doc = "Ask a Terrain about many points at once, in world space, of the running world while there is one. ask: "
                         "height (x, y, z each: heights, the highest floor not above the point), solid (x, y, z: solid), material "
                         "(x, y, z: materials, into Terrain.materials), surfaces (x, z each: counts, and in heights every floor of the "
                         "columns from the top down), ray (origin and direction: distances, normals, materials). No hit: NaN to a "
                         "script, null to a tool. A script gets typed arrays and may give one as points.",
                  .kind = CommandKind::query,
                  .args = object({which, {"ask", one_of({"height", "solid", "material", "surfaces", "ray"}, ""), true}, {"points", array(number(""), "Numbers, one point after another"), true}}),
                  .result = object({{"count", integer("Points")}, {"heights", array(any(""), "")}, {"solid", array(any(""), "")}, {"materials", array(any(""), "")},
                                    {"counts", array(any(""), "")}, {"distances", array(any(""), "")}, {"normals", array(any(""), "")}}),
                  .handler = &query});
    registry.add({.name = "terrain.status", .game = true,
                  .doc = "How a Terrain stands: its strokes, the changes still being built, the delay in ticks of the last one, its pieces and what building took.",
                  .kind = CommandKind::query,
                  .args = object({which}),
                  .result = object({{"strokes", integer("")}, {"revision", integer("Changes taken")}, {"pending", integer("Changes not yet solid and seen")},
                                    {"delay_ticks", integer("From the tick that saw the last change; 0: built at once")}, {"pieces", integer("")}, {"vertices", integer("")},
                                    {"triangles", integer("")}, {"rebuilt_pieces", integer("By the last change")}, {"field_ms", number("")}, {"pieces_ms", number("")},
                                    {"problem", string("A stroke that could not be read")}}),
                  .handler = &status});
}

}  // namespace aether::nexus
