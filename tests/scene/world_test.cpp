#include <array>

#include "aether/scene/world.h"
#include "support.h"

using namespace aether;
using namespace aether::scene;
using test::errors;
using test::has_path;
using test::ok;

namespace {
EntityId named(World& world, const char* name, EntityId parent = {}) {
    return ok(world.create({Name{name}}, parent));
}
Transform at(float x, float y, float z) { return Transform{.position = {x, y, z}}; }
}  // namespace

TEST_CASE("create, read, change, remove") {
    World world;
    const EntityId e = ok(world.create({at(1, 2, 3), Name{"cube"}}));
    CHECK(e == EntityId{1});
    CHECK(world.revision() == 1);
    CHECK(world.get<Transform>(e)->position == Vec3{1, 2, 3});
    CHECK(world.get<Camera>(e) == nullptr);
    CHECK(world.record(e)->components.front().index() == 0);  // type order

    ok(world.set(e, PointLight{.lumens = 100}));
    CHECK(world.get<PointLight>(e)->lumens == 100);
    ok(world.remove(e, ComponentType::point_light));
    CHECK(world.get<PointLight>(e) == nullptr);
    CHECK_FALSE(world.remove(e, ComponentType::point_light));
    CHECK_FALSE(world.set(EntityId{99}, Camera{}));
    CHECK_FALSE(world.create({Camera{}, Camera{}}));
    CHECK_FALSE(world.create({}, EntityId{99}));
}

TEST_CASE("failed calls change nothing") {
    World world;
    const EntityId e = ok(world.create({Name{"a"}, Material{}}));
    const auto before = world.revision();
    CHECK(has_path(errors(world.set(e, Material{.roughness = 2})), "Material.roughness"));
    const auto all = errors(world.patch(e, "Material", Json::make_object().set("roughness", 0.1).set("metallic", 7),
                                        "ops[0].set.Material"));
    CHECK(has_path(all, "ops[0].set.Material.metallic"));
    CHECK(world.get<Material>(e)->roughness == 0.5f);
    CHECK_FALSE(world.patch(e, "Nope", Json::make_object()));
    CHECK_FALSE(world.create({Name{"a"}}));
    CHECK(world.revision() == before);
    CHECK(world.size() == 1);
    CHECK(world.next_id() == 2);
}

TEST_CASE("paths are unique among siblings") {
    World world;
    const EntityId village = named(world, "village");
    const EntityId inn = named(world, "inn", village);
    const EntityId door = named(world, "door", inn);
    CHECK(world.path(door) == "/village/inn/door");
    CHECK(world.find_path("/village/inn/door") == door);
    CHECK(ok(world.resolve("/village/inn")) == inn);
    CHECK(ok(world.resolve(to_string(inn))) == inn);
    for (const char* bad : {"", "/", "village", "/village/", "//village", "/village//inn", "/nope"}) {
        CAPTURE(bad);
        CHECK_FALSE(world.resolve(bad));
    }

    CHECK(has_path(errors(world.create({Name{"inn"}}, village)), "Name.value"));
    const EntityId other = named(world, "inn");  // same name, different parent
    CHECK(has_path(errors(world.set_parent(other, village)), "parent"));
    CHECK(world.set(door, Name{"door"}));  // keeping its own name is no clash
    const EntityId window = named(world, "window", inn);
    CHECK(has_path(errors(world.set(window, Name{"door"})), "Name.value"));

    ok(world.set(inn, Name{"tavern"}));  // rename moves the subtree
    CHECK(world.path(door) == "/village/tavern/door");
    CHECK_FALSE(world.find_path("/village/inn"));
    ok(world.remove(inn, ComponentType::name));
    CHECK_FALSE(world.path(door));
    CHECK_FALSE(world.find_path("/village/tavern/door"));
}

