#include <utility>

#include "aether/core/json.h"
#include "aether/scene/diff.h"
#include "aether/scene/serialize.h"
#include "aether/scene/world.h"
#include "support.h"

using namespace aether;
using namespace aether::scene;
using test::errors;
using test::has_path;
using test::ok;

// Allocation failure terminates: no mutator lets an exception leave a World half changed.
static_assert(noexcept(std::declval<World&>().create()));
static_assert(noexcept(std::declval<World&>().destroy({})));
static_assert(noexcept(std::declval<World&>().revive({})));
static_assert(noexcept(std::declval<World&>().apply({}, {})));
static_assert(noexcept(std::declval<World&>().set({}, Camera{})));
static_assert(noexcept(std::declval<World&>().remove({}, ComponentType::camera)));
static_assert(noexcept(std::declval<World&>().set_parent({}, {})));
static_assert(noexcept(std::declval<World&>().restore(Snapshot{})));
static_assert(noexcept(std::declval<World&>().snapshot()));
static_assert(noexcept(std::declval<World&>().fork()));

TEST_CASE("the entity limit refuses every way of growing, before anything changes") {
    World w;
    CHECK(w.entity_limit() == kMaxEntities);
    w.set_entity_limit(kMaxEntities * 2);
    CHECK(w.entity_limit() == kMaxEntities);
    const EntityId a = ok(w.create({Name{"a"}}));
    const EntityId b = ok(w.create({Name{"b"}}));
    const Snapshot two = w.snapshot();
    const auto removed = ok(w.destroy(b));
    w.set_entity_limit(1);
    const auto revision = w.revision();

    CHECK(errors(w.create()).front().code == ErrorCode::limit_exceeded);
    CHECK(errors(w.revive(removed)).front().code == ErrorCode::limit_exceeded);
    CHECK(errors(w.restore(two)).front().code == ErrorCode::limit_exceeded);
    CHECK(errors(w.apply(removed, {})).front().code == ErrorCode::limit_exceeded);
    CHECK(w.revision() == revision);
    CHECK(w.size() == 1);
    CHECK(w.next_id() == b.value + 1);
    CHECK(w.fork().entity_limit() == 1);
    // Replacing one entity by another stays within the limit.
    CHECK(w.apply(removed, std::vector{a}));

    w.set_entity_limit(0);  // below what is already there: existing content stays editable
    CHECK(w.set(b, Name{"c"}));
    const Snapshot one = w.snapshot();
    CHECK(w.set(b, Name{"d"}));
    CHECK(w.restore(one));
}

TEST_CASE("more than the maximum is refused by from_records and load") {
    std::vector<EntityRecord> records(kMaxEntities + 1);
    for (std::size_t i = 0; i < records.size(); ++i) records[i].id = EntityId{i + 1};
    CHECK(errors(World::from_records(records, kMaxEntities + 2)).front().code == ErrorCode::limit_exceeded);

    std::string text = R"({"format":"aether.scene","version":1,"next_id":"e_0000000000000001","entities":[)";
    for (std::size_t i = 0; i <= kMaxEntities; ++i) text += "0,";
    text.back() = ']';
    text += '}';
    const auto all = errors(load_scene(text));
    CHECK(all.size() == 1);
    CHECK(all.front().code == ErrorCode::limit_exceeded);
}

TEST_CASE("running out of IDs leaves a scene that still saves and loads") {
    const std::string last = to_string(EntityId{kMaxEntityId - 1});
    World w = ok(load_scene(R"({"format":"aether.scene","version":1,"next_id":")" + last + R"(","entities":[]})"));
    const EntityId only = ok(w.create({Name{"last"}}));
    CHECK(only.value == kMaxEntityId - 1);
    CHECK(errors(w.create()).front().code == ErrorCode::limit_exceeded);
    CHECK(w.next_id() == kMaxEntityId);
    World again = ok(load_scene(ok(save_scene(w))));
    CHECK(again.alive(only));
    CHECK_FALSE(again.create());
    CHECK(World::from_records(std::vector{*w.record(only)}, w.next_id()));
    CHECK_FALSE(World::from_records({}, kMaxEntityId + 1));
}

TEST_CASE("a scene too large to load is not produced") {
    World w;
    for (int i = 0; i < 20; ++i) ok(w.create({Transform{}}));
    const std::string text = ok(save_scene(w));
    CHECK(ok(save_scene(w, {.max_bytes = text.size()})) == text);
    CHECK(errors(save_scene(w, {.max_bytes = text.size() - 1})).front().code == ErrorCode::limit_exceeded);
    CHECK(errors(save_scene(w, {.max_bytes = 100})).front().code == ErrorCode::limit_exceeded);
}

