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

namespace {

// A project with the figure, one of it at /one with events, and a script that says what it hears.
void with_events(const std::filesystem::path& project) {
    std::ofstream(project / "figure.glb", std::ios::binary) << test::figure_glb();
    std::filesystem::create_directories(project / "scripts");
    std::ofstream(project / "scripts/hears.ts") << "export default script({\n  on_message(name, data, from) { console.log(\"heard\", name, from.path, data === null) },\n})\n";
    Engine engine({.project = project});
    const Caller call{engine};
    REQUIRE_OK(call("assets.import", R"({"path":"figure.glb"})"));
    settle(call);
    REQUIRE_OK(call("assets.instantiate", R"({"asset":"figure.glb","name":"one"})"));
    REQUIRE_OK(call("entity.patch", R"({"entity":"/one","patch":{"Animator":{"clip":"figure.glb#animation/Lean","events":[
        {"clip":"Lean","time":1,"name":"end"},{"clip":"Lean","time":0.5,"name":"mid"},{"clip":"Lean","time":0,"name":"start"},
        {"clip":"figure.glb#animation/Rise","time":0.25,"name":"rise"}]},"Script":{"file":"scripts/hears.ts"}}})"));
    REQUIRE_OK(call("scene.save", R"({"path":"level.scene"})"));
}
// What was heard since the last call of this, in order.
std::string heard(const Caller& call, std::uint64_t& after) {
    const Json log = call("log.query", std::format(R"({{"category":"script","limit":500,"after":{}}})", after));
    std::string out;
    const Json records = at(log, "result.records");
    if (const Json::Array* list = records.as_array())
        for (const Json& one : *list) {
            after = static_cast<std::uint64_t>(num(one, "sequence"));
            const std::string message = str(one, "message");
            if (message.starts_with("heard ")) out += message.substr(6, message.find(' ', 6) - 6) + " ";
            else out += "[" + message + "] ";
        }
    return out;
}

}  // namespace

TEST_CASE("events of a clip are heard once each time playback passes them, forwards, backwards, over many rounds in a tick") {
    TempDir dir;
    with_events(dir.path);
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("scene.load", R"({"path":"level.scene"})"));
    settle(call);
    std::uint64_t after = 0;
    const auto step = [&](int ticks) {
        REQUIRE_OK(call("sim.step", std::format(R"({{"ticks":{}}})", ticks)));
        return heard(call, after);
    };
    const auto set = [&](std::string_view what) { REQUIRE_OK(call("entity.patch", std::format(R"({{"entity":"/one","patch":{{"Animator":{}}}}})", what))); };
    CHECK(step(1) == "start ");
    CHECK(step(139) == "mid end start mid end start ");  // 2.33 s, the start of a round after the end of the one before
    REQUIRE_OK(call("sim.animation", R"({"entity":"/one"})"));

    // 0.67 s of the clip in each tick, three ticks: two rounds from the start, and nothing twice.
    REQUIRE_OK(call("animator.play", R"({"entity":"/one","clip":"Lean","speed":40,"time":0})"));
    CHECK(step(3) == "start mid end start mid end start ");

    REQUIRE_OK(call("animator.play", R"({"entity":"/one","clip":"Lean","speed":1,"loop":false})"));
    CHECK(step(100) == "start mid end ");
    CHECK(step(30) == "");
    set(R"({"speed":-1})");
    CHECK(step(100) == "mid start ");  // back from the end, which it was at
    REQUIRE_OK(call("animator.play", R"({"entity":"/one","clip":"Lean","speed":-1,"time":1})"));
    CHECK(step(100) == "end mid start ");

    // Only the clip that is named: what is being left is silent.
    REQUIRE_OK(call("animator.play", R"({"entity":"/one","clip":"Lean","speed":1,"loop":true,"time":0.4,"blend":2})"));
    CHECK(step(1) == "");
    REQUIRE_OK(call("animator.play", R"({"entity":"/one","clip":"Rise","time":0})"));
    CHECK(step(30) == "rise ");
    CHECK_FALSE(ok(call("entity.patch", R"({"entity":"/one","patch":{"Animator":{"events":[{"clip":"Lean","name":"x"}]}}})")));
}

