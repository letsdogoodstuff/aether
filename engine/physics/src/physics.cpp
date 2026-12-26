#include "aether/physics/physics.h"
#include "record.h"

#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorderImpl.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <format>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <set>

namespace aether::physics {
namespace {


constexpr float kGravity = 9.81f;
constexpr float kContactDistance = 0.02f;
// Of dynamic bodies: a car's wheel at motorway speed turns some 100 rad/s.
constexpr float kMostSpeed = 500, kMostSpin = 400;
constexpr std::uint32_t kMostBodies = 65536;
// Beyond this, positions turn into infinities and then into nothing.
bool finite(Vec3 v) { return std::abs(v.x) <= 1e6f && std::abs(v.y) <= 1e6f && std::abs(v.z) <= 1e6f; }

JPH::Vec3 jolt(Vec3 v) { return {v.x, v.y, v.z}; }
Vec3 ours(JPH::Vec3 v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
Quat ours(JPH::Quat q) { return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()}; }

// An object layer is whether the body ever moves (bit 0) and, above it, which combination of layer and mask it has.
struct Filtering {
    std::uint32_t layer = 1, mask = ~0u;  // one bit, and the bits it meets
    friend bool operator==(const Filtering&, const Filtering&) = default;
};
struct Combinations {
    std::vector<Filtering> all{Filtering{}};
    JPH::ObjectLayer object_layer(const Filtering& f, bool moving) {
        auto it = std::ranges::find(all, f);
        if (it == all.end() && all.size() < 32000) it = all.insert(all.end(), f);
        const auto index = it == all.end() ? 0 : it - all.begin();
        return static_cast<JPH::ObjectLayer>(index * 2 + (moving ? 1 : 0));
    }
    const Filtering& of(JPH::ObjectLayer layer) const { return all[static_cast<std::size_t>(layer) / 2]; }
};
bool moving_layer(JPH::ObjectLayer layer) { return (layer & 1) != 0; }

class BroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override { return JPH::BroadPhaseLayer(static_cast<JPH::uint8>(layer & 1)); }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer) const override { return ""; }
#endif
};
class AgainstBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::BroadPhaseLayer b) const override { return moving_layer(a) || b != JPH::BroadPhaseLayer(0); }
};
class AgainstLayer final : public JPH::ObjectLayerPairFilter {
public:
    explicit AgainstLayer(const Combinations& c) : combinations(c) {}
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        const Filtering &x = combinations.of(a), &y = combinations.of(b);
        return (moving_layer(a) || moving_layer(b)) && (x.mask & y.layer) != 0 && (y.mask & x.layer) != 0;
    }
    const Combinations& combinations;
};

void start_jolt() {
    static const struct Library {
        std::unique_ptr<JPH::Factory> factory;
        Library() {
            JPH::RegisterDefaultAllocator();
            factory = std::make_unique<JPH::Factory>();
            JPH::Factory::sInstance = factory.get();
            JPH::RegisterTypes();
        }
        ~Library() {
            JPH::UnregisterTypes();
            JPH::Factory::sInstance = nullptr;
        }
    } library;
}

// Position, rotation and scale of a world matrix. A sheared one, from a scaled and turned parent, is taken as near as can be.
struct Pose {
    Vec3 position{};
    JPH::Quat rotation = JPH::Quat::sIdentity();
    Vec3 scale{1, 1, 1};
};
Pose pose_of(const Mat4& m) {
    Pose out;
    out.position = {m.m[12], m.m[13], m.m[14]};
    JPH::Vec3 axis[3];
    for (std::size_t c = 0; c < 3; ++c) axis[c] = {m.m[c * 4], m.m[c * 4 + 1], m.m[c * 4 + 2]};
    float length[3];
    for (int c = 0; c < 3; ++c) {
        length[c] = axis[c].Length();
        axis[c] = length[c] > 1e-8f ? axis[c] / length[c] : JPH::Vec3(c == 0, c == 1, c == 2);
    }
    if (axis[0].Cross(axis[1]).Dot(axis[2]) < 0) {  // mirrored
        axis[0] = -axis[0];
        length[0] = -length[0];
    }
    out.scale = {length[0], length[1], length[2]};
    const JPH::Mat44 r(JPH::Vec4(axis[0], 0), JPH::Vec4(axis[1], 0), JPH::Vec4(axis[2], 0), JPH::Vec4(0, 0, 0, 1));
    out.rotation = r.GetQuaternion().Normalized();
    return out;
}
bool same_point(Vec3 a, Vec3 b) { return jolt(a).IsClose(jolt(b), 1e-8f); }
bool same_turn(JPH::Quat a, JPH::Quat b) { return std::abs(a.Dot(b)) > 1 - 1e-6f; }
bool same_place(const Pose& a, const Pose& b) { return same_point(a.position, b.position) && same_turn(a.rotation, b.rotation); }
// Scales come out of world matrices, where every turn rounds them anew.
bool same_scale(Vec3 a, Vec3 b) {
    const auto close = [](float x, float y) { return std::abs(x - y) <= 1e-4f * std::max({std::abs(x), std::abs(y), 1e-3f}); };
    return close(a.x, b.x) && close(a.y, b.y) && close(a.z, b.z);
}
// Whether a scaled parent above a turned child leaves the axes of the matrix at odd angles.
bool sheared(const Mat4& m) {
    const auto axis = [&](std::size_t c) { return JPH::Vec3(m.m[c * 4], m.m[c * 4 + 1], m.m[c * 4 + 2]).NormalizedOr(JPH::Vec3::sZero()); };
    const JPH::Vec3 x = axis(0), y = axis(1), z = axis(2);
    return std::abs(x.Dot(y)) > 1e-3f || std::abs(y.Dot(z)) > 1e-3f || std::abs(z.Dot(x)) > 1e-3f;
}

// One collider as it sits on its body.
struct Part {
    scene::Collider collider;
    Vec3 position{};  // in the body's space
    JPH::Quat rotation = JPH::Quat::sIdentity();
    Vec3 scale{1, 1, 1};
    std::shared_ptr<const Geometry> geometry;
};
bool same_shape(const Part& a, const Part& b) {
    const scene::Collider &x = a.collider, &y = b.collider;
    return x.shape == y.shape && x.size == y.size && x.radius == y.radius && x.height == y.height && x.offset == y.offset && a.geometry == b.geometry &&
           same_point(a.position, b.position) && same_turn(a.rotation, b.rotation) && same_scale(a.scale, b.scale);
}

enum class Kind : std::uint8_t { still, kinematic, dynamic, character };

// What a body is made of. While this stays equal the body stays; the rest is changed on the living body.
struct Recipe {
    Kind kind = Kind::still;
    std::vector<Part> parts;
    std::optional<scene::CharacterController> character;
    float mass = 0;
    bool continuous = false;
    Filtering filtering;
    // Changed without building anew.
    float friction = 0.5f, restitution = 0, gravity_scale = 1, linear_damping = 0, angular_damping = 0;
    bool sensor = false;
    EntityId bearer{};  // the character it hangs under, which therefore walks through it
    Pose pose;          // where the scene has it

    bool same_body(const Recipe& o) const {
        return kind == o.kind && character == o.character && mass == o.mass && continuous == o.continuous && filtering == o.filtering &&
               std::ranges::equal(parts, o.parts, same_shape);
    }
};

struct Entry {
    Recipe recipe;
    Pose seen;                  // still and kinematic: where the body was last put
    scene::Transform local;     // dynamic and character: what the scene had, or was given
    EntityId parent{};
    JPH::BodyID id;
    JPH::ShapeRefC shape;       // kept while the parts are the same
    JPH::Ref<JPH::CharacterVirtual> character;
    Vec3 wish{};
    Vec3 actual{};              // of a character: what it really did in the last step
    bool jump = false;
    bool present = false;       // during a sync
    bool failed = false;        // not tried again until the recipe changes
    bool touched = false;       // made or moved since contacts were last looked at
    std::vector<Part> shaped;   // the parts as `shape` was built from them, which may differ from the recipe's by less than matters
    bool rest = false;          // still, and nothing about it to read until something that bears on it changes
};

Result<JPH::ShapeRefC> shape_of(const Part& part, bool dynamic) {
    const scene::Collider& c = part.collider;
    const Vec3 s{std::abs(part.scale.x), std::abs(part.scale.y), std::abs(part.scale.z)};
    JPH::Ref<JPH::ShapeSettings> settings;
    if (c.shape == scene::ColliderShape::mesh && part.geometry)
        if (const auto& made = dynamic ? part.geometry->hull : part.geometry->cooked) {
            JPH::ShapeRefC shape(static_cast<const JPH::Shape*>(made.get()));
            if (!(part.scale == Vec3{1, 1, 1})) shape = new JPH::ScaledShape(shape, JPH::Vec3(part.scale.x, part.scale.y, part.scale.z));
            const Vec3 offset{c.offset.x * part.scale.x, c.offset.y * part.scale.y, c.offset.z * part.scale.z};
            if (offset.x != 0 || offset.y != 0 || offset.z != 0) shape = new JPH::RotatedTranslatedShape(jolt(offset), JPH::Quat::sIdentity(), shape);
            return shape;
        }
    switch (c.shape) {
        case scene::ColliderShape::box: {
            const JPH::Vec3 half(std::max(c.size.x * s.x / 2, 0.01f), std::max(c.size.y * s.y / 2, 0.01f), std::max(c.size.z * s.z / 2, 0.01f));
            settings = new JPH::BoxShapeSettings(half, std::min(0.05f, half.ReduceMin() / 2));
            break;
        }
        case scene::ColliderShape::sphere:
            settings = new JPH::SphereShapeSettings(std::max(c.radius * std::max({s.x, s.y, s.z}), 0.01f));
            break;
        case scene::ColliderShape::capsule: {
            const float radius = std::max(c.radius * std::max(s.x, s.z), 0.01f);
            settings = new JPH::CapsuleShapeSettings(std::max(c.height * s.y / 2 - radius, 0.001f), radius);
            break;
        }
        case scene::ColliderShape::mesh: {
            if (!part.geometry || part.geometry->indices.size() < 3) return fail(ErrorCode::not_found, "there is no mesh to collide with");
            const Geometry& g = *part.geometry;
            // The shape is built on the game thread: 1,000,000 triangles take 0.5 s resting and 2.2 s as a hull (M4).
            const std::size_t most = dynamic ? kMostMovingTriangles : kMostRestingTriangles;
            if (g.indices.size() / 3 > most)
                return fail(ErrorCode::limit_exceeded, std::format("a mesh collider {} may have {} triangles; this mesh has {}: use a box or a simpler mesh",
                                                                   dynamic ? "that moves" : "at rest", most, g.indices.size() / 3));
            const auto at = [&](std::size_t i) { return JPH::Float3{g.positions[i].x * part.scale.x, g.positions[i].y * part.scale.y, g.positions[i].z * part.scale.z}; };
            if (dynamic) {  // a moving mesh has no inside, so its hull is taken
                JPH::Array<JPH::Vec3> points;
                points.reserve(g.positions.size());
                for (std::size_t i = 0; i < g.positions.size(); ++i) points.push_back(JPH::Vec3(at(i)));
                settings = new JPH::ConvexHullShapeSettings(points);
            } else {
                JPH::VertexList vertices;
                vertices.reserve(g.positions.size());
                for (std::size_t i = 0; i < g.positions.size(); ++i) vertices.push_back(at(i));
                // Mirrored, the triangles would face inwards, and what falls on them would pass.
                const bool mirrored = part.scale.x * part.scale.y * part.scale.z < 0;
                JPH::IndexedTriangleList triangles;
                for (std::size_t i = 0; i + 2 < g.indices.size(); i += 3) {
                    if (std::max({g.indices[i], g.indices[i + 1], g.indices[i + 2]}) >= g.positions.size()) return fail(ErrorCode::invalid_value, "the mesh names vertices it does not have");
                    triangles.push_back(JPH::IndexedTriangle(g.indices[i], g.indices[i + (mirrored ? 2 : 1)], g.indices[i + (mirrored ? 1 : 2)], 0));
                }
                settings = new JPH::MeshShapeSettings(std::move(vertices), std::move(triangles));
            }
            break;
        }
    }
    auto made = settings->Create();
    if (made.HasError()) return fail(ErrorCode::invalid_value, std::string("the collider cannot be made: ") + made.GetError().c_str());
    JPH::ShapeRefC shape = made.Get();
    const Vec3 offset{c.offset.x * part.scale.x, c.offset.y * part.scale.y, c.offset.z * part.scale.z};
    if (offset.x != 0 || offset.y != 0 || offset.z != 0) shape = new JPH::RotatedTranslatedShape(jolt(offset), JPH::Quat::sIdentity(), shape);
    return shape;
}

