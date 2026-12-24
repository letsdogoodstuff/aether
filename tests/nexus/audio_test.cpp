#include <algorithm>
#include <fstream>
#include <iterator>

#include "harness.h"
#include "../audio/wav.h"

using namespace test;

namespace {

std::string bytes_of(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void clips(const std::filesystem::path& project) {
    test::write_wav(project / "sounds/torch.wav", test::noise(1.3, 0.08, 0, 44100), 1, 44100);
    test::write_wav(project / "sounds/step.wav", test::noise(0.5, 0.6, 0.5));
    test::write_wav(project / "sounds/door.wav", test::sine(0.4, 180, 0.5, 22050), 1, 22050);
}

// The mean level of both ears over the steps of rms from `from` to `to` seconds.
double level(const Json& capture, double from, double to) {
    double sum = 0;
    int count = 0;
    for (int i = static_cast<int>(from * 10); i < static_cast<int>(to * 10); ++i, ++count)
        sum += num(capture, "result.rms.left." + std::to_string(i)) + num(capture, "result.rms.right." + std::to_string(i));
    return sum / (2 * count);
}

Json heard(const Json& capture, std::string_view clip) {
    for (const Json& one : *at(capture, "result.heard").as_array())
        if (str(one, "clip") == clip) return one;
    FAIL("not heard: ", std::string(clip));
    return {};
}

TEST_CASE("a corner of the vault: a torch, steps that go past, a door; the capture tells where and when") {
    TempDir dir;
    clips(dir.path);
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/floor","set":{"Transform":{"position":[0,-0.5,0],"scale":[40,1,40]},"Collider":{}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/camera","set":{"Transform":{"position":[0,1.6,0]},"Camera":{"active":true}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/torch","set":{"Transform":{"position":[3,1.6,-1]},"AudioSource":{"clip":"sounds/torch.wav","loop":true}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/walker","set":{"Transform":{"position":[-6,0.95,-2]},"CharacterController":{},"AudioSource":{"clip":"sounds/step.wav","loop":true}}})"));
    REQUIRE_OK(call("sim.step"));
    REQUIRE_OK(call("sim.move", R"({"entity":"/walker","velocity":[2,0,0]})"));
    REQUIRE_OK(call("audio.play", R"({"clip":"sounds/door.wav","position":[-5,1,-4]})"));
    const Json out = call("audio.capture", R"({"seconds":6,"name":"vault"})");
    REQUIRE_OK(out);
    CHECK(str(out, "result.state") == "paused");
    CHECK(str(call("sim.pause"), "result.state") == "paused");
    CHECK(num(out, "result.ticks") == 360);
    CHECK(num(out, "result.clipped_samples") == 0);
    CHECK(at(out, "result.rms.left").as_array()->size() == 60);
    CHECK(std::filesystem::file_size(str(out, "result.path")) == 44 + 6 * 48000 * 4);

    // The walker passes in front of the camera after 3 s, and is loudest then.
    const Json steps = heard(out, "sounds/step.wav");
    CHECK(str(steps, "path") == "/walker");
    CHECK(num(steps, "nearest_at_s") == doctest::Approx(3).epsilon(0.1));
    CHECK(num(steps, "loudest_at_s") == doctest::Approx(3).epsilon(0.15));
    CHECK(num(steps, "nearest_m") < 2.2);
    CHECK(level(out, 2.5, 3.5) > 1.5 * level(out, 0.5, 1.5));
    CHECK(level(out, 2.5, 3.5) > 1.5 * level(out, 5, 6));
    // The torch is to the right.
    const Json torch = heard(out, "sounds/torch.wav");
    CHECK(num(torch, "right") > 2 * num(torch, "left"));
    CHECK(num(torch, "from_s") == 0);
    CHECK(num(torch, "to_s") == doctest::Approx(6));
    // The door at the start, on the left, and over after 0.4 s.
    const Json door = heard(out, "sounds/door.wav");
    CHECK(num(door, "left") > 2 * num(door, "right"));
    CHECK(num(door, "to_s") < 0.45);
}

TEST_CASE("the same ticks give the same file, and the master volume of the project is in it") {
    TempDir dir;
    clips(dir.path);
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/music","set":{"AudioSource":{"clip":"sounds/torch.wav","loop":true,"spatial":false}}})"));
    const auto take = [&](const char* name) {
        const Json out = call("audio.capture", std::string(R"({"seconds":1.5,"name":")") + name + R"("})");
        REQUIRE_OK(out);
        return out;
    };
    const Json first = take("first");
    REQUIRE_OK(call("sim.reset"));
    const Json second = take("second");
    CHECK(bytes_of(str(first, "result.path")) == bytes_of(str(second, "result.path")));
    std::ofstream(dir.path / "audio.json") << R"({"master_volume":0.5})";
    REQUIRE_OK(call("sim.reset"));
    const Json quieter = take("quieter");
    CHECK(num(quieter, "result.peak") == doctest::Approx(num(first, "result.peak") / 2).epsilon(0.001));
    CHECK(num(call("audio.state"), "result.master_volume") == 0.5);
}

