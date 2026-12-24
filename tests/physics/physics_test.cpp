#include <algorithm>
#include <cmath>

#include <doctest/doctest.h>

#include "aether/physics/physics.h"

namespace {

using namespace aether;
using scene::CharacterController, scene::Collider, scene::ColliderShape, scene::ComponentValue, scene::RigidBody, scene::Transform;

constexpr float kStep = 1.0f / 60;

EntityId add(scene::World& world, std::vector<ComponentValue> parts, EntityId parent = {}) {
    auto id = world.create(std::move(parts), parent);
    REQUIRE(id);
    return *id;
}
Transform at(float x, float y, float z, Vec3 scale = {1, 1, 1}) { return {.position = {x, y, z}, .scale = scale}; }
// A floor whose top is at height 0.
EntityId floor_of(scene::World& world) { return add(world, {at(0, -0.5f, 0, {40, 1, 40}), Collider{}}); }

void run(physics::World& physics, scene::World& world, int ticks) {
    for (int i = 0; i < ticks; ++i)
        for (const physics::Moved& m : physics.step(world, kStep)) REQUIRE(world.set(m.id, m.transform));
}
Vec3 where(const scene::World& world, EntityId id) {
    const Mat4 m = *world.world_transform(id);
    return {m.m[12], m.m[13], m.m[14]};
}

bool has_problem(const physics::World& physics, EntityId id) {
    for (const auto& [entity, why] : physics.problems())
        if (entity == id) return true;
    return false;
}

TEST_CASE("a crate falls and comes to rest on the floor, and is found there") {
    scene::World world;
    const EntityId ground = floor_of(world), crate = add(world, {at(0, 3, 0), Collider{}, RigidBody{}});
    physics::World physics;
    run(physics, world, 180);
    CHECK(where(world, crate).y == doctest::Approx(0.5).epsilon(0.05));
    CHECK(physics.bodies() == 2);

    const auto down = physics.raycast(world, {0, 5, 0}, {0, -1, 0}, 100);
    REQUIRE(down);
    CHECK(down->entity == crate);
    CHECK(down->normal.y == doctest::Approx(1));
    CHECK(down->distance == doctest::Approx(4).epsilon(0.02));
    const auto through = physics.raycast(world, {0, 5, 0}, {0, -1, 0}, 100, crate);
    REQUIRE(through);
    CHECK(through->entity == ground);
    CHECK_FALSE(physics.raycast(world, {0, 5, 0}, {0, 1, 0}, 100));

    // It has gone to sleep by now, and is still touching.
    run(physics, world, 120);
    const auto contacts = physics.contacts();
    REQUIRE(contacts.size() == 1);
    CHECK(contacts[0].a == crate);
    CHECK(contacts[0].b == ground);
    CHECK(contacts[0].normal.y == doctest::Approx(1));
}

TEST_CASE("an impulse moves a dynamic body and nothing else") {
    scene::World world;
    const EntityId ground = floor_of(world), crate = add(world, {at(0, 0.5f, 0), Collider{}, RigidBody{}});
    physics::World physics;
    run(physics, world, 30);
    REQUIRE(physics.impulse(crate, {40, 0, 0}));
    CHECK_FALSE(physics.impulse(ground, {40, 0, 0}));
    CHECK_FALSE(physics.impulse(EntityId{12345}, {40, 0, 0}));
    run(physics, world, 30);
    CHECK(where(world, crate).x > 0.5f);
}

TEST_CASE("what is moved, removed or changed in the scene is so in physics") {
    scene::World world;
    floor_of(world);
    const EntityId crate = add(world, {at(0, 0.5f, 0), Collider{}, RigidBody{}});
    physics::World physics;
    run(physics, world, 30);
    REQUIRE(world.set(crate, at(5, 4, 0)));
    run(physics, world, 1);
    CHECK(where(world, crate).x == doctest::Approx(5));
    run(physics, world, 120);
    CHECK(where(world, crate).y == doctest::Approx(0.5).epsilon(0.05));

    REQUIRE(world.set(crate, Collider{.shape = ColliderShape::sphere, .radius = 1.0f}));
    run(physics, world, 120);
    CHECK(where(world, crate).y == doctest::Approx(1).epsilon(0.05));

    REQUIRE(world.destroy(crate));
    run(physics, world, 1);
    CHECK(physics.bodies() == 1);
}

TEST_CASE("a character walks, stops at a wall, climbs a step, jumps and pushes a crate") {
    scene::World world;
    floor_of(world);
    add(world, {at(3, 1, 0, {0.2f, 2, 4}), Collider{}});  // a wall whose near face is at x 2.9
    const EntityId person = add(world, {at(0, 0.95f, 0), CharacterController{}});
    physics::World physics;
    run(physics, world, 30);
    CHECK(physics.on_ground(person));
    CHECK(where(world, person).y == doctest::Approx(0.9).epsilon(0.05));

    REQUIRE(physics.move(person, {4, 0, 0}, false));
    run(physics, world, 120);
    CHECK(where(world, person).x == doctest::Approx(2.6).epsilon(0.03));

    add(world, {at(-3, 0.1f, 0, {2, 0.2f, 4}), Collider{}});  // a kerb 20 cm high
    REQUIRE(physics.move(person, {-3, 0, 0}, false));
    run(physics, world, 110);
    CHECK(where(world, person).x < -2.2f);
    CHECK(where(world, person).y == doctest::Approx(1.1).epsilon(0.05));

    REQUIRE(physics.move(person, {}, true));
    run(physics, world, 20);
    CHECK_FALSE(physics.on_ground(person));
    CHECK(where(world, person).y > 1.6f);
    run(physics, world, 60);
    CHECK(physics.on_ground(person));

    const EntityId crate = add(world, {at(0, 0.4f, 3, {0.8f, 0.8f, 0.8f}), Collider{}, RigidBody{}});
    REQUIRE(world.set(person, at(-1.5f, 0.95f, 3)));
    REQUIRE(physics.move(person, {3, 0, 0}, false));
    run(physics, world, 90);
    CHECK(where(world, crate).x > 0.8f);
}

TEST_CASE("a kinematic body follows its transform and pushes; a sensor only watches") {
    scene::World world;
    floor_of(world);
    const EntityId door = add(world, {at(-2, 0.5f, 0), Collider{}, RigidBody{.kinematic = true}});
    const EntityId crate = add(world, {at(0, 0.5f, 0), Collider{}, RigidBody{}});
    const EntityId zone = add(world, {at(5, 0.5f, 0, {2, 1, 2}), Collider{.sensor = true}});
    physics::World physics;
    run(physics, world, 30);
    for (int i = 0; i < 60; ++i) {
        REQUIRE(world.set(door, at(-2 + 0.05f * static_cast<float>(i), 0.5f, 0)));
        run(physics, world, 1);
    }
    CHECK(where(world, crate).x > 1.5f);
    CHECK(physics.contacts(zone).empty());

    REQUIRE(world.set(crate, at(5, 0.5f, 0)));
    run(physics, world, 30);
    const auto inside = physics.contacts(zone);
    REQUIRE_FALSE(inside.empty());
    CHECK(inside[0].a == zone);
    CHECK(inside[0].sensor);
    CHECK(where(world, crate).x == doctest::Approx(5).epsilon(0.02));  // the sensor did not push it
    const auto ray = physics.raycast(world, {5, 5, 0}, {0, -1, 0}, 10);
    REQUIRE(ray);
    CHECK(ray->entity == crate);
}

TEST_CASE("a mesh collider takes the triangles it is given, and says when there are none") {
    scene::World world;
    const EntityId ground = add(world, {at(0, 0, 0, {10, 1, 10}), Collider{.shape = ColliderShape::mesh, .mesh = "a-square"}});
    const EntityId ball = add(world, {at(1, 2, 1), Collider{.shape = ColliderShape::sphere}, RigidBody{}});
    bool there = false;
    physics::World physics([&](std::string_view) -> std::shared_ptr<const physics::Geometry> {
        if (!there) return nullptr;
        static const auto square = std::make_shared<const physics::Geometry>(physics::Geometry{
            .positions = {{-0.5f, 0, -0.5f}, {0.5f, 0, -0.5f}, {0.5f, 0, 0.5f}, {-0.5f, 0, 0.5f}}, .indices = {0, 2, 1, 0, 3, 2}});
        return square;
    });
    physics.sync(world);
    REQUIRE(physics.problems().size() == 1);
    CHECK(physics.problems()[0].first == ground);
    there = true;
    run(physics, world, 120);
    CHECK(physics.problems().empty());
    CHECK(where(world, ball).y == doctest::Approx(0.5).epsilon(0.05));
}

TEST_CASE("a body under a parent is written in the parent's space") {
    scene::World world;
    floor_of(world);
    Transform turned = at(10, 2, 0, {2, 2, 2});
    turned.rotation = quat_from_euler(0, 1.5707963f, 0);
    const EntityId parent = add(world, {turned});
    const EntityId child = add(world, {at(0.5f, 0, 0, {0.5f, 0.5f, 0.5f}), Collider{}, RigidBody{}}, parent);
    physics::World physics;
    physics.sync(world);
    const Vec3 before = where(world, child);
    run(physics, world, 120);
    const Vec3 after = where(world, child);
    CHECK(after.x == doctest::Approx(before.x).epsilon(0.02));
    CHECK(after.z == doctest::Approx(before.z).epsilon(0.02));
    CHECK(after.y == doctest::Approx(0.5).epsilon(0.05));
}

Quat turned(float x, float y, float z, float degrees) {
    const float length = std::sqrt(x * x + y * y + z * z), half = degrees * 3.14159265f / 360;
    const float k = std::sin(half) / length;
    return {x * k, y * k, z * k, std::cos(half)};
}
// A square floor of size 2 by 2, faces up.
std::shared_ptr<const physics::Geometry> quad() {
    auto out = std::make_shared<physics::Geometry>();
    out->positions = {{-1, 0, -1}, {1, 0, -1}, {1, 0, 1}, {-1, 0, 1}};
    out->indices = {0, 2, 1, 0, 3, 2};
    return out;
}

TEST_CASE("a body that turns is not built anew, and a tumbled pile comes to rest high") {
    scene::World world;
    add(world, {at(0, -0.5f, 0, {200, 1, 200}), Collider{}});  // wide: a crate that rolls off never comes to rest
    std::vector<EntityId> crates;
    for (int i = 0; i < 300; ++i) {
        const float x = static_cast<float>(i % 5) * 1.1f, z = static_cast<float>(i / 5 % 5) * 1.1f, y = 1 + static_cast<float>(i / 25) * 1.3f;
        Transform t = at(x, y, z);
        t.rotation = turned(1, static_cast<float>(i % 3), 1, static_cast<float>(i % 40));
        crates.push_back(add(world, {t, Collider{}, RigidBody{}}));
    }
    physics::World physics;
    // Crates still settle for 600 to 900 ticks, how long depending on the rounding of the build; how soon they sleep says nothing. At
    // rest is a second in which none moves by 2 cm.
    float most = 1, highest = 0;
    int ticks = 600;
    run(physics, world, ticks);
    while (most >= 0.02f && ticks < 1500) {
        std::vector<Vec3> then;
        for (const EntityId id : crates) then.push_back(where(world, id));
        run(physics, world, 60);
        ticks += 60;
        most = highest = 0;
        for (std::size_t i = 0; i < crates.size(); ++i) {
            const Vec3 now = where(world, crates[i]);
            most = std::max({most, std::abs(now.x - then[i].x), std::abs(now.y - then[i].y), std::abs(now.z - then[i].z)});
            highest = std::max(highest, now.y);
        }
    }
    MESSAGE("at rest after ", ticks, " ticks, the highest at ", highest, " m");
    CHECK(most < 0.02f);
    CHECK(highest > 5.0f);
    CHECK(physics.built() == 301);
}

TEST_CASE("a dynamic body under a parent falls like a free one, whatever the parent does") {
    scene::World world;
    const EntityId moved = add(world, {at(0, 0, 0)}), mirrored = add(world, {at(5, 0, 0, {-1, 1, 1})}),
                   uneven = add(world, {at(10, 0, 0, {2, 1, 1})}), free = add(world, {at(-5, 100, 0), Collider{}, RigidBody{}});
    Transform t = at(0, 100, 0);
    const EntityId a = add(world, {t, Collider{}, RigidBody{}}, moved);
    t.rotation = turned(1, 2, 3, 35);
    const EntityId b = add(world, {t, Collider{}, RigidBody{}}, mirrored), c = add(world, {t, Collider{}, RigidBody{}}, uneven);
    physics::World physics;
    run(physics, world, 1);
    const Mat4 before = *world.world_transform(b);
    for (int i = 0; i < 59; ++i) {
        REQUIRE(world.set(moved, at(0.01f * static_cast<float>(i), 0, 0)));
        run(physics, world, 1);
    }
    for (const EntityId id : {a, b, c}) CHECK(where(world, id).y == doctest::Approx(where(world, free).y).epsilon(0.001));
    // Nothing turns it, so it does not turn.
    const Mat4 after = *world.world_transform(b);
    for (const std::size_t i : {0u, 1u, 2u, 4u, 5u, 6u}) CHECK(after.m[i] == doctest::Approx(before.m[i]).epsilon(0.01));
    CHECK(physics.built() == 4);
    CHECK(has_problem(physics, c));
}

TEST_CASE("colliders below a body are parts of it; a character walks through what it carries") {
    scene::World world;
    floor_of(world);
    const EntityId table = add(world, {at(0, 1.5f, 0), Collider{}, RigidBody{}});
    add(world, {at(-0.3f, -0.75f, 0, {0.2f, 0.5f, 0.2f}), Collider{}}, table);
    add(world, {at(0.3f, -0.75f, 0, {0.2f, 0.5f, 0.2f}), Collider{}}, table);
    const EntityId person = add(world, {at(5, 0.95f, 0), CharacterController{}});
    add(world, {at(0.35f, 0, 0, {0.1f, 1, 0.1f}), Collider{}}, person);
    physics::World physics;
    run(physics, world, 120);
    CHECK(where(world, table).y == doctest::Approx(1.0f).epsilon(0.05));
    const float from = where(world, person).x;
    REQUIRE(physics.move(person, {4, 0, 0}, false));
    run(physics, world, 60);
    CHECK(where(world, person).x == doctest::Approx(from + 4).epsilon(0.1));
}

TEST_CASE("a mirrored mesh floor holds") {
    for (const Vec3 scale : {Vec3{-10, 1, 10}, Vec3{10, 1, -10}}) {
        scene::World world;
        add(world, {at(0, 0, 0, scale), Collider{.shape = ColliderShape::mesh, .mesh = "quad"}});
        const EntityId ball = add(world, {at(1, 2, 1), Collider{.shape = ColliderShape::sphere}, RigidBody{}});
        physics::World physics([](std::string_view) { return quad(); });
        run(physics, world, 120);
        CHECK(where(world, ball).y == doctest::Approx(0.5).epsilon(0.05));
        const auto down = physics.raycast(world, {-3, 5, -3}, {0, -1, 0}, 50);
        REQUIRE(down);
        CHECK(down->normal.y == doctest::Approx(1));
    }
}

TEST_CASE("a big packed pile stays on the floor") {
    scene::World world;
    floor_of(world);
    std::vector<EntityId> crates;
    for (int y = 0; y < 13; ++y)
        for (int x = 0; x < 13; ++x)
            for (int z = 0; z < 13; ++z)
                crates.push_back(add(world, {at(static_cast<float>(x) * 1.05f - 7, 0.5f + static_cast<float>(y) * 1.02f, static_cast<float>(z) * 1.05f - 7), Collider{}, RigidBody{}}));
    physics::World physics;
    run(physics, world, 180);
    std::size_t under = 0;
    for (const EntityId id : crates) under += where(world, id).y < 0 ? 1u : 0u;
    CHECK(under == 0);
    CHECK(physics.take_errors().empty());
}

TEST_CASE("the slowest creep and turn of a collider arrive in physics") {
    scene::World world;
    const EntityId wall = add(world, {at(20, 1, 0), Collider{}}), bridge = add(world, {at(0, 3, 0, {4, 0.2f, 1}), Collider{}});
    physics::World physics;
    run(physics, world, 1);
    for (int i = 1; i <= 600; ++i) {
        REQUIRE(world.set(wall, at(20 + 0.00009f * static_cast<float>(i), 1, 0)));
        Transform t = at(0, 3, 0, {4, 0.2f, 1});
        t.rotation = turned(0, 0, 1, 0.14f * static_cast<float>(i));
        REQUIRE(world.set(bridge, t));
        run(physics, world, 1);
    }
    const auto side = physics.raycast(world, {25, 1, 0}, {-1, 0, 0}, 50);
    REQUIRE(side);
    CHECK(side->point.x == doctest::Approx(20.554).epsilon(0.0005));
    // Upright by now, but for 6 degrees.
    const auto down = physics.raycast(world, {0.2f, 8, 0}, {0, -1, 0}, 50);
    REQUIRE(down);
    CHECK(down->point.y > 4.8f);
    CHECK(physics.built() == 2);
}

TEST_CASE("asking between steps changes nothing, and friction or a sensor flag keep the body") {
    float carried[2];
    for (const bool asked : {false, true}) {
        scene::World world;
        const EntityId lift = add(world, {at(0, 0, 0, {2, 0.2f, 2}), Collider{}, RigidBody{.kinematic = true}});
        const EntityId crate = add(world, {at(0, 0.6f, 0), Collider{}, RigidBody{}});
        physics::World physics;
        run(physics, world, 30);
        for (int i = 1; i <= 20; ++i) {
            REQUIRE(world.set(lift, at(0.05f * static_cast<float>(i), 0, 0, {2, 0.2f, 2})));
            if (asked) physics.sync(world);
            run(physics, world, 1);
        }
        carried[asked ? 1 : 0] = where(world, crate).x;
        const std::size_t built = physics.built();
        REQUIRE(world.set(crate, Collider{.friction = 0.9f, .sensor = true}));
        run(physics, world, 1);
        CHECK(physics.built() == built);
    }
    CHECK(carried[0] > 0.1f);
    CHECK(carried[1] == carried[0]);
}

TEST_CASE("absurd numbers are refused, and a changed CharacterController keeps falling as fast") {
    scene::World world;
    floor_of(world);
    const EntityId crate = add(world, {at(3, 0.5f, 0), Collider{}, RigidBody{}}), person = add(world, {at(0, 50, 0), CharacterController{}});
    physics::World physics;
    run(physics, world, 60);
    CHECK_FALSE(physics.move(person, {1e30f, 0, 0}, false));
    CHECK_FALSE(physics.impulse(crate, {1e30f, 0, 0}));
    CHECK_FALSE(physics.set_motion(crate, Vec3{std::nanf(""), 0, 0}));
    const float falling = physics.motion(person)->velocity.y;
    REQUIRE(world.set(person, CharacterController{.speed = 7}));
    run(physics, world, 1);
    CHECK(physics.motion(person)->velocity.y < falling);
}

TEST_CASE("contacts begin and end, also within one tick; continuous bodies do not pass through") {
    scene::World world;
    const EntityId zone = add(world, {at(0, 1, 0, {0.2f, 2, 2}), Collider{.sensor = true}}),
                   wall = add(world, {at(10, 1, 0, {0.2f, 2, 2}), Collider{}});
    const RigidBody fast{.gravity_scale = 0, .linear_damping = 0, .continuous = true};
    const EntityId ball = add(world, {at(-3, 1, 0), Collider{.shape = ColliderShape::sphere, .radius = 0.1f}, fast});
    physics::World physics;
    run(physics, world, 1);
    REQUIRE(physics.set_motion(ball, Vec3{40, 0, 0}));
    int begun = 0, ended = 0;
    for (int i = 0; i < 40; ++i) {
        run(physics, world, 1);
        for (const physics::ContactEvent& e : physics.events())
            if (e.a == zone && e.b == ball) e.begin ? ++begun : ++ended;
    }
    CHECK(begun == 1);
    CHECK(ended == 1);
    CHECK(where(world, ball).x < 10);
    static_cast<void>(wall);
}

TEST_CASE("layers and masks decide what meets and what a ray finds") {
    scene::World world;
    floor_of(world);
    const EntityId ghost = add(world, {at(0, 3, 0), Collider{.layer = "ghost", .mask = "default"}, RigidBody{}});
    const EntityId shy = add(world, {at(0, 6, 0), Collider{.layer = "shy", .mask = "shy"}, RigidBody{}});
    physics::World physics;
    run(physics, world, 120);
    CHECK(where(world, ghost).y == doctest::Approx(0.5).epsilon(0.05));
    CHECK(where(world, shy).y < -1);  // falls through the floor
    CHECK(physics.raycast(world, {0, 5, 0}, {0, -1, 0}, 100)->entity == ghost);
    CHECK(physics.raycast(world, {0, 5, 0}, {0, -1, 0}, 100, {}, "default")->entity != ghost);
    CHECK(physics.raycast(world, {0, 5, 0}, {0, -1, 0}, 100, {}, "shy")->entity == shy);

    physics::World named({}, {"default", "ghost"});
    named.sync(world);
    CHECK(has_problem(named, shy));
    CHECK_FALSE(has_problem(named, ghost));
}

TEST_CASE("what sleeps on a floor notices that it has changed") {
    for (const int change : {0, 1, 2}) {
        scene::World world;
        const EntityId ground = floor_of(world);
        if (change == 2) REQUIRE(world.set(ground, RigidBody{.kinematic = true}));
        Transform slope = at(0, 2, 0, {6, 0.5f, 6});
        slope.rotation = turned(0, 0, 1, 10);
        const EntityId ramp = add(world, {slope, Collider{.friction = 1}});
        Transform resting = at(-0.13f, 2.741f, 0);
        resting.rotation = slope.rotation;
        const EntityId crate = add(world, {resting, Collider{.friction = 1}, RigidBody{}});
        physics::World physics;
        run(physics, world, 300);
        REQUIRE(physics.step(world, kStep).empty());  // asleep
        const Vec3 was = where(world, crate);
        if (change == 0) REQUIRE(world.set(ramp, Collider{.friction = 1, .sensor = true}));
        if (change == 1) REQUIRE(world.set(ramp, Collider{.friction = 0}));
        if (change == 2) {
            REQUIRE(world.destroy(ramp));
            run(physics, world, 120);
            REQUIRE(world.set(ground, Collider{.sensor = true}));
        }
        run(physics, world, 120);
        const Vec3 now = where(world, crate);
        CHECK(std::abs(now.x - was.x) + std::abs(now.y - was.y) > 0.5f);
    }
}

TEST_CASE("when the order of a pair turns, its end is told before its beginning") {
    scene::World world;
    const EntityId a = add(world, {at(0, 0, 0), Collider{}, RigidBody{.gravity_scale = 0}}),
                   b = add(world, {at(0.9f, 0, 0), Collider{}, RigidBody{.kinematic = true}});
    physics::World physics;
    run(physics, world, 2);
    REQUIRE(world.set(b, Collider{.sensor = true}));  // the sensor is named first
    static_cast<void>(a);
    run(physics, world, 1);
    int begin = -1, end = -1;
    for (std::size_t i = 0; i < physics.events().size(); ++i) (physics.events()[i].begin ? begin : end) = static_cast<int>(i);
    REQUIRE(begin >= 0);
    REQUIRE(end >= 0);
    CHECK(end < begin);
}

TEST_CASE("a character's velocity is what it does; a ceiling ends a jump") {
    scene::World world;
    floor_of(world);
    add(world, {at(2, 1, 0, {0.2f, 2, 4}), Collider{}});
    add(world, {at(-5, 2.3f, 0, {3, 0.2f, 3}), Collider{}});
    const EntityId walker = add(world, {at(0, 0.9f, 0), CharacterController{}}), jumper = add(world, {at(-5, 0.9f, 0), CharacterController{.jump_speed = 6}});
    physics::World physics;
    run(physics, world, 30);
    CHECK(physics.motion(walker)->velocity.y == 0);
    REQUIRE(physics.move(walker, {3, 0, 0}, false));
    run(physics, world, 10);
    CHECK(physics.motion(walker)->velocity.x == doctest::Approx(3).epsilon(0.05));
    run(physics, world, 90);
    CHECK(std::abs(physics.motion(walker)->velocity.x) < 0.05f);

    REQUIRE(physics.move(jumper, {}, true));
    int high = 0;
    for (int i = 0; i < 60; ++i) {
        run(physics, world, 1);
        high += where(world, jumper).y > 1.25f ? 1 : 0;
    }
    CHECK(high < 12);
    CHECK_FALSE(physics.blocked(jumper));
    REQUIRE(world.set(jumper, at(2, 0.9f, 0)));
    physics.sync(world);
    CHECK(physics.blocked(jumper));
}

TEST_CASE("a wheel may turn fast; asking for more than the limit is refused") {
    scene::World world;
    const EntityId wheel = add(world, {at(0, 5, 0), Collider{.shape = ColliderShape::sphere}, RigidBody{.gravity_scale = 0, .angular_damping = 0}});
    physics::World physics;
    run(physics, world, 1);
    REQUIRE(physics.set_motion(wheel, std::nullopt, Vec3{200, 0, 0}));
    run(physics, world, 10);
    CHECK(physics.motion(wheel)->angular.x == doctest::Approx(200).epsilon(0.01));
    CHECK_FALSE(physics.set_motion(wheel, std::nullopt, Vec3{1000, 0, 0}));
    CHECK_FALSE(physics.set_motion(wheel, Vec3{600, 0, 0}));
    CHECK_FALSE(physics.impulse(wheel, {1e5f, 0, 0}));
}

}  // namespace