TEST_CASE("errors never echo unbounded input") {
    World w;
    const EntityId e = ok(w.create());
    const std::string huge(10'000'000, 'x');
    const auto size = [](const Errors& all) { return write_json(to_json(all)).size(); };
    CHECK(size(errors(w.patch(e, huge, Json::make_object()))) < 4000);
    CHECK(size(errors(w.patch(e, "Material", Json::make_object().set("roughness", 7), huge))) < 4000);
    CHECK(size(errors(w.set(e, Material{.roughness = 7}, huge))) < 4000);
    CHECK(size(errors(w.patch(e, "Material", Json::make_object().set(huge, huge)))) < 4000);
    CHECK(size(errors(w.resolve("/" + huge))) < 4000);
    const std::vector<EntityRecord> twins{{.id = e, .parent = {}, .components = {Name{huge}}},
                                          {.id = e, .parent = {}, .components = {Name{huge}}}};
    for (const Error& each : errors(World::from_records(twins, 100))) CHECK(size({each}) < 4000);
    Errors raw;
    add_error(raw, {.message = huge, .path = huge, .got = Json(huge), .hint = huge});
    CHECK(raw.front().message.size() <= kMaxErrorText);
    CHECK(size(raw) < 4000);
    CHECK(size({Error{.message = huge, .got = Json(huge)}}) < 4000);
}

TEST_CASE("restore relinks without duplicates and stamps what it changes") {
    World w;
    const EntityId root = ok(w.create({Name{"root"}}));
    const EntityId child = ok(w.create({Name{"c"}, Material{}}, root));
    const Snapshot s = w.snapshot();
    ok(w.set(child, Name{"renamed"}));
    ok(w.set(child, Camera{}));
    ok(w.restore(s));
    CHECK(w.children(root) == std::vector{child});
    CHECK_FALSE(w.find_path("/root/renamed"));
    CHECK(w.component_version(child, ComponentType::camera) == w.revision());
    CHECK(w.component_version(child, ComponentType::name) == w.revision());
    CHECK(w.component_version(child, ComponentType::material) == 2);
}

TEST_CASE("failed calls do not move the revision") {
    World w;
    const EntityId a = ok(w.create({Name{"a"}}));
    const EntityId b = ok(w.create({Name{"a"}}, a));
    const auto revision = w.revision();
    CHECK_FALSE(w.set_parent(b, {}));
    CHECK_FALSE(w.remove(a, ComponentType::camera));
    CHECK_FALSE(w.revive(std::vector{*w.record(a)}));
    CHECK_FALSE(w.create({Name{"a"}}));
    CHECK(w.revision() == revision);
    CHECK(w.next_id() == b.value + 1);
}

TEST_CASE("revive counts depth under a living parent") {
    World w;
    EntityId tip{};
    EntityId at250{};
    EntityId at251{};
    for (std::size_t i = 1; i <= kMaxHierarchyDepth; ++i) {
        tip = ok(w.create({}, tip));
        if (i == 250) at250 = tip;
        if (i == 251) at251 = tip;
    }
    EntityId six = ok(w.create());
    const EntityId top = six;
    for (int i = 1; i < 6; ++i) six = ok(w.create({}, six));
    auto records = ok(w.destroy(top));
    records.front().parent = at251;
    CHECK(errors(w.revive(records)).front().code == ErrorCode::limit_exceeded);
    records.front().parent = at250;
    CHECK(w.revive(records));
}

TEST_CASE("a fork keeps roots and names") {
    World w;
    const EntityId a = ok(w.create({Name{"a"}}));
    const EntityId b = ok(w.create({Name{"b"}}));
    const World f = w.fork();
    CHECK(f.children({}) == std::vector{a, b});
    CHECK(f.world_transforms().size() == 2);
    CHECK(f.find_path("/b") == b);
}

TEST_CASE("restoring another world's snapshot reserves its IDs") {
    World other;
    ok(other.create());
    const EntityId second = ok(other.create());
    World w;
    ok(w.restore(other.snapshot()));
    CHECK(w.next_id() == second.value + 1);
    CHECK(ok(w.create()).value > second.value);
}

TEST_CASE("typed writes normalise rotations and enforce string rules") {
    World w;
    const EntityId e = ok(w.create({Transform{}}));
    ok(w.set(e, Transform{.rotation = {0, 0, 0, 2}}));
    CHECK(w.get<Transform>(e)->rotation == Quat{});
    CHECK_FALSE(w.set(e, Name{"\xC0\xAF"}));  // overlong '/'
    CHECK(w.set(e, Name{std::string(255, 'n')}));
    CHECK_FALSE(w.set(e, Name{std::string(256, 'n')}));
    CHECK(w.set(e, MeshRenderer{.mesh = std::string(4096, 'm')}));
    CHECK_FALSE(w.set(e, MeshRenderer{.mesh = std::string(4097, 'm')}));
}

TEST_CASE("an unreadable parent ID is an error, not a root") {
    const auto all = errors(load_scene(
        R"({"format":"aether.scene","version":1,"next_id":"e_0000000000000009","entities":[{"id":"e_0000000000000001","parent":"nope"}]})"));
    CHECK(has_path(all, "entities[0].parent"));
}
