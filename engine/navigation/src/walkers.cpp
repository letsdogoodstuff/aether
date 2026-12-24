#include <algorithm>
#include <cmath>
#include <map>

#include <DetourCommon.h>
#include <DetourLocalBoundary.h>
#include <DetourObstacleAvoidance.h>
#include <DetourPathCorridor.h>

#include "internal.h"

namespace aether::navigation {
namespace {

constexpr std::uint64_t kStuckTicks = 120;    // without coming kProgress nearer
constexpr float kProgress = 0.25f;
constexpr std::uint64_t kFollowEvery = 10;    // ticks between two new paths of a follower
constexpr float kFollowMoved = 0.5f;          // m its target must have gone for one
constexpr std::uint64_t kStalledTicks = 15;   // slower than a quarter of what is wanted
constexpr std::uint64_t kYieldLimit = 600;
constexpr std::uint64_t kQueueLimit = 1200;   // ticks that a queue may make one wait
constexpr float kNeighbours = 2.0f;           // m within which others are steered around
constexpr int kCorners = 16;

Vec3 flat(Vec3 v) { return {v.x, 0, v.z}; }
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 scaled(Vec3 v, float s) { return {v.x * s, v.y * s, v.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.z * b.z; }  // along the ground
float length(Vec3 v) { return std::hypot(v.x, v.z); }
Vec3 unit(Vec3 v) {
    const float l = length(v);
    return l > 1e-5f ? Vec3{v.x / l, 0, v.z / l} : Vec3{};
}

struct Agent {
    Goal goal;
    State state = State::on_way;
    Reason reason = Reason::none;
    std::optional<Vec3> nearest;
    std::vector<EntityId> blocked_by;

    const Mesh* mesh = nullptr;
    std::uint64_t version = 0;
    std::unique_ptr<dtPathCorridor> corridor = std::make_unique<dtPathCorridor>();
    bool plan = true, has_path = false, partial = false, halt = false;
    Reason partial_reason = Reason::none;
    Vec3 planned{};  // the point the path was made for
    Vec3 corner[kCorners]{};
    int corners = 0;

    Vec3 wanted{};  // by the path
    float remaining = 0, best = 1e9f;
    std::uint64_t progress = 0, slow = 0;
    bool retried = false, begun = false;
    std::uint64_t advanced = 0;  // the last tick that brought it nearer
    EntityId yields{};  // to whom
    std::uint64_t yield_ticks = 0;
};

}  // namespace

std::string_view to_string(State state) {
    constexpr std::string_view names[]{"on_way", "arrived", "no_path"};
    return names[static_cast<std::size_t>(state)];
}

struct Walkers::Impl {
    std::map<EntityId, Agent> agents;
    std::unique_ptr<dtObstacleAvoidanceQuery, void (*)(dtObstacleAvoidanceQuery*)> avoidance{dtAllocObstacleAvoidanceQuery(), dtFreeObstacleAvoidanceQuery};

    // The walls around one, found anew each time: a kept copy would be one more thing that a saved game could not hold.
    std::unique_ptr<dtLocalBoundary> boundary = std::make_unique<dtLocalBoundary>();

    Impl() { avoidance->init(16, 8); }

    static const Body* find(std::span<const Body> bodies, EntityId id) {
        const auto it = std::ranges::lower_bound(bodies, id, {}, &Body::id);
        return it != bodies.end() && it->id == id ? &*it : nullptr;
    }

    static void plan(Agent& a, const Body& body) {
        a.plan = false;
        a.has_path = a.partial = false;
        a.planned = a.goal.point;
        Mesh::Impl& mesh = *body.mesh->impl_;
        const Mesh::Impl::Found found = mesh.find(body.feet, a.goal.point);
        a.partial_reason = found.reason;
        if (!found.count) return;
        if (!a.corridor->getPath()) a.corridor->init(kMaxPath);
        a.corridor->reset(found.polys[0], found.at);
        a.corridor->setCorridor(found.end, found.polys, found.count);
        a.has_path = true;
        a.partial = found.reason != Reason::none;
    }

