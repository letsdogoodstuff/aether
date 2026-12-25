#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/id.h"
#include "aether/core/math.h"
#include "aether/scene/components.h"

namespace aether::scene {

inline constexpr std::size_t kMaxHierarchyDepth = 256;  // a root is at depth 1
// Live entities per World. Anything that would exceed it fails with limit_exceeded.
inline constexpr std::size_t kMaxEntities = std::size_t{1} << 20;

// The whole persistent state of one entity.
struct EntityRecord {
    EntityId id{};
    EntityId parent{};                        // 0 for a root
    std::vector<ComponentValue> components;   // at most one per type, in ComponentType order
    friend bool operator==(const EntityRecord&, const EntityRecord&) = default;
};

// What happened to an entity at one revision.
struct Change {
    std::uint64_t revision = 0;
    EntityId id{};
    std::uint32_t components = 0;  // bit per ComponentType that was added, changed or removed
    bool structure = false;        // created, destroyed or reparented
};
static_assert(kComponentTypeCount <= 32, "Change::components has a bit for each ComponentType");

// An immutable picture of a World. Cheap to copy, safe to read from any thread. Unchanged
// entities share storage with earlier snapshots.
class Snapshot {
public:
    using Records = std::vector<std::shared_ptr<const EntityRecord>>;  // ascending by ID

    Snapshot() = default;
    std::size_t size() const { return records().size(); }
    std::uint64_t revision() const { return revision_; }
    const Records& records() const;
    const EntityRecord* find(EntityId id) const;

private:
    friend class World;
    std::shared_ptr<const Records> records_;
    std::uint64_t revision_ = 0;
};

// Entities, their components and hierarchy. Every successful mutation raises revision() by one
// and stamps what it changed with that number; a failed call changes nothing. Allocation failure
// terminates the process (the mutators are noexcept), so a half-changed World is never observed.
//
// Revisions and versions count within one World object. Forks start equal and then count
// independently, and loaded worlds start again at 1: the same number in two worlds says nothing
// about their content.
//
// Not thread-safe, including const calls (snapshot() fills a cache). Pointers returned by get()
// are invalidated by any mutation. A moved-from World may only be assigned to or destroyed.
class World {
public:
    World();
    World(World&&) noexcept;
    World& operator=(World&&) noexcept;
    ~World();

    // Builds a world from records (any order), all or nothing. Every ID must be below `next_id`.
    // Error paths are "entities[i]..." with i the index in `records`.
    static Result<World> from_records(std::span<const EntityRecord> records, std::uint64_t next_id) noexcept;

    // A copy for running: same IDs, versions and revision. Both worlds draw new IDs from one
    // allocator, so they can never collide.
    World fork() const noexcept;

    Result<EntityId> create(std::vector<ComponentValue> components = {}, EntityId parent = {}) noexcept;
    // Destroys the entity and all its descendants. Returns their records, parents before children,
    // which revive() accepts.
    Result<std::vector<EntityRecord>> destroy(EntityId id) noexcept;
    // Brings destroyed entities back under their old IDs, all or nothing. Only IDs this world (or
    // its fork family) has issued, and that are not alive, are accepted.
    Result<void> revive(std::span<const EntityRecord> records) noexcept;

    // Atomically removes `removals` and creates or replaces `upserts`, as one mutation. Names, parents,
    // cycles and depth are checked on the final state only, so siblings may swap names. A removed
    // entity's children must be removed or re-parented too. New entities must use IDs that this world
    // (or its fork family) has issued. Versions change only where content does.
    Result<void> apply(std::span<const EntityRecord> upserts, std::span<const EntityId> removals) noexcept;

    // Lowers (never raises above kMaxEntities) how many entities may be alive, for project
    // limits. Entities already alive stay. Forks inherit it.
    void set_entity_limit(std::size_t limit);
    std::size_t entity_limit() const;

    bool alive(EntityId id) const;
    std::size_t size() const;
    std::vector<EntityId> entities() const;  // ascending

    // Adds or replaces a component after validating it. Errors are prefixed with `path`
    // (default: the component name).
    Result<void> set(EntityId id, ComponentValue value, std::string_view path = {}) noexcept;
    // Applies JSON fields over the existing component, or over the default if absent.
    Result<void> patch(EntityId id, std::string_view component, const Json& fields, std::string_view path = {}) noexcept;
    Result<void> remove(EntityId id, ComponentType type) noexcept;
    // set() of many Transforms at once, as one mutation and several times quicker: values[i] for ids[i]. One that is
    // not alive or not valid is left as it was; `done[i]` (if given) says which were taken. Returns how many.
    std::size_t set_transforms(std::span<const EntityId> ids, std::span<const Transform> values, std::uint8_t* done = nullptr) noexcept;

    template <class T>
    const T* get(EntityId id) const {
        return static_cast<const T*>(raw(id, component_type_v<T>));
    }
    std::optional<ComponentValue> component(EntityId id, ComponentType type) const;
    std::optional<EntityRecord> record(EntityId id) const;

    // Parent 0 makes a root. The local Transform is unchanged, so the world transform may move.
    Result<void> set_parent(EntityId child, EntityId parent) noexcept;
    EntityId parent(EntityId id) const;              // 0 for roots and unknown IDs
    std::vector<EntityId> children(EntityId id) const;  // ascending; id 0 lists the roots

    // "/a/b/c", or nothing unless the entity and all its ancestors have a Name.
    std::optional<std::string> path(EntityId id) const;
    std::optional<EntityId> find_path(std::string_view path) const;
    // An entity ID string or a path, as commands accept.
    Result<EntityId> resolve(std::string_view reference) const;

    // Product of local transforms from the root; a missing Transform is identity.
    std::optional<Mat4> world_transform(EntityId id) const;
    std::vector<std::pair<EntityId, Mat4>> world_transforms() const;  // all, parents before children

    // Entities having all the given components, ascending. An empty list matches all.
    std::vector<EntityId> query(std::span<const ComponentType> all_of) const;

    std::uint64_t revision() const;
    // Versions: see the class comment; compare only values read from this same World.
    // Revision of the last add, change or removal of that component; 0 if never present, or the
    // entity is not alive.
    std::uint64_t component_version(EntityId id, ComponentType type) const;
    // Revision of the last creation or reparenting (renames are versions of Name); 0 if not alive.
    std::uint64_t structure_version(EntityId id) const;
    // Everything stamped after `revision`, oldest first, destroyed entities too: for those who keep something per entity
    // and do not want to look at all of them. Nothing if the list no longer reaches back that far (it is bounded, and
    // starts anew in a fork); then look at everything. An entity may be listed more than once.
    std::optional<std::span<const Change>> changes_since(std::uint64_t revision) const;
    // A number of its own for every World that is made, forks and loaded ones too: revisions and changes are only to be
    // compared within one of them. It moves with the content.
    std::uint64_t lineage() const;
    std::uint64_t next_id() const;
    // Makes every ID issued from now on (here and in forks) at least `next`. Never lowers it.
    void reserve_ids(std::uint64_t next);

    Snapshot snapshot() const noexcept;
    // Makes the content equal to the snapshot's. Versions change only where content does, the
    // revision only moves forward, and IDs issued since stay used.
    Result<void> restore(const Snapshot& snapshot) noexcept;

private:
    struct Impl;
    const void* raw(EntityId id, ComponentType type) const;
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::scene
