// The mesh alone: what a change rebuilds, and when it shows.

#include <map>

#include <doctest/doctest.h>

#include "aether/navigation/navigation.h"

using namespace aether;
using namespace aether::navigation;

namespace {

Piece slab(std::uint64_t id, Vec3 lo, Vec3 hi) {
    auto t = std::make_shared<Triangles>();
    for (int i = 0; i < 8; ++i) t->positions.push_back({i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z});
    constexpr std::uint32_t faces[6][4]{{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
    for (const auto& f : faces)
        for (const int i : {0, 1, 2, 0, 2, 3}) t->indices.push_back(f[i]);
    return {.id = EntityId{id}, .signature = id * 1000 + static_cast<std::uint64_t>(lo.x * 10 + 500), .min = lo, .max = hi, .triangles = t, .convex = true};
}

std::shared_ptr<const Pieces> ground(std::initializer_list<Piece> more) {
    auto out = std::make_shared<Pieces>(Pieces{slab(1, {-40, -1, -40}, {40, 0, 40})});
    out->insert(out->end(), more);
    return out;
}

}  // namespace

TEST_CASE("a changed piece rebuilds its tiles only, and shows after kDelay ticks") {
    JobSystem jobs(3);
    Mesh mesh(Size{}, jobs);
    mesh.update(ground({slab(2, {5, 0, -30}, {6, 2, 30})}), 1);
    const std::uint64_t all = mesh.tiles_built(), version = mesh.version();
    CHECK(all > 100);
    const Vec3 from{2, 0, 0}, to{9, 0, 0};
    const float around = mesh.path(from, to).length;
    CHECK(around > 50);

    const auto without = ground({});
    for (std::uint64_t tick = 2; tick < 2 + kDelay; ++tick) {
        mesh.update(without, tick);
        CHECK(mesh.version() == version);
    }
    mesh.update(without, 2 + kDelay);
    CHECK(mesh.version() == version + 1);
    const std::uint64_t changed = mesh.tiles_built() - all;
    CHECK(changed > 0);
    CHECK(changed < all / 5);
    CHECK(mesh.path(from, to).length == doctest::Approx(7).epsilon(0.05));
    mesh.update(without, 100);
    CHECK(mesh.tiles_built() == all + changed);  // nothing changed, nothing built
}

TEST_CASE("a size is rounded to the safe side") {
    const Size s = rounded({0.24f, 1.35f, 0.3f, 0.87f});
    CHECK(s.radius == doctest::Approx(0.25));
    CHECK(s.height == doctest::Approx(1.35));
    CHECK(s.step == doctest::Approx(0.3));
    CHECK(s.slope == doctest::Approx(0.85));
}

// What a saved game rests on: a mesh changed tile by tile and one put together from what the first keeps are the same to
// the walkers on them, whatever came and went before.
TEST_CASE("a mesh restored from what it keeps walks the same walkers the same way") {
    JobSystem jobs(3);
    // Posts, of which a third comes and goes at a time, and ground that grows where a mesh built at once would hold its
    // tiles first: tiles change, empty and fill again, in other slots than a new mesh would give them.
    const auto town = [](int phase) {
        auto out = std::make_shared<Pieces>(Pieces{slab(1, {0, -1, 0}, {30, 0, 30}), slab(2, {phase % 2 ? -14.0f : -3.0f, -1, 0}, {0, 0, 30})});
        for (std::uint64_t i = 0; i < 60; ++i) {
            const float x = static_cast<float>((i * 7) % 29) + 0.5f, z = static_cast<float>((i * 11) % 27) + 1;
            if (i % 3 != static_cast<std::uint64_t>(phase % 3)) out->push_back(slab(10 + i, {x, 0, z}, {x + 0.4f, 2, z + 2}));
        }
        return out;
    };
    struct Run {
        Mesh mesh;
        Walkers walkers;
        std::vector<Body> bodies;
        explicit Run(JobSystem& j) : mesh(Size{}, j) {}
        // One tick: what the walkers were told, and what a saved game would hold then, references to polygons and all.
        std::vector<double> tick(const std::shared_ptr<const Pieces>& pieces, std::uint64_t t) {
            mesh.update(pieces, t);
            std::vector<Event> events;
            std::vector<double> out;
            for (const Steer& s : walkers.update(bodies, t, events)) {
                out.push_back(static_cast<double>(s.velocity.x)), out.push_back(static_cast<double>(s.velocity.z));
                for (Body& b : bodies)
                    if (b.id == s.id) b.velocity = s.velocity, b.feet.x += s.velocity.x / 60, b.feet.z += s.velocity.z / 60;
            }
            for (const Event& e : events) out.push_back(static_cast<double>(e.id.value)), out.push_back(e.arrived ? 1 : 0);
            out.push_back(static_cast<double>(mesh.version()));
            for (const Walker& w : walkers.kept()) {
                for (const std::uint64_t ref : w.polys) out.push_back(static_cast<double>(ref));
                for (const Vec3& c : w.corners) out.push_back(static_cast<double>(c.x)), out.push_back(static_cast<double>(c.z));
            }
            for (const Mesh::Slot& slot : mesh.kept().slots)
                out.push_back(slot.salt), out.push_back(slot.tile ? slot.tile->first * 1000 + slot.tile->second : -1);
            return out;
        }
    };
    const auto pieces_at = [&](std::uint64_t t) { return town(static_cast<int>(t / 20)); };
    std::map<int, std::shared_ptr<const Pieces>> made;  // the same object while nothing changes
    const auto at = [&](std::uint64_t t) {
        auto& p = made[static_cast<int>(t / 20)];
        if (!p) p = pieces_at(t);
        return p;
    };
    Run whole(jobs);
    whole.mesh.update(at(1), 1);
    for (std::uint64_t i = 0; i < 30; ++i) {
        const float z = static_cast<float>(i) * 0.9f + 1.5f;
        whole.bodies.push_back({.id = EntityId{200 + i}, .feet = {i % 2 ? 31.0f : 0.2f, 0, z}, .velocity = {}, .speed = 3, .mesh = &whole.mesh});
        whole.walkers.go(whole.bodies.back().id, {.point = {i % 2 ? 0.5f : 31.5f, 0, 29.0f - z + 1}});
    }
    std::uint64_t t = 2;
    for (const std::uint64_t save : {23u, 67u, 101u, 166u, 250u}) {
        for (; t <= save; ++t) whole.tick(at(t), t);
        Run again(jobs);
        again.mesh.restore(whole.mesh.kept());
        again.bodies = whole.bodies;
        for (Body& b : again.bodies) b.mesh = &again.mesh;
        again.walkers.restore(whole.walkers.kept(), [&](EntityId) { return &again.mesh; });
        CHECK(again.mesh.tiles() == whole.mesh.tiles());
        // Both go on, beside each other, past two more changes.
        for (std::uint64_t n = 0; n < 45; ++n, ++t) REQUIRE_MESSAGE(again.tick(at(t), t) == whole.tick(at(t), t), "saved at " << save << ", tick " << t);
    }
    CHECK(whole.mesh.version() > 5);
}