    // The corners ahead, and how far it still is.
    static void look_ahead(Agent& a, const Body& body) {
        Mesh::Impl& mesh = *body.mesh->impl_;
        a.corridor->movePosition(&body.feet.x, mesh.query.get(), &mesh.filter);
        float points[3 * kCorners];
        unsigned char flags[kCorners];
        dtPolyRef polys[kCorners];
        a.corners = a.corridor->findCorners(points, flags, polys, kCorners, mesh.query.get(), &mesh.filter);
        for (int i = 0; i < a.corners; ++i) a.corner[i] = vec(points + 3 * i);
        if (a.corners > 1) a.corridor->optimizePathVisibility(points + 3, body.radius * 30, mesh.query.get(), &mesh.filter);
        float far = 0;
        Vec3 at = body.feet;
        for (int i = 0; i < a.corners; ++i) far += flat_distance(at, a.corner[i]), at = a.corner[i];
        a.remaining = far + flat_distance(at, vec(a.corridor->getTarget()));
    }

    static void finish(Agent& a, const Body& body, State state, Reason reason, std::vector<Event>& events) {
        a.state = state;
        a.reason = reason;
        a.halt = true;
        a.wanted = {};
        a.yields = {};
        a.blocked_by.clear();
        a.nearest.reset();
        Event e{.id = body.id, .arrived = state == State::arrived, .at = body.feet, .reason = reason, .blocked_by = {}};
        if (state == State::no_path) {
            a.nearest = body.feet;
            if (reason != Reason::stuck && reason != Reason::target_gone) {
                Path why = body.mesh->path(body.feet, a.goal.point);
                a.blocked_by = why.blocked_by;
                if (!why.found && why.reason != Reason::none) e.reason = a.reason = why.reason;
            }
            e.blocked_by = a.blocked_by;
        }
        events.push_back(std::move(e));
    }

    // Whether there is no room to pass beside a body at `at` that faces along `dir`.
    static bool narrow(const Body& body, const Agent& a, Vec3 at, Vec3 dir, float room) {
        const Vec3 side{-dir.z, 0, dir.x};
        return !clear(body, a, at, scaled(side, room)) && !clear(body, a, at, scaled(side, -room));
    }
    // Whether the ground goes on from `at` for `way`.
    static bool clear(const Body& body, const Agent& a, Vec3 at, Vec3 way) {
        Mesh::Impl& mesh = *body.mesh->impl_;
        const float extents[3]{body.radius, 1, body.radius};
        float from[3];
        dtPolyRef ref = 0;
        mesh.query->findNearestPoly(&at.x, extents, &mesh.filter, &ref, from);
        if (!ref || !a.has_path) return false;
        const float to[3]{from[0] + way.x, from[1], from[2] + way.z};
        float t = 0, normal[3];
        dtPolyRef visited[16];
        int count = 0;
        mesh.query->raycast(ref, from, to, &mesh.filter, &t, normal, visited, &count, 16);
        return t >= 1;
    }

    bool let_through(EntityId id) const {
        return std::ranges::any_of(agents, [&](const auto& e) { return e.second.yields == id; });
    }