TEST_CASE("events of a clip after a load: what was passed stays passed, what was not is heard once") {
    TempDir dir;
    with_events(dir.path);
    for (const int saved_at : {29, 30, 31, 60}) {
        CAPTURE(saved_at);
        std::string whole, parts;
        {
            Engine engine({.project = dir.path});
            const Caller call{engine};
            REQUIRE_OK(call("scene.load", R"({"path":"level.scene"})"));
            settle(call);
            std::uint64_t after = 0;
            REQUIRE_OK(call("sim.step", std::format(R"({{"ticks":{}}})", saved_at)));
            parts = heard(call, after);
            REQUIRE_OK(call("game.save", R"({"slot":"one"})"));
            REQUIRE_OK(call("sim.step", std::format(R"({{"ticks":{}}})", 100 - saved_at)));
            whole = parts + heard(call, after);
        }
        Engine engine({.project = dir.path});
        const Caller call{engine};
        REQUIRE_OK(call("scene.load", R"({"path":"level.scene"})"));
        settle(call);
        REQUIRE_OK(call("game.load", R"({"slot":"one"})"));
        std::uint64_t after = 0;
        static_cast<void>(heard(call, after));
        REQUIRE_OK(call("sim.step", std::format(R"({{"ticks":{}}})", 100 - saved_at)));
        parts += heard(call, after);
        CHECK(parts == whole);
        CHECK(whole == "start mid end start mid ");
    }
}