// The parts as one shape.
Result<JPH::ShapeRefC> shape_of(const std::vector<Part>& parts, bool dynamic) {
    if (parts.empty()) return fail(ErrorCode::not_found, "a RigidBody needs a Collider, on itself or below it");
    const auto at_origin = [](const Part& p) { return same_point(p.position, {}) && same_turn(p.rotation, JPH::Quat::sIdentity()); };
    if (parts.size() == 1 && at_origin(parts.front())) return shape_of(parts.front(), dynamic);
    JPH::StaticCompoundShapeSettings compound;
    std::vector<JPH::ShapeRefC> held;
    for (const Part& p : parts) {
        auto one = shape_of(p, dynamic);
        if (!one) return one;
        held.push_back(*one);
        compound.AddShape(jolt(p.position), p.rotation, *one);
    }
    if (parts.size() == 1) return JPH::ShapeRefC(new JPH::RotatedTranslatedShape(jolt(parts.front().position), parts.front().rotation, held.front()));
    auto made = compound.Create();
    if (made.HasError()) return fail(ErrorCode::invalid_value, std::string("the colliders cannot be joined: ") + made.GetError().c_str());
    return JPH::ShapeRefC(made.Get());
}

using Pair = std::pair<EntityId, EntityId>;

// Hears what the step itself found, for what has come and gone again before it ended.
class Listener final : public JPH::ContactListener {
public:
    void OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold&, JPH::ContactSettings&) override {
        const EntityId x{a.GetUserData()}, y{b.GetUserData()};
        added.insert(std::minmax(x, y));
    }
    std::set<Pair> added;  // unordered pairs
};

}  // namespace

struct World::Impl {
    Impl(MeshSource m, std::vector<std::string> names) : meshes(std::move(m)), against_layer(combinations) {
        declared = !names.empty();
        layers_named = std::move(names);
        if (std::ranges::find(layers_named, "default") == layers_named.end()) layers_named.insert(layers_named.begin(), "default");
        if (layers_named.size() > 32) layers_named.resize(32);
        system.Init(kMostBodies, 0, 65536, 65536, layers, against_broadphase, against_layer);
        system.SetGravity({0, -kGravity, 0});
        system.SetContactListener(&listener);
    }

    MeshSource meshes;
    TerrainSource terrain;
    std::vector<EntityId> read_terrains;
    Combinations combinations;
    std::vector<std::string> layers_named;
    bool declared = false;  // by the project: then no other name is a layer
    BroadPhaseLayers layers;
    AgainstBroadPhase against_broadphase;
    AgainstLayer against_layer;
    Listener listener;
    JPH::TempAllocatorImplWithMallocFallback temp{32 * 1024 * 1024};
    JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
    JPH::PhysicsSystem system;
    std::map<EntityId, Entry> entries;  // in order, so that a run is the same every time
    std::map<EntityId, std::string> problems;
    std::map<Pair, Contact> touching;  // keyed (a, b) as in Contact
    std::vector<ContactEvent> events;
    std::vector<std::string> errors;
    std::uint32_t told_errors = 0;
    std::size_t built = 0;
    std::uint64_t synced = ~0ull;  // the scene's revision as last taken in

    // What a step goes through, so that what rests costs it nothing. Made anew when everything is read.
    std::vector<EntityId> read_walkers, read_movers, read_colliders;  // whose recipes are made again each time
    std::vector<std::pair<EntityId, Entry*>> live;                    // entries a step looks at, ascending
    std::set<EntityId> carriers;                                      // what rests, and everything above it
    std::map<EntityId, std::string> rest_problems;
    std::uint64_t lineage = 0;  // of the World all of the above is from; 0: read everything
    bool all_touched = false;   // everything was read since contacts were last looked at

    // Whether something changed since the last look that may bear on a body at rest, or on who has a body at all.
    bool bears_on_the_rest(const scene::World& scene) const {
        if (scene.lineage() != lineage) return true;
        const auto changes = scene.changes_since(synced);
        if (!changes) return true;
        const auto bit = [](scene::ComponentType type) { return 1u << static_cast<unsigned>(type); };
        const std::uint32_t makes = bit(scene::ComponentType::collider) | bit(scene::ComponentType::rigid_body) | bit(scene::ComponentType::character_controller) |
                                    bit(scene::ComponentType::terrain);
        return std::ranges::any_of(*changes, [&](const scene::Change& c) {
            if (c.structure || (c.components & makes)) return true;
            if ((c.components & bit(scene::ComponentType::transform)) && carriers.contains(c.id)) return true;
            if (!(c.components & bit(scene::ComponentType::mesh_renderer))) return false;
            const auto* collider = scene.get<scene::Collider>(c.id);
            return collider && collider->shape == scene::ColliderShape::mesh && collider->mesh.empty();
        });
    }

    JPH::BodyInterface& bodies() { return system.GetBodyInterface(); }

    // Body ids are handed out here and not by Jolt, so that a loaded game has the same ones and goes on handing out the same.
    // Jolt's record must be about these very bodies, or it is not handed to it.
    bool fits(std::string_view exact) const {
        JPH::BodyIDVector ids;
        system.GetBodies(ids);
        std::vector<RecordedBody> known;
        known.reserve(ids.size());
        for (const JPH::BodyID id : ids) {
            const JPH::BodyLockRead lock(system.GetBodyLockInterface(), id);
            known.push_back({id.GetIndexAndSequenceNumber(), lock.Succeeded() && lock.GetBody().GetMotionPropertiesUnchecked() != nullptr});
        }
        std::ranges::sort(known, {}, [](const RecordedBody& b) { return JPH::BodyID(b.id).GetIndex(); });
        const auto characters = std::ranges::count_if(entries, [](const auto& e) { return e.second.character != nullptr; });
        return well_formed(exact, known, static_cast<std::size_t>(characters), kGravity);
    }

    std::uint32_t next_index = 0;
    std::vector<std::pair<std::uint32_t, std::uint8_t>> freed;  // index, and the sequence number of its next body
    std::map<EntityId, std::uint32_t> wanted_ids;               // while loading
    std::map<EntityId, std::vector<Part>> wanted_shapes;        // likewise, their places only
    JPH::BodyID take_id(EntityId entity) {
        if (const auto it = wanted_ids.find(entity); it != wanted_ids.end()) return JPH::BodyID(it->second);
        if (!freed.empty()) {
            const auto [index, sequence] = freed.back();
            freed.pop_back();
            return JPH::BodyID(index, sequence);
        }
        return next_index < kMostBodies ? JPH::BodyID(next_index++, 1) : JPH::BodyID();
    }
    void give_back(JPH::BodyID id) {
        if (!id.IsInvalid()) freed.emplace_back(id.GetIndex(), static_cast<std::uint8_t>(id.GetSequenceNumber() % 255 + 1));
    }

    // The bit of a layer's name; 0 if there is no such layer.
    std::uint32_t bit_of(std::string_view name, bool create = true) {
        if (name.empty()) return 1u << index_of("default", create);
        const int at = index_of(name, create);
        return at < 0 ? 0u : 1u << at;
    }
    int index_of(std::string_view name, bool create = true) {
        const auto it = std::ranges::find(layers_named, name);
        if (it != layers_named.end()) return static_cast<int>(it - layers_named.begin());
        // Without a list of the project, a name is a layer as soon as somebody uses it.
        if (!create || declared || layers_named.size() >= 32) return -1;
        layers_named.emplace_back(name);
        return static_cast<int>(layers_named.size()) - 1;
    }
    // Names separated by spaces or commas; none: everything.
    std::uint32_t mask_of(std::string_view names, std::string& unknown, bool create = true) {
        std::uint32_t mask = 0;
        bool any = false;
        while (!names.empty()) {
            const std::size_t end = std::min(names.find_first_of(", "), names.size());
            const std::string_view one = names.substr(0, end);
            names.remove_prefix(std::min(end + 1, names.size()));
            if (one.empty()) continue;
            any = true;
            const std::uint32_t bit = bit_of(one, create);
            if (!bit) unknown = one;
            mask |= bit;
        }
        return any ? mask : ~0u;
    }
    Filtering filtering_of(EntityId id, std::string_view layer, std::string_view mask) {
        Filtering out;
        std::string unknown;
        out.layer = bit_of(layer);
        if (!out.layer) unknown = layer;
        out.mask = mask_of(mask, unknown);
        if (!unknown.empty()) problems[id] = "there is no layer named '" + unknown + "'";
        if (!out.layer) out.layer = bit_of("default");
        return out;
    }

    void drop(Entry& e) {
        if (e.character) {
            e.character = nullptr;  // takes its inner body with it
            give_back(e.id);
        } else if (!e.id.IsInvalid()) {
            // What rests on it has to notice.
            JPH::AABox box = bodies().GetTransformedShape(e.id).GetWorldSpaceBounds();
            box.ExpandBy(JPH::Vec3::sReplicate(0.1f));
            bodies().RemoveBody(e.id);
            bodies().DestroyBody(e.id);
            give_back(e.id);
            bodies().ActivateBodiesInAABox(box, {}, {});
        }
        e.id = JPH::BodyID();
    }