namespace {

TEST_CASE("what never moves is read again only when something bears on it") {
    int asked = 0;
    auto quad = std::make_shared<physics::Geometry>(physics::Geometry{{{-20, 0, -20}, {-20, 0, 20}, {20, 0, 20}, {20, 0, -20}}, {0, 1, 2, 0, 2, 3}});
    physics::World physics([&](std::string_view) -> std::shared_ptr<const physics::Geometry> {
        ++asked;
        return quad;
    });
    scene::World world;
    const EntityId house = add(world, {at(0, 0, 0)});
    const EntityId floor = add(world, {at(0, 0, 0), Collider{.shape = ColliderShape::mesh}, scene::MeshRenderer{.mesh = "a"}}, house);
    const EntityId crate = add(world, {at(0, 1, 0), Collider{}, RigidBody{}});
    const EntityId lamp = add(world, {at(3, 3, 0)});
    run(physics, world, 120);
    CHECK(asked == 1);
    CHECK(where(world, crate).y == doctest::Approx(0.5).epsilon(0.05));

    // Changes that do not bear on it.
    REQUIRE(world.set(lamp, at(4, 3, 0)));
    REQUIRE(world.set(floor, scene::MeshRenderer{.mesh = "a", .camera_visible = false}));
    run(physics, world, 1);
    CHECK(asked == 2);  // a mesh collider without a mesh of its own takes the renderer's: that is read again
    REQUIRE(world.set(floor, Collider{.shape = ColliderShape::mesh, .mesh = "a"}));
    run(physics, world, 1);
    CHECK(asked == 3);
    REQUIRE(world.set(floor, scene::MeshRenderer{.mesh = "a"}));
    REQUIRE(world.set(lamp, at(5, 3, 0)));
    run(physics, world, 30);
    CHECK(asked == 3);

    // What does: the parent moves, a collider comes and goes, the meshes change.
    REQUIRE(world.set(house, at(0, -1, 0)));
    run(physics, world, 90);
    CHECK(asked == 4);
    CHECK(where(world, crate).y == doctest::Approx(-0.5).epsilon(0.05));
    const EntityId shelf = add(world, {at(0, 1, 0), Collider{}});
    run(physics, world, 1);
    CHECK(asked == 5);
    CHECK(physics.bodies() == 3);
    REQUIRE(world.destroy(shelf));
    run(physics, world, 1);
    CHECK(physics.bodies() == 2);
    quad = std::make_shared<physics::Geometry>(*quad);
    for (Vec3& p : quad->positions) p.y -= 1;
    run(physics, world, 1);
    CHECK(asked == 6);
    physics.meshes_changed();
    run(physics, world, 90);
    CHECK(asked == 7);
    CHECK(where(world, crate).y == doctest::Approx(-1.5).epsilon(0.05));
}

TEST_CASE("another world with the same numbers is read anew") {
    scene::World world;
    const EntityId ground = floor_of(world);
    add(world, {at(0, 3, 0), Collider{}, RigidBody{}});
    physics::World physics;
    scene::World one = world.fork(), other = world.fork();
    REQUIRE(one.set(ground, at(0, -0.5f, 0, {40, 1, 40})));
    REQUIRE(other.set(ground, at(100, -0.5f, 0, {40, 1, 40})));
    physics.sync(one);
    CHECK(physics.raycast(one, {10, 1, 0}, {0, -1, 0}, 10));
    REQUIRE(one.set(ground, at(0, -0.5f, 0, {40, 1, 40})));
    physics.sync(other);
    CHECK_FALSE(physics.raycast(other, {10, 1, 0}, {0, -1, 0}, 10));
}

}  // namespace
