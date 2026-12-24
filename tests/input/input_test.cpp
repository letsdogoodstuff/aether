#include <doctest/doctest.h>

#include "aether/core/json.h"
#include "aether/input/input.h"

namespace {

using namespace aether;

TEST_CASE("devices become actions: dead zone, taps, release, keys by place") {
    const input::Map map = input::Map::defaults();
    input::Devices devices;
    CHECK(input::key_name(26) == "W");  // SDL_SCANCODE_W, wherever the letter is printed
    CHECK(input::key_name(225) == "Left Shift");
    CHECK(input::key_name(44) == "Space");

    devices.key("W", true);
    devices.key("D", true);
    devices.key("Space", true);
    devices.key("Space", false);  // tapped between two ticks
    auto frame = devices.sample(map, 1.0f / 60);
    CHECK(frame.at("move").x == doctest::Approx(0.7071).epsilon(0.001));
    CHECK(frame.at("move").y == doctest::Approx(0.7071).epsilon(0.001));
    CHECK(frame.at("jump").held);
    frame = devices.sample(map, 1.0f / 60);
    CHECK_FALSE(frame.contains("jump"));
    CHECK(frame.contains("move"));

    devices.release_all();
    CHECK(devices.sample(map, 1.0f / 60).empty());

    devices.stick(false, 0.1f, 0.05f);  // inside the dead zone
    CHECK(devices.sample(map, 1.0f / 60).empty());
    devices.stick(false, 0, -1);  // pushed away from the player: forward
    CHECK(devices.sample(map, 1.0f / 60).at("move").y == doctest::Approx(1));

    devices.stick(false, 0, 0);
    devices.mouse_move(100, -50);
    devices.stick(true, 1, 0);
    frame = devices.sample(map, 0.1f);
    CHECK(frame.at("look").x == doctest::Approx(10 + 15));
    CHECK(frame.at("look").y == doctest::Approx(5));
    CHECK(devices.sample(map, 0.1f).at("look").x == doctest::Approx(15));  // the mouse has been used up
}

TEST_CASE("input.json replaces and adds actions, and says what is wrong") {
    input::Map map = input::Map::defaults();
    REQUIRE(map.merge(*parse_json(R"({"dead_zone":0.3,"actions":{"jump":{"keys":["F"]},"dance":{"pad":["b"]},
        "steer":{"axis":true,"keys":{"left":["J"],"right":["L"]}}}})")));
    CHECK(map.dead_zone == doctest::Approx(0.3));
    CHECK(map.actions.at("jump").keys == std::vector<std::string>{"F"});
    CHECK(map.actions.at("dance").kind == input::Kind::button);
    CHECK(map.actions.at("steer").kind == input::Kind::direction);
    CHECK(map.actions.contains("move"));

    const auto wrong = map.merge(*parse_json(R"({"actions":{"jump":{"keys":["Spacebar"]}}})"));
    REQUIRE_FALSE(wrong);
    CHECK(wrong.error().front().path == "actions.jump.keys");
    CHECK_FALSE(input::frame_from_json(map, *parse_json(R"({"fly":true})")));
    CHECK_FALSE(input::frame_from_json(map, *parse_json(R"({"move":[2,0]})")));
}

}  // namespace