TEST_CASE("a model that both levels use is not read again, and plays in the second") {
    TempDir dir;
    std::ofstream(dir.path / "figure.glb", std::ios::binary) << test::figure_glb();
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("assets.import", R"({"path":"figure.glb"})"));
    settle(call);
    REQUIRE_OK(call("assets.instantiate", R"({"asset":"figure.glb","name":"one"})"));
    REQUIRE_OK(call("entity.set", R"({"entity":"/one","set":{"Animator":{"clip":"figure.glb#animation/Lean","loop":false}}})"));
    REQUIRE_OK(call("scene.save", R"({"path":"two.scene"})"));
    REQUIRE_OK(call("scene.save", R"({"path":"main.scene"})"));
    REQUIRE_OK(call("sim.play"));
    engine.advance(std::chrono::steady_clock::now());
    REQUIRE_OK(call("game.load_level", R"({"path":"two"})"));
    // Nothing was asked of the importer, so the simulation is not held.
    CHECK_FALSE(engine.assets_loading());
    REQUIRE_OK(call("sim.pause"));
    REQUIRE_OK(call("sim.step", R"({"ticks":30})"));
    CHECK(num(call("sim.animation", R"({"entity":"/one"})"), "result.playing.0.seconds") > 0.4);
}

namespace {

// The walker (figure_gltf.h) at /w, walking; the blade on its arm is a Socket, whose Transform says where the arm is.
void with_walker(const std::filesystem::path& project) {
    std::ofstream(project / "walker.glb", std::ios::binary) << test::walker_glb();
    Engine engine({.project = project});
    const Caller call{engine};
    REQUIRE_OK(call("assets.import", R"({"path":"walker.glb"})"));
    settle(call);
    REQUIRE_OK(call("assets.instantiate", R"({"asset":"walker.glb","name":"w"})"));
    REQUIRE_OK(call("entity.patch", R"({"entity":"/w","patch":{"Animator":{"clip":"walker.glb#animation/Walk"}}})"));
    REQUIRE_OK(call("scene.save", R"({"path":"walker.scene"})"));
}
std::string arm(const Caller& call) { return aether::write_json(at(place(call, "/w/arm", "running"), "components.Transform.position")); }
double arm_y(const Caller& call) { return num(place(call, "/w/arm", "running"), "components.Transform.position.1"); }

}  // namespace

TEST_CASE("animator.play with a layer strikes over a walk, and sim.animation says how each stands") {
    TempDir dir;
    with_walker(dir.path);
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("scene.load", R"({"path":"walker.scene"})"));
    settle(call);
    const auto play = [&](std::string_view rest) { return call("animator.play", std::format(R"({{"entity":"/w",{}}})", rest)); };
    const auto state = [&] { return call("sim.animation", R"({"entity":"/w"})"); };
    const auto says = [](const Json& r, std::string_view what) { return aether::write_json(r).contains(what); };

    Json wrong = play(R"("clip":"Attack","layer":4)");
    CHECK_FALSE(ok(wrong));
    CHECK(says(wrong, "there is no layer 4"));
    CHECK(says(play(R"("clip":"Attack","from":"spine")"), "of a layer"));
    CHECK(says(play(R"("clip":"Breathe","layer":1,"additive":true)"), "reference"));
    wrong = play(R"("clip":"Attack","layer":0,"from":"neck")");
    CHECK(says(wrong, "no joint 'neck'"));
    CHECK(says(wrong, "spine"));
    CHECK_FALSE(ok(call("entity.patch", R"({"entity":"/w","patch":{"Animator":{"layers":[{},{},{},{},{}]}}})")));
    CHECK_FALSE(ok(call("entity.patch", R"({"entity":"/w","patch":{"Animator":{"layers":[{"wieght":1}]}}})")));

    REQUIRE_OK(call("sim.step", R"({"ticks":30})"));
    CHECK(at(state(), "result.layers").as_array()->empty());  // never started
    const Json played = play(R"("clip":"Attack","layer":0,"from":"spine","loop":false,"blend":0.1,"blend_out":0.1)");
    REQUIRE_OK(played);
    CHECK(str(played, "result.clip") == "walker.glb#animation/Attack");
    REQUIRE_OK(call("sim.step", R"({"ticks":30})"));
    Json now = state();
    CHECK(str(now, "result.playing.0.clip").ends_with("Walk"));
    CHECK(num(now, "result.layers.0.layer") == 0);
    CHECK(str(now, "result.layers.0.from") == "spine");
    CHECK(num(now, "result.layers.0.weight") == doctest::Approx(1));
    CHECK(num(now, "result.layers.0.seconds") == doctest::Approx(0.5));
    CHECK(arm_y(call) == doctest::Approx(2.5).epsilon(0.001));
    REQUIRE_OK(call("sim.step", R"({"ticks":60})"));
    now = state();
    CHECK(at(now, "result.layers.0.ended").as_bool() == true);  // finished
    CHECK(num(now, "result.layers.0.weight") == 0);
    CHECK(arm_y(call) == doctest::Approx(2.0).epsilon(0.001));
    REQUIRE_OK(play(R"("clip":"Attack","layer":0,"weight":0,"loop":true)"));
    REQUIRE_OK(call("sim.step", R"({"ticks":30})"));
    now = state();
    const Json last = at(now, std::format("result.layers.{}", at(now, "result.layers").as_array()->size() - 1));
    CHECK(num(last, "weight") == 0);  // playing, and weighing nothing
    CHECK(at(last, "ended").as_bool() == false);
    REQUIRE_OK(play(R"("clip":"","layer":0)"));
    REQUIRE_OK(call("sim.step", R"({"ticks":30})"));
    CHECK(at(state(), "result.layers").as_array()->empty());  // stopped
}

TEST_CASE("a run with layers repeats, and goes on alike after a save in the middle of a fade") {
    TempDir dir;
    with_walker(dir.path);
    // A layer fading in over another that fades out, and an additive one. A script writes them, as a game does: what commands
    // write is the scene's, and a saved game has what the run wrote.
    std::filesystem::create_directories(dir.path / "scripts");
    std::ofstream(dir.path / "scripts/plays.ts") << R"(export default script({
  state: { ticks: 0 },
  update() {
    const at = ++this.state.ticks, to = this.entity.animator
    if (at === 5) to.play("Attack", { layer: 0, from: "spine", loop: false, blend: 0.5, blend_out: 0.4 })
    if (at === 8) to.play("Breathe", { layer: 2, additive: true, blend: 0.3, reference: { clip: "Breathe", time: 0.5 } })
    if (at === 20) to.play("Walk", { layer: 0, loop: true, blend: 0.6 })
    if (at === 40) to.play("", { layer: 0, blend_out: 0.5 })
  },
}))";
    const auto steps = [](const Caller& call, int ticks, std::vector<std::string>& seen) {
        for (int i = 0; i < ticks; ++i) {
            REQUIRE_OK(call("sim.step"));
            seen.push_back(arm(call));
        }
    };
    const auto start = [](Engine& engine) {
        const Caller call{engine};
        REQUIRE_OK(call("scene.load", R"({"path":"walker.scene"})"));
        REQUIRE_OK(call("entity.patch", R"({"entity":"/w","patch":{"Script":{"file":"scripts/plays.ts"}}})"));
        settle(call);
    };
    std::vector<std::string> whole, again;
    for (std::vector<std::string>* run : {&whole, &again}) {
        Engine engine({.project = dir.path});
        start(engine);
        steps(Caller{engine}, 70, *run);
    }
    CHECK(whole == again);
    CHECK(std::ranges::adjacent_find(whole, std::not_equal_to{}) != whole.end());  // something moved
    {
        // Again in the engine that has run it.
        Engine engine({.project = dir.path});
        start(engine);
        const Caller call{engine};
        std::vector<std::string> first, second;
        steps(call, 50, first);
        REQUIRE_OK(call("sim.reset"));
        steps(call, 50, second);
        CHECK(first == second);
    }
    for (const int saved_at : {12, 25, 45}) {
        CAPTURE(saved_at);
        std::vector<std::string> parts;
        {
            Engine engine({.project = dir.path});
            start(engine);
            const Caller call{engine};
            steps(call, saved_at, parts);
            REQUIRE_OK(call("game.save", R"({"slot":"mid"})"));
        }
        Engine engine({.project = dir.path});
        start(engine);
        const Caller call{engine};
        REQUIRE_OK(call("game.load", R"({"slot":"mid"})"));
        steps(call, 70 - saved_at, parts);
        REQUIRE(parts.size() == whole.size());
        for (std::size_t i = 0; i < parts.size(); ++i) {
            CAPTURE(i);
            REQUIRE(parts[i] == whole[i]);
        }
    }
}

