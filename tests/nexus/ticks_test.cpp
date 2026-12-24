// What systems hear of a run, and what pictures between two ticks show.
#include <chrono>

#include "aether/nexus/sim.h"
#include "aether/render/live_scene.h"
#include "aether/render/render_scene.h"
#include "harness.h"

using namespace test;

TEST_CASE("a system hears when the running world is new or gone") {
    struct Listener final : SimSystem {
        int* resets;
        explicit Listener(int* r) : resets(r) {}
        std::string_view name() const override { return "listener"; }
        void tick(SimContext&) override {}
        void reset() override { ++*resets; }
    };
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    int resets = 0;
    engine.add_system(std::make_unique<Listener>(&resets));
    const auto heard = [&](std::string_view command, std::string_view args = "{}") {
        const int before = resets;
        REQUIRE_OK(call(command, args));
        return resets > before;
    };
    CHECK(heard("sim.play"));
    CHECK_FALSE(heard("sim.pause"));
    CHECK_FALSE(heard("sim.step"));
    CHECK(heard("sim.reset"));
    CHECK(heard("sim.step"));
    CHECK(heard("scene.new"));
}

TEST_CASE("between two ticks, what moved is drawn on its way") {
    scene::World world;
    auto id = world.create({scene::Transform{}, scene::MeshRenderer{.mesh = "asset:box"}});
    REQUIRE(id);
    render::Extractor extractor;
    const auto first = extractor.extract(world, 1, 1);
    CHECK(render::between(first, 0.5f) == first);
    REQUIRE(world.set(*id, scene::Transform{.position = {2, 0, 0}}));
    const auto second = extractor.extract(world, 2, 2);
    REQUIRE(second->instances.size() == 1);
    const auto half = render::between(second, 0.5f);
    CHECK(half->instances[0].transform.m[12] == doctest::Approx(1));
    CHECK(half->instances[0].transform.m[0] == doctest::Approx(1));
    CHECK(render::between(second, 1) == second);
}

TEST_CASE("an edit within a tick does not set the picture between ticks back, and a jump is not drawn on the way") {
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/box","set":{"Transform":{}}})"));
    const auto live = engine.live_scene();
    const auto watching = render::LiveScene::watch(live);
    REQUIRE_OK(call("sim.play"));
    REQUIRE_OK(call("sim.pause"));
    REQUIRE_OK(call("sim.step"));
    const auto ticked = live->get();
    REQUIRE_OK(call("entity.create", R"({"path":"/late","set":{"Transform":{}}})"));
    CHECK(live->get().since == ticked.since);

    scene::World world;
    auto id = world.create({scene::Transform{}, scene::MeshRenderer{.mesh = "asset:box"}});
    REQUIRE(id);
    render::Extractor extractor;
    static_cast<void>(extractor.extract(world, 1, 1));
    REQUIRE(world.set(*id, scene::Transform{.position = {100, 0, 0}}));
    const auto jumped = extractor.extract(world, 2, 2);
    CHECK(render::between(jumped, 0.5f)->instances[0].transform.m[12] == doctest::Approx(100));
}
