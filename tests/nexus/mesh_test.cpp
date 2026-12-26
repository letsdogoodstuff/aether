// Meshes made while the game runs, in pictures. The wall stands outside the view: what is seen of it on the floor, rays brought.

#include <array>
#include <format>
#include <future>
#include <chrono>

#include "harness.h"

using namespace test;

TEST_CASE("a mesh made while the game runs gives its bounced light, and a replaced one that of its new triangles") {
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[30,1,30]},"MeshRenderer":{"mesh":"asset:box"}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/wall","set":{"Transform":{},"MeshRenderer":{"mesh":"runtime:wall"}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/sun","set":{"Transform":{"rotation":{"deg":[-45,-90,0]}},"DirectionalLight":{"lux":80000}}})"));
    REQUIRE_OK(call("sim.step"));

    // Mean red and green of the light that came indirectly to what is seen.
    int number = 0;
    const auto bounced = [&] {
        const Json taken = call("capture", std::format(R"({{"world":"running","width":160,"height":90,"frames":8,"ui":false,"buffers":["indirect"],"exr":false,"exposure":13,"name":"wall{}",)"
                                                       R"("settings":{{"mode":"radiance"}},"view":{{"position":[0,3,0.01],"look_at":[0,0,0]}}}})", number++));
        REQUIRE_OK(taken);
        return std::array{num(taken, "result.images.0.statistics.mean.0"), num(taken, "result.images.0.statistics.mean.1")};
    };
    // 4 m high, facing the floor that is seen, at x = 3.5.
    const auto wall = [&](const char* color) {
        std::string colors;
        for (int i = 0; i < 4; ++i) colors += std::string(i ? "," : "") + color;
        REQUIRE_OK(call("mesh.set", R"({"name":"wall","positions":[3.5,0,-5,3.5,0,5,3.5,4,5,3.5,4,-5],"indices":[0,1,2,0,2,3],"colors":[)" + colors + "]}"));
    };

    const auto none = bounced();
    wall("1,0,0,1");
    const auto red = bounced();
    CHECK(red[0] > none[0] * 1.2);
    CHECK(red[0] - none[0] > 4 * (red[1] - none[1]));
    wall("0,1,0,1");
    const auto green = bounced();
    CHECK(green[1] > none[1] * 1.2);
    CHECK(green[1] - none[1] > 4 * (green[0] - none[0]));
    REQUIRE_OK(call("mesh.remove", R"({"name":"wall"})"));
    const auto gone = bounced();
    CHECK(gone[0] == doctest::Approx(none[0]).epsilon(0.05));
    CHECK(gone[1] == doctest::Approx(none[1]).epsilon(0.05));
}

TEST_CASE("a mesh that the game made is no missing asset, whatever its name; a wrong built-in name is") {
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/dice","set":{"Transform":{},"MeshRenderer":{"mesh":"runtime:dice"}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/piece","set":{"Transform":{},"MeshRenderer":{"mesh":"runtime:table/piece.1"}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/wrong","set":{"Transform":{},"MeshRenderer":{"mesh":"asset:boxx"}}})"));
    const auto issues = [&] {
        const Json checked = call("scene.validate");
        REQUIRE_OK(checked);
        return write_json(checked);
    };
    REQUIRE_OK(call("sim.step"));
    for (const char* name : {"dice", "table/piece.1"})
        REQUIRE_OK(call("mesh.set", std::format(R"({{"name":"{}","positions":[0,0,0,1,0,0,0,1,0],"indices":[0,1,2]}})", name)));
    const std::string made = issues();
    CHECK_MESSAGE(made.find("runtime:") == std::string::npos, made);
    CHECK_MESSAGE(made.find("asset:boxx: nothing built in") != std::string::npos, made);
    REQUIRE_OK(call("mesh.remove", R"({"name":"dice"})"));
    CHECK_MESSAGE(issues().find("runtime:dice: the game has made no mesh") != std::string::npos, issues());
}