TEST_CASE("of the sounds played by command only so many stay, the quietest go first; variants are chosen alike every run") {
    TempDir dir;
    clips(dir.path);
    std::ofstream(dir.path / "audio.json") << R"({"max_sounds":2})";
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/radio","set":{"Transform":{},"AudioSource":{"clip":"sounds/torch.wav","loop":true}}})"));
    REQUIRE_OK(call("sim.step"));
    const auto play = [&](const char* x) {
        const Json out = call("audio.play", std::string(R"({"clip":"sounds/door.wav","loop":true,"position":[)") + x + ",0,0]}");
        REQUIRE_OK(out);
        return num(out, "result.voice");
    };
    const auto sounding = [&] {
        std::vector<double> ids;
        for (const Json& v : *at(call("audio.state"), "result.voices").as_array())
            if (str(v, "clip") == "sounds/door.wav") ids.push_back(num(v, "voice"));
        std::ranges::sort(ids);
        return ids;
    };
    const double near = play("1"), far = play("30"), middle = play("5");
    CHECK(sounding() == std::vector<double>{near, middle});
    play("40");  // quieter than all: it is the one that goes
    CHECK(sounding() == std::vector<double>{near, middle});
    CHECK(far != middle);
    CHECK(num(call("audio.state"), "result.total") == 3);  // the AudioSource does not count

    const auto chosen = [&] {
        REQUIRE_OK(call("sim.reset"));
        std::vector<std::string> all;
        for (int i = 0; i < 12; ++i) {
            REQUIRE_OK(call("sim.step"));
            const Json out = call("audio.play", R"({"clip":"sounds/door.wav","variants":["sounds/step.wav"]})");
            REQUIRE_OK(out);
            all.push_back(str(out, "result.clip"));
        }
        return all;
    };
    const std::vector<std::string> first = chosen();
    CHECK(std::ranges::count(first, std::string("sounds/door.wav")) > 0);
    CHECK(std::ranges::count(first, std::string("sounds/step.wav")) > 0);
    CHECK(chosen() == first);
}