    // Two that want opposite ways where there is no room for both: one of them gets out of the way.
    void decide_yields(std::span<const Body> bodies) {
        for (auto i = agents.begin(); i != agents.end(); ++i) {
            for (auto j = std::next(i); j != agents.end(); ++j) {
                Agent &a = i->second, &b = j->second;
                if (a.state != State::on_way || b.state != State::on_way || a.yields || b.yields || !a.has_path || !b.has_path) continue;
                const Body &x = *find(bodies, i->first), &y = *find(bodies, j->first);
                const Vec3 apart = sub(y.feet, x.feet), da = unit(a.wanted), db = unit(b.wanted);
                const float distance = length(apart), touch = x.radius + y.radius;
                if (std::abs(apart.y) > x.height || distance > touch + 1.0f || dot(da, db) > -0.5f || dot(da, apart) <= 0) continue;
                const float room = touch + 0.05f;
                const bool x_narrow = narrow(x, a, x.feet, da, room), y_narrow = narrow(y, b, y.feet, db, room);
                const bool stalled = a.slow >= kStalledTicks || b.slow >= kStalledTicks;
                if (!stalled && !((x_narrow || y_narrow) && distance < touch + 0.6f)) continue;
                // The one with more room behind it gives way; with no difference, the later entity.
                const bool x_let = let_through(i->first), y_let = let_through(j->first);
                if (x_let != y_let ? y_let : y_narrow && !x_narrow) a.yields = j->first, a.yield_ticks = 0;
                else b.yields = i->first, b.yield_ticks = 0;
            }
        }
        for (bool more = true; more;) {
            more = false;
            for (const auto& [id, y] : agents) {
                if (!y.yields) continue;
                const Body &front = *find(bodies, id);
                const auto winner = agents.find(y.yields);
                if (winner == agents.end()) continue;
                const Vec3 way = unit(winner->second.wanted);
                for (auto& [other, c] : agents) {
                    if (other == id || other == y.yields || c.yields || c.state != State::on_way || !c.has_path) continue;
                    const Body& behind = *find(bodies, other);
                    if (flat_distance(behind.feet, front.feet) > behind.radius + front.radius + 0.3f || dot(unit(c.wanted), way) > -0.5f) continue;
                    c.yields = y.yields, c.yield_ticks = 0;
                    more = true;
                }
            }
        }
    }

    // Where the one that gives way goes: aside where there is room, or else ahead of the other on the other's way.
    Vec3 give_way(Agent& a, const Body& me, std::span<const Body> bodies) {
        const auto other = agents.find(a.yields);
        const Body* them = find(bodies, a.yields);
        const auto done = [&] {
            a.yields = {};
            a.plan = true;
            return Vec3{};
        };
        if (other == agents.end() || !them || other->second.state != State::on_way || ++a.yield_ticks > kYieldLimit) return done();
        const Agent& w = other->second;
        const Vec3 dir = unit(w.wanted), rel = flat(sub(me.feet, them->feet));
        const float need = me.radius + them->radius + 0.08f, along = dot(rel, dir);
        if (length(dir) == 0) return {};
        if (along < -need || length(rel) > need + 1.5f) return done();
        const Vec3 lateral = sub(rel, scaled(dir, along));
        const float off = length(lateral);
        if (off >= need) return {};  // out of the way: wait
        const Vec3 side = off > 1e-3f ? unit(lateral) : Vec3{-dir.z, 0, dir.x};
        if (clear(me, a, me.feet, scaled(side, need - off + 0.05f))) return scaled(side, me.speed);
        if (clear(me, a, me.feet, scaled(side, -(need + off + 0.05f)))) return scaled(side, -me.speed);
        for (int i = 0; i < w.corners; ++i)
            if (flat_distance(them->feet, w.corner[i]) > length(rel) + 0.15f) return scaled(unit(sub(w.corner[i], me.feet)), me.speed);
        return scaled(dir, me.speed);
    }

