#include <thread>

#include "aether/core/json.h"
#include "aether/scene/diff.h"
#include "aether/scene/serialize.h"
#include "support.h"

using namespace aether;
using namespace aether::scene;
using test::ok;

namespace {
std::string text_of(const World& world) { return ok(save_scene(world)); }
}  // namespace

TEST_CASE("snapshots are immutable and share unchanged entities") {
    World world;
    const EntityId a = ok(world.create({Name{"a"}}));
    const EntityId b = ok(world.create({Name{"b"}}));
    const Snapshot first = world.snapshot();
    ok(world.set(a, Name{"z"}));
    const Snapshot second = world.snapshot();
    CHECK(std::get<Name>(first.find(a)->components[0]).value == "a");
    CHECK(first.find(b) == second.find(b));
    CHECK(first.find(a) != second.find(a));
    CHECK(first.find(EntityId{9}) == nullptr);
    CHECK(Snapshot{}.size() == 0);
}

TEST_CASE("diff reports added, removed and changed") {
    World world;
    const EntityId a = ok(world.create({Name{"a"}, Material{}}));
    const EntityId b = ok(world.create({Name{"b"}}));
    const Snapshot before = world.snapshot();
    ok(world.set(a, Material{.roughness = 0.9f}));
    ok(world.set(a, Camera{}));
    ok(world.destroy(b));
    const EntityId c = ok(world.create({}, a));
    const SceneDiff d = diff(before, world.snapshot());
    REQUIRE(d.added.size() == 1);
    CHECK(d.added[0].id == c);
    REQUIRE(d.removed.size() == 1);
    CHECK(d.removed[0].id == b);
    REQUIRE(d.changed.size() == 1);
    REQUIRE(d.changed[0].components.size() == 2);
    CHECK_FALSE(d.changed[0].components[0].before);  // Camera added
    CHECK(d.changed[0].components[1].fields == std::vector<std::string_view>{"roughness"});
    CHECK(to_json(d).find("changed")->as_array()->size() == 1);
    CHECK(diff(before, before).empty());

    // A change that is undone by hand is no difference.
    const Snapshot now = world.snapshot();
    ok(world.set(a, Name{"q"}));
    ok(world.set(a, Name{"a"}));
    CHECK(diff(now, world.snapshot()).empty());
}

TEST_CASE("restore handles swapped names and inverted hierarchies") {
    World world;
    const EntityId a = ok(world.create({Name{"a"}}));
    const EntityId b = ok(world.create({Name{"b"}}, a));
    const EntityId x = ok(world.create({Name{"x"}}));
    const EntityId y = ok(world.create({Name{"y"}}));
    const Snapshot before = world.snapshot();
    const std::string text = text_of(world);

    ok(world.set_parent(b, {}));
    ok(world.set_parent(a, b));
    ok(world.set(x, Name{"t"}));
    ok(world.set(y, Name{"x"}));
    ok(world.set(x, Name{"y"}));
    const auto moved = world.revision();
    const auto untouched = world.component_version(y, ComponentType::transform);

    ok(world.restore(before));
    CHECK(world.revision() == moved + 1);
    CHECK(diff(before, world.snapshot()).empty());
    CHECK(world.find_path("/a/b") == b);
    CHECK(world.find_path("/x") == x);
    CHECK(world.find_path("/y") == y);
    CHECK(world.component_version(y, ComponentType::transform) == untouched);
    CHECK(world.component_version(y, ComponentType::name) == world.revision());
    CHECK(world.structure_version(b) == world.revision());
    CHECK(world.structure_version(x) < moved);
    // Restoring what is already there changes nothing.
    ok(world.restore(before));
    CHECK(world.revision() == moved + 1);
    CHECK(text_of(world) == text);
}

TEST_CASE("restore after many random edits") {
    World world;
    std::uint64_t state = 7;
    const auto random = [&](std::size_t n) {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<std::size_t>((state >> 33) % n);
    };
    const auto edit = [&] {
        const auto ids = world.entities();
        const EntityId any = ids.empty() ? EntityId{} : ids[random(ids.size())];
        const EntityId other = ids.empty() ? EntityId{} : ids[random(ids.size())];
        const std::string name = "n" + std::to_string(random(30));
        // Many of these are refused (clashes, cycles), which is part of the test.
        switch (random(8)) {
            case 0:
            case 1: (void)world.create({Name{name}, Transform{}}, random(2) ? any : EntityId{}); break;
            case 2: if (any && random(3) == 0) (void)world.destroy(any); break;
            case 3: (void)world.set_parent(any, random(4) ? other : EntityId{}); break;
            case 4: (void)world.set(any, Name{name}); break;
            case 5: (void)world.set(any, Material{.roughness = static_cast<float>(random(10)) / 10}); break;
            case 6: (void)world.remove(any, random(2) ? ComponentType::name : ComponentType::material); break;
            default: (void)world.set(any, Transform{.position = {static_cast<float>(random(100)), 0, 0}}); break;
        }
    };
    std::vector<std::pair<Snapshot, std::string>> saved;
    std::uint64_t highest = 0;
    for (int round = 0; round < 8; ++round) {
        for (int i = 0; i < 400; ++i) edit();
        saved.emplace_back(world.snapshot(), text_of(world));
    }
    highest = world.next_id();
    for (const std::size_t pick : {0u, 7u, 3u, 3u, 6u, 1u}) {
        CAPTURE(pick);
        const auto before = world.revision();
        ok(world.restore(saved[pick].first));
        CHECK(world.revision() >= before);
        CHECK(world.next_id() == highest);  // restore never frees IDs
        CHECK(diff(saved[pick].first, world.snapshot()).empty());
        // Same bytes apart from next_id, which only moves forward.
        const auto body = [](const std::string& s) { return s.substr(s.find("\"entities\"")); };
        CHECK(body(text_of(world)) == body(saved[pick].second));
        for (const EntityId id : world.entities()) {
            if (const auto path = world.path(id)) CHECK(world.find_path(*path) == id);
            for (const EntityId child : world.children(id)) CHECK(world.parent(child) == id);
        }
    }
}

TEST_CASE("snapshots and forks can be used on other threads") {
    World world;
    for (int i = 0; i < 200; ++i) ok(world.create({Transform{}}));
    World running = world.fork();
    const Snapshot snapshot = world.snapshot();
    std::jthread sim([&] {
        for (int i = 0; i < 200; ++i) {
            CHECK(running.create());
            (void)running.snapshot();
        }
    });
    std::jthread reader([&] {
        for (const auto& record : snapshot.records()) CHECK(record->components.size() == 1);
    });
    for (int i = 0; i < 200; ++i) ok(world.create());
    sim.join();
    reader.join();
    CHECK(world.next_id() == 601);
    CHECK(world.size() == 400);
}
