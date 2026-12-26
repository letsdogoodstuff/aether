#pragma once

// Rigid bodies and characters for the entities of a scene::World that have a Collider, a RigidBody or a
// CharacterController. Colliders below a RigidBody are parts of its shape; sensors and what hangs under a character are
// bodies of their own that go along, and a character walks through what it carries. The scene
// is the input of every step and is compared with what was there before, so that whoever changes it (a command, a script)
// needs no other call: new entities get bodies, a moved one is put there, a moved kinematic body pushes its way there.
// The output is the new local Transform of what physics moved. Nothing here is thread-safe.
//
// What never moves (a collider with no RigidBody or CharacterController on it or above) is read only when something that
// bears on it changed, which the World's list of changes says; a step does not cost more for more of it. Still sensors are
// the exception: each is looked at in every step for who is in it.

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/json.h"
#include "aether/scene/world.h"

namespace aether::physics {

// The triangles behind a Collider of shape mesh, in the mesh's own space.
struct Geometry {
    std::vector<Vec3> positions;
    std::vector<std::uint32_t> indices;
    std::shared_ptr<const void> cooked{};  // cook() has made the shape of one that does not move
    std::shared_ptr<const void> hull{};    // and of one that does
    bool pending = false;                  // not solid yet: a body with such a collider waits, without a word
};
// The most triangles a mesh collider may have.
inline constexpr std::size_t kMostRestingTriangles = 1'050'000, kMostMovingTriangles = 300'000;

// Makes the shape of a mesh collider, so that the game's thread does not have to: of one that does not move, or with
// `hull` of one that does. On any thread. Does nothing to one with no triangles, or with more than such a collider may have.
void cook(Geometry& geometry, bool hull = false);
// Null while there is none: it is asked again at the next step.
using MeshSource = std::function<std::shared_ptr<const Geometry>(std::string_view reference)>;

// A collider as the bodies have it, for those who must know the shapes without a simulation, such as navigation.
struct Solid {
    enum class Moves : std::uint8_t { never, kinematic, dynamic };
    EntityId entity{};
    Mat4 transform;  // of the entity, in the world
    scene::Collider collider;
    std::shared_ptr<const Geometry> geometry;  // shape mesh
    Moves moves = Moves::never;  // of the body that it is part of
    std::uint32_t part = 0;      // of a terrain: which piece, counted from 1; the same while the piece is there
};
// The pieces of the Terrain of an entity, in the terrain's own space, as they are solid now.
struct TerrainShape {
    std::uint32_t part = 0;  // Solid::part
    std::shared_ptr<const Geometry> geometry;
};
using TerrainSource = std::function<std::vector<TerrainShape>(const scene::World& scene, EntityId entity)>;  // ascending by part
// Every solid collider, ascending by entity. Sensors, characters and what hangs under a character are left out. A terrain
// is one Solid of shape mesh for each of its pieces.
std::vector<Solid> solids(const scene::World& scene, const MeshSource& meshes, const TerrainSource& terrain = {});
// Its shape in world space, appended; faces wind counter-clockwise seen from outside.
void triangles(const Solid& solid, std::vector<Vec3>& positions, std::vector<std::uint32_t>& indices);
// Whether two that name these layers and masks (as of a Collider) meet.
bool layers_meet(std::string_view layer, std::string_view mask, std::string_view other_layer, std::string_view other_mask);

struct Moved {
    EntityId id{};
    scene::Transform transform;
};
// Two bodies came within 2 cm (begin) or parted, in the last step; a and b as in Contact. What comes and goes within one
// step is reported as both.
struct ContactEvent {
    EntityId a{}, b{};
    bool begin = false, sensor = false;
};
struct Motion {
    Vec3 velocity{};  // m/s
    Vec3 angular{};   // rad/s; a character has none
    bool on_ground = false;  // of a character
};
struct RayHit {
    EntityId entity{};
    Vec3 point{}, normal{};
    float distance = 0;
};
// Two bodies closer than 2 cm, at least one of which can move.
struct Contact {
    EntityId a{}, b{};  // a moves, or is the sensor
    Vec3 point{}, normal{};  // on b; the normal points from b towards a
    bool sensor = false;     // one of them is
};

// What the bodies know beyond what the scene says, for a saved game.
struct State {
    Json bodies;        // readable: which body is whose, what each was told, who touches whom
    std::string exact;  // Jolt's own record and each character's, as bytes; only the same build may read them
};

// The same, taken quickly. The copy holds nothing of the World: `bodies` writes it out, once or again, on any thread, also
// after the World has gone on or gone. copy_state() itself is for the thread that steps the World, between steps, as save()
// is. Per body it copies a few hundred bytes and Jolt's record of it; writing them out is what takes long, about 16 us a
// body on an M4.
struct StateCopy {
    std::function<Json()> bodies;
    std::string exact;
};

class World {
public:
    State save() const;
    StateCopy copy_state() const;
    // Whether load() will take what save() gave: not if something is so far out, or so fast, that the record does not hold it.
    Result<void> holds(const State& saved) const;
    // Into a World that has not been used, with the scene as it was when save() was called. With `exact` the next steps are
    // those the saved one would have made, bit for bit; without (another build), positions and velocities are right and the
    // rest is found anew. Fails, leaving this World to be thrown away, if the two do not fit the scene.
    Result<void> load(const scene::World& scene, const Json& bodies, std::string_view exact);