TEST_CASE("play, stop, state, restart and the errors") {
    TempDir dir;
    clips(dir.path);
    std::ofstream(dir.path / "sounds/broken.wav") << "no sound here";
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/door","set":{"Transform":{"position":[0,0,-4]},"AudioSource":{"clip":"sounds/door.wav","autoplay":false}}})"));
    REQUIRE_OK(call("entity.create", R"({"path":"/bad","set":{"AudioSource":{"clip":"sounds/broken.wav"}}})"));
    CHECK_FALSE(ok(call("audio.play", R"({"clip":"sounds/door.wav"})")));  // stopped
    CHECK_FALSE(ok(call("audio.stop")));
    REQUIRE_OK(call("audio.state"));
    REQUIRE_OK(call("sim.step"));

    Json state = call("audio.state");
    REQUIRE_OK(state);
    CHECK(num(state, "result.total") == 0);
    CHECK(str(state, "result.listener.which") == "scene");
    CHECK(at(state, "result.device").as_bool() == false);
    CHECK(str(state, "result.problems.0.path") == "/bad");

    const Json missing = call("audio.play", R"({"clip":"sounds/dor.wav"})");
    CHECK(str(missing, "error.code") == "not_found");
    CHECK(str(missing, "error.hint").find("sounds/door.wav") != std::string::npos);
    CHECK(str(call("audio.play", R"({"clip":"sounds/broken.wav"})"), "error.code") == "invalid_value");
    CHECK(str(call("audio.play", R"({"clip":"../outside.wav"})"), "error.code") == "permission_denied");
    CHECK_FALSE(ok(call("audio.play", R"({"clip":"sounds/door.wav","entity":"/nobody"})")));
    CHECK_FALSE(ok(call("audio.play", R"({"clip":"sounds/door.wav","entity":"/door","position":[0,0,0]})")));

    REQUIRE_OK(call("entity.patch", R"({"entity":"/door","patch":{"AudioSource":{"restart":1}}})"));
    REQUIRE_OK(call("sim.step", R"({"ticks":6})"));
    state = call("audio.state");
    CHECK(num(state, "result.total") == 1);
    CHECK(str(state, "result.voices.0.path") == "/door");
    CHECK(num(state, "result.voices.0.distance") == doctest::Approx(4));
    CHECK(num(state, "result.voices.0.left") == doctest::Approx(0.25 * std::sqrt(0.5)));
    CHECK(num(state, "result.voices.0.at_s") == doctest::Approx(5.0 / 60));
    REQUIRE_OK(call("entity.patch", R"({"entity":"/door","patch":{"AudioSource":{"restart":2}}})"));
    REQUIRE_OK(call("sim.step"));
    CHECK(num(call("audio.state"), "result.voices.0.at_s") == 0);

    const Json played = call("audio.play", R"({"clip":"sounds/step.wav","entity":"/door","loop":true,"pitch":2})");
    REQUIRE_OK(played);
    CHECK(num(played, "result.seconds") == doctest::Approx(0.25));
    CHECK(num(call("audio.state"), "result.total") == 2);
    CHECK(num(call("audio.stop", R"({"entity":"/door"})"), "result.stopped") == 2);
    REQUIRE_OK(call("audio.play", R"({"clip":"sounds/step.wav"})"));
    REQUIRE_OK(call("audio.play", R"({"clip":"sounds/step.wav"})"));
    CHECK(num(call("audio.stop"), "result.stopped") == 2);
    REQUIRE_OK(call("sim.step"));
    CHECK(num(call("audio.state"), "result.total") == 0);  // a stopped source stays so

    // A file that has changed is read anew at the next start.
    test::write_wav(dir.path / "sounds/step.wav", test::noise(2, 0.5));
    CHECK(num(call("audio.play", R"({"clip":"sounds/step.wav"})"), "result.seconds") == doctest::Approx(2));

    REQUIRE_OK(call("sim.reset"));
    CHECK(num(call("audio.state"), "result.total") == 0);
    CHECK_FALSE(ok(call("audio.capture", R"({"seconds":0.1,"name":"../x"})")));
    CHECK_FALSE(ok(call("audio.capture", R"({"seconds":61})")));
}

// The device's side, with miniaudio's null backend: nothing is heard. Under tsan this covers play, pause and stop.
TEST_CASE("with a device, sounds follow play, pause, step and stop") {
    TempDir dir;
    clips(dir.path);
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE(engine.open_audio_device(true));
    REQUIRE_OK(call("entity.create", R"({"path":"/torch","set":{"AudioSource":{"clip":"sounds/torch.wav","loop":true}}})"));
    const auto run = [&](int times) {
        for (int i = 0; i < times; ++i) {
            engine.advance(std::chrono::steady_clock::now());
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    for (int round = 0; round < 3; ++round) {
        REQUIRE_OK(call("sim.play"));
        run(20);
        REQUIRE_OK(call("sim.pause"));
        run(3);
        REQUIRE_OK(call("sim.step", R"({"ticks":7})"));
        REQUIRE_OK(call("sim.play"));
        run(10);
        REQUIRE_OK(call("audio.capture", R"({"seconds":0.1,"name":"while"})"));
        REQUIRE_OK(call("entity.patch", R"({"entity":"/torch","patch":{"AudioSource":{"restart":1}}})"));
        run(5);
        REQUIRE_OK(call("sim.reset"));
        run(3);
    }
    CHECK(at(call("audio.state"), "result.device").as_bool() == true);
}

}  // namespace

TEST_CASE("the built-in clips play by name, short and not too loud") {
    TempDir dir;
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/hearth","set":{"Transform":{"position":[0,0,-2]},"AudioSource":{"clip":"asset:fire","loop":true}}})"));
    REQUIRE_OK(call("sim.step"));
    for (const char* name : {"step", "hit", "door", "coin", "click", "whoosh", "explosion", "fire"}) {
        CAPTURE(name);
        const Json played = call("audio.play", std::string(R"({"clip":"asset:)") + name + R"("})");
        REQUIRE_OK(played);
        CHECK(num(played, "result.seconds") > 0.02);
        CHECK(num(played, "result.seconds") <= 4);
    }
    const Json out = call("audio.capture", R"({"seconds":1,"name":"all"})");
    REQUIRE_OK(out);
    CHECK(num(out, "result.rms.left.0") > 0);
    const Json unknown = call("audio.play", R"({"clip":"asset:bang"})");
    CHECK(str(unknown, "error.hint").find("asset:explosion") != std::string::npos);
}