    Result<void> make(EntityId entity, Entry& e, const Pose& pose) {
        const Recipe& r = e.recipe;
        if (r.character) {
            const scene::CharacterController& c = *r.character;
            const float radius = std::max(c.radius, 0.05f);
            JPH::Ref<JPH::CharacterVirtualSettings> settings = new JPH::CharacterVirtualSettings();
            settings->mShape = new JPH::CapsuleShape(std::max(c.height / 2 - radius, 0.001f), radius);
            settings->mInnerBodyShape = settings->mShape;  // so that rays, sensors and crates find it
            settings->mInnerBodyLayer = combinations.object_layer(r.filtering, true);
            settings->mMaxSlopeAngle = c.max_slope;
            settings->mMaxStrength = c.push_force;
            settings->mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), c.height / 2 - radius);
            settings->mID = JPH::CharacterID(static_cast<std::uint32_t>(entity.value));  // not a count of the process
            settings->mInnerBodyIDOverride = take_id(entity);
            if (settings->mInnerBodyIDOverride.IsInvalid()) return fail(ErrorCode::limit_exceeded, "there are too many bodies");
            e.character = new JPH::CharacterVirtual(settings, jolt(pose.position), JPH::Quat::sIdentity(), entity.value, &system);
            e.id = e.character->GetInnerBodyID();
            if (e.id.IsInvalid()) {
                e.character = nullptr;
                return fail(ErrorCode::limit_exceeded, "there are too many bodies");
            }
            bodies().SetUserData(e.id, entity.value);
            return {};
        }
        const bool dynamic = r.kind == Kind::dynamic;
        if (!e.shape) {
            e.shaped = r.parts;
            if (const auto it = wanted_shapes.find(entity); it != wanted_shapes.end() && it->second.size() == e.shaped.size())
                for (std::size_t i = 0; i < e.shaped.size(); ++i) {
                    // Only what differs by less than matters is taken: a saved game makes no shape the scene does not.
                    const Part& w = it->second[i];
                    Part& p = e.shaped[i];
                    if (same_point(w.position, p.position) && same_turn(w.rotation, p.rotation) && same_scale(w.scale, p.scale))
                        p.position = w.position, p.rotation = w.rotation, p.scale = w.scale;
                }
            auto shape = shape_of(e.shaped, dynamic);
            if (!shape) return fail(std::move(shape.error()));
            e.shape = *shape;
        }
        const JPH::EMotionType motion = dynamic ? JPH::EMotionType::Dynamic : r.kind == Kind::kinematic ? JPH::EMotionType::Kinematic : JPH::EMotionType::Static;
        JPH::BodyCreationSettings settings(e.shape, jolt(pose.position), pose.rotation, motion, combinations.object_layer(r.filtering, r.kind != Kind::still));
        settings.mFriction = r.friction;
        settings.mRestitution = r.restitution;
        settings.mIsSensor = r.sensor;
        settings.mUserData = entity.value;
        if (r.kind == Kind::still) settings.mAllowDynamicOrKinematic = false;
        if (dynamic) {
            settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            settings.mMassPropertiesOverride.mMass = r.mass;
            settings.mGravityFactor = r.gravity_scale;
            settings.mLinearDamping = r.linear_damping;
            settings.mAngularDamping = r.angular_damping;
            settings.mMaxLinearVelocity = kMostSpeed;
            settings.mMaxAngularVelocity = kMostSpin;
            if (r.continuous) settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
        }
        const JPH::BodyID wanted = take_id(entity);
        if (wanted.IsInvalid() || !bodies().CreateBodyWithID(wanted, settings)) return fail(ErrorCode::limit_exceeded, "there are too many bodies");
        e.id = wanted;
        bodies().AddBody(e.id, r.kind == Kind::still ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
        return {};
    }

    // What can be changed on a living body.
    void adjust(Entry& e, const Recipe& now) {
        const Recipe& was = e.recipe;
        if (e.character || e.id.IsInvalid()) return;
        if (now.friction == was.friction && now.restitution == was.restitution && now.sensor == was.sensor && now.gravity_scale == was.gravity_scale &&
            now.linear_damping == was.linear_damping && now.angular_damping == was.angular_damping)
            return;
        bodies().SetFriction(e.id, now.friction);
        bodies().SetRestitution(e.id, now.restitution);
        {
            const JPH::BodyLockWrite lock(system.GetBodyLockInterface(), e.id);
            if (lock.Succeeded()) {
                JPH::Body& body = lock.GetBody();
                body.SetIsSensor(now.sensor);
                if (body.IsDynamic()) {
                    body.GetMotionProperties()->SetGravityFactor(now.gravity_scale);
                    body.GetMotionProperties()->SetLinearDamping(now.linear_damping);
                    body.GetMotionProperties()->SetAngularDamping(now.angular_damping);
                }
            }
        }
        if (now.kind != Kind::still) bodies().ActivateBody(e.id);
        // What sleeps on it has to notice, as in drop().
        JPH::AABox box = bodies().GetTransformedShape(e.id).GetWorldSpaceBounds();
        box.ExpandBy(JPH::Vec3::sReplicate(0.1f));
        bodies().ActivateBodiesInAABox(box, {}, {});
        e.touched = true;
    }

    // The nearest entity above with a RigidBody or a CharacterController.
    static EntityId mover_above(const scene::World& scene, EntityId id) {
        for (EntityId at = scene.parent(id); at.value != 0; at = scene.parent(at))
            if (scene.get<scene::RigidBody>(at) || scene.get<scene::CharacterController>(at)) return at;
        return {};
    }

    Part part_of(const scene::World& scene, EntityId id, const Pose& body, const Pose& at) {
        Part out{.collider = *scene.get<scene::Collider>(id)};
        const JPH::Quat back = body.rotation.Conjugated();
        out.position = ours(back * (jolt(at.position) - jolt(body.position)));
        out.rotation = (back * at.rotation).Normalized();
        out.scale = at.scale;
        if (out.collider.shape == scene::ColliderShape::mesh) {
            std::string reference = out.collider.mesh;
            if (reference.empty())
                if (const auto* renderer = scene.get<scene::MeshRenderer>(id)) reference = renderer->mesh;
            if (meshes && !reference.empty()) out.geometry = meshes(reference);
        }
        return out;
    }

    using Wanted = std::vector<std::pair<EntityId, Recipe>>;  // in the order of the entities
    static Recipe* find(Wanted& in, EntityId id) {
        const auto it = std::ranges::lower_bound(in, id, {}, &Wanted::value_type::first);
        return it != in.end() && it->first == id ? &it->second : nullptr;
    }

    // Which of these entities have bodies, and what each is made of. `movers` and `walkers` are those with a RigidBody and
    // with a CharacterController, `colliders` those with a Collider, or all of these that may have changed.
    Wanted recipes(const scene::World& scene, const std::vector<EntityId>& movers, const std::vector<EntityId>& walkers,
                   const std::vector<EntityId>& colliders) {
        Wanted out;
        out.reserve(movers.size() + walkers.size() + colliders.size());
        const auto by_entity = [](const auto& a, const auto& b) { return a.first < b.first; };
        const auto pose = [&](EntityId id) { return pose_of(*scene.world_transform(id)); };
        const auto material = [&](EntityId id, Recipe& r, const scene::Collider& c) {
            r.friction = c.friction;
            r.restitution = c.restitution;
            r.sensor = c.sensor;
            r.filtering = filtering_of(id, c.layer, c.mask);
        };
        for (const EntityId id : walkers) {
            Recipe& r = out.emplace_back(id, Recipe{}).second;
            r.kind = Kind::character;
            r.character = *scene.get<scene::CharacterController>(id);
            r.filtering = filtering_of(id, r.character->layer, r.character->mask);
            r.pose = pose(id);
        }
        for (const EntityId id : movers) {
            if (scene.get<scene::CharacterController>(id)) continue;
            const scene::RigidBody& body = *scene.get<scene::RigidBody>(id);
            Recipe& r = out.emplace_back(id, Recipe{}).second;
            r.kind = body.kinematic ? Kind::kinematic : Kind::dynamic;
            r.mass = body.mass;
            r.continuous = body.continuous;
            r.gravity_scale = body.gravity_scale;
            r.linear_damping = body.linear_damping;
            r.angular_damping = body.angular_damping;
            r.pose = pose(id);
            if (const auto* c = scene.get<scene::Collider>(id)) {
                material(id, r, *c);
                r.parts.push_back(part_of(scene, id, r.pose, r.pose));
            }
        }
        std::ranges::sort(out, by_entity);
        const std::size_t with_movers = out.size();
        Wanted rest;
        rest.reserve(colliders.size());
        for (const EntityId id : colliders) {
            if (with_movers && find(out, id)) continue;
            const scene::Collider& c = *scene.get<scene::Collider>(id);
            const EntityId above = with_movers ? mover_above(scene, id) : EntityId{};
            Recipe* owner = above.value != 0 ? find(out, above) : nullptr;
            // A solid collider below a moving body is part of its shape; a sensor is a body of its own that goes along.
            if (!c.sensor && owner && owner->kind != Kind::character && !owner->sensor) {
                if (owner->parts.empty()) material(above, *owner, c);
                owner->parts.push_back(part_of(scene, id, owner->pose, pose(id)));
                continue;
            }
            Recipe& r = rest.emplace_back(id, Recipe{}).second;
            r.kind = above.value != 0 ? Kind::kinematic : Kind::still;
            material(id, r, c);
            r.pose = pose(id);
            r.parts.push_back(part_of(scene, id, r.pose, r.pose));
        }
        std::ranges::move(rest, std::back_inserter(out));
        std::ranges::sort(out, by_entity);
        // A terrain is one still body of its pieces. One that has a Collider or a body of its own is left to those.
        Wanted grounds;
        for (const EntityId id : read_terrains) {
            const scene::Terrain& t = *scene.get<scene::Terrain>(id);
            if (!t.collide || !terrain || find(out, id)) continue;
            Recipe r;
            r.pose = pose(id);
            r.pose.rotation = JPH::Quat::sIdentity();
            r.pose.scale = {1, 1, 1};
            const scene::Collider as{.shape = scene::ColliderShape::mesh, .layer = t.layer};
            material(id, r, as);
            for (TerrainShape& piece : terrain(scene, id)) r.parts.push_back(Part{.collider = as, .geometry = std::move(piece.geometry)});
            if (!r.parts.empty()) grounds.emplace_back(id, std::move(r));
        }
        if (!grounds.empty()) {
            std::ranges::move(grounds, std::back_inserter(out));
            std::ranges::sort(out, by_entity);
        }
        std::erase_if(out, [](const Wanted::value_type& one) {
            return std::ranges::any_of(one.second.parts, [](const Part& p) { return p.geometry && p.geometry->pending; });
        });
        if (!walkers.empty())
            for (auto& [id, r] : out)
                for (EntityId at = scene.parent(id); at.value != 0; at = scene.parent(at))
                    if (scene.get<scene::CharacterController>(at)) {
                        r.bearer = at;
                        break;
                    }
        return out;
    }

    // `dt` 0: a look at the scene between steps. It must not change what the next step does, so kinematic bodies, which
    // have to travel to where they are put, are left for the step.
    void sync(const scene::World& scene, float dt) {
        const bool everything = bears_on_the_rest(scene);
        if (everything) {
            read_movers = scene.query(std::array{scene::ComponentType::rigid_body});
            read_walkers = scene.query(std::array{scene::ComponentType::character_controller});
            read_colliders = scene.query(std::array{scene::ComponentType::collider});
            read_terrains = scene.query(std::array{scene::ComponentType::terrain});
            problems.clear();
        } else {
            problems = rest_problems;
        }
        Wanted wanted = recipes(scene, read_movers, read_walkers, read_colliders);
        for (auto it = entries.begin(); everything && it != entries.end();) {
            if (find(wanted, it->first)) {
                ++it;
            } else {
                drop(it->second);
                it = entries.erase(it);
            }
        }
        for (auto& [id, recipe] : wanted) {
            const Pose pose = recipe.pose;
            const auto* transform = scene.get<scene::Transform>(id);
            const scene::Transform local = transform ? *transform : scene::Transform{};
            const EntityId parent = scene.parent(id);
            Entry& e = entries[id];
            // Under an unevenly scaled parent the scale of a turning body changes with every turn; it keeps the one it has.
            if (recipe.kind == Kind::dynamic && !e.id.IsInvalid() && recipe.parts.size() == e.recipe.parts.size() && parent.value != 0 &&
                parent == e.parent && local.scale == e.local.scale && sheared(*scene.world_transform(id)))
                for (std::size_t i = 0; i < recipe.parts.size(); ++i) recipe.parts[i].scale = e.recipe.parts[i].scale;
            const bool new_parts = !std::ranges::equal(e.recipe.parts, recipe.parts, same_shape) || e.recipe.kind != recipe.kind;
            const bool fresh = !e.recipe.same_body(recipe) || (e.id.IsInvalid() && !e.failed);
            if (fresh) {
                JPH::Vec3 linear = JPH::Vec3::sZero(), angular = JPH::Vec3::sZero();
                const bool keeps = !e.id.IsInvalid() && !e.character;
                Pose place = pose;
                if (keeps && recipe.kind == Kind::dynamic && parent == e.parent && same_point(local.position, e.local.position) && same_turn(jolt_quat(local.rotation), jolt_quat(e.local.rotation))) {
                    // Only its make changed: it stays where physics has it.
                    JPH::Vec3 position;
                    bodies().GetPositionAndRotation(e.id, position, place.rotation);
                    place.position = ours(position);
                }
                if (keeps) bodies().GetLinearAndAngularVelocity(e.id, linear, angular);
                const bool walked = e.character != nullptr;
                const JPH::Vec3 pace = walked ? e.character->GetLinearVelocity() : JPH::Vec3::sZero();
                drop(e);
                if (new_parts) e.shape = nullptr;
                e.recipe = std::move(recipe);
                e.seen = place;
                e.local = local;
                e.parent = parent;
                e.failed = false;
                e.touched = true;
                ++built;
                if (auto made = make(id, e, place); !made) {
                    e.failed = true;
                    failures[id] = made.error().front().message;
                } else {
                    failures.erase(id);
                    if (keeps && e.recipe.kind == Kind::dynamic) bodies().SetLinearAndAngularVelocity(e.id, linear, angular);
                    if (walked && e.character) e.character->SetLinearVelocity(pace);
                }
                continue;
            }
            adjust(e, recipe);
            e.recipe = std::move(recipe);
            if (e.id.IsInvalid()) continue;
            if (e.recipe.kind == Kind::dynamic || e.character) {
                // Teleported only if its own Transform was changed; a parent that moves leaves it where it is.
                const bool moved = parent != e.parent || !same_point(local.position, e.local.position) ||
                                   (!e.character && !same_turn(jolt_quat(local.rotation), jolt_quat(e.local.rotation)));
                if (!moved) continue;
                e.local = local;
                e.parent = parent;
                e.touched = true;
                if (e.character) {
                    e.character->SetPosition(jolt(pose.position));
                    e.character->SetLinearVelocity(JPH::Vec3::sZero());
                    bodies().SetPosition(e.id, jolt(pose.position), JPH::EActivation::Activate);
                } else {
                    place_body(e, pose);
                    bodies().SetLinearAndAngularVelocity(e.id, JPH::Vec3::sZero(), JPH::Vec3::sZero());
                }
            } else if (e.recipe.kind == Kind::kinematic) {
                if (dt <= 0) continue;
                if (!same_place(pose, e.seen)) e.touched = true;
                // Also when it has not moved: that stops what the last step left it with.
                bodies().MoveKinematic(e.id, jolt(pose.position), pose.rotation, dt);
                e.seen = pose;
            } else if (!same_place(pose, e.seen)) {
                // Compared with where the body is, not with the last look, so that the slowest creep arrives too.
                place_body(e, pose);
                e.seen = pose;
                e.touched = true;
            }
        }
        if (everything) {
            put_to_rest(scene);
            lineage = scene.lineage();
            all_touched = true;
        }
        std::erase_if(failures, [&](const auto& f) { return !entries.contains(f.first); });
        for (const auto& [id, why] : failures) problems[id] = why;
        synced = scene.revision();
    }

    // After everything was read: what is still and has all its triangles rests until something bears on it.
    void put_to_rest(const scene::World& scene) {
        live.clear();
        carriers.clear();
        rest_problems.clear();
        for (auto& [id, e] : entries) {
            e.rest = e.recipe.kind == Kind::still && std::ranges::all_of(e.recipe.parts, [](const Part& p) {
                return p.collider.shape != scene::ColliderShape::mesh || p.geometry;
            });
            if (!e.rest || e.recipe.sensor) live.emplace_back(id, &e);
            if (!e.rest) continue;
            for (EntityId at = id; at.value != 0 && carriers.insert(at).second; at = scene.parent(at)) {}
            if (const auto it = problems.find(id); it != problems.end()) rest_problems.insert(*it);
        }
        const auto resting = [&](EntityId id) {
            const auto it = entries.find(id);
            return it != entries.end() && it->second.rest;
        };
        std::erase_if(read_colliders, resting);
        std::erase_if(read_terrains, resting);
    }

    static JPH::Quat jolt_quat(Quat q) { return JPH::Quat(q.x, q.y, q.z, q.w).Normalized(); }

    void place_body(Entry& e, const Pose& pose) {
        JPH::AABox before = bodies().GetTransformedShape(e.id).GetWorldSpaceBounds();
        bodies().SetPositionAndRotation(e.id, jolt(pose.position), pose.rotation,
                                        e.recipe.kind == Kind::still ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
        before.ExpandBy(JPH::Vec3::sReplicate(0.1f));
        bodies().ActivateBodiesInAABox(before, {}, {});
    }

    void walk(EntityId self, Entry& e, float dt) {
        JPH::CharacterVirtual& c = *e.character;
        const scene::CharacterController& rules = *e.recipe.character;
        c.UpdateGroundVelocity();
        JPH::Vec3 wish(e.wish.x, 0, e.wish.z);
        if (const float length = wish.Length(); length > rules.speed && length > 0) wish *= rules.speed / length;
        const bool standing = c.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround &&
                              c.GetLinearVelocity().GetY() - c.GetGroundVelocity().GetY() < 0.1f;
        JPH::Vec3 velocity = standing ? c.GetGroundVelocity() : JPH::Vec3(0, c.GetLinearVelocity().GetY(), 0);
        if (standing && e.jump) velocity += JPH::Vec3(0, rules.jump_speed, 0);
        e.jump = false;
        velocity += wish + JPH::Vec3(0, -kGravity * dt, 0);
        c.SetLinearVelocity(velocity);
        JPH::CharacterVirtual::ExtendedUpdateSettings update;
        update.mWalkStairsStepUp = {0, rules.step_height, 0};
        update.mStickToFloorStepDown = {0, -rules.step_height, 0};
        // What the character carries does not stop it.
        class Filter final : public JPH::BodyFilter {
        public:
            Filter(const Impl& i, EntityId who) : impl(i), self(who) {}
            bool ShouldCollideLocked(const JPH::Body& body) const override {
                const auto it = impl.entries.find(EntityId{body.GetUserData()});
                return it == impl.entries.end() || it->second.recipe.bearer != self;
            }
            const Impl& impl;
            EntityId self;
        } filter(*this, self);
        const JPH::ObjectLayer layer = combinations.object_layer(e.recipe.filtering, true);
        const JPH::Vec3 from = c.GetPosition();
        c.ExtendedUpdate(dt, {0, -kGravity, 0}, update, system.GetDefaultBroadPhaseLayerFilter(layer), system.GetDefaultLayerFilter(layer), filter, {}, temp);
        JPH::Vec3 did = (c.GetPosition() - from) / dt;
        // A head against a ceiling ends the way up.
        if (const JPH::Vec3 wanted = c.GetLinearVelocity(); wanted.GetY() > 0 && did.GetY() < wanted.GetY() - 0.5f)
            c.SetLinearVelocity({wanted.GetX(), std::max(did.GetY(), 0.0f), wanted.GetZ()});
        if (did.LengthSq() < 1e-4f) did = JPH::Vec3::sZero();
        e.actual = ours(did);
    }

    static bool moves(const Entry& e) { return e.recipe.kind == Kind::dynamic || e.recipe.kind == Kind::character; }

    // What touches the body of `id` now, keyed as in Contact.
    void find_contacts(EntityId id, const Entry& e, std::map<Pair, Contact>& found) const {
        if (e.id.IsInvalid()) return;
        const JPH::BodyInterface& interface = system.GetBodyInterface();
        const bool sensor = e.recipe.sensor;
        const JPH::TransformedShape shape = interface.GetTransformedShape(e.id);
        JPH::CollideShapeSettings settings;
        settings.mMaxSeparationDistance = kContactDistance;
        JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
        const JPH::IgnoreSingleBodyFilter others(e.id);
        system.GetNarrowPhaseQuery().CollideShape(shape.mShape, shape.GetShapeScale(), shape.GetCenterOfMassTransform(), settings,
                                                  JPH::RVec3::sZero(), hits, {}, {}, others);
        // The order of the hits depends on how the broad phase came to be, which a loaded game does not share. The deepest
        // of a pair speaks for it.
        std::ranges::sort(hits.mHits, [](const JPH::CollideShapeResult& a, const JPH::CollideShapeResult& b) {
            if (a.mPenetrationDepth != b.mPenetrationDepth) return a.mPenetrationDepth > b.mPenetrationDepth;
            if (a.mBodyID2 != b.mBodyID2) return a.mBodyID2 < b.mBodyID2;
            if (a.mSubShapeID1.GetValue() != b.mSubShapeID1.GetValue()) return a.mSubShapeID1.GetValue() < b.mSubShapeID1.GetValue();
            return a.mSubShapeID2.GetValue() < b.mSubShapeID2.GetValue();
        });
        for (const JPH::CollideShapeResult& hit : hits.mHits) {
            const EntityId other{interface.GetUserData(hit.mBodyID2)};
            const auto theirs = entries.find(other);
            if (theirs == entries.end()) continue;
            const bool other_sensor = theirs->second.recipe.sensor;
            const bool a_moves = moves(e) || e.recipe.kind == Kind::kinematic, b_moves = moves(theirs->second) || theirs->second.recipe.kind == Kind::kinematic;
            // Scenery against scenery is not news, also not to a sensor; nor is what layers keep apart.
            if (!a_moves && !b_moves) continue;
            const Filtering &x = e.recipe.filtering, &y = theirs->second.recipe.filtering;
            if ((x.mask & y.layer) == 0 || (y.mask & x.layer) == 0) continue;
            const bool first = sensor != other_sensor ? sensor : moves(e) != moves(theirs->second) ? moves(e) : id < other;
            // The penetration axis points from the first body into the second.
            const JPH::Vec3 into = hit.mPenetrationAxis.NormalizedOr(-JPH::Vec3::sAxisY());
            const Contact contact = first ? Contact{id, other, ours(hit.mContactPointOn2), ours(-into), sensor || other_sensor}
                                          : Contact{other, id, ours(hit.mContactPointOn1), ours(into), sensor || other_sensor};
            found.try_emplace({contact.a, contact.b}, contact);
        }
    }

    // A body fast enough to be on the far side of a thin sensor at the end of a step: what it passed on the way.
    void passed_sensors(const Entry& e, JPH::Vec3 from) {
        const JPH::TransformedShape shape = bodies().GetTransformedShape(e.id);
        const JPH::Vec3 to = e.character ? e.character->GetPosition() : bodies().GetPosition(e.id);
        const JPH::Vec3 way = to - from;
        if (way.LengthSq() < 0.05f * 0.05f) return;
        class Sensors final : public JPH::BodyFilter {
        public:
            bool ShouldCollideLocked(const JPH::Body& body) const override { return body.IsSensor(); }
        } sensors;
        const JPH::RMat44 start = shape.GetCenterOfMassTransform().PostTranslated(-way);
        const JPH::RShapeCast cast(shape.mShape, shape.GetShapeScale(), start, way);
        JPH::AllHitCollisionCollector<JPH::CastShapeCollector> hits;
        system.GetNarrowPhaseQuery().CastShape(cast, {}, JPH::RVec3::sZero(), hits, {}, {}, sensors);
        for (const JPH::ShapeCastResult& hit : hits.mHits) {
            const EntityId self{bodies().GetUserData(e.id)}, other{bodies().GetUserData(hit.mBodyID2)};
            const auto theirs = entries.find(other);
            if (self == other || theirs == entries.end()) continue;
            const Filtering &x = e.recipe.filtering, &y = theirs->second.recipe.filtering;
            if ((x.mask & y.layer) != 0 && (y.mask & x.layer) != 0) listener.added.insert(std::minmax(self, other));
        }
    }

    // Looks again at what has been at work in this tick; what sleeps or stands still has the contacts it had.
    void follow_contacts() {
        std::set<EntityId> looked;
        std::map<Pair, Contact> now;
        const auto look = [&](EntityId id, Entry& e) {
            const bool busy = e.touched || e.character || e.recipe.sensor || (!e.id.IsInvalid() && e.recipe.kind != Kind::still && bodies().IsActive(e.id));
            e.touched = false;
            if (!busy) return;
            looked.insert(id);
            find_contacts(id, e, now);
        };
        // Only reading everything touches what rests.
        if (std::exchange(all_touched, false))
            for (auto& [id, e] : entries) look(id, e);
        else
            for (const auto& [id, e] : live) look(id, *e);
        for (const auto& [pair, contact] : touching)
            if (!looked.contains(pair.first) && !looked.contains(pair.second) && entries.contains(pair.first) && entries.contains(pair.second)) now.try_emplace(pair, contact);

        events.clear();
        for (const auto& [pair, c] : touching)
            if (!now.contains(pair)) events.push_back({c.a, c.b, false, c.sensor});
        for (const auto& [pair, c] : now)
            if (!touching.contains(pair)) events.push_back({c.a, c.b, true, c.sensor});
        // Came and went within the step: it began and ended.
        for (const auto& [x, y] : listener.added) {
            if (now.contains({x, y}) || now.contains({y, x}) || touching.contains({x, y}) || touching.contains({y, x})) continue;
            const auto a = entries.find(x), b = entries.find(y);
            if (a == entries.end() || b == entries.end()) continue;
            const bool sensor = a->second.recipe.sensor || b->second.recipe.sensor;
            const bool first = a->second.recipe.sensor != b->second.recipe.sensor ? a->second.recipe.sensor : moves(a->second) != moves(b->second) ? moves(a->second) : true;
            events.push_back({first ? x : y, first ? y : x, true, sensor});
            events.push_back({first ? x : y, first ? y : x, false, sensor});
        }
        listener.added.clear();
        touching = std::move(now);
    }

    std::map<EntityId, std::string> failures;  // bodies that could not be made
};