TEST_CASE("cyclic parenting and excessive depth are refused") {
    World world;
    const EntityId a = named(world, "a");
    const EntityId b = named(world, "b", a);
    const EntityId c = named(world, "c", b);
    CHECK(has_path(errors(world.set_parent(a, a)), "parent"));
    CHECK(has_path(errors(world.set_parent(a, c)), "parent"));
    CHECK(world.parent(a) == EntityId{});

    EntityId tip = c;
    for (std::size_t i = 3; i < kMaxHierarchyDepth; ++i) tip = ok(world.create({}, tip));
    CHECK(errors(world.create({}, tip)).front().code == ErrorCode::limit_exceeded);
    const EntityId pair = ok(world.create());
    ok(world.create({}, pair));
    const EntityId above_tip = world.parent(tip);
    CHECK(errors(world.set_parent(pair, above_tip)).front().code == ErrorCode::limit_exceeded);
    ok(world.set_parent(pair, world.parent(above_tip)));
}

TEST_CASE("world transforms follow the hierarchy") {
    World world;
    const EntityId root =
        ok(world.create({Transform{.position = {10, 0, 0}, .rotation = quat_from_euler(0, 1.5707963f, 0),
                                   .scale = {2, 2, 2}}}));
    const EntityId plain = ok(world.create({}, root));  // no Transform: identity
    const EntityId leaf = ok(world.create({at(1, 0, 0)}, plain));
    const Vec3 p = transform_point(*world.world_transform(leaf), {});
    CHECK(p.x == doctest::Approx(10));
    CHECK(p.z == doctest::Approx(-2));
    const auto all = world.world_transforms();
    REQUIRE(all.size() == 3);
    CHECK(all[0].first == root);
    CHECK(all[2].first == leaf);
    CHECK(all[2].second == *world.world_transform(leaf));
    CHECK_FALSE(world.world_transform(EntityId{99}));
}

TEST_CASE("deleting a parent removes the subtree, and it can be revived under the same IDs") {
    World world;
    const EntityId house = named(world, "house");
    const EntityId room = named(world, "room", house);
    const EntityId lamp = ok(world.create({Name{"lamp"}, PointLight{.lumens = 42}}, room));
    const EntityId tree = named(world, "tree");
    const auto removed = ok(world.destroy(house));
    REQUIRE(removed.size() == 3);
    CHECK(removed.front().id == house);
    CHECK(world.size() == 1);
    CHECK_FALSE(world.alive(lamp));
    CHECK_FALSE(world.find_path("/house/room/lamp"));
    CHECK(world.children({}) == std::vector{tree});
    CHECK_FALSE(world.destroy(house));

    const EntityId fresh = named(world, "house");  // the name is free; the ID is not reused
    CHECK(fresh.value > lamp.value);
    CHECK(has_path(errors(world.revive(removed)), "entities[0].components.Name.value"));
    CHECK(world.size() == 2);
    ok(world.destroy(fresh));
    ok(world.revive(removed));
    CHECK(world.find_path("/house/room/lamp") == lamp);
    CHECK(world.get<PointLight>(lamp)->lumens == 42);
    CHECK(has_path(errors(world.revive(removed)), "entities[0].id"));  // already alive
}

TEST_CASE("revive refuses hostile records") {
    World world;
    const EntityId a = ok(world.create());
    const EntityId b = ok(world.create());
    ok(world.destroy(a));
    ok(world.destroy(b));
    const auto check = [&](std::vector<EntityRecord> records, const char* path) {
        CAPTURE(path);
        CHECK(has_path(errors(world.revive(records)), path));
        CHECK(world.size() == 0);
    };
    check({{.id = EntityId{50}, .parent = {}, .components = {}}}, "entities[0].id");  // never issued
    check({{.id = {}, .parent = {}, .components = {}}}, "entities[0].id");
    check({{.id = a, .parent = {}, .components = {}}, {.id = a, .parent = {}, .components = {}}}, "entities[1].id");
    check({{.id = a, .parent = EntityId{77}, .components = {}}}, "entities[0].parent");
    check({{.id = a, .parent = a, .components = {}}}, "entities[0].parent");
    check({{.id = a, .parent = b, .components = {}}, {.id = b, .parent = a, .components = {}}}, "entities[0].parent");
    check({{.id = a, .parent = {}, .components = {Material{.opacity = 3}}}},
          "entities[0].components.Material.opacity");
}