    Vec3 avoid(EntityId id, Agent& a, const Body& me, float speed, std::span<const Body> bodies) {
        avoidance->reset();
        int near = 0;
        for (const Body& o : bodies) {
            if (o.id == id || std::abs(o.feet.y - me.feet.y) > me.height || flat_distance(o.feet, me.feet) > kNeighbours) continue;
            const auto it = agents.find(o.id);
            if (it != agents.end() && it->second.yields == id) continue;  // it gets out of the way by itself
            const Vec3 wish = it != agents.end() ? it->second.wanted : o.velocity;
            avoidance->addCircle(&o.feet.x, o.radius + 0.02f, &o.velocity.x, &wish.x);
            ++near;
        }
        if (!near) return a.wanted;
        Mesh::Impl& mesh = *me.mesh->impl_;
        const float range = me.radius * 8;
        boundary->reset();
        boundary->update(a.corridor->getFirstPoly(), &me.feet.x, range, mesh.query.get(), &mesh.filter);
        for (int i = 0; i < boundary->getSegmentCount(); ++i) {
            const float* s = boundary->getSegment(i);
            if (dtTriArea2D(&me.feet.x, s, s + 3) >= 0) avoidance->addSegment(s, s + 3);
        }
        dtObstacleAvoidanceParams params{};
        params.velBias = 0.4f;
        params.weightDesVel = 2.0f;
        params.weightCurVel = 0.75f;
        params.weightSide = 0.75f;
        params.weightToi = 2.5f;
        params.horizTime = 1.5f;
        params.gridSize = 33;
        params.adaptiveDivs = 7;
        params.adaptiveRings = 2;
        params.adaptiveDepth = 4;
        float out[3]{};
        avoidance->sampleVelocityAdaptive(&me.feet.x, me.radius, speed, &me.velocity.x, &a.wanted.x, out, &params);
        return {out[0], 0, out[2]};
    }
};

Walkers::Walkers() : impl_(std::make_unique<Impl>()) {}
Walkers::~Walkers() = default;

void Walkers::go(EntityId id, const Goal& goal) {
    Agent& a = impl_->agents[id];
    a = Agent{};
    a.goal = goal;
}
bool Walkers::stop(EntityId id) { return impl_->agents.erase(id) != 0; }
void Walkers::retarget(EntityId id, Vec3 point) {
    if (const auto it = impl_->agents.find(id); it != impl_->agents.end()) it->second.goal.point = point;
}
void Walkers::lose(EntityId id) {
    if (const auto it = impl_->agents.find(id); it != impl_->agents.end()) {
        Agent& a = it->second;
        if (a.state == State::no_path && a.reason == Reason::target_gone) return;
        a.reason = Reason::target_gone;
        a.goal.follows = false;
        a.yields = {};
    }
}
bool Walkers::empty() const { return impl_->agents.empty(); }

std::vector<Steer> Walkers::update(std::span<const Body> bodies, std::uint64_t tick, std::vector<Event>& events) {
    Impl& m = *impl_;
    std::erase_if(m.agents, [&](const auto& e) {
        const Body* b = Impl::find(bodies, e.first);
        return !b || !b->mesh;
    });

    std::uint64_t order = 0;
    for (auto& [id, a] : m.agents) {
        const Body& body = *Impl::find(bodies, id);
        const std::uint64_t turn = order++;
        if (!a.begun) a.begun = true, a.progress = a.advanced = tick;
        const bool changed = a.mesh != body.mesh || a.version != body.mesh->version();
        a.mesh = body.mesh;
        a.version = body.mesh->version();
        if (a.reason == Reason::target_gone) {
            if (a.state != State::no_path) Impl::finish(a, body, State::no_path, Reason::target_gone, events);
            continue;
        }
        const bool moved = a.goal.follows && (tick + turn) % kFollowEvery == 0 && flat_distance(a.goal.point, a.planned) > kFollowMoved;
        const float to_goal = flat_distance(body.feet, a.goal.point);
        const bool there = to_goal <= a.goal.arrive && std::abs(a.goal.point.y - body.feet.y) < body.height;
        const auto again = [&] {
            a.state = State::on_way;
            a.reason = Reason::none;
            a.blocked_by.clear();
            a.nearest.reset();
            a.plan = true;
            a.retried = false;
            a.best = 1e9f;
            a.progress = a.advanced = tick;
        };
        if (a.state == State::arrived) {
            if (!a.goal.follows || to_goal <= a.goal.arrive + 0.3f) continue;
            again();
        } else if (a.state == State::no_path) {
            // Quietly: only a way that has opened, or a target that has gone elsewhere, sets it off again.
            if (!moved && !(changed && body.mesh->impl_->find(body.feet, a.goal.point).reason == Reason::none)) continue;
            again();
        }
        if (there) {
            Impl::finish(a, body, State::arrived, Reason::none, events);
            continue;
        }
        if (changed || moved) a.plan = true;
        if (a.has_path && !a.plan && flat_distance(vec(a.corridor->getPos()), body.feet) > body.radius + 0.5f) a.plan = true;  // put or pushed away
        if (a.plan) Impl::plan(a, body);
        a.wanted = {};
        if (!a.has_path) {
            a.remaining = 1e9f;
            continue;
        }
        Impl::look_ahead(a, body);
        // A point beside the ground, in a wall's margin, is reached where the ground ends.
        if (!a.goal.follows && !a.partial && a.remaining <= a.goal.arrive) {
            Impl::finish(a, body, State::arrived, Reason::none, events);
            continue;
        }
        if (a.partial && a.remaining <= 0.15f) {
            // A follower goes as near as it can and waits there.
            Impl::finish(a, body, State::no_path, a.partial_reason, events);
            continue;
        }
        Vec3 next = vec(a.corridor->getTarget());
        for (int i = 0; i < a.corners; ++i)
            if (flat_distance(body.feet, a.corner[i]) > 0.05f) {
                next = a.corner[i];
                break;
            }
        const float limit = a.goal.speed > 0 ? std::min(a.goal.speed, body.speed) : body.speed;
        a.wanted = scaled(unit(sub(next, body.feet)), std::min(limit, std::max(a.remaining * 8, 0.3f)));
        a.slow = length(body.velocity) < 0.25f * length(a.wanted) ? a.slow + 1 : 0;
    }

    m.decide_yields(bodies);

    std::vector<Steer> out;
    for (auto& [id, a] : m.agents) {
        const Body& body = *Impl::find(bodies, id);
        if (a.state != State::on_way) {
            if (std::exchange(a.halt, false)) out.push_back({id, {}});
            continue;
        }
        Vec3 velocity{};
        if (a.yields) {
            velocity = m.give_way(a, body, bodies);
        } else if (a.has_path) {
            const float limit = a.goal.speed > 0 ? std::min(a.goal.speed, body.speed) : body.speed;
            velocity = m.avoid(id, a, body, limit, bodies);
        }
        out.push_back({id, velocity});

        // Waiting in a queue that moves is no standstill.
        const bool queued = std::ranges::any_of(m.agents, [&](const auto& e) {
            if (e.first == id || e.second.state != State::on_way || tick - e.second.advanced > kStalledTicks) return false;
            const Body& o = *Impl::find(bodies, e.first);
            return flat_distance(o.feet, body.feet) < o.radius + body.radius + 0.3f;
        });
        if (a.remaining < a.best - kProgress) a.advanced = tick;
        if (a.yields || a.remaining < a.best - kProgress) {
            a.best = a.remaining;
            a.progress = tick;
            if (!a.yields) a.retried = false;
        } else if (queued && tick - a.advanced < kQueueLimit) {
            a.progress = tick;
        } else if (tick - a.progress > kStuckTicks) {
            a.progress = tick;
            if (!a.retried) {
                a.retried = a.plan = true;
                continue;
            }
            const Reason why = a.has_path && !a.partial ? Reason::stuck : a.partial_reason;
            Impl::finish(a, body, State::no_path, why == Reason::none ? Reason::stuck : why, events);
            if (a.reason == Reason::stuck) {
                // Who is in the way.
                for (const Body& o : bodies)
                    if (o.id != id && a.blocked_by.size() < 3 && flat_distance(o.feet, body.feet) < o.radius + body.radius + 0.4f) a.blocked_by.push_back(o.id);
                events.back().blocked_by = a.blocked_by;
            }
            a.halt = false;
            out.back().velocity = {};
        }
    }
    return out;
}

std::vector<Walker> Walkers::kept() const {
    std::vector<Walker> out;
    for (const auto& [id, a] : impl_->agents) {
        Walker w{.id = id, .yields = a.yields, .goal = a.goal, .state = a.state, .reason = a.reason, .partial_reason = a.partial_reason,
                 .nearest = a.nearest, .blocked_by = a.blocked_by, .plan = a.plan, .has_path = a.has_path && a.state == State::on_way,
                 .partial = a.partial, .halt = a.halt, .retried = a.retried, .begun = a.begun, .planned = a.planned, .wanted = a.wanted,
                 .at = {}, .target = {}, .corners = {}, .polys = {}, .remaining = a.remaining, .best = a.best, .version = a.version,
                 .progress = a.progress, .slow = a.slow, .advanced = a.advanced, .yield_ticks = a.yield_ticks};
        if (w.has_path) {
            w.at = vec(a.corridor->getPos());
            w.target = vec(a.corridor->getTarget());
            w.polys.assign(a.corridor->getPath(), a.corridor->getPath() + a.corridor->getPathCount());
            w.corners.assign(a.corner, a.corner + a.corners);
        }
        out.push_back(std::move(w));
    }
    return out;
}

void Walkers::restore(const std::vector<Walker>& kept, const std::function<Mesh*(EntityId)>& mesh_of) {
    impl_->agents.clear();
    for (const Walker& w : kept) {
        Agent& a = impl_->agents[w.id];
        a = Agent{};  // of one named twice, the last counts
        a.goal = w.goal;
        a.state = w.state;
        a.reason = w.reason;
        a.partial_reason = w.partial_reason;
        a.nearest = w.nearest;
        a.blocked_by = w.blocked_by;
        a.plan = w.plan;
        a.partial = w.partial;
        a.halt = w.halt;
        a.retried = w.retried;
        a.begun = w.begun;
        a.planned = w.planned;
        a.wanted = w.wanted;
        a.remaining = w.remaining;
        a.best = w.best;
        a.version = w.version;
        a.progress = w.progress;
        a.slow = w.slow;
        a.advanced = w.advanced;
        a.yields = w.yields;
        a.yield_ticks = w.yield_ticks;
        Mesh* const mesh = mesh_of(w.id);
        a.mesh = mesh;
        if (!w.has_path) continue;
        const bool fits = mesh && !w.polys.empty() && w.polys.size() <= kMaxPath && w.corners.size() <= kCorners &&
                          std::ranges::all_of(w.polys, [&](std::uint64_t p) { return mesh->impl_->query->isValidPolyRef(static_cast<dtPolyRef>(p), &mesh->impl_->filter); });
        if (!fits) {
            a.plan = true;
            continue;
        }
        std::vector<dtPolyRef> polys;
        for (const std::uint64_t p : w.polys) polys.push_back(static_cast<dtPolyRef>(p));
        a.corridor->init(kMaxPath);
        a.corridor->reset(polys.front(), &w.at.x);
        a.corridor->setCorridor(&w.target.x, polys.data(), static_cast<int>(polys.size()));
        a.has_path = true;
        a.corners = static_cast<int>(w.corners.size());
        std::ranges::copy(w.corners, a.corner);
    }
}

std::vector<Status> Walkers::states() const {
    std::vector<Status> out;
    for (const auto& [id, a] : impl_->agents)
        out.push_back({.id = id, .state = a.state, .goal = a.goal, .remaining = a.state == State::arrived || a.remaining > 1e8f ? 0 : a.remaining,
                       .reason = a.reason, .nearest = a.nearest, .blocked_by = a.blocked_by});
    return out;
}

}  // namespace aether::navigation