World::World(MeshSource meshes, std::vector<std::string> layers) {
    start_jolt();
    impl_ = std::make_unique<Impl>(std::move(meshes), std::move(layers));
}
World::~World() {
    for (auto& [id, e] : impl_->entries) impl_->drop(e);
}

void World::meshes_changed() { impl_->lineage = 0; }
void World::set_terrain(TerrainSource terrain) {
    impl_->terrain = std::move(terrain);
    impl_->lineage = 0;
}

void cook(Geometry& geometry, bool hull) {
    start_jolt();
    if (geometry.indices.size() < 3) return;
    const auto made = shape_of(Part{.collider = {.shape = scene::ColliderShape::mesh}, .geometry = std::shared_ptr<const Geometry>(std::shared_ptr<const Geometry>(), &geometry)}, hull);
    if (!made) return;  // whoever takes it as a collider is told why
    (hull ? geometry.hull : geometry.cooked) = std::shared_ptr<const void>(made->GetPtr(), [held = *made](const void*) {});
}

namespace {

Json numbers(std::initializer_list<float> values) {
    Json out = Json::make_array();
    for (const float v : values) out.push(v);
    return out;
}
Json of(Vec3 v) { return numbers({v.x, v.y, v.z}); }
Json of(Quat q) { return numbers({q.x, q.y, q.z, q.w}); }
Json of(JPH::Quat q) { return numbers({q.GetX(), q.GetY(), q.GetZ(), q.GetW()}); }

// Reads a saved record, remembering whether anything in it was not as written.
struct Reader {
    bool good = true;
    const Json& at(const Json& object, std::string_view key) {
        static const Json kNothing;
        const Json* found = object.find(key);
        if (!found) good = false;
        return found ? *found : kNothing;
    }
    std::uint64_t whole(const Json& v, std::uint64_t most = std::numeric_limits<std::uint64_t>::max()) {
        const auto n = v.as_uint();
        if (!n || *n > most) good = false;
        return good ? *n : 0;
    }
    bool flag(const Json& v) {
        if (!v.as_bool()) good = false;
        return v.as_bool().value_or(false);
    }
    template <std::size_t N>
    std::array<float, N> floats(const Json& v) {
        std::array<float, N> out{};
        const Json::Array* a = v.as_array();
        if (!a || a->size() != N) good = false;
        for (std::size_t i = 0; good && i < N; ++i) {
            const auto n = (*a)[i].as_number();
            if (!n || !(std::abs(*n) <= 1e9)) good = false;  // nothing of a body is beyond this, and Jolt squares them
            else out[i] = static_cast<float>(*n);
        }
        return out;
    }
    Vec3 vector(const Json& v) {
        const auto f = floats<3>(v);
        return {f[0], f[1], f[2]};
    }
    const Json::Array& list(const Json& v) {
        static const Json::Array kNone;
        if (!v.as_array()) good = false;
        return v.as_array() ? *v.as_array() : kNone;
    }
};

}  // namespace