TEST_CASE("versions track each component and the structure") {
    World world;
    const EntityId e = ok(world.create({Name{"a"}, Transform{}}));
    const EntityId p = ok(world.create());
    const auto created = world.component_version(e, ComponentType::transform);
    CHECK(created == 1);
    CHECK(world.component_version(e, ComponentType::material) == 0);
    ok(world.set(e, Material{}));
    CHECK(world.component_version(e, ComponentType::material) == world.revision());
    CHECK(world.component_version(e, ComponentType::transform) == created);
    CHECK(world.structure_version(e) == 1);
    ok(world.set_parent(e, p));
    CHECK(world.structure_version(e) == world.revision());
    ok(world.remove(e, ComponentType::material));
    CHECK(world.component_version(e, ComponentType::material) == world.revision());
    ok(world.destroy(e));
    CHECK(world.component_version(e, ComponentType::transform) == 0);
}

TEST_CASE("query by components") {
    World world;
    const EntityId a = ok(world.create({Transform{}, PointLight{}}));
    const EntityId b = ok(world.create({Transform{}}));
    const EntityId c = ok(world.create({PointLight{}}));
    const std::array both{ComponentType::transform, ComponentType::point_light};
    const std::array lights{ComponentType::point_light};
    const std::array cameras{ComponentType::camera};
    CHECK(world.query(both) == std::vector{a});
    CHECK(world.query(lights) == std::vector{a, c});
    CHECK(world.query(cameras).empty());
    CHECK(world.query({}) == std::vector{a, b, c});
}

TEST_CASE("a forked world is independent and never collides on IDs") {
    World authored;
    const EntityId a = ok(authored.create({Name{"a"}, at(1, 0, 0)}));
    World running = authored.fork();
    CHECK(running.revision() == authored.revision());
    CHECK(running.find_path("/a") == a);
    CHECK(running.component_version(a, ComponentType::transform) == 1);

    ok(running.set(a, at(5, 0, 0)));
    CHECK(authored.get<Transform>(a)->position.x == 1);
    const EntityId spawned = ok(running.create());
    const EntityId added = ok(authored.create());
    CHECK(spawned != added);
    CHECK(running.alive(a));
    ok(running.destroy(a));
    CHECK(authored.alive(a));
    CHECK(authored.find_path("/a") == a);
}

TEST_CASE("many siblings deleted one by one stay consistent") {
    World world;
    const EntityId root = named(world, "root");
    std::vector<EntityId> ids;
    for (int i = 0; i < 200; ++i) ids.push_back(named(world, std::to_string(i).c_str(), root));
    for (std::size_t i = 0; i < ids.size(); i += 3) ok(world.destroy(ids[i]));
    const auto left = world.children(root);
    CHECK(left.size() == 133);
    for (const EntityId id : left) CHECK(world.find_path(*world.path(id)) == id);
}

TEST_CASE("the list of changes says what was stamped since a revision, within one world") {
    World world;
    const EntityId a = *world.create({Transform{}});
    const std::uint64_t then = world.revision();
    CHECK(world.changes_since(then)->empty());
    REQUIRE(world.set(a, Transform{.position = {1, 0, 0}}));
    const EntityId b = *world.create({}, a);
    REQUIRE(world.destroy(b));
    const auto changes = world.changes_since(then);
    REQUIRE(changes);
    REQUIRE(changes->size() == 3);
    CHECK((*changes)[0].id == a);
    CHECK((*changes)[0].components == 1u << static_cast<unsigned>(ComponentType::transform));
    CHECK_FALSE((*changes)[0].structure);
    CHECK((*changes)[2].id == b);
    CHECK((*changes)[2].structure);
    World fork = world.fork();
    CHECK(fork.lineage() != world.lineage());
    CHECK_FALSE(fork.changes_since(then));
    CHECK(fork.changes_since(world.revision())->empty());
    const std::uint64_t own = fork.lineage();
    const World moved = std::move(fork);
    CHECK(moved.lineage() == own);
}