TEST_CASE("ground painted by layers: the screen shows each layer's colours, rays the middle of them, and what is wrong is named") {
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/ground","set":{"Transform":{},"MeshRenderer":{"mesh":"runtime:ground"},"Material":{"layers":[{"kind":"grass"},{"kind":"rock","patches":0},{"kind":"sand"}]}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/many","set":{"Transform":{},"MeshRenderer":{"mesh":"runtime:many"}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/sun","set":{"Transform":{"rotation":{"deg":[-60,30,0]}},"DirectionalLight":{"lux":80000}}})"));
    REQUIRE_OK(call("sim.step"));

    // 8 m by 8 m, one quad; the weights of its four corners alike.
    const auto ground = [&](const std::string& weights) {
        std::string all;
        for (int i = 0; i < 4; ++i) all += std::string(i ? "," : "") + weights;
        return call("mesh.set", R"({"name":"ground","positions":[-4,0,-4,-4,0,4,4,0,4,4,0,-4],"indices":[0,1,2,0,2,3],"layer_weights":[)" + all + "]}");
    };
    int number = 0;
    const auto albedo = [&] {
        const Json taken = call("capture", std::format(R"({{"world":"running","width":320,"height":180,"frames":8,"ui":false,"buffers":["albedo"],"exr":false,"name":"ground{}",)"
                                                       R"("view":{{"position":[0,5,0.01],"look_at":[0,0,0],"fov_y":{{"deg":45}}}}}})", number++));
        REQUIRE_OK(taken);
        return std::array{num(taken, "result.images.0.statistics.mean.0"), num(taken, "result.images.0.statistics.mean.1"), num(taken, "result.images.0.statistics.mean.2")};
    };
    // The middle of the two colours of rock and of sand (terrain/parse.cpp), to which the screen keeps on average.
    REQUIRE_OK(ground("0,1,0"));
    const auto rock = albedo();
    CHECK(rock[0] == doctest::Approx((0.25 + 0.18) / 2).epsilon(0.08));
    // The store of all meshes has to grow for one more, and what is in it moves. The other lies out of sight.
    std::string many = "0,-50,0,1,-50,0,0,-50,-1";
    for (int i = 0; i < 70000; ++i) many += ",0,-50,0";
    REQUIRE_OK(call("mesh.set", R"({"name":"many","indices":[0,1,2],"positions":[)" + many + "]}"));
    const auto moved = albedo();
    for (std::size_t i = 0; i < 3; ++i) CHECK(moved[i] == doctest::Approx(rock[i]).epsilon(0.001));
    REQUIRE_OK(ground("0,0,2"));  // of any sum
    const auto sand = albedo();
    CHECK(sand[0] == doctest::Approx((0.42 + 0.36) / 2).epsilon(0.05));
    CHECK(sand[2] == doctest::Approx((0.17 + 0.14) / 2).epsilon(0.05));
    REQUIRE_OK(ground("0,0,0"));  // none said: the first
    const auto grass = albedo();
    CHECK(grass[1] > grass[0] * 1.5);

    const Json odd = call("mesh.set", R"({"name":"ground","positions":[0,0,0,0,0,1,1,0,0],"indices":[0,1,2],"layer_weights":[1,0,1,0]})");
    CHECK_FALSE(odd.find("ok")->as_bool().value_or(true));
    CHECK(write_json(odd).find("3 for one layer") != std::string::npos);
    CHECK_FALSE(call("entity.patch", R"({"entity":"/ground","patch":{"Material":{"layers":[{"kind":"moss"}]}}})").find("ok")->as_bool().value_or(true));
    CHECK_FALSE(call("entity.patch", R"({"entity":"/ground","patch":{"Material":{"layers":[{},{},{},{},{},{},{},{},{}]}}})").find("ok")->as_bool().value_or(true));
    REQUIRE_OK(call("entity.patch", R"({"entity":"/ground","patch":{"Material":{"base_color":[1,0,0]}}})"));
    const Json warned = call("capture", R"({"world":"running","width":64,"height":36,"frames":1,"name":"warned","exr":false})");
    REQUIRE_OK(warned);
    CHECK(write_json(warned).find("a material with layers takes its colours") != std::string::npos);
}