State World::save() const {
    StateCopy copy = copy_state();
    return {.bodies = copy.bodies(), .exact = std::move(copy.exact)};
}

namespace {

// What of a body goes into a saved game, as it was when it was copied.
struct SavedBody {
    std::uint64_t entity = 0;
    std::optional<std::uint64_t> body;
    bool rest = false, touched = false, jump = false, moving = false;
    Pose seen;
    scene::Transform local;
    std::uint64_t parent = 0;
    struct Placed {  // of a Part, what is written of it
        Vec3 position;
        JPH::Quat rotation;
        Vec3 scale;
    };
    std::vector<Placed> shaped;
    Vec3 wish{}, actual{}, velocity{}, angular{};
};
struct SavedBodies {
    std::vector<SavedBody> entries;
    std::uint64_t next = 0;
    std::vector<std::pair<std::uint32_t, std::uint8_t>> freed;
    std::vector<std::pair<Pair, Contact>> touching;
    std::vector<ContactEvent> events;
    std::vector<std::string> layers;
    bool all_touched = false;
};

Json written(const SavedBodies& s) {
    Json entries = Json::make_array();
    for (const SavedBody& e : s.entries) {
        Json one(Json::Object{{"id", e.entity}, {"body", e.body ? Json(*e.body) : Json()}});
        if (!e.rest) {
            const scene::Transform& l = e.local;
            one.set("seen", Json(Json::Array{of(e.seen.position), of(e.seen.rotation), of(e.seen.scale)}));
            one.set("local", Json(Json::Array{of(l.position), of(l.rotation), of(l.scale)})).set("parent", e.parent);
            Json parts = Json::make_array();
            for (const SavedBody::Placed& p : e.shaped) parts.push(Json(Json::Array{of(p.position), of(p.rotation), of(p.scale)}));
            one.set("shape", std::move(parts));
            one.set("wish", of(e.wish)).set("actual", of(e.actual)).set("jump", e.jump).set("touched", e.touched);
            if (e.moving) one.set("velocity", of(e.velocity)).set("angular", of(e.angular));
        } else if (e.touched) {
            one.set("touched", true);
        }
        entries.push(std::move(one));
    }
    Json freed = Json::make_array(), touching = Json::make_array(), events = Json::make_array(), layers = Json::make_array();
    for (const auto& [index, sequence] : s.freed) freed.push(Json(Json::Array{std::uint64_t{index}, std::uint64_t{sequence}}));
    for (const auto& [pair, c] : s.touching)
        touching.push(Json(Json::Array{pair.first.value, pair.second.value, c.a.value, c.b.value, of(c.point), of(c.normal), c.sensor}));
    for (const ContactEvent& e : s.events) events.push(Json(Json::Array{e.a.value, e.b.value, e.begin, e.sensor}));
    for (const std::string& name : s.layers) layers.push(name);
    Json out(Json::Object{{"entries", std::move(entries)}, {"next", s.next}, {"freed", std::move(freed)},
                                   {"touching", std::move(touching)}, {"events", std::move(events)}, {"layers", std::move(layers)}});
    if (s.all_touched) out.set("all_touched", true);  // by a look since the last step
    return out;
}

}  // namespace

