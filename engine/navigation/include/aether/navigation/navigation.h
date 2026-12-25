#pragma once

// Where characters can walk, and walking them there. A Mesh is built from solid pieces for one size of character, in
// tiles, on worker threads; Walkers steers many along paths on such meshes and past each other. Nothing here knows of
// scenes or physics, and nothing is thread-safe.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "aether/core/id.h"
#include "aether/core/jobs.h"
#include "aether/core/math.h"

namespace aether::navigation {

// What a character needs: m, m, m, rad.
struct Size {
    float radius = 0.3f, height = 1.8f, step = 0.3f, slope = 0.87f;
    friend auto operator<=>(const Size&, const Size&) = default;
};
// To 5 cm (slope: 0.05 rad) on the safe side: radius and height up, step and slope down. Nobody is sent where it does not fit.
Size rounded(Size size);

struct Triangles {
    std::vector<Vec3> positions;
    std::vector<std::uint32_t> indices;  // counter-clockwise seen from outside
};
// Something solid where it is now.
struct Piece {
    EntityId id{};
    std::uint32_t part = 0;       // which of several pieces of one entity, as of a terrain
    std::uint64_t signature = 0;  // another one whenever the triangles are
    Vec3 min{}, max{};
    std::shared_ptr<const Triangles> triangles;
    bool convex = false;   // and closed: what is inside is solid too
    bool movable = false;  // a door or a crate: what to name when it is in the way
    bool loose = false;    // lies about: built in only where it is taller than a step
};
using Pieces = std::vector<Piece>;  // ascending by id and part

enum class Reason : std::uint8_t { none, blocked, gap, no_ground_at_from, no_ground_at_to, stuck, target_gone };
std::string_view to_string(Reason reason);

struct Path {
    bool found = false;
    std::vector<Vec3> points;  // on the ground; to `nearest` if not found
    float length = 0;
    Reason reason = Reason::none;
    std::optional<Vec3> nearest;  // of what can be reached, if `to` cannot
    std::vector<EntityId> blocked_by;  // at most three, the nearest first
};

// Ticks from a change of the pieces until the mesh shows it: fixed, so that a run is the same however long a build takes.
inline constexpr std::uint64_t kDelay = 6;

class Mesh {
public:
    Mesh(Size size, JobSystem& jobs);
    ~Mesh();
    Mesh(const Mesh&) = delete;
    Mesh& operator=(const Mesh&) = delete;

    // The pieces as they are at `tick`. The first call builds everything and waits for it; later only the tiles that a
    // change touches are built, and they take effect kDelay ticks after it was seen (a late build is waited for).
    void update(const std::shared_ptr<const Pieces>& pieces, std::uint64_t tick);
    // The same, at once: for asking outside a run.
    void set(const std::shared_ptr<const Pieces>& pieces);

    // With `reason`, `nearest` and, if something is in the way, `blocked_by`.
    Path path(Vec3 from, Vec3 to);

    const Size& size() const;
    std::uint64_t version() const;  // rises when tiles change
    std::size_t tiles() const;
    std::uint64_t tiles_built() const;  // over its life
    bool overflowed() const;            // the ground is larger than 4096 tiles; the rest is left out

    // What of a mesh a saved game holds: the pieces its tiles show, and what is on the way. The tiles themselves are built
    // again from these, the same to the last polygon reference.
    struct Slot {  // where Detour holds a tile, which is part of every reference to its polygons
        std::optional<std::pair<int, int>> tile;  // null: free
        std::uint32_t salt = 0;                   // of what is or was last in it
    };
    struct Kept {
        std::shared_ptr<const Pieces> applied, launched, seen;  // launched: null if nothing is being built
        std::vector<Slot> slots;                                // by index
        std::vector<std::pair<int, int>> building, waiting;     // tiles
        std::uint64_t due = 0, version = 0;
    };
    Kept kept() const;
    void restore(const Kept& kept);  // onto a new mesh; `applied` and `seen` are there

    struct Impl;

private:
    friend class Walkers;
    std::unique_ptr<Impl> impl_;
};

enum class State : std::uint8_t { on_way, arrived, no_path };
std::string_view to_string(State state);

struct Goal {
    Vec3 point{};  // on the ground; of a follower, where the other is now
    bool follows = false;
    float speed = 0;  // m/s at most; 0: the body's
    float arrive = 0.25f;  // m from the point, along the ground
    float turn = 0;  // rad/s at which the walker's +z is turned to where it goes; 0: left as it is. For who moves it
};
// A character as it is now.
struct Body {
    EntityId id{};
    Vec3 feet{}, velocity{};
    float radius = 0.3f, height = 1.8f, speed = 4;
    Mesh* mesh = nullptr;  // null: it only is in others' way
};
struct Steer {
    EntityId id{};
    Vec3 velocity{};  // along the ground
};
struct Event {
    EntityId id{};
    bool arrived = false;  // or else there is no path
    Vec3 at{};             // where it arrived, or the nearest it got
    Reason reason = Reason::none;
    std::vector<EntityId> blocked_by;
};
struct Status {
    EntityId id{};
    State state = State::on_way;
    Goal goal;
    float remaining = 0;  // m along the path
    Reason reason = Reason::none;
    std::optional<Vec3> nearest;
    std::vector<EntityId> blocked_by;
};

// All that one under way is, for a saved game. Of one that is not on its way any more, no path is kept: it gets a new
// one when it sets off again.
struct Walker {
    EntityId id{}, yields{};
    Goal goal;
    State state = State::on_way;
    Reason reason = Reason::none, partial_reason = Reason::none;
    std::optional<Vec3> nearest;
    std::vector<EntityId> blocked_by;
    bool plan = true, has_path = false, partial = false, halt = false, retried = false, begun = false;
    Vec3 planned{}, wanted{}, at{}, target{};
    std::vector<Vec3> corners;       // at most 16
    std::vector<std::uint64_t> polys;  // at most 512: of the mesh it walks on
    float remaining = 0, best = 1e9f;
    std::uint64_t version = 0, progress = 0, slow = 0, advanced = 0, yield_ticks = 0;
};

class Walkers {
public:
    Walkers();
    ~Walkers();
    Walkers(const Walkers&) = delete;
    Walkers& operator=(const Walkers&) = delete;

    void go(EntityId id, const Goal& goal);
    bool stop(EntityId id);
    // Where a follower's target is now.
    void retarget(EntityId id, Vec3 point);
    void lose(EntityId id);  // its target is gone
    // One tick. `bodies`: every character, ascending by id. Returns what to tell those that are on their way, and a
    // standstill, once, to those that have just stopped.
    std::vector<Steer> update(std::span<const Body> bodies, std::uint64_t tick, std::vector<Event>& events);
    std::vector<Status> states() const;  // ascending by id
    bool empty() const;

    std::vector<Walker> kept() const;  // ascending by id
    // In place of all. `mesh_of`: the one an entity walks on, null if there is none. A path that is not of its mesh is
    // dropped and looked for anew.
    void restore(const std::vector<Walker>& kept, const std::function<Mesh*(EntityId)>& mesh_of);

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::navigation
