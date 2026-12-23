#include <doctest/doctest.h>

#include "aether/scene/world.h"

using namespace aether;
using namespace aether::scene;

namespace {
EntityRecord named(EntityId id, const char* name, EntityId parent = {}) {
    return {.id = id, .parent = parent, .components = {Name{name}}};
}
}  // namespace

TEST_CASE("apply swaps names and reparents as one revision") {
    World w;
    const EntityId a = *w.create({Name{"a"}});
    const EntityId b = *w.create({Name{"b"}});
    const auto revision = w.revision();
    const auto parent_version = w.structure_version(a);
    const std::vector<EntityRecord> swap{named(a, "b"), named(b, "a")};
    REQUIRE(w.apply(swap, {}));
    CHECK(w.revision() == revision + 1);
    CHECK(w.find_path("/a") == b);
    CHECK(w.find_path("/b") == a);
    CHECK(w.structure_version(a) == parent_version);
    // Equal content is not a mutation.
    REQUIRE(w.apply(swap, {}));
    CHECK(w.revision() == revision + 1);
}

TEST_CASE("apply is all or nothing") {
    World w;
    const EntityId a = *w.create({Name{"a"}});
    const EntityId b = *w.create({Name{"b"}}, a);
    const EntityId c = *w.create({Name{"c"}});
    const auto revision = w.revision();
    const std::vector<EntityId> only_a{a};
    CHECK_FALSE(w.apply({}, only_a));  // b would be orphaned
    CHECK_FALSE(w.apply(std::vector{named(a, "a", b)}, {}));  // cycle
    CHECK_FALSE(w.apply(std::vector{named(c, "a")}, {}));     // name taken
    CHECK_FALSE(w.apply(std::vector{named(EntityId{99}, "z")}, {}));  // never issued
    CHECK(w.revision() == revision);
    const std::vector<EntityRecord> move{named(b, "b", c)};
    REQUIRE(w.apply(move, only_a));
    CHECK_FALSE(w.alive(a));
    CHECK(w.path(b) == "/c/b");
}

TEST_CASE("apply enforces the depth limit across a moved subtree") {
    World w;
    EntityId top{};
    for (std::size_t i = 0; i < kMaxHierarchyDepth - 1; ++i) top = *w.create({}, top);
    const EntityId root = *w.create();
    const EntityId child = *w.create({}, root);
    CHECK_FALSE(w.apply(std::vector{EntityRecord{.id = root, .parent = top, .components = {}}}, {}));
    // Touching the child without moving it must not hide it from the check.
    const std::vector<EntityRecord> both{{.id = root, .parent = top, .components = {}},
                                         {.id = child, .parent = root, .components = {Name{"x"}}}};
    CHECK_FALSE(w.apply(both, {}));
    CHECK(w.parent(root) == EntityId{});
}
