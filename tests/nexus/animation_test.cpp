#include <chrono>
#include <format>
#include <fstream>
#include <thread>

#include "../animation/figure_gltf.h"
#include "harness.h"

using namespace test;

namespace {

void settle(const Caller& call) {
    for (int i = 0; i < 2000; ++i) {
        call.engine.advance(std::chrono::steady_clock::now());
        if (num(call("status"), "result.assets.pending") == 0) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    FAIL("the import did not finish");
}
Json place(const Caller& call, std::string_view path, std::string_view world = "authored") {
    const Json r = call("scene.query", std::format(R"({{"ids":["{}"],"fields":["Transform"],"world":"{}"}})", path, world));
    REQUIRE_OK(r);
    return at(r, "result.entities.0");
}

}  // namespace

TEST_CASE("an Animator plays in the simulation, sockets follow, and a run repeats exactly") {
    TempDir dir;
    std::ofstream(dir.path / "figure.glb", std::ios::binary) << test::figure_glb();
    Engine engine({.project = dir.path});
    const Caller call{engine};
    const Json imported = call("assets.import", R"({"path":"figure.glb"})");
    REQUIRE_OK(imported);
    settle(call);
    const Json what = call("assets.inspect", R"({"asset":"figure.glb"})");
    REQUIRE_OK(what);
    CHECK(str(what, "result.clips.0.ref") == "figure.glb#animation/Lean");
    CHECK(num(what, "result.clips.0.seconds") == doctest::Approx(1));
    CHECK(str(what, "result.joints.1") == "hand");
    REQUIRE_OK(call("assets.instantiate", R"({"asset":"figure.glb","name":"one"})"));
    CHECK_FALSE(ok(call("sim.animation", R"({"entity":"/one"})")));  // no run yet
    REQUIRE_OK(call("entity.set", R"({"entity":"/one","set":{"Animator":{"clip":"figure.glb#animation/Lean","loop":false}}})"));

    const std::string before = aether::write_json(place(call, "/one/hand"));
    REQUIRE_OK(call("sim.step", R"({"ticks":30})"));
    const Json half = call("sim.animation", R"({"entity":"/one"})");
    REQUIRE_OK(half);
    CHECK(num(half, "result.playing.0.seconds") == doctest::Approx(0.5));
    CHECK(num(half, "result.playing.0.length") == doctest::Approx(1));
    const Json hand = place(call, "/one/hand", "running");
    CAPTURE(aether::write_json(hand));
    CHECK(num(hand, "components.Transform.position.0") == doctest::Approx(-0.7071).epsilon(0.002));
    CHECK(num(hand, "components.Transform.position.1") == doctest::Approx(0.7071).epsilon(0.002));
    CHECK(aether::write_json(place(call, "/one/hand")) == before);  // the authored world is as it was

    REQUIRE_OK(call("sim.step", R"({"ticks":60})"));
    CHECK(aether::write_json(call("sim.animation", R"({"entity":"/one"})")).contains(R"("ended":true)"));

    // Set while it runs: the other clip goes over within its blend time.
    REQUIRE_OK(call("entity.set", R"({"entity":"/one","set":{"Animator":{"clip":"figure.glb#animation/Rise"}}})"));
    REQUIRE_OK(call("sim.step", R"({"ticks":3})"));
    const Json both = call("sim.animation", R"({"entity":"/one"})");
    CHECK(str(both, "result.playing.0.clip").ends_with("Lean"));
    CHECK(str(both, "result.playing.1.clip").ends_with("Rise"));
    CHECK(num(both, "result.playing.1.weight") == doctest::Approx(0.25).epsilon(0.01));

    // The same clip again, by its name alone.
    REQUIRE_OK(call("sim.step", R"({"ticks":60})"));
    const auto play = [&](std::string_view rest) { return call("animator.play", std::format(R"({{"entity":"/one",{}}})", rest)); };
    const Json again = play(R"("clip":"Rise","blend":0.1)");
    REQUIRE_OK(again);
    CHECK(str(again, "result.clip") == "figure.glb#animation/Rise");
    REQUIRE_OK(call("sim.step", R"({"ticks":3})"));
    const Json stroke = call("sim.animation", R"({"entity":"/one"})");
    CHECK(num(stroke, "result.playing.1.seconds") == doctest::Approx(0.05));
    CHECK(num(stroke, "result.playing.1.weight") == doctest::Approx(0.5).epsilon(0.01));
    const Json wrong = play(R"("clip":"Leap")");
    CHECK_FALSE(ok(wrong));
    CHECK(aether::write_json(wrong).contains("Lean, Rise"));
    // On a figure that names no clip yet, the meshes say which file; and one step back undoes it.
    REQUIRE_OK(call("assets.instantiate", R"({"asset":"figure.glb","name":"two"})"));
    REQUIRE_OK(call("animator.play", R"({"entity":"/two","clip":"Lean","loop":false})"));
    const auto two = [&] { return aether::write_json(call("scene.query", R"({"ids":["/two"],"fields":["Animator"]})")); };
    CHECK(two().contains("figure.glb#animation/Lean"));
    REQUIRE_OK(call("txn.undo"));
    CHECK_FALSE(two().contains("figure.glb#animation/Lean"));

    std::vector<std::string> runs;
    for (int run = 0; run < 2; ++run) {
        REQUIRE_OK(call("sim.reset"));
        REQUIRE_OK(call("sim.step", run == 0 ? R"({"ticks":37})" : R"({"ticks":36})"));
        if (run == 1) REQUIRE_OK(call("sim.step"));
        runs.push_back(aether::write_json(place(call, "/one/hand", "running")));
    }
    CHECK(runs[0] == runs[1]);
}
