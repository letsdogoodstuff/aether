// A large mesh that comes into a run under way: solid at a tick that follows from its size, the same every time.

#include <fstream>
#include <thread>
#include <vector>

#include "harness.h"

using namespace aether;
using namespace aether::nexus;
using namespace test;

namespace {

void settle(const Caller& call) {
    for (int i = 0; i < 4000; ++i) {
        call.engine.advance(std::chrono::steady_clock::now());
        if (num(call("status"), "result.assets.pending") == 0) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    FAIL("the import did not finish");
}

// A square of `n` by `n` cells, 8 m wide and 1 m up, as a binary STL (z up).
void write_plate(const std::filesystem::path& file, int n) {
    std::string out(80, '\0');
    const auto count = static_cast<std::uint32_t>(2 * n * n);
    out.append(reinterpret_cast<const char*>(&count), 4);
    const auto put = [&](float x, float y) {
        const float p[3]{x, y, 1};
        out.append(reinterpret_cast<const char*>(p), 12);
    };
    const float step = 8.0f / static_cast<float>(n);
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const float x = -4 + step * static_cast<float>(i), y = -4 + step * static_cast<float>(j);
            const float normal[3]{0, 0, 1};
            for (int half = 0; half < 2; ++half) {
                out.append(reinterpret_cast<const char*>(normal), 12);
                put(x, y);
                if (half == 0) put(x + step, y), put(x + step, y + step);
                else put(x + step, y + step), put(x, y + step);
                out.append(2, '\0');
            }
        }
    std::ofstream(file, std::ios::binary) << out;
}

}  // namespace

TEST_CASE("a mesh of more than 200,000 triangles collides with a coarser level of itself, and says so") {
    TempDir dir;
    write_plate(dir.path / "plate.stl", 400);  // 320,000 triangles
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("assets.import", R"({"path":"plate.stl"})"));
    settle(call);
    const Json what = call("assets.inspect", R"({"asset":"plate.stl#mesh/model"})");
    REQUIRE_OK(what);
    CHECK(num(what, "result.collider.level") >= 1);
    CHECK(num(what, "result.collider.triangles") <= 200000);
    CHECK(num(what, "result.collider.error_m") < 0.01);
    REQUIRE_OK(call("entity.create", R"({"path":"/plate","set":{"Transform":{},"Collider":{"shape":"mesh","mesh":"plate.stl#mesh/model"}}})"));
    REQUIRE_OK(call("sim.step"));
    const Json ray = call("sim.raycast", R"({"origin":[3,9,3],"direction":[0,-1,0]})");
    REQUIRE_OK(ray);
    CHECK(num(ray, "result.distance") == doctest::Approx(8).epsilon(0.01));
}

TEST_CASE("a large mesh collider that comes into a run is solid some ticks later, the same after a load") {
    TempDir dir;
    write_plate(dir.path / "plate.stl", 200);  // 80,000 triangles: 6 ticks
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("assets.import", R"({"path":"plate.stl"})"));
    settle(call);
    REQUIRE_OK(call("entity.create", R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[40,1,40]},"Collider":{}}})"));
    REQUIRE_OK(call("scene.save", R"({"path":"main.scene"})"));
    const char* plate = R"({"path":"/plate","set":{"Transform":{"scale":[2,1,2]},"Collider":{"shape":"mesh","mesh":"plate.stl#mesh/model"}}})";
    const auto top = [&] {  // the height of what a ray from above meets
        const Json ray = call("sim.raycast", R"({"origin":[6,9,6],"direction":[0,-1,0]})");
        REQUIRE_OK(ray);
        return 9 - num(ray, "result.distance");
    };
    const auto step = [&] { REQUIRE_OK(call("sim.step")); };
    const auto trace = [&](int ticks) {
        std::vector<double> out{top()};
        for (int i = 0; i < ticks; ++i) step(), out.push_back(top());
        return out;
    };

    REQUIRE_OK(call("sim.step", R"({"ticks":5})"));
    REQUIRE_OK(call("entity.create", plate));
    const std::vector<double> came = trace(8);
    CHECK(came[0] == doctest::Approx(0).epsilon(0.01));
    CHECK(came[5] == doctest::Approx(0).epsilon(0.01));
    CHECK(came[6] == doctest::Approx(1).epsilon(0.01));

    // What a run starts with is solid at once.
    REQUIRE_OK(call("sim.reset"));
    step();
    CHECK(top() == doctest::Approx(1).epsilon(0.01));

    // Saved on the way, it comes at the same tick.
    REQUIRE_OK(call("entity.destroy", R"({"entity":"/plate"})"));
    REQUIRE_OK(call("sim.reset"));
    REQUIRE_OK(call("sim.step", R"({"ticks":5})"));
    REQUIRE_OK(call("entity.create", plate));
    step(), step();
    REQUIRE_OK(call("game.save", R"({"slot":"one"})"));
    const std::vector<double> first = trace(6);
    const Json hash = call("sim.hash");
    REQUIRE_OK(call("game.load", R"({"slot":"one"})"));
    CHECK(trace(6) == first);
    CHECK(str(call("sim.hash"), "result.all") == str(hash, "result.all"));
    CHECK(first.front() == doctest::Approx(0).epsilon(0.01));
    CHECK(first.back() == doctest::Approx(1).epsilon(0.01));
}