TEST_CASE("music that is kept goes on into the next level, and the other sounds stop") {
    TempDir dir;
    clips(dir.path);
    Engine engine({.project = dir.path});
    const Caller call{engine};
    REQUIRE_OK(call("scene.save", R"({"path":"two.scene"})"));
    REQUIRE_OK(call("scene.save", R"({"path":"main.scene"})"));
    const auto voices = [&] {
        std::vector<std::pair<double, std::string>> out;
        for (const Json& one : *at(call("audio.state"), "result.voices").as_array()) out.emplace_back(num(one, "voice"), str(one, "clip"));
        std::ranges::sort(out);
        return out;
    };
    const char* music = R"({"clip":"sounds/torch.wav","loop":true,"keep":true})";
    const auto run = [&] {
        REQUIRE_OK(call("sim.reset"));
        REQUIRE_OK(call("sim.step", R"({"ticks":1})"));
        REQUIRE_OK(call("audio.volume", R"({"volume":0.25})"));
        const Json song = call("audio.play", music);
        REQUIRE_OK(song);
        REQUIRE_OK(call("audio.play", R"({"clip":"sounds/step.wav","loop":true})"));
        REQUIRE_OK(call("sim.step", R"({"ticks":20})"));
        CHECK(voices().size() == 2);
        REQUIRE_OK(call("game.load_level", R"({"path":"two"})"));
        // The level names its music as the first one did: it is the voice that plays already.
        const Json again = call("audio.play", music);
        REQUIRE_OK(again);
        CHECK(num(again, "result.voice") == num(song, "result.voice"));
        REQUIRE_OK(call("sim.step", R"({"ticks":20})"));
        REQUIRE(voices().size() == 1);
        CHECK(voices()[0] == std::pair{num(song, "result.voice"), std::string("sounds/torch.wav")});
        CHECK(num(call("audio.state"), "result.master_volume") == 0.25);
        return str(call("sim.hash"), "result.all");
    };
    const std::string first = run();
    CHECK(run() == first);

    // A saved game keeps that it is kept.
    REQUIRE_OK(call("game.save", R"({"slot":"song"})"));
    REQUIRE_OK(call("sim.reset"));
    REQUIRE_OK(call("sim.step", R"({"ticks":1})"));
    CHECK(voices().empty());
    REQUIRE_OK(call("game.load", R"({"slot":"song"})"));
    CHECK(str(call("sim.hash"), "result.all") == first);
    REQUIRE_OK(call("game.load_level", R"({"path":"main"})"));
    CHECK(voices().size() == 1);

    // A level that wants other music stops what the level before kept, without knowing its voice.
    const Json stopped = call("audio.stop", R"({"kept":true})");
    REQUIRE_OK(stopped);
    CHECK(num(stopped, "result.stopped") == 1);
    REQUIRE_OK(call("audio.play", R"({"clip":"sounds/step.wav","loop":true,"keep":true})"));
    REQUIRE_OK(call("sim.step", R"({"ticks":5})"));
    REQUIRE_OK(call("game.save", R"({"slot":"other"})"));
    REQUIRE_OK(call("sim.reset"));
    REQUIRE_OK(call("sim.step", R"({"ticks":1})"));
    REQUIRE_OK(call("game.load", R"({"slot":"other"})"));
    REQUIRE(voices().size() == 1);
    CHECK(voices()[0].second == "sounds/step.wav");
    CHECK_FALSE(ok(call("audio.stop", R"({"kept":true,"voice":1})")));

    // A run that starts again is silent, and a sound with a place cannot be kept.
    REQUIRE_OK(call("game.restart"));
    CHECK(voices().empty());
    CHECK_FALSE(ok(call("audio.play", R"({"clip":"sounds/torch.wav","keep":true,"position":[0,0,0]})")));
}