TEST_CASE("a script strikes into a layer while the figure walks") {
    TempDir dir;
    with_walker(dir.path);
    std::filesystem::create_directories(dir.path / "scripts");
    std::ofstream(dir.path / "scripts/strikes.ts") << R"(export default script({
  state: { ticks: 0 },
  update() {
    this.state.ticks++
    if (this.state.ticks === 5) this.entity.animator.play("Attack", { layer: 0, from: "spine", loop: false, blend: 0 })
    if (this.state.ticks === 30) console.log("weight", this.entity.animation(0)[0].weight, this.entity.animation().length)
    if (this.state.ticks === 40) this.entity.animator.play("", { layer: 0, blend_out: 0 })
  },
}))";
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("scene.load", R"({"path":"walker.scene"})"));
    REQUIRE_OK(call("entity.patch", R"({"entity":"/w","patch":{"Script":{"file":"scripts/strikes.ts"}}})"));
    settle(call);
    REQUIRE_OK(call("sim.step", R"({"ticks":34})"));
    CHECK(arm_y(call) == doctest::Approx(2.5).epsilon(0.001));
    CHECK(aether::write_json(call("log.query", R"({"category":"script"})")).contains("weight 1 1"));
    REQUIRE_OK(call("sim.step", R"({"ticks":20})"));
    CHECK(at(call("sim.animation", R"({"entity":"/w"})"), "result.layers").as_array()->empty());
    CHECK(arm_y(call) == doctest::Approx(2.0).epsilon(0.001));
}