StateCopy World::copy_state() const {
    Impl& s = *impl_;
    StateCopy out;
    // A body that went since the last step is still in Jolt's list of contacts. The next step throws those away.
    class Living final : public JPH::StateRecorderFilter {
    public:
        explicit Living(const JPH::PhysicsSystem& s) : bodies(s.GetBodyLockInterface()) {}
        bool ShouldSaveContact(const JPH::BodyID& a, const JPH::BodyID& b) const override { return bodies.TryGetBody(a) != nullptr && bodies.TryGetBody(b) != nullptr; }
        const JPH::BodyLockInterface& bodies;
    } living(s.system);
    JPH::StateRecorderImpl record;
    s.system.SaveState(record, JPH::EStateRecorderState::All, &living);
    auto copy = std::make_shared<SavedBodies>();
    copy->entries.reserve(s.entries.size());
    for (const auto& [id, e] : s.entries) {
        if (e.character) e.character->SaveState(record);
        SavedBody one{.entity = id.value, .rest = e.rest, .touched = e.touched};
        if (!e.id.IsInvalid()) one.body = e.id.GetIndexAndSequenceNumber();
        if (!e.rest) {
            one.jump = e.jump;
            one.seen = e.seen, one.local = e.local, one.parent = e.parent.value, one.wish = e.wish, one.actual = e.actual;
            one.shaped.reserve(e.shaped.size());
            for (const Part& p : e.shaped) one.shaped.push_back({p.position, p.rotation, p.scale});
            if (!e.id.IsInvalid() && Impl::moves(e)) {
                one.moving = true;
                one.velocity = e.character ? ours(e.character->GetLinearVelocity()) : ours(s.bodies().GetLinearVelocity(e.id));
                one.angular = ours(s.bodies().GetAngularVelocity(e.id));
            }
        }
        copy->entries.push_back(std::move(one));
    }
    copy->next = s.next_index;
    copy->freed = s.freed;
    copy->touching.assign(s.touching.begin(), s.touching.end());
    copy->events = s.events;
    copy->layers = s.layers_named;
    copy->all_touched = s.all_touched;
    out.bodies = [copy] { return written(*copy); };
    out.exact = record.GetData();
    return out;
}

Result<void> World::holds(const State& saved) const {
    if (impl_->fits(saved.exact)) return {};
    const auto most = [](Vec3 v) { return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}); };
    EntityId worst{};
    float far = 0;
    for (const auto& [id, e] : impl_->entries)
        if (const float out = most(e.seen.position); !(out <= far)) worst = id, far = out;
    return fail(ErrorCode::invalid_value, std::format("a body is too far out or too fast for a saved game; the farthest is {}, {:.3g} m from the middle of the world", to_string(worst), far), "physics");
}

Result<void> World::load(const scene::World& scene, const Json& bodies, std::string_view exact) {
    Impl& s = *impl_;
    const auto unfit = [](std::string_view why) { return fail(ErrorCode::invalid_value, "the saved bodies do not fit: " + std::string(why), "physics"); };
    Reader read;
    // Layers get their bits in the order they were first named.
    const Json::Array& layers = read.list(read.at(bodies, "layers"));
    if (!s.declared && layers.size() <= 32) {
        s.layers_named.clear();
        for (const Json& name : layers)
            if (name.as_string()) s.layers_named.push_back(*name.as_string());
    }
    const Json::Array& entries = read.list(read.at(bodies, "entries"));
    std::set<std::uint32_t> taken;
    for (const Json& one : entries) {
        const EntityId id{read.whole(read.at(one, "id"))};
        if (const Json& body = read.at(one, "body"); !body.is_null()) {
            const JPH::BodyID wanted(static_cast<std::uint32_t>(read.whole(body, 0xffffffffu)));
            if (wanted.IsInvalid() || wanted.GetIndex() >= kMostBodies || !taken.insert(wanted.GetIndex()).second) return unfit("a body id is not one");
            s.wanted_ids.emplace(id, wanted.GetIndexAndSequenceNumber());
        }
    }
    for (const Json& one : entries) {
        const Json* shape = one.find("shape");
        if (!shape) continue;
        std::vector<Part>& parts = s.wanted_shapes[EntityId{read.whole(read.at(one, "id"))}];
        for (const Json& p : read.list(*shape)) {
            const Json::Array& a = read.list(p);
            if (a.size() != 3) return unfit("a part is not one");
            const auto turn = read.floats<4>(a[1]);
            parts.push_back({.position = read.vector(a[0]), .rotation = JPH::Quat(turn[0], turn[1], turn[2], turn[3]), .scale = read.vector(a[2])});
        }
    }
    if (!read.good) return unfit("the record is not as written");
    // Without Jolt's record the scene may be another one: then bodies get ids of their own, and what is gone is passed over.
    const bool bit_for_bit = !exact.empty();
    if (!bit_for_bit) s.wanted_ids.clear();
    s.next_index = bit_for_bit ? kMostBodies / 2 : 0;  // out of the way of those wanted, should the scene ask for one that is not
    s.sync(scene, 0);
    const auto has_body = [&](EntityId id) {
        const auto it = s.entries.find(id);
        return it != s.entries.end() && !it->second.id.IsInvalid();
    };
    const auto with_body = std::ranges::count_if(s.entries, [](const auto& one) { return !one.second.id.IsInvalid(); });
    const bool other = static_cast<std::size_t>(with_body) != taken.size() || !std::ranges::all_of(s.wanted_ids, [&](const auto& one) { return has_body(one.first); });
    s.wanted_ids.clear();
    s.wanted_shapes.clear();
    // Nothing is damaged by that: without Jolt's record they can be put in.
    if (bit_for_bit && other) return fail(ErrorCode::conflict, "the saved bodies do not fit: the scene has other bodies", "physics");

    if (!exact.empty()) {
        if (!s.fits(exact)) return unfit("Jolt's record is not as written");
        JPH::StateRecorderImpl record;
        record.WriteBytes(exact.data(), exact.size());
        record.Rewind();
        if (!s.system.RestoreState(record)) return unfit("Jolt refuses its record");
        for (auto& [id, e] : s.entries)
            if (e.character) e.character->RestoreState(record);
        if (record.IsFailed()) return unfit("Jolt's record ends early");
    }
    // Nothing of them is new: what rests has been looked at long ago, and only saying so keeps a later full reading from
    // asking it, which would answer with contacts seen from the other side.
    for (auto& [id, e] : s.entries) e.touched = false;
    for (const Json& one : entries) {
        const auto it = s.entries.find(EntityId{read.whole(read.at(one, "id"))});
        if (it == s.entries.end()) {
            if (bit_for_bit) return unfit("an entity of it has no body");
            continue;
        }
        Entry& e = it->second;
        if (!one.find("seen")) {  // at rest: all it has is in the scene
            if (const Json* touched = one.find("touched")) e.touched = read.flag(*touched);
            continue;
        }
        const Json::Array& seen = read.list(read.at(one, "seen"));
        const Json::Array& local = read.list(read.at(one, "local"));
        if (seen.size() != 3 || local.size() != 3) return unfit("a pose is not one");
        const auto turn = read.floats<4>(seen[1]), own = read.floats<4>(local[1]);
        e.seen = {read.vector(seen[0]), JPH::Quat(turn[0], turn[1], turn[2], turn[3]), read.vector(seen[2])};
        e.local = {.position = read.vector(local[0]), .rotation = {own[0], own[1], own[2], own[3]}, .scale = read.vector(local[2])};
        e.parent = EntityId{read.whole(read.at(one, "parent"))};
        e.wish = read.vector(read.at(one, "wish"));
        e.actual = read.vector(read.at(one, "actual"));
        e.jump = read.flag(read.at(one, "jump"));
        e.touched = read.flag(read.at(one, "touched"));
        if (exact.empty() && !e.id.IsInvalid() && one.find("velocity")) {
            const Vec3 v = read.vector(read.at(one, "velocity"));
            if (e.character) e.character->SetLinearVelocity(jolt(v));
            else s.bodies().SetLinearAndAngularVelocity(e.id, jolt(v), jolt(read.vector(read.at(one, "angular"))));
        }
    }
    if (bit_for_bit) s.next_index = static_cast<std::uint32_t>(read.whole(read.at(bodies, "next"), kMostBodies)), s.freed.clear();
    // A freed index is one below the next, named once, with no body at it.
    std::set<std::uint32_t> at_work;
    for (const auto& [id, e] : s.entries)
        if (!e.id.IsInvalid()) at_work.insert(e.id.GetIndex());
    if (bit_for_bit && !at_work.empty() && *at_work.rbegin() >= s.next_index) return unfit("a body id is not one");
    static const Json::Array kNoneFreed;
    for (const Json& one : bit_for_bit ? read.list(read.at(bodies, "freed")) : kNoneFreed) {
        const Json::Array& pair = read.list(one);
        if (pair.size() != 2) return unfit("a freed id is not one");
        const auto index = static_cast<std::uint32_t>(read.whole(pair[0], kMostBodies - 1));
        const auto sequence = static_cast<std::uint8_t>(read.whole(pair[1], 255));
        if (!read.good || index >= s.next_index || sequence == 0 || !at_work.insert(index).second) return unfit("a freed id is not one");
        s.freed.emplace_back(index, sequence);
    }
    s.touching.clear();
    for (const Json& one : read.list(read.at(bodies, "touching"))) {
        const Json::Array& c = read.list(one);
        if (c.size() != 7) return unfit("a contact is not one");
        // Of what went since the last step, the next one tells the end.
        if (!bit_for_bit && (!s.entries.contains(EntityId{read.whole(c[0])}) || !s.entries.contains(EntityId{read.whole(c[1])}))) continue;
        s.touching.emplace(Pair{EntityId{read.whole(c[0])}, EntityId{read.whole(c[1])}},
                           Contact{EntityId{read.whole(c[2])}, EntityId{read.whole(c[3])}, read.vector(c[4]), read.vector(c[5]), read.flag(c[6])});
    }
    s.events.clear();
    for (const Json& one : read.list(read.at(bodies, "events"))) {
        const Json::Array& c = read.list(one);
        if (c.size() != 4) return unfit("an event is not one");
        s.events.push_back({EntityId{read.whole(c[0])}, EntityId{read.whole(c[1])}, read.flag(c[2]), read.flag(c[3])});
    }
    const Json* all_touched = bodies.find("all_touched");
    s.all_touched = all_touched && read.flag(*all_touched);
    s.listener.added.clear();
    if (!read.good) return unfit("the record is not as written");
    return {};
}

void World::sync(const scene::World& scene) {
    if (impl_->synced != scene.revision() || impl_->lineage != scene.lineage()) impl_->sync(scene, 0);
}

