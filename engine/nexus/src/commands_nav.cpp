// Navigation in the simulation: the walkable mesh from what physics has as solid, and characters walked along it.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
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
// A mesh has 4096 tiles. Of something larger than this many tiles to each side of the world's middle, such as the floor
// of a new scene, only that part is walked on: 96 m for characters of the default size.
constexpr float kWalkedTiles = 20;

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

// An entity, and which of its pieces: a terrain has several.
using Slot = std::pair<EntityId, std::uint32_t>;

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

// How far from the middle that is, in metres. A tile is as wide as navigation makes it: 48 cells of a third of the
// radius, at least 3 cm.
float walked_to(const Key& key) { return kWalkedTiles * 48 * std::max(key.size.radius / 3, 0.03f); }

// Said when there is no way to a point that far out: that the floor stops counting there is not to be seen.
std::optional<Json> outside_walked_area(const Key& key, Vec3 target) {
    const float most = walked_to(key);
    if (std::abs(target.x) <= most && std::abs(target.z) <= most) return std::nullopt;
    return Json(Json::Object{{"code", "outside_walked_area"},
                             {"message", std::format("the target is more than {:.0f} m from the world's middle along x or z, where something as large as the "
                                                     "floor of a new scene is not walked on. Put floors narrower than {:.0f} m under places that far out",
                                                     most, 2 * most)}});
}

// The tiles a mesh builds are those that a piece's box reaches: the box of a very large one is cut to the middle.
void cut_to_middle(const Key& key, navigation::Piece& p) {
    const float most = walked_to(key);
    if (p.max.x - p.min.x > 2 * most) p.min.x = std::max(p.min.x, -most), p.max.x = std::min(p.max.x, most);
    if (p.max.z - p.min.z > 2 * most) p.min.z = std::max(p.min.z, -most), p.max.z = std::min(p.max.z, most);
}