// In real time. What is checked is the EV100 that the first and the last
// picture were drawn with; the film itself is not decoded. The ticks come from here, as a server gives them: handle() alone
// would leave the game standing while the film is made.
TEST_CASE("a film of a running game takes its camera's exposure at every picture") {
    TempDir dir;
    dir.write("scripts/dark.ts", R"ts(
export default script({
  state: { ticks: 0 },
  update() { if (++this.state.ticks === 90) aether.call("entity.set", { entity: "/cam", set: { Camera: { manual_exposure: true, exposure_ev100: 0 } } }) },
})
)ts");
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[30,1,30]},"MeshRenderer":{"mesh":"asset:box"}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/sun","set":{"Transform":{"rotation":{"deg":[-45,-90,0]}},"DirectionalLight":{"lux":80000}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/cam","set":{"Transform":{"position":[0,3,6],"rotation":{"deg":[-25,0,0]}},"Camera":{"manual_exposure":true,"exposure_ev100":13},"Script":{"file":"scripts/dark.ts"}}})"));
    REQUIRE_OK(call("sim.play"));
    const auto film = [&](const char* more, int seconds) {
        std::promise<Json> answer;
        std::future<Json> made = answer.get_future();
        engine.submit(1, envelope("capture.video", std::format(R"({{"width":160,"height":90,"seconds":{},"fps":30,"ui":false,"wait_for_assets":false,"world":"running"{}}})", seconds, more), "{}"), nullptr,
                      [&](Json r) { answer.set_value(std::move(r)); });
        while (made.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready) engine.advance(std::chrono::steady_clock::now());
        const Json done = made.get();
        REQUIRE_OK(done);
        return done;
    };
    film(R"(,"name":"first_use","exposure":13)", 1);  // so that the next starts at once
    REQUIRE_OK(call("sim.reset"));
    REQUIRE_OK(call("sim.play"));
    const Json followed = film(R"(,"name":"followed")", 3);
    CHECK_MESSAGE(num(followed, "result.ev100.first") == 13, write_json(followed));
    CHECK_MESSAGE(num(followed, "result.ev100.last") == 0, write_json(followed));
    // Asked for by number, it stays.
    REQUIRE_OK(call("sim.reset"));
    REQUIRE_OK(call("sim.play"));
    const Json held = film(R"(,"name":"held","exposure":11)", 3);
    CHECK(num(held, "result.ev100.first") == 11);
    CHECK(num(held, "result.ev100.last") == 11);
}

TEST_CASE("a film without world is of the run while there is one, and of the authored scene otherwise") {
    TempDir dir;
    dir.write("scripts/go.ts", R"ts(
export default script({ update() { aether.call("entity.set", { entity: "/cam", set: { Transform: { position: [4, 3, 6] } } }) } })
)ts");
    Engine engine({.project = dir.path});
    const auto call = [&](const char* command, const std::string& args) {
        std::promise<Json> answer;
        std::future<Json> made = answer.get_future();
        engine.submit(1, envelope(command, args, "{}"), nullptr, [&](Json r) { answer.set_value(std::move(r)); });
        while (made.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready) engine.advance(std::chrono::steady_clock::now());
        return made.get();
    };
    REQUIRE_OK(call("entity.create", R"({"path":"/cam","set":{"Transform":{"position":[0,3,6]},"Camera":{},"Script":{"file":"scripts/go.ts"}}})"));
    const std::string film = R"({"camera":"/cam","width":64,"height":64,"seconds":0.2,"fps":10,"wait_for_assets":false})";
    const auto x = [&](const Json& made) { return num(made, "result.view.position.0"); };
    const Json before = call("capture.video", film);
    REQUIRE_OK(before);
    CHECK(str(before, "result.world") == "authored");
    CHECK(x(before) == 0);
    // Stepped, and so paused: still a run.
    REQUIRE_OK(call("sim.step", R"({"ticks":3})"));
    const Json during = call("capture.video", film);
    REQUIRE_OK(during);
    CHECK_MESSAGE(str(during, "result.world") == "running", write_json(during));
    CHECK(x(during) == 4);
    const Json asked = call("capture.video", R"({"camera":"/cam","width":64,"height":64,"seconds":0.2,"fps":10,"world":"authored"})");
    REQUIRE_OK(asked);
    CHECK(x(asked) == 0);
    // Offline, without world, the run is stepped. It draws one picture for each moment, so frames is for the authored scene.
    const Json averaged = call("capture.video", R"({"camera":"/cam","width":64,"height":64,"seconds":0.1,"fps":10,"realtime":false,"frames":1})");
    CHECK_FALSE(ok(averaged));
    CHECK(write_json(averaged).find("authored") != std::string::npos);
    const Json stepped = call("capture.video", R"({"camera":"/cam","width":64,"height":64,"seconds":0.2,"fps":10,"realtime":false})");
    REQUIRE_OK(stepped);
    CHECK_MESSAGE(str(stepped, "result.world") == "running", write_json(stepped));
    const Json by_name = call("capture.video", R"({"camera":"/cam","width":64,"height":64,"seconds":0.1,"fps":10,"realtime":false,"frames":1,"world":"authored"})");
    REQUIRE_OK(by_name);
    CHECK(str(by_name, "result.world") == "authored");
}