std::vector<Moved> World::step(const scene::World& scene, float dt) {
    Impl& s = *impl_;
    s.listener.added.clear();
    s.sync(scene, dt);
    std::vector<std::pair<const Entry*, JPH::Vec3>> from;
    if (std::ranges::any_of(s.live, [](const auto& e) { return e.second->recipe.sensor; }))
        for (const auto& [id, e] : s.live)
            if (!e->id.IsInvalid() && Impl::moves(*e) && !e->recipe.sensor) from.emplace_back(e, e->character ? e->character->GetPosition() : s.bodies().GetPosition(e->id));
    for (const auto& [id, e] : s.live)
        if (e->character) s.walk(id, *e, dt);
    const JPH::EPhysicsUpdateError error = s.system.Update(dt, 1, &s.temp, &s.jobs);
    if (const auto bits = static_cast<std::uint32_t>(error) & ~s.told_errors) {
        s.told_errors |= bits;
        s.errors.emplace_back("too much touches at once: some contacts were dropped, and bodies may sink into one another. Spread the bodies out");
    }
    for (const auto& [entry, position] : from) s.passed_sensors(*entry, position);
    s.follow_contacts();

    // Where each body that physics moves is now.
    std::map<EntityId, Pose> now;
    for (const auto& [id, entry] : s.live) {
        const Entry& e = *entry;
        if (e.id.IsInvalid() || !Impl::moves(e)) continue;
        Pose pose = pose_of(*scene.world_transform(id));
        if (e.character) {
            pose.position = ours(e.character->GetPosition());
        } else {
            JPH::Vec3 position;
            s.bodies().GetPositionAndRotation(e.id, position, pose.rotation);
            pose.position = ours(position);
        }
        now.emplace(id, pose);
    }
    // Where things are after the step: what physics moves where it put them, the rest along with their parents.
    std::map<EntityId, Mat4> after;
    const auto matrix = [&](const auto& self, EntityId id) -> Mat4 {
        if (const auto it = after.find(id); it != after.end()) return it->second;
        const scene::Transform* t = scene.get<scene::Transform>(id);
        const scene::Transform local = t ? *t : scene::Transform{};
        const EntityId parent = scene.parent(id);
        Mat4 out;
        if (const auto moved = now.find(id); moved != now.end()) {
            const bool character = s.entries.at(id).character != nullptr;
            const Pose whole = pose_of(*scene.world_transform(id));
            out = compose(moved->second.position, ours(character ? whole.rotation : moved->second.rotation), whole.scale);
        } else {
            out = compose(local.position, local.rotation, local.scale);
            if (parent.value != 0) out = self(self, parent) * out;
        }
        after.emplace(id, out);
        return out;
    };

    std::vector<Moved> out;
    for (const auto& [id, pose] : now) {
        Entry& e = s.entries.at(id);
        const scene::Transform* t = scene.get<scene::Transform>(id);
        scene::Transform local = t ? *t : scene::Transform{};
        const EntityId parent = scene.parent(id);
        if (parent.value != 0) {
            const Mat4 above = matrix(matrix, parent);
            if (sheared(above) || sheared(*scene.world_transform(id))) s.problems[id] = "its parent is sheared (scaled unevenly above a turned child): it cannot be placed exactly";
            const Pose p = pose_of(above);
            const JPH::Vec3 v = p.rotation.Conjugated() * (jolt(pose.position) - jolt(p.position));
            const auto divide = [](float a, float b) { return std::abs(b) > 1e-8f ? a / b : 0.0f; };
            local.position = {divide(v.GetX(), p.scale.x), divide(v.GetY(), p.scale.y), divide(v.GetZ(), p.scale.z)};
            if (!e.character) {
                JPH::Quat q = (p.rotation.Conjugated() * pose.rotation).Normalized();
                // Mirrored (pose_of puts the mirror on x), a turn below goes the other way round y and z.
                if (p.scale.x < 0) q = JPH::Quat(q.GetX(), -q.GetY(), -q.GetZ(), q.GetW());
                local.rotation = ours(q);
            }
        } else {
            local.position = pose.position;
            if (!e.character) local.rotation = ours(pose.rotation);
        }
        if (same_point(local.position, e.local.position) && (e.character || same_turn(Impl::jolt_quat(local.rotation), Impl::jolt_quat(e.local.rotation)))) continue;
        e.local = local;
        out.push_back({id, local});
    }
    return out;
}

std::optional<RayHit> World::raycast(const scene::World& scene, Vec3 origin, Vec3 direction, float max_distance, EntityId ignore,
                                     std::string_view layers) const {
    Impl& s = *impl_;
    std::string unknown;
    const std::uint32_t mask = s.mask_of(layers, unknown, false);  // asking names no new layer
    class Layers final : public JPH::ObjectLayerFilter {
    public:
        Layers(const Combinations& c, std::uint32_t m) : combinations(c), mask(m) {}
        bool ShouldCollide(JPH::ObjectLayer layer) const override { return (combinations.of(layer).layer & mask) != 0; }
        const Combinations& combinations;
        std::uint32_t mask;
    } in_layers(s.combinations, mask);
    const JPH::Vec3 d = jolt(direction).NormalizedOr(JPH::Vec3::sZero());
    if (d.IsNearZero() || !(max_distance > 0)) return {};
    class Filter final : public JPH::BodyFilter {
    public:
        Filter(const scene::World& w, EntityId skip) : world(w), ignore(skip) {}
        bool ShouldCollideLocked(const JPH::Body& body) const override {
            if (body.IsSensor()) return false;
            if (ignore.value == 0) return true;
            for (EntityId at{body.GetUserData()}; at.value != 0; at = world.parent(at))
                if (at == ignore) return false;
            return true;
        }
        const scene::World& world;
        EntityId ignore;
    } filter(scene, ignore);
    const JPH::RRayCast ray(jolt(origin), d * max_distance);
    JPH::RayCastResult hit;
    if (!s.system.GetNarrowPhaseQuery().CastRay(ray, hit, {}, in_layers, filter)) return {};
    const JPH::BodyLockRead lock(s.system.GetBodyLockInterface(), hit.mBodyID);
    if (!lock.Succeeded()) return {};
    const JPH::RVec3 point = ray.GetPointOnRay(hit.mFraction);
    return RayHit{EntityId{lock.GetBody().GetUserData()}, ours(JPH::Vec3(point)),
                  ours(lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point)), hit.mFraction * max_distance};
}

std::optional<RayHit> World::sweep(const scene::World& scene, Vec3 from, Vec3 to, float radius, std::span<const EntityId> ignore,
                                   std::string_view layers) const {
    Impl& s = *impl_;
    std::string unknown;
    const std::uint32_t mask = s.mask_of(layers, unknown, false);
    class Layers final : public JPH::ObjectLayerFilter {
    public:
        Layers(const Combinations& c, std::uint32_t m) : combinations(c), mask(m) {}
        bool ShouldCollide(JPH::ObjectLayer layer) const override { return (combinations.of(layer).layer & mask) != 0; }
        const Combinations& combinations;
        std::uint32_t mask;
    } in_layers(s.combinations, mask);
    class Filter final : public JPH::BodyFilter {
    public:
        Filter(const scene::World& w, std::span<const EntityId> skip) : world(w), ignore(skip) {}
        bool ShouldCollideLocked(const JPH::Body& body) const override {
            if (body.IsSensor()) return false;
            if (ignore.empty()) return true;
            for (EntityId at{body.GetUserData()}; at.value != 0; at = world.parent(at))
                if (std::ranges::find(ignore, at) != ignore.end()) return false;
            return true;
        }
        const scene::World& world;
        std::span<const EntityId> ignore;
    } filter(scene, ignore);
    const JPH::Vec3 way = jolt(to) - jolt(from);
    const float length = way.Length();
    if (!(length > 1e-6f)) return {};
    JPH::BodyID body;
    JPH::SubShapeID part;
    float fraction = 0;
    JPH::Vec3 point, normal;
    if (radius > 0) {
        const JPH::SphereShape sphere(radius);
        sphere.SetEmbedded();  // it lives here, and nothing may delete it
        const JPH::RShapeCast cast(&sphere, JPH::Vec3::sReplicate(1), JPH::RMat44::sTranslation(jolt(from)), way);
        JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> hits;
        s.system.GetNarrowPhaseQuery().CastShape(cast, {}, JPH::RVec3::sZero(), hits, {}, in_layers, filter);
        if (!hits.HadHit()) return {};
        body = hits.mHit.mBodyID2;
        fraction = hits.mHit.mFraction;
        point = hits.mHit.mContactPointOn2;
        normal = -hits.mHit.mPenetrationAxis.NormalizedOr(way / length);
    } else {
        const JPH::RRayCast ray(jolt(from), way);
        JPH::RayCastResult hit;
        if (!s.system.GetNarrowPhaseQuery().CastRay(ray, hit, {}, in_layers, filter)) return {};
        body = hit.mBodyID;
        part = hit.mSubShapeID2;
        fraction = hit.mFraction;
        point = JPH::Vec3(ray.GetPointOnRay(hit.mFraction));
    }
    const JPH::BodyLockRead lock(s.system.GetBodyLockInterface(), body);
    if (!lock.Succeeded()) return {};
    if (!(radius > 0)) normal = lock.GetBody().GetWorldSpaceSurfaceNormal(part, JPH::RVec3(point));
    return RayHit{EntityId{lock.GetBody().GetUserData()}, ours(point), ours(normal), fraction * length};
}

Result<void> World::impulse(EntityId entity, Vec3 impulse, std::optional<Vec3> point) {
    Impl& s = *impl_;
    if (!finite(impulse) || (point && !finite(*point))) return fail(ErrorCode::invalid_value, "an impulse or a point is at most a million");
    const auto it = s.entries.find(entity);
    if (it == s.entries.end() || it->second.id.IsInvalid() || it->second.character || it->second.recipe.kind != Kind::dynamic)
        return fail(ErrorCode::invalid_value, "only a dynamic body takes an impulse: an entity with Collider and RigidBody, not kinematic");
    const JPH::Vec3 after = s.bodies().GetLinearVelocity(it->second.id) + jolt(impulse) / std::max(it->second.recipe.mass, 1e-6f);
    if (!(after.Length() <= kMostSpeed)) return fail(ErrorCode::invalid_value, "the impulse would take the body past 500 m/s", "impulse");
    if (point) s.bodies().AddImpulse(it->second.id, jolt(impulse), jolt(*point));
    else s.bodies().AddImpulse(it->second.id, jolt(impulse));
    return {};
}

Result<void> World::move(EntityId entity, Vec3 velocity, bool jump) {
    if (!finite(velocity)) return fail(ErrorCode::invalid_value, "a velocity is at most a million m/s");
    const auto it = impl_->entries.find(entity);
    if (it == impl_->entries.end() || !it->second.character) return fail(ErrorCode::invalid_value, "the entity has no CharacterController");
    it->second.wish = velocity;
    it->second.jump |= jump;
    return {};
}

bool World::on_ground(EntityId entity) const {
    const auto it = impl_->entries.find(entity);
    return it != impl_->entries.end() && it->second.character && it->second.character->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
}

