// The film of a running game that is not made in real time: the game is stepped by exactly the ticks of each picture.

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <future>
#include <thread>

#include "aether/assets/texture.h"
#include "aether/platform/files.h"
#include "harness.h"
#include "support.h"

using namespace test;

namespace {

// Commands as a server gives them: the engine's loop turns until the answer is there.
struct Film {
    TempDir dir;
    std::unique_ptr<Engine> engine;

    Film() {
        // A bright block that jumps from the left to the right at tick 20, and says what the player did.
        dir.write("scripts/jump.ts", R"ts(
export default script({
  state: { ticks: 0, pressed: 0 },
  update() {
    if (++this.state.ticks === 20) aether.call("entity.set", { entity: "/block", set: { Transform: { position: [2, 0, 0] } } })
    if (this.input.pressed("jump")) aether.call("entity.set", { entity: "/block", set: { Transform: { position: [0, 2, 0] } } })
  },
})
)ts");
        engine = std::make_unique<Engine>(EngineOptions{.project = dir.path});
        REQUIRE_OK(call("entity.create", R"({"path":"/block","set":{"Transform":{"position":[-2,0,0]},"MeshRenderer":{"mesh":"asset:box"},"Material":{"emissive_nits":20000},"Script":{"file":"scripts/jump.ts"}}})"));
        REQUIRE_OK(call("entity.create", R"({"path":"/cam","set":{"Transform":{"position":[0,0,8]},"Camera":{"manual_exposure":true,"exposure_ev100":13}}})"));
        REQUIRE_OK(call("sim.step"));
    }
    Json call(std::string_view command, const std::string& args = "{}", std::uint64_t connection = 1) {
        std::promise<Json> answer;
        std::future<Json> made = answer.get_future();
        engine->submit(connection, envelope(command, args, "{}"), nullptr, [&](Json r) { answer.set_value(std::move(r)); });
        while (made.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready) engine->advance(std::chrono::steady_clock::now());
        return made.get();
    }
    Json film(std::string_view name, std::string_view more = "") {
        const Json made = call("capture.video", std::format(R"({{"camera":"/cam","width":160,"height":90,"seconds":0.6,"fps":30,"realtime":false,"format":"png","name":"{}"{}}})", name, more));
        REQUIRE_OK(made);
        return made;
    }
    // Whether the block is at this point of picture `i`.
    static bool lit(const Json& made, int i, std::uint32_t x, std::uint32_t y) {
        const std::filesystem::path file = std::filesystem::path(str(made, "result.path")) / std::format("frame_{:05}.png", i);
        const assets::Mip picture = ok(assets::decode_image(ok(platform::read_file(file))));
        return picture.bytes[(std::size_t{y} * picture.width + x) * 4] > 128;
    }
    static Json record(const Json& made) { return ok(parse_json(ok(platform::read_file(str(made, "result.record"))))); }
};

}  // namespace

TEST_CASE("a stepped film shows each tick in its picture, gives the same film twice and the game as before") {
    Film f;
    const Json made = f.film("first");  // from tick 1, two ticks to a picture: the jump of tick 20 is first in picture 10
    CHECK(num(made, "result.pictures") == 18);
    CHECK(num(made, "result.from_tick") == 1);
    CHECK(num(made, "result.to_tick") == 35);
    CHECK(num(made, "result.nan_pixels") == 0);
    CHECK(num(made, "result.offline.would_reach_fps") > 0);
    for (const int i : {0, 9}) {
        CHECK_MESSAGE(Film::lit(made, i, 60, 45), i);
        CHECK_FALSE(Film::lit(made, i, 100, 45));
    }
    for (const int i : {10, 17}) {
        CHECK_MESSAGE(Film::lit(made, i, 100, 45), i);
        CHECK_FALSE(Film::lit(made, i, 60, 45));
    }
    const Json status = f.call("status");
    CHECK_MESSAGE(str(status, "result.simulation.state") == "paused", write_json(status));
    CHECK(num(status, "result.simulation.tick") == 35);

    const Json record = Film::record(made);
    const Json::Array hashes = *at(record, "hashes").as_array();
    REQUIRE(hashes.size() == 18);
    CHECK(str(made, "result.first_hash") == *hashes.front().as_string());
    CHECK(str(made, "result.last_hash") == *hashes.back().as_string());

    // The hash with a picture's number is that of its tick, as a run shows that is stepped there.
    REQUIRE_OK(f.call("sim.reset"));
    REQUIRE_OK(f.call("sim.step"));
    for (std::size_t i = 0; i < hashes.size(); ++i) {
        if (i > 0) REQUIRE_OK(f.call("sim.step", R"({"ticks":2})"));
        CHECK_MESSAGE(str(f.call("sim.hash"), "result.all") == *hashes[i].as_string(), i);
    }

    REQUIRE_OK(f.call("sim.reset"));
    REQUIRE_OK(f.call("sim.step"));
    const Json again = f.film("again");
    CHECK(write_json(at(Film::record(again), "hashes")) == write_json(at(record, "hashes")));
}

TEST_CASE("a stepped film takes the player's input at its ticks, and leaves a playing game playing") {
    Film f;
    REQUIRE_OK(f.call("sim.play"));
    const Json status = f.call("status");
    const auto tick = static_cast<std::uint64_t>(num(status, "result.simulation.tick"));
    const Json made = f.film("pressed", std::format(R"(,"input":[{{"at":{},"ticks":1,"actions":{{"jump":true}}}}])", tick + 30));
    for (int i = 0; i < 14; ++i) CHECK_MESSAGE(!Film::lit(made, i, 80, 25), i);
    CHECK(Film::lit(made, 17, 80, 25));
    CHECK(str(f.call("status"), "result.simulation.state") == "playing");
}

TEST_CASE("while a film is made nothing else moves the game, and a cancelled one gives it back where it stopped") {
    Film f;
    std::promise<Json> answer;
    std::future<Json> made = answer.get_future();
    std::atomic<bool> cancel = false;
    f.engine->submit(1, envelope("capture.video", R"({"width":160,"height":90,"seconds":20,"fps":30,"realtime":false,"name":"long"})", "{}"), &cancel,
                     [&](Json r) { answer.set_value(std::move(r)); });
    const auto filmed = [&] { return num(f.engine->handle(2, envelope("status", "{}", "{}")), "result.simulation.tick"); };
    for (int i = 0; i < 20'000 && filmed() < 20; ++i) {
        f.engine->advance(std::chrono::steady_clock::now());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const Json refused = f.call("sim.step", "{}", 2);
    CHECK_FALSE(ok(refused));
    CHECK_MESSAGE(write_json(refused).find(" of 600") != std::string::npos, write_json(refused));
    CHECK(write_json(refused).find("cancel") != std::string::npos);
    cancel = true;
    while (made.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready) f.engine->advance(std::chrono::steady_clock::now());
    CHECK_FALSE(ok(made.get()));
    const Json status = f.call("status");
    CHECK(str(status, "result.simulation.state") == "paused");
    CHECK(num(status, "result.simulation.tick") < 1000);
    CHECK(std::filesystem::exists(f.dir.path / ".aether/captures/long.mp4"));
    REQUIRE_OK(f.call("sim.step"));
}