    // `layers`: the names the project declares, at most 32 with "default"; none: any name is a layer once it is used.
    explicit World(MeshSource meshes = {}, std::vector<std::string> layers = {});
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    // Brings the bodies in line with the scene without letting time pass, for asking and telling between steps. It does
    // not change what the next step does: kinematic bodies are left where they are until then.
    void sync(const scene::World& scene);
    // What the MeshSource answered before may have changed: ask it again for every body, at the next sync or step.
    // Without this, a still body that has its triangles is not asked about again.
    void meshes_changed();
    // Where the Terrain components get their shapes. Call meshes_changed() when it answers otherwise than before.
    void set_terrain(TerrainSource terrain);
    // sync(), then `dt` seconds.
    std::vector<Moved> step(const scene::World& scene, float dt);

    // Sensors are not hit. `ignore` and what hangs under it are not either. `layers`: names; none: all.
    std::optional<RayHit> raycast(const scene::World& scene, Vec3 origin, Vec3 direction, float max_distance, EntityId ignore = {},
                                  std::string_view layers = {}) const;
    // The first that a sphere of `radius` meets on its way from `from` to `to`; empty: nothing is in the way. Radius 0 is
    // a ray. Sensors are not met, nor what is or hangs under one of `ignore`. It blocks too if the sphere starts in it.
    std::optional<RayHit> sweep(const scene::World& scene, Vec3 from, Vec3 to, float radius, std::span<const EntityId> ignore = {},
                                std::string_view layers = {}) const;
    // kg m/s, on a dynamic body; at `point` in world space, or else at its centre of mass.
    Result<void> impulse(EntityId entity, Vec3 impulse, std::optional<Vec3> point = {});
    // Where a character wants to go, m/s on the ground plane, until told otherwise; `jump` once, if it stands on something.
    Result<void> move(EntityId entity, Vec3 velocity, bool jump);
    bool on_ground(EntityId entity) const;
    // Of a body that is there; empty otherwise.
    std::optional<Motion> motion(EntityId entity) const;
    // A dynamic body or a character. A character's ground velocity is overruled by move() at the next step.
    Result<void> set_motion(EntityId entity, std::optional<Vec3> velocity, std::optional<Vec3> angular = {});
    // Those of the last step, ordered: begins, ends, then what did both.
    const std::vector<ContactEvent>& events() const;
    // What went wrong in the steps themselves, each thing once.
    std::vector<std::string> take_errors();
    // All contacts as of now, or those of one entity; ordered by a, then b.
    std::vector<Contact> contacts(EntityId entity = {}) const;

    // What a ray's `layers` names that there is no layer of, with the names there are; empty if all are known.
    std::string unknown_layer(std::string_view layers) const;
    // Whether a character is well inside something solid that does not give way, as after being put into a wall.
    bool blocked(EntityId entity) const;
    std::size_t built() const;  // bodies made so far: a body that only moves, turns or slides stays the same one
    std::size_t bodies() const;
    // Entities that have no body although they ask for one, with the reason.
    std::vector<std::pair<EntityId, std::string>> problems() const;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::physics