std::vector<Contact> World::contacts(EntityId entity) const {
    const Impl& s = *impl_;
    // Asked of the shapes, not remembered from the step: what has gone to sleep is still touching.
    std::map<Pair, Contact> found;
    if (entity.value != 0) {
        if (const auto it = s.entries.find(entity); it != s.entries.end()) s.find_contacts(entity, it->second, found);
    } else {
        for (const auto& [id, e] : s.entries)
            if (e.recipe.kind != Kind::still || e.recipe.sensor) s.find_contacts(id, e, found);
    }
    std::vector<Contact> out;
    out.reserve(found.size());
    for (const auto& [pair, contact] : found) out.push_back(contact);
    return out;
}

const std::vector<ContactEvent>& World::events() const { return impl_->events; }

std::vector<std::string> World::take_errors() { return std::exchange(impl_->errors, {}); }

std::optional<Motion> World::motion(EntityId entity) const {
    Impl& s = *impl_;
    const auto it = s.entries.find(entity);
    if (it == s.entries.end() || it->second.id.IsInvalid()) return std::nullopt;
    const Entry& e = it->second;
    if (e.character)
        return Motion{.velocity = e.actual, .on_ground = e.character->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround};
    return Motion{.velocity = ours(s.bodies().GetLinearVelocity(e.id)), .angular = ours(s.bodies().GetAngularVelocity(e.id))};
}

Result<void> World::set_motion(EntityId entity, std::optional<Vec3> velocity, std::optional<Vec3> angular) {
    Impl& s = *impl_;
    if (velocity && !(jolt(*velocity).Length() <= kMostSpeed)) return fail(ErrorCode::invalid_value, "a velocity is at most 500 m/s", "velocity");
    if (angular && !(jolt(*angular).Length() <= kMostSpin)) return fail(ErrorCode::invalid_value, "a turning speed is at most 400 rad/s", "angular");
    const auto it = s.entries.find(entity);
    if (it == s.entries.end() || it->second.id.IsInvalid() || !Impl::moves(it->second))
        return fail(ErrorCode::invalid_value, "only a dynamic body or a character has a velocity to set");
    if (it->second.character) {
        if (velocity) {
            it->second.character->SetLinearVelocity(jolt(*velocity));
            it->second.actual = *velocity;
        }
        return {};
    }
    if (velocity) s.bodies().SetLinearVelocity(it->second.id, jolt(*velocity));
    if (angular) s.bodies().SetAngularVelocity(it->second.id, jolt(*angular));
    s.bodies().ActivateBody(it->second.id);
    return {};
}

std::string World::unknown_layer(std::string_view names) const {
    std::string unknown;
    impl_->mask_of(names, unknown, false);
    if (unknown.empty()) return {};
    std::string all;
    for (const std::string& name : impl_->layers_named) all += (all.empty() ? "" : ", ") + name;
    return "there is no layer named '" + unknown + "'; there are: " + all;
}

bool World::blocked(EntityId entity) const {
    Impl& s = *impl_;
    const auto it = s.entries.find(entity);
    if (it == s.entries.end() || !it->second.character) return false;
    const JPH::TransformedShape shape = s.bodies().GetTransformedShape(it->second.id);
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
    const JPH::IgnoreSingleBodyFilter others(it->second.id);
    s.system.GetNarrowPhaseQuery().CollideShape(shape.mShape, shape.GetShapeScale(), shape.GetCenterOfMassTransform(), {},
                                                JPH::RVec3::sZero(), hits, {}, {}, others);
    for (const JPH::CollideShapeResult& hit : hits.mHits) {
        const auto theirs = s.entries.find(EntityId{s.bodies().GetUserData(hit.mBodyID2)});
        if (theirs == s.entries.end()) continue;
        const Recipe& r = theirs->second.recipe;
        const Filtering &x = it->second.recipe.filtering, &y = r.filtering;
        // Standing on it is not being in it.
        if (!r.sensor && r.kind != Kind::dynamic && r.bearer != entity && (x.mask & y.layer) != 0 && (y.mask & x.layer) != 0 && hit.mPenetrationDepth > 0.1f) return true;
    }
    return false;
}

std::size_t World::built() const { return impl_->built; }

std::size_t World::bodies() const { return impl_->system.GetNumBodies(); }

std::vector<std::pair<EntityId, std::string>> World::problems() const { return {impl_->problems.begin(), impl_->problems.end()}; }

std::vector<Solid> solids(const scene::World& scene, const MeshSource& meshes, const TerrainSource& terrain) {
    std::vector<Solid> out;
    for (const EntityId id : scene.query(std::array{scene::ComponentType::collider})) {
        const scene::Collider& c = *scene.get<scene::Collider>(id);
        if (c.sensor) continue;
        Solid one{.entity = id, .transform = *scene.world_transform(id), .collider = c, .geometry = nullptr};
        bool carried = false;
        for (EntityId at = id; at.value != 0; at = scene.parent(at)) {
            if (scene.get<scene::CharacterController>(at)) carried = true;
            if (const auto* body = scene.get<scene::RigidBody>(at); body && one.moves == Solid::Moves::never)
                one.moves = body->kinematic ? Solid::Moves::kinematic : Solid::Moves::dynamic;
        }
        if (carried) continue;
        if (c.shape == scene::ColliderShape::mesh) {
            std::string reference = c.mesh;
            if (reference.empty())
                if (const auto* renderer = scene.get<scene::MeshRenderer>(id)) reference = renderer->mesh;
            if (meshes && !reference.empty()) one.geometry = meshes(reference);
            const std::size_t most = one.moves == Solid::Moves::dynamic ? kMostMovingTriangles : kMostRestingTriangles;
            if (!one.geometry || one.geometry->indices.empty() || one.geometry->indices.size() / 3 > most) continue;
        }
        out.push_back(std::move(one));
    }
    for (const EntityId id : terrain ? scene.query(std::array{scene::ComponentType::terrain}) : std::vector<EntityId>{}) {
        const scene::Terrain& t = *scene.get<scene::Terrain>(id);
        if (!t.collide || scene.get<scene::Collider>(id)) continue;
        Mat4 place;
        const Mat4 at = *scene.world_transform(id);
        for (std::size_t i = 12; i < 15; ++i) place.m[i] = at.m[i];
        for (TerrainShape& piece : terrain(scene, id))
            out.push_back({.entity = id, .transform = place, .collider = {.shape = scene::ColliderShape::mesh, .layer = t.layer},
                           .geometry = std::move(piece.geometry), .part = piece.part});
    }
    std::ranges::stable_sort(out, {}, &Solid::entity);
    return out;
}

void triangles(const Solid& solid, std::vector<Vec3>& positions, std::vector<std::uint32_t>& indices) {
    const Pose pose = pose_of(solid.transform);
    const scene::Collider& c = solid.collider;
    const Vec3 s{std::abs(pose.scale.x), std::abs(pose.scale.y), std::abs(pose.scale.z)};
    const auto base = static_cast<std::uint32_t>(positions.size());
    const auto put = [&](Vec3 local) {
        const JPH::Vec3 turned = pose.rotation * JPH::Vec3(local.x + c.offset.x * pose.scale.x, local.y + c.offset.y * pose.scale.y, local.z + c.offset.z * pose.scale.z);
        positions.push_back({turned.GetX() + pose.position.x, turned.GetY() + pose.position.y, turned.GetZ() + pose.position.z});
    };
    const auto face = [&](std::uint32_t a, std::uint32_t b, std::uint32_t d) { indices.insert(indices.end(), {base + a, base + b, base + d}); };
    switch (c.shape) {
        case scene::ColliderShape::box: {
            const Vec3 half{std::max(c.size.x * s.x / 2, 0.01f), std::max(c.size.y * s.y / 2, 0.01f), std::max(c.size.z * s.z / 2, 0.01f)};
            for (int i = 0; i < 8; ++i) put({i & 1 ? half.x : -half.x, i & 2 ? half.y : -half.y, i & 4 ? half.z : -half.z});
            constexpr std::uint32_t faces[6][4]{{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
            for (const auto& f : faces) face(f[0], f[1], f[2]), face(f[0], f[2], f[3]);
            break;
        }
        case scene::ColliderShape::sphere:
        case scene::ColliderShape::capsule: {
            // Rings from the bottom to the top; a capsule is a sphere pulled apart at its equator.
            constexpr int kAround = 12, kUp = 8;
            float radius = std::max(c.radius * std::max({s.x, s.y, s.z}), 0.01f), straight = 0;
            if (c.shape == scene::ColliderShape::capsule) {
                radius = std::max(c.radius * std::max(s.x, s.z), 0.01f);
                straight = std::max(c.height * s.y / 2 - radius, 0.001f);
            }
            std::uint32_t rings = 0;
            for (int up = 0; up <= kUp; ++up) {
                const int copies = up == kUp / 2 && straight > 0 ? 2 : 1;
                for (int copy = 0; copy < copies; ++copy, ++rings) {
                    const float angle = (static_cast<float>(up) / kUp - 0.5f) * JPH::JPH_PI;
                    const float lift = straight > 0 ? (up > kUp / 2 || copy == 1 ? straight : -straight) : 0;
                    for (int i = 0; i < kAround; ++i) {
                        const float turn = static_cast<float>(i) / kAround * 2 * JPH::JPH_PI;
                        put({radius * std::cos(angle) * std::cos(turn), radius * std::sin(angle) + lift, radius * std::cos(angle) * std::sin(turn)});
                    }
                }
            }
            for (std::uint32_t r = 0; r + 1 < rings; ++r)
                for (std::uint32_t i = 0; i < kAround; ++i) {
                    const std::uint32_t a = r * kAround + i, b = r * kAround + (i + 1) % kAround;
                    face(a, a + kAround, b + kAround);
                    face(a, b + kAround, b);
                }
            break;
        }
        case scene::ColliderShape::mesh: {
            if (!solid.geometry) break;
            const Geometry& g = *solid.geometry;
            for (const Vec3& p : g.positions) put({p.x * pose.scale.x, p.y * pose.scale.y, p.z * pose.scale.z});
            const bool mirrored = pose.scale.x * pose.scale.y * pose.scale.z < 0;
            for (std::size_t i = 0; i + 2 < g.indices.size(); i += 3) {
                if (std::max({g.indices[i], g.indices[i + 1], g.indices[i + 2]}) >= g.positions.size()) continue;
                face(g.indices[i], g.indices[i + (mirrored ? 2 : 1)], g.indices[i + (mirrored ? 1 : 2)]);
            }
            break;
        }
    }
}

bool layers_meet(std::string_view layer, std::string_view mask, std::string_view other_layer, std::string_view other_mask) {
    const auto names = [](std::string_view list, std::string_view name) {
        bool any = false;
        while (!list.empty()) {
            const std::size_t end = std::min(list.find_first_of(", "), list.size());
            const std::string_view one = list.substr(0, end);
            list.remove_prefix(std::min(end + 1, list.size()));
            if (one == name) return true;
            any |= !one.empty();
        }
        return !any;  // no mask: all
    };
    const auto named = [](std::string_view l) { return l.empty() ? std::string_view("default") : l; };
    return names(mask, named(other_layer)) && names(other_mask, named(layer));
}

}  // namespace aether::physics