std::shared_ptr<const navigation::Pieces> limited(const Key& key, const std::shared_ptr<const navigation::Pieces>& pieces) {
    if (!pieces) return pieces;
    auto made = std::make_shared<navigation::Pieces>(*pieces);
    for (navigation::Piece& p : *made) cut_to_middle(key, p);
    return made;
}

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

    bool game_time() const override { return true; }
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
        std::map<EntityId, float> turns;
        for (const navigation::Status& s : walkers_->states()) {
            agents.push_back(s.id);
            if (s.goal.turn > 0) turns.emplace(s.id, s.goal.turn);
        }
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
        for (const navigation::Steer& steer : walkers_->update(bodies, context.tick(), events)) {
            (void)physics.move(steer.id, steer.velocity, false);
            if (const auto it = turns.find(steer.id); it != turns.end()) face(context, steer.id, steer.velocity, it->second * static_cast<float>(context.dt()));
        }
        for (const navigation::Event& e : events) {
            script::NavEvent out{.arrived = e.arrived, .at = e.at, .reason = std::string(navigation::to_string(e.reason)), .blocked_by = e.blocked_by};
            events_[e.id].push_back(std::move(out));
        }
        std::erase_if(follows_, [&](const auto& f) { return !std::ranges::binary_search(characters, f.first); });
    }

    // Turns it about the vertical, by `most` at the most, to where it is steered; what stands or shuffles keeps its way.
    static void face(SimContext& context, EntityId id, Vec3 velocity, float most) {
        const scene::World& world = context.world();
        const auto* now = world.get<scene::Transform>(id);
        if (!now || std::hypot(velocity.x, velocity.z) < 0.2f) return;
        constexpr float kTurn = 6.2831853f;
        // Yaw of the +z of a rotation.
        const auto yaw_of = [](Quat q) { return std::atan2(2 * (q.x * q.z + q.w * q.y), 1 - 2 * (q.x * q.x + q.y * q.y)); };
        float above = 0;
        if (const EntityId parent = world.parent(id))
            if (const auto m = world.world_transform(parent)) above = std::atan2(m->m[8], m->m[10]);
        const float have = yaw_of(now->rotation), want = std::atan2(velocity.x, velocity.z) - above;
        const float off = std::remainder(want - have, kTurn);
        if (std::abs(off) < 1e-3f) return;
        scene::Transform turned = *now;
        turned.rotation = quat_from_euler(0, have + std::clamp(off, -most, most), 0);
        (void)context.set(id, turned);
    }

    // A later sim.move that walks has the last word.
    void release(EntityId id) {
        walkers_->stop(id);
        follows_.erase(id);
    }

    std::map<Slot, navigation::Piece> at_rest(const scene::World& world);
    Json save(const scene::World& world);
    Result<void> load(const scene::World& world, const Json& saved, bool exact);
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
        std::map<Slot, Track> tracks;
        if (running) tracks = tracks_;
        if (!asked_.contains(key) && asked_.size() >= kMeshes) asked_.clear();
        auto& mesh = asked_[key];
        if (!mesh) mesh = std::make_unique<navigation::Mesh>(key.size, jobs_);
        mesh->set(filtered(key, gather(world, tracks, false)));
        return *mesh;
    }

    // What is solid now and at rest. `advance`: this is a tick of the run, which counts how long things have been still.
    std::vector<Entry> gather(const scene::World& world, std::map<Slot, Track>& tracks, bool advance) {
        std::vector<Entry> out;
        const auto meshes = [this](std::string_view reference) { return collision_geometry(engine_, reference); };
        for (physics::Solid& s : physics::solids(world, meshes, [this](const scene::World& in, EntityId id) { return terrain_shapes(engine_, in, id); })) {
            const auto [it, first] = tracks.try_emplace({s.entity, s.part});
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
                track.piece = {.id = s.entity, .part = s.part, .signature = signature, .min = low, .max = high, .triangles = std::move(made),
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
            if (physics::layers_meet(key.layer, key.mask, e.layer, e.mask)) cut_to_middle(key, made->emplace_back(e.piece));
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
    std::map<Slot, Track> tracks_;
    std::map<Key, std::shared_ptr<const navigation::Pieces>> pieces_;
};

// ---- saved games

namespace {

constexpr std::size_t kMostSaved = 65536;  // pieces, tracks, walkers, tiles
constexpr double kBound = 1e6;             // of any coordinate, speed or distance

Json triple_of(Vec3 v) { return Json(Json::Array{v.x, v.y, v.z}); }

// Reads a saved part; after the first thing that is wrong nothing is good, and what is read is nothing.
struct Saved {
    bool good = true;
    const Json& at(const Json& object, std::string_view key) {
        static const Json kNothing;
        const Json* found = object.find(key);
        good = good && found;
        return found ? *found : kNothing;
    }
    const Json::Array& list(const Json& v, std::size_t most = kMostSaved) {
        static const Json::Array kNone;
        good = good && v.as_array() && v.as_array()->size() <= most;
        return good ? *v.as_array() : kNone;
    }
    // A list of exactly so many, or as many nulls.
    const Json::Array& row(const Json& v, std::size_t n) {
        const Json::Array& a = list(v);
        good = good && a.size() == n;
        static const Json::Array kNulls(32);
        return good ? a : kNulls;
    }
    std::uint64_t whole(const Json& v, std::uint64_t most = std::numeric_limits<std::uint64_t>::max()) {
        const auto n = v.as_uint();
        good = good && n && *n <= most;
        return good ? *n : 0;
    }
    float number(const Json& v, double bound = kBound) {
        const auto n = v.as_number();
        good = good && n && std::abs(*n) <= bound;
        return good ? static_cast<float>(*n) : 0;
    }
    bool flag(const Json& v) {
        good = good && v.as_bool().has_value();
        return v.as_bool().value_or(false);
    }
    std::string text(const Json& v) {
        good = good && v.as_string() && v.as_string()->size() <= 256;
        return good ? *v.as_string() : std::string();
    }
    Vec3 vector(const Json& v) {
        const Json::Array& a = row(v, 3);
        return {number(a[0]), number(a[1]), number(a[2])};
    }
    EntityId id(const Json& v) { return EntityId{whole(v)}; }
};

Json ids_of(const std::vector<EntityId>& ids) {
    Json::Array out;
    for (const EntityId id : ids) out.push_back(id.value);
    return Json(std::move(out));
}
std::vector<EntityId> ids_from(Saved& read, const Json& v) {
    std::vector<EntityId> out;
    for (const Json& one : read.list(v)) out.push_back(read.id(one));
    return out;
}

// A number for an entity's one piece, [entity, piece] for one of several.
Json slot_json(EntityId id, std::uint32_t part) {
    if (part == 0) return Json(id.value);
    return Json(Json::Array{id.value, std::uint64_t{part}});
}
Slot slot_from(Saved& read, const Json& v) {
    if (!v.as_array()) return {read.id(v), 0};
    const Json::Array& a = read.row(v, 2);
    return {read.id(a[0]), static_cast<std::uint32_t>(read.whole(a[1], 0xFFFFFFFF))};
}

// A piece that is as the collider is now is named; one that has changed or gone since the mesh took it is written out.
Json pieces_json(const std::shared_ptr<const navigation::Pieces>& pieces, const std::map<Slot, navigation::Piece>& now) {
    if (!pieces) return Json();
    Json::Array out;
    for (const navigation::Piece& p : *pieces) {
        if (const auto it = now.find({p.id, p.part}); it != now.end() && it->second.signature == p.signature) {
            out.push_back(slot_json(p.id, p.part));
            continue;
        }
        Json::Array points, indices;
        for (const Vec3 v : p.triangles->positions) points.push_back(triple_of(v));
        for (const std::uint32_t i : p.triangles->indices) indices.push_back(std::uint64_t{i});
        out.push_back(Json(Json::Object{{"id", slot_json(p.id, p.part)}, {"signature", p.signature}, {"min", triple_of(p.min)}, {"max", triple_of(p.max)},
                                        {"convex", p.convex}, {"movable", p.movable}, {"loose", p.loose},
                                        {"points", Json(std::move(points))}, {"indices", Json(std::move(indices))}}));
    }
    return Json(std::move(out));
}

std::shared_ptr<const navigation::Pieces> pieces_from(Saved& read, const Json& v, const std::map<Slot, navigation::Piece>& now) {
    auto out = std::make_shared<navigation::Pieces>();
    Slot last{};
    std::size_t written_out = 0;  // few change in the ticks a build takes
    for (const Json& one : read.list(v)) {
        navigation::Piece p;
        if (!one.as_object()) {
            const auto it = now.find(slot_from(read, one));
            read.good = read.good && it != now.end();
            if (read.good) p = it->second;
        } else {
            read.good = read.good && ++written_out <= 1024;
            std::tie(p.id, p.part) = slot_from(read, read.at(one, "id"));
            p.signature = read.whole(read.at(one, "signature"));
            p.min = read.vector(read.at(one, "min"));
            p.max = read.vector(read.at(one, "max"));
            p.convex = read.flag(read.at(one, "convex"));
            p.movable = read.flag(read.at(one, "movable"));
            p.loose = read.flag(read.at(one, "loose"));
            auto triangles = std::make_shared<navigation::Triangles>();
            for (const Json& point : read.list(read.at(one, "points"), 1 << 20)) triangles->positions.push_back(read.vector(point));
            for (const Json& i : read.list(read.at(one, "indices"), 3 << 20))
                triangles->indices.push_back(static_cast<std::uint32_t>(read.whole(i, triangles->positions.empty() ? 0 : triangles->positions.size() - 1)));
            read.good = read.good && !triangles->positions.empty() && !triangles->indices.empty() && triangles->indices.size() % 3 == 0;
            // It says how far it reaches, and the tiles it asks for are counted from that: no further than it does.
            const auto within = [&](Vec3 v) {
                return v.x >= p.min.x && v.x <= p.max.x && v.y >= p.min.y && v.y <= p.max.y && v.z >= p.min.z && v.z <= p.max.z;
            };
            read.good = read.good && std::ranges::all_of(triangles->positions, within) && p.max.x - p.min.x <= 4096 && p.max.z - p.min.z <= 4096;
            p.triangles = std::move(triangles);
        }
        // Ascending by id, as the mesh compares them.
        const Slot slot{p.id, p.part};
        read.good = read.good && p.id.value > 0 && (out->empty() || last < slot);
        if (!read.good) break;
        last = slot;
        out->push_back(std::move(p));
    }
    return out;
}

Json tiles_json(const std::vector<std::pair<int, int>>& tiles) {
    Json::Array out;
    for (const auto& [x, z] : tiles) out.push_back(Json(Json::Array{std::int64_t{x}, std::int64_t{z}}));
    return Json(std::move(out));
}
Json slots_json(const std::vector<navigation::Mesh::Slot>& slots) {
    Json::Array out;
    for (const navigation::Mesh::Slot& slot : slots) {
        Json::Array one{std::uint64_t{slot.salt}};
        if (slot.tile) one.push_back(std::int64_t{slot.tile->first}), one.push_back(std::int64_t{slot.tile->second});
        out.push_back(Json(std::move(one)));
    }
    return Json(std::move(out));
}
std::vector<navigation::Mesh::Slot> slots_from(Saved& read, const Json& v) {
    std::vector<navigation::Mesh::Slot> out;
    for (const Json& one : read.list(v, 4096)) {
        const Json::Array& a = read.list(one, 3);
        read.good = read.good && (a.size() == 1 || a.size() == 3);
        if (!read.good) break;
        navigation::Mesh::Slot slot{.tile = {}, .salt = static_cast<std::uint32_t>(read.whole(a[0], 1023))};
        if (a.size() == 3) slot.tile = std::pair(static_cast<int>(read.number(a[1])), static_cast<int>(read.number(a[2])));
        out.push_back(slot);
    }
    return out;
}
std::vector<std::pair<int, int>> tiles_from(Saved& read, const Json& v) {
    std::vector<std::pair<int, int>> out;
    for (const Json& one : read.list(v, 16384)) {
        const Json::Array& a = read.row(one, 2);
        out.emplace_back(static_cast<int>(read.number(a[0])), static_cast<int>(read.number(a[1])));
    }
    return out;
}

Json walker_json(const navigation::Walker& w) {
    Json::Array corners, polys;
    for (const Vec3 c : w.corners) corners.push_back(triple_of(c));
    for (const std::uint64_t p : w.polys) polys.push_back(p);
    return Json(Json::Object{
        {"id", w.id.value}, {"point", triple_of(w.goal.point)}, {"follows", w.goal.follows}, {"speed", w.goal.speed}, {"arrive", w.goal.arrive}, {"turn", w.goal.turn},
        {"state", static_cast<std::uint64_t>(w.state)}, {"reason", static_cast<std::uint64_t>(w.reason)},
        {"partial_reason", static_cast<std::uint64_t>(w.partial_reason)}, {"nearest", w.nearest ? triple_of(*w.nearest) : Json()},
        {"blocked_by", ids_of(w.blocked_by)}, {"plan", w.plan}, {"has_path", w.has_path}, {"partial", w.partial}, {"halt", w.halt},
        {"retried", w.retried}, {"begun", w.begun}, {"planned", triple_of(w.planned)}, {"wanted", triple_of(w.wanted)}, {"at", triple_of(w.at)},
        {"target", triple_of(w.target)}, {"corners", Json(std::move(corners))}, {"polys", Json(std::move(polys))}, {"remaining", w.remaining},
        {"best", w.best}, {"version", w.version}, {"progress", w.progress}, {"slow", w.slow}, {"advanced", w.advanced},
        {"yields", w.yields.value}, {"yield_ticks", w.yield_ticks}});
}
navigation::Walker walker_from(Saved& read, const Json& v) {
    constexpr double kFar = 2e9;  // "no path yet" is 1e9 to go
    navigation::Walker w;
    w.id = read.id(read.at(v, "id"));
    w.goal = {.point = read.vector(read.at(v, "point")), .follows = read.flag(read.at(v, "follows")), .speed = read.number(read.at(v, "speed")),
              .arrive = read.number(read.at(v, "arrive"))};
    if (v.find("turn")) w.goal.turn = read.number(read.at(v, "turn"));  // saves from before walkers were turned have none
    const auto reason = [&](std::string_view key) { return static_cast<navigation::Reason>(read.whole(read.at(v, key), 6)); };
    w.state = static_cast<navigation::State>(read.whole(read.at(v, "state"), 2));
    w.reason = reason("reason");
    w.partial_reason = reason("partial_reason");
    if (const Json& n = read.at(v, "nearest"); !n.is_null()) w.nearest = read.vector(n);
    w.blocked_by = ids_from(read, read.at(v, "blocked_by"));
    w.plan = read.flag(read.at(v, "plan"));
    w.has_path = read.flag(read.at(v, "has_path"));
    w.partial = read.flag(read.at(v, "partial"));
    w.halt = read.flag(read.at(v, "halt"));
    w.retried = read.flag(read.at(v, "retried"));
    w.begun = read.flag(read.at(v, "begun"));
    w.planned = read.vector(read.at(v, "planned"));
    w.wanted = read.vector(read.at(v, "wanted"));
    w.at = read.vector(read.at(v, "at"));
    w.target = read.vector(read.at(v, "target"));
    for (const Json& c : read.list(read.at(v, "corners"), 16)) w.corners.push_back(read.vector(c));
    for (const Json& p : read.list(read.at(v, "polys"), 512)) w.polys.push_back(read.whole(p));
    w.remaining = read.number(read.at(v, "remaining"), kFar);
    w.best = read.number(read.at(v, "best"), kFar);
    w.version = read.whole(read.at(v, "version"));
    w.progress = read.whole(read.at(v, "progress"));
    w.slow = read.whole(read.at(v, "slow"));
    w.advanced = read.whole(read.at(v, "advanced"));
    w.yields = read.id(read.at(v, "yields"));
    w.yield_ticks = read.whole(read.at(v, "yield_ticks"));
    return w;
}

}  // namespace

// The pieces of the colliders at rest, as the next tick of the run would take them.
std::map<Slot, navigation::Piece> NavSystem::at_rest(const scene::World& world) {
    std::map<Slot, Track> tracks = tracks_;  // seen without the run counting them as looked at
    std::map<Slot, navigation::Piece> out;
    for (Entry& e : gather(world, tracks, false)) {
        const Slot slot{e.piece.id, e.piece.part};
        if (tracks_.contains(slot)) out.emplace(slot, std::move(e.piece));
    }
    return out;
}

Json NavSystem::save(const scene::World& world) {
    if (walkers_->empty() && run_.empty() && tracks_.empty() && follows_.empty() && events_.empty()) return Json();
    const std::map<Slot, navigation::Piece> now = at_rest(world);
    Json::Array tracks, meshes, walkers, follows, events;
    for (const auto& [id, track] : tracks_) {
        Json::Array anchor;
        for (const float f : track.anchor.m) anchor.push_back(f);
        tracks.push_back(Json(Json::Array{slot_json(id.first, id.second), std::uint64_t{track.still}, Json(std::move(anchor))}));
    }
    for (const auto& [key, mesh] : run_) {
        const navigation::Mesh::Kept k = mesh->kept();
        meshes.push_back(Json(Json::Object{
            {"radius", key.size.radius}, {"height", key.size.height}, {"step", key.size.step}, {"slope", key.size.slope},
            {"layer", key.layer}, {"mask", key.mask}, {"version", k.version}, {"due", k.due}, {"building", tiles_json(k.building)},
            {"waiting", tiles_json(k.waiting)}, {"applied", pieces_json(k.applied, now)}, {"launched", pieces_json(k.launched, now)},
            {"seen", pieces_json(k.seen, now)}, {"slots", slots_json(k.slots)}}));
    }
    for (const navigation::Walker& w : walkers_->kept()) walkers.push_back(walker_json(w));
    for (const auto& [agent, target] : follows_) follows.push_back(Json(Json::Array{agent.value, target.value}));
    for (const auto& [id, list] : events_)
        for (const script::NavEvent& e : list)
            events.push_back(Json(Json::Array{id.value, e.arrived, triple_of(e.at), e.reason, ids_of(e.blocked_by)}));
    return Json(Json::Object{{"tracks", Json(std::move(tracks))}, {"meshes", Json(std::move(meshes))}, {"walkers", Json(std::move(walkers))},
                             {"follows", Json(std::move(follows))}, {"events", Json(std::move(events))}});
}

Result<void> NavSystem::load(const scene::World& world, const Json& saved, bool exact) {
    reset();
    if (saved.is_null()) return {};
    const auto unfit = [this] {
        reset();
        return fail(ErrorCode::invalid_value, "the saved navigation is not as written", "navigation");
    };
    Saved read;
    std::vector<navigation::Walker> walkers;
    for (const Json& one : read.list(read.at(saved, "walkers"))) {
        walkers.push_back(walker_from(read, one));
        // Ascending, so that there is one of each.
        read.good = read.good && (walkers.size() < 2 || walkers[walkers.size() - 2].id < walkers.back().id);
    }
    for (const Json& one : read.list(read.at(saved, "follows"))) {
        const Json::Array& a = read.row(one, 2);
        follows_[read.id(a[0])] = read.id(a[1]);
    }
    for (const Json& one : read.list(read.at(saved, "events"))) {
        const Json::Array& a = read.row(one, 5);
        script::NavEvent e{.arrived = read.flag(a[1]), .at = read.vector(a[2]), .reason = read.text(a[3]), .blocked_by = ids_from(read, a[4])};
        events_[read.id(a[0])].push_back(std::move(e));
    }
    if (!read.good) return unfit();
    if (!exact) {
        // Another scene or build: the mesh and the paths would not be theirs. Those under way set off again.
        follows_.clear();
        events_.clear();
        for (const navigation::Walker& w : walkers) {
            if (w.state != navigation::State::on_way || !world.alive(w.id)) continue;
            walkers_->go(w.id, w.goal);
        }
        for (const Json& one : read.list(read.at(saved, "follows"))) {
            const Json::Array& a = read.row(one, 2);
            follows_[read.id(a[0])] = read.id(a[1]);
        }
        return {};
    }
    for (const Json& one : read.list(read.at(saved, "tracks"))) {
        const Json::Array& a = read.row(one, 3);
        Track track;
        const Json::Array& anchor = read.row(a[2], 16);
        for (std::size_t i = 0; i < 16; ++i) track.anchor.m[i] = read.number(anchor[i]);
        track.still = static_cast<std::uint32_t>(read.whole(a[1], kLooseRest));
        const Slot slot = slot_from(read, a[0]);
        tracks_.emplace(slot, std::move(track));
    }
    if (!read.good) return unfit();
    // A mesh is built where the colliders are: an anchor is near its collider, or it is not taken.
    for (const physics::Solid& s : physics::solids(world, [this](std::string_view reference) { return collision_geometry(engine_, reference); }))
        if (const auto it = tracks_.find({s.entity, s.part}); it != tracks_.end())
            for (std::size_t i = 0; i < 16; ++i)
                if (!(std::abs(it->second.anchor.m[i] - s.transform.m[i]) <= 100)) {
                    it->second.anchor = s.transform;
                    break;
                }
    // The tracks' own pieces, so that the next tick finds them made. Only of those that were: one that is new since the run
    // last looked is its to find.
    std::map<Slot, Track> seen = tracks_;
    (void)gather(world, seen, false);
    for (auto& [id, track] : tracks_)
        if (const auto it = seen.find(id); it != seen.end()) track = it->second;
    const std::map<Slot, navigation::Piece> now = at_rest(world);
    for (const Json& one : read.list(read.at(saved, "meshes"), kMeshes)) {
        Key key{{read.number(read.at(one, "radius"), 100), read.number(read.at(one, "height"), 100), read.number(read.at(one, "step"), 100),
                 read.number(read.at(one, "slope"), 2)},
                read.text(read.at(one, "layer")), read.text(read.at(one, "mask"))};
        read.good = read.good && key.size == navigation::rounded(key.size) && !run_.contains(key);
        navigation::Mesh::Kept k;
        k.version = read.whole(read.at(one, "version"));
        k.due = read.whole(read.at(one, "due"));
        k.building = tiles_from(read, read.at(one, "building"));
        k.waiting = tiles_from(read, read.at(one, "waiting"));
        k.slots = slots_from(read, read.at(one, "slots"));
        k.applied = pieces_from(read, read.at(one, "applied"), now);
        k.seen = pieces_from(read, read.at(one, "seen"), now);
        if (const Json& launched = read.at(one, "launched"); !launched.is_null()) k.launched = pieces_from(read, launched, now);
        read.good = read.good && (k.launched ? k.due >= navigation::kDelay : k.building.empty());
        if (!read.good) return unfit();
        k.applied = limited(key, k.applied);
        k.seen = limited(key, k.seen);
        k.launched = limited(key, k.launched);
        auto mesh = std::make_unique<navigation::Mesh>(key.size, jobs_);
        mesh->restore(k);
        pieces_[key] = k.seen;
        run_.emplace(std::move(key), std::move(mesh));
    }
    if (!read.good) return unfit();
    walkers_->restore(walkers, [&](EntityId id) -> navigation::Mesh* {
        const auto* c = world.alive(id) ? world.get<scene::CharacterController>(id) : nullptr;
        const auto it = c ? run_.find(key_of(*c)) : run_.end();
        return it == run_.end() ? nullptr : it->second.get();
    });
    return {};
}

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
    const Json* turn = args.find("turn");
    goal.turn = static_cast<float>(turn ? *turn->as_number() : 540.0) * 0.017453292f;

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
    if (!path.found)
        if (auto outside = outside_walked_area(key_of(*character), goal.point)) reply.warnings.push_back(std::move(*outside));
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
    if (!found.found) {
        auto outside = outside_walked_area(key_of(size), ends[1]);
        if (!outside) outside = outside_walked_area(key_of(size), ends[0]);
        if (outside) reply.warnings.push_back(std::move(*outside));
    }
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
Json save_navigation(Engine::Impl& engine) { return engine.nav->save(*engine.sim.world); }
Result<void> load_navigation(Engine::Impl& engine, const Json& saved, bool exact) { return engine.nav->load(*engine.sim.world, saved, exact); }
std::vector<script::NavEvent> take_nav_events(Engine::Impl& engine, EntityId id) { return engine.nav->take(id); }

void register_nav_commands(Registry& registry) {
    using namespace shape;
    const auto three = [](std::string doc) { return array(number(""), std::move(doc), 3, 3); };
    const Shape who = object({{"entity", string("ID")}, {"path", string("")}});
    registry.add({.name = "nav.go", .game = true,
                  .doc = "Walk a CharacterController to a point, or after an entity, around walls, closed doors and other characters. "
                         "It goes on until it is there, nav.stop, or a sim.move of the entity with a horizontal velocity (standing still does not end it). Needs a run.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entity", string("ID or /path"), true}, {"to", three("A point on the ground; or follow")},
                                  {"follow", string("ID or /path to keep after. A new path at most every 10 ticks, once it has moved 0.5 m")},
                                  {"speed", number("m/s; default the CharacterController's", 0.01, 100)},
                                  {"arrive", number("m along the ground; default 0.25, following 1.2", 0.01, 100)},
                                  {"turn", number("Degrees/s at which its +z is turned to where it walks; default 540. 0: a script turns it", 0, 36000)}}),
                  .result = object({{"state", string("on_way")}, {"length", number("Of the path now, m")}, {"reaches", boolean("false: the goal is out of reach; it goes as near as it can")}}),
                  .permission = "sim.control", .handler = &go});
    registry.add({.name = "nav.stop", .game = true,
                  .doc = "Stop one that nav.go sent, or all.",
                  .kind = CommandKind::mutation,
                  .args = object({{"entity", string("ID or /path")}}),
                  .result = object({{"stopped", integer("")}}),
                  .permission = "sim.control", .handler = &stop});
    registry.add({.name = "nav.state", .game = true,
                  .doc = "Those that nav.go sent in this run: under way, arrived, or why not and what is in the way.",
                  .kind = CommandKind::query,
                  .args = object({{"entity", string("ID or /path")}}),
                  .result = object({{"agents", array(object({{"entity", string("ID")}, {"path", string("")}, {"state", string("on_way, arrived or no_path")},
                                                              {"target", three("On the ground")}, {"follow", who}, {"remaining_m", number("Along the path")},
                                                              {"reason", string("blocked, gap, no_ground_at_from, no_ground_at_to, stuck or target_gone")},
                                                              {"nearest", three("How far it got")}, {"blocked_by", array(who, "At most three, the nearest first")}}), "")},
                                    {"total", integer("")}}),
                  .handler = &state});
    registry.add({.name = "nav.path", .game = true,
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
