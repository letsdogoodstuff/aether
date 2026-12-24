#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <thread>

#include <unistd.h>

#include <doctest/doctest.h>

#include "aether/audio/sound.h"
#include "wav.h"

namespace {

using namespace aether;
using namespace aether::audio;
using scene::AudioListener, scene::AudioSource, scene::ComponentValue, scene::Transform;
namespace fs = std::filesystem;

constexpr std::uint32_t kTick = kRate / 60;

struct Dir {
    fs::path path;
    Dir() {
        std::string pattern = (fs::temp_directory_path() / "aether-audio-XXXXXX").string();
        REQUIRE(::mkdtemp(pattern.data()));
        path = pattern;
    }
    ~Dir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

std::shared_ptr<const Clip> clip_of(std::vector<std::int16_t> samples, std::uint32_t channels = 1, std::uint32_t rate = kRate) {
    return std::make_shared<const Clip>(Clip{std::move(samples), channels, rate});
}

Transform at(float x, float y = 0, float z = 0) { return {.position = {x, y, z}}; }
EntityId add(scene::World& world, std::vector<ComponentValue> parts) {
    auto id = world.create(std::move(parts), {});
    REQUIRE(id);
    return *id;
}

// A scene, its sounds and a mixer that hears them, tick by tick.
struct Rig {
    scene::World world;
    std::map<std::string, std::shared_ptr<const Clip>, std::less<>> clips;
    Sounds sounds{[this](std::string_view name) -> Result<std::shared_ptr<const Clip>> {
        const auto it = clips.find(name);
        if (it == clips.end()) return fail(ErrorCode::not_found, "there is no such clip");
        return it->second;
    }};
    std::unique_ptr<Mixer> mixer = std::make_unique<Mixer>();
    Feed feed;
    struct Direct final : Sink {
        Mixer& mixer;
        explicit Direct(Mixer& m) : mixer(m) {}
        void send(const Command& c, std::shared_ptr<const Clip>) override { mixer.apply(c); }
    } direct{*mixer};
    std::vector<float> out;  // interleaved

    void run(int ticks, const std::function<void(int)>& before = {}) {
        for (int i = 0; i < ticks; ++i) {
            if (before) before(i);
            sounds.tick(world, kTick);
            feed.follow(sounds, world, listener_of(world), direct, kTick);
            const std::size_t from = out.size();
            out.resize(from + 2 * kTick);
            mixer->render(out.data() + from, kTick);
            mixer->forget_released(mixer->released().size());
        }
    }
    float left(std::size_t frame) const { return out[2 * frame]; }
    float right(std::size_t frame) const { return out[2 * frame + 1]; }
    float last_left() const { return out[out.size() - 2]; }
    float last_right() const { return out[out.size() - 1]; }
    // The largest step between neighbouring samples, either ear, from a frame on.
    float largest_step(std::size_t from = 1) const {
        float most = 0;
        for (std::size_t i = 2 * from; i < out.size(); ++i) most = std::max(most, std::abs(out[i] - out[i - 2]));
        return most;
    }
};

TEST_CASE("clips are read as they are, and what cannot be read says why") {
    const Dir dir;
    test::write_wav(dir.path / "a.wav", test::sine(0.5, 440, 0.5, 22050), 1, 22050);
    const auto a = load_clip(dir.path / "a.wav");
    REQUIRE(a);
    CHECK((*a)->rate == 22050);
    CHECK((*a)->channels == 1);
    CHECK((*a)->frames() == 11025);
    CHECK((*a)->samples == test::sine(0.5, 440, 0.5, 22050));
    test::write_wav(dir.path / "four.wav", std::vector<std::int16_t>(400, 1000), 4);
    const auto four = load_clip(dir.path / "four.wav");
    REQUIRE(four);
    CHECK((*four)->channels == 2);
    CHECK((*four)->frames() == 100);

    const auto missing = load_clip(dir.path / "nothing.wav");
    REQUIRE_FALSE(missing);
    CHECK(missing.error().front().code == ErrorCode::not_found);
    for (const char* name : {"text.wav", "text.mp3", "text.flac", "text.ogg"}) {
        std::ofstream(dir.path / name) << "this is no sound at all, only some words that fill a file";
        CAPTURE(name);
        CHECK_FALSE(load_clip(dir.path / name));
    }
    std::ofstream(dir.path / "empty.wav");
    CHECK_FALSE(load_clip(dir.path / "empty.wav"));
    test::write_wav(dir.path / "headonly.wav", {});
    CHECK_FALSE(load_clip(dir.path / "headonly.wav"));
    // Cut off in the middle: what is there is read, or it is refused; nothing crashes.
    fs::resize_file(dir.path / "a.wav", 1000);
    if (const auto cut = load_clip(dir.path / "a.wav")) CHECK((*cut)->frames() < 11025);
}

TEST_CASE("loudness follows the inverse law, fades over the last fifth and ends at max_distance") {
    CHECK(attenuation(0.5f, 1, 50) == 1);
    CHECK(attenuation(2, 1, 50) == doctest::Approx(0.5));
    CHECK(attenuation(10, 2, 50) == doctest::Approx(0.2));
    CHECK(attenuation(40, 1, 50) == doctest::Approx(1.0 / 40));
    CHECK(attenuation(45, 1, 50) == doctest::Approx(1.0 / 45 * 0.5));
    CHECK(attenuation(50, 1, 50) == 0);
    CHECK(attenuation(80, 1, 50) == 0);
    for (const float side : {-1.0f, -0.6f, 0.0f, 0.3f, 1.0f}) {
        const Ears e = pan(side);
        CHECK(std::min(e.left, e.right) >= doctest::Approx(0.25f * std::max(e.left, e.right)));
    }
    CHECK(pan(0).left == doctest::Approx(std::sqrt(0.5)));
    CHECK(pan(1).right == doctest::Approx(1));
    CHECK(pan(1).left == doctest::Approx(0.25));

    // As mixed, straight ahead at three distances.
    for (const float distance : {1.0f, 4.0f, 16.0f}) {
        Rig rig;
        rig.clips["c"] = clip_of(test::level(1, 0.5));
        add(rig.world, {at(0), AudioListener{}});
        add(rig.world, {at(0, 0, -distance), AudioSource{.clip = "c", .volume = 0.8f}});
        rig.run(3);
        const double expected = 16383.0 / 32768 * 0.8 * (1.0 / static_cast<double>(distance)) * std::sqrt(0.5);
        CAPTURE(distance);
        CHECK(rig.last_left() == doctest::Approx(expected).epsilon(0.001));
        CHECK(rig.last_right() == doctest::Approx(expected).epsilon(0.001));
    }
}

TEST_CASE("left is left and right is right, as the listener is turned") {
    Rig rig;
    rig.clips["c"] = clip_of(test::level(2, 0.5));
    const EntityId ears = add(rig.world, {at(0), AudioListener{}});
    add(rig.world, {at(4), AudioSource{.clip = "c"}});
    rig.run(3);
    CHECK(rig.last_right() == doctest::Approx(0.5 / 4).epsilon(0.001));
    CHECK(rig.last_left() == doctest::Approx(0.5 / 16).epsilon(0.001));
    Transform turned = at(0);
    turned.rotation = quat_from_euler(0, 3.14159265f, 0);
    REQUIRE(rig.world.set(ears, turned));
    rig.run(3);
    CHECK(rig.last_left() == doctest::Approx(0.5 / 4).epsilon(0.001));
    CHECK(rig.last_right() == doctest::Approx(0.5 / 16).epsilon(0.001));
}

TEST_CASE("without a place a stereo clip is heard as it is; with one it is mixed to mono") {
    std::vector<std::int16_t> stereo;
    for (int i = 0; i < 48000; ++i) stereo.insert(stereo.end(), {test::sample(0.5), test::sample(0.1)});
    Rig rig;
    rig.clips["s"] = clip_of(std::move(stereo), 2);
    add(rig.world, {AudioSource{.clip = "s", .spatial = false}});
    rig.run(2);
    CHECK(rig.last_left() == doctest::Approx(0.5).epsilon(0.001));
    CHECK(rig.last_right() == doctest::Approx(0.1).epsilon(0.001));
    add(rig.world, {AudioListener{}});
    scene::World& w = rig.world;
    const scene::ComponentType type = scene::ComponentType::audio_source;
    const EntityId id = w.query({&type, 1}).front();
    REQUIRE(w.set(id, AudioSource{.clip = "s"}));
    rig.run(2);
    CHECK(rig.last_left() == doctest::Approx(0.3 * std::sqrt(0.5)).epsilon(0.001));
}

TEST_CASE("a loop has no gap, also at another rate and pitch") {
    // 100 Hz fits a tenth of a second exactly: a loop of it must be the same sine all along.
    for (const auto& [rate, pitch] : {std::pair{48000u, 1.0f}, std::pair{22050u, 1.0f}, std::pair{44100u, 1.5f}}) {
        Rig rig;
        rig.clips["c"] = clip_of(test::sine(0.1, 100, 0.5, rate), 1, rate);
        add(rig.world, {AudioSource{.clip = "c", .pitch = pitch, .loop = true, .spatial = false}});
        rig.run(60);
        double worst = 0;
        for (std::size_t i = 0; i < rig.out.size() / 2; ++i)
            worst = std::max(worst, std::abs(static_cast<double>(rig.left(i)) - 0.5 * std::sin(2 * std::numbers::pi * 100 * static_cast<double>(pitch) * static_cast<double>(i) / kRate)));
        CAPTURE(rate);
        CAPTURE(pitch);
        CHECK(worst < 0.002);
    }
}

TEST_CASE("the same ticks give the same samples") {
    const auto play = [] {
        Rig rig;
        rig.clips["c"] = clip_of(test::noise(0.7, 0.4, 0, 44100), 1, 44100);
        add(rig.world, {AudioListener{}});
        const EntityId mover = add(rig.world, {at(-5, 0, -1), AudioSource{.clip = "c", .pitch = 1.3f, .loop = true}});
        rig.run(90, [&](int i) { REQUIRE(rig.world.set(mover, at(-5 + 0.1f * static_cast<float>(i), 0, -1))); });
        return rig.out;
    };
    CHECK(play() == play());
}

TEST_CASE("restart, another clip and removal; none of them clicks") {
    Rig rig;
    rig.clips["a"] = clip_of(test::level(0.1, 0.5));
    rig.clips["b"] = clip_of(test::level(5, -0.5));
    const AudioSource once{.clip = "a", .spatial = false};
    const EntityId id = add(rig.world, {once});
    rig.run(12);
    CHECK(rig.sounds.voices().empty());  // 0.1 s are 6 ticks
    CHECK(rig.last_left() == 0);
    CHECK(rig.mixer->playing() == 0);
    AudioSource again = once;
    again.restart = 1;
    REQUIRE(rig.world.set(id, again));
    rig.run(2);
    CHECK(rig.last_left() == doctest::Approx(0.5).epsilon(0.001));
    again.volume = 0.9f;  // no restart: it goes on
    REQUIRE(rig.world.set(id, again));
    rig.run(10);
    CHECK(rig.last_left() == 0);

    AudioSource other = again;
    other.clip = "b";
    other.volume = 1;
    REQUIRE(rig.world.set(id, other));
    rig.run(3);
    CHECK(rig.last_left() == doctest::Approx(-0.5).epsilon(0.001));
    const std::size_t from = rig.out.size() / 2;
    other.clip = "a";
    REQUIRE(rig.world.set(id, other));
    rig.run(2);
    REQUIRE(rig.world.destroy(id));
    rig.run(3);
    CHECK(rig.last_left() == 0);
    CHECK(rig.sounds.voices().empty());
    CHECK(rig.mixer->playing() == 0);
    // Removal and the change fade over 5 ms; only the start of a clip from its beginning is sharp (here 0.5).
    float most = 0;
    for (std::size_t i = from + 8; i < rig.out.size() / 2; ++i) most = std::max(most, std::abs(rig.left(i) - rig.left(i - 1)));
    CHECK(most <= 0.5f + 0.01f);
    CHECK(std::abs(rig.left(rig.out.size() / 2 - 3 * kTick + kRamp / 2)) == doctest::Approx(0.25).epsilon(0.05));
}

TEST_CASE("a source that passes the listener at 20 m/s makes no jump of its own") {
    Rig rig;
    rig.clips["c"] = clip_of(test::level(3, 0.5));
    add(rig.world, {AudioListener{}});
    const EntityId mover = add(rig.world, {at(-10, 0, -0.5f), AudioSource{.clip = "c", .max_distance = 8}});
    rig.run(60, [&](int i) { REQUIRE(rig.world.set(mover, at(-10 + 20.0f / 60 * static_cast<float>(i), 0, -0.5f))); });
    // From out of range, past the nose and out again. It comes into range faded in, not switched on.
    CHECK(*std::ranges::max_element(rig.out) > 0.4f);
    CHECK(rig.largest_step() < 0.002f);
    CHECK(rig.last_left() == 0);
    CHECK(rig.mixer->playing() == 0);
    CHECK(rig.sounds.voices().size() == 1);  // silent, but still keeping time
}

TEST_CASE("more than 256 voices: the quietest lose their place, loops come back at the right point") {
    Rig rig;
    rig.clips["c"] = clip_of(test::sine(1.0 / 3, 30, 0.001));
    add(rig.world, {AudioListener{}});
    std::vector<EntityId> near;
    for (int i = 0; i < 256; ++i) near.push_back(add(rig.world, {at(0, 0, -2), AudioSource{.clip = "c", .loop = true}}));
    const EntityId far = add(rig.world, {at(0, 0, -20), AudioSource{.clip = "c", .loop = true}});
    const EntityId once = add(rig.world, {at(0, 0, -30), AudioSource{.clip = "c"}});
    rig.run(10);
    CHECK(rig.mixer->playing() == 256);
    CHECK(rig.sounds.voices().size() == 258);
    const auto voice_of = [&](EntityId id) -> std::uint64_t {
        for (const Voice& v : rig.sounds.voices())
            if (v.entity == id) return v.id;
        return 0;
    };
    CHECK(rig.feed.serial_of(voice_of(far)) == 0);
    CHECK(rig.feed.serial_of(voice_of(once)) == 0);
    for (int i = 0; i < 3; ++i) REQUIRE(rig.world.destroy(near[static_cast<std::size_t>(i)]));
    rig.run(1);
    CHECK(rig.feed.serial_of(voice_of(far)) != 0);
    CHECK(rig.feed.serial_of(voice_of(once)) == 0);  // a one-off that lost its place is gone
    CHECK(rig.mixer->playing() <= 2 * 256);
    for (const Voice& v : rig.sounds.voices())
        if (v.entity == far) CHECK(v.at == (10ull * kTick % 16000) << 32);
}

TEST_CASE("the limiter keeps many at once below full scale") {
    Mixer mixer;
    const auto clip = clip_of(test::noise(1, 0.9));
    for (std::uint64_t i = 0; i < 40; ++i)
        mixer.apply({.type = Command::Type::start, .serial = i + 1, .clip = clip.get(), .step = step_of(*clip, 1), .left = 1, .right = 1});
    std::vector<float> out(2 * 4800);
    mixer.render(out.data(), 4800);
    CHECK(mixer.peak_before_limiter() > 10);
    CHECK(mixer.limited_frames() == 4800);
    for (const float v : out) REQUIRE(std::abs(v) <= kCeiling + 1e-5f);
}

TEST_CASE("pause holds every voice where it is") {
    const auto clip = clip_of(test::sine(1, 100, 0.5));
    Mixer mixer;
    mixer.apply({.type = Command::Type::start, .serial = 1, .clip = clip.get(), .step = step_of(*clip, 1), .left = 1, .right = 1});
    std::vector<float> out(2 * 2400);
    mixer.render(out.data(), 2400);
    mixer.apply({.type = Command::Type::pause});
    mixer.render(out.data(), 2400);
    CHECK(out.back() == 0);
    CHECK(mixer.playing() == 1);
    mixer.apply({.type = Command::Type::resume});
    mixer.render(out.data(), 2400);
    // It went on for the 5 ms of the fade, and from there.
    const double expected = 0.5 * std::sin(2 * std::numbers::pi * 100 * (2400 + kRamp + 1000) / static_cast<double>(kRate));
    CHECK(out[2000] == doctest::Approx(expected).epsilon(0.01));
}

TEST_CASE("a clip of more than five minutes is named as a problem") {
    Rig rig;
    rig.clips["long"] = clip_of(test::level(301, 0.1, 100), 1, 100);
    add(rig.world, {AudioSource{.clip = "long", .spatial = false}});
    add(rig.world, {AudioSource{.clip = "none"}});
    rig.run(1);
    const auto problems = rig.sounds.problems();
    REQUIRE(problems.size() == 2);
    CHECK(problems[0].clip == "none");
    CHECK(problems[1].clip == "long");
}

// The queue, with a second thread for the audio thread. This is the test for tsan.
TEST_CASE("commands cross to the audio thread and clips are freed only when it has let go") {
    auto output = Output::without_device();
    std::atomic<bool> done = false;
    std::thread mixing([&] {
        std::vector<float> out(2 * 480);
        while (!done) output->render(out.data(), 480);
    });
    std::weak_ptr<const Clip> last;
    std::uint64_t serial = 0;
    for (int round = 0; round < 400; ++round) {
        auto clip = clip_of(test::level(0.02, 0.1));
        last = clip;
        for (int i = 0; i < 40; ++i) {
            ++serial;
            output->send({.type = Command::Type::start, .loop = i % 2 == 0, .serial = serial, .clip = clip.get(), .step = step_of(*clip, 1), .left = 0.1f, .right = 0.1f}, clip);
            output->send({.type = Command::Type::update, .loop = i % 2 == 0, .serial = serial, .step = step_of(*clip, 2), .left = 0.2f, .glide = 100});
            if (i % 2 == 0) output->send({.type = Command::Type::stop, .serial = serial});
        }
        output->collect();
    }
    output->send({.type = Command::Type::stop_all});
    for (int i = 0; i < 2000 && output->held(); ++i) {
        output->collect();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    done = true;
    mixing.join();
    CHECK(output->held() == 0);
    CHECK(last.expired());
}

TEST_CASE("the output runs with miniaudio's null backend, which plays nothing") {
    auto opened = Output::open(true);
    REQUIRE(opened);
    Output& output = **opened;
    auto clip = clip_of(test::level(0.05, 0.5));
    output.send({.type = Command::Type::start, .serial = 1, .clip = clip.get(), .step = step_of(*clip, 1), .left = 1, .right = 1}, clip);
    for (int i = 0; i < 2000 && output.held(); ++i) {
        output.collect();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(output.held() == 0);  // the device's thread has played it to its end
}

TEST_CASE("200 sources at once: time per 10 ms of sound") {
    Rig rig;
    rig.clips["c"] = clip_of(test::noise(2, 0.01, 0, 44100), 1, 44100);
    add(rig.world, {AudioListener{}});
    for (int i = 0; i < 200; ++i)
        add(rig.world, {at(static_cast<float>(i % 20) - 10, 0, -1 - static_cast<float>(i / 20)), AudioSource{.clip = "c", .pitch = 1.1f, .loop = true}});
    rig.run(2);
    REQUIRE(rig.mixer->playing() == 200);
    using clock = std::chrono::steady_clock;
    std::vector<float> out(2 * 480);
    std::vector<double> mixing, following;
    for (int i = 0; i < 1000; ++i) {
        const auto from = clock::now();
        rig.mixer->render(out.data(), 480);
        mixing.push_back(std::chrono::duration<double, std::milli>(clock::now() - from).count());
    }
    for (int i = 0; i < 600; ++i) {
        const auto from = clock::now();
        rig.sounds.tick(rig.world, kTick);
        rig.feed.follow(rig.sounds, rig.world, listener_of(rig.world), rig.direct, kTick);
        following.push_back(std::chrono::duration<double, std::milli>(clock::now() - from).count());
        rig.mixer->render(out.data(), 480);
    }
    std::ranges::sort(mixing);
    std::ranges::sort(following);
    MESSAGE("mixing 10 ms of 200 voices: median " << mixing[500] << " ms, p99 " << mixing[990] << " ms; a tick of 200 sources: median " << following[300]
                                                  << " ms, p99 " << following[594] << " ms");
}

}  // namespace

// Run only where ffmpeg can make the files; see CMakeLists.txt.
TEST_SUITE("formats") {
TEST_CASE("mp3, flac and ogg made by ffmpeg are read") {
    const Dir dir;
    test::write_wav(dir.path / "in.wav", [] {
        std::vector<std::int16_t> out;
        for (const std::int16_t s : test::sine(1, 440, 0.5, 44100)) out.insert(out.end(), {s, s});
        return out;
    }(), 2, 44100);
    for (const auto& [name, options] : {std::pair{"a.mp3", "-c:a libmp3lame"}, std::pair{"a.flac", "-c:a flac"}, std::pair{"a.ogg", "-c:a vorbis -strict -2"}}) {
        CAPTURE(name);
        const std::string command = std::string(AETHER_FFMPEG) + " -v error -y -i " + (dir.path / "in.wav").string() + " " + options + " " + (dir.path / name).string();
        REQUIRE(std::system(command.c_str()) == 0);
        const auto clip = load_clip(dir.path / name);
        REQUIRE(clip);
        CHECK((*clip)->channels == 2);
        CHECK((*clip)->rate == 44100);
        CHECK((*clip)->seconds() == doctest::Approx(1).epsilon(0.1));
        double sum = 0;
        for (const std::int16_t s : (*clip)->samples) sum += (s / 32768.0) * (s / 32768.0);
        CHECK(std::sqrt(sum / static_cast<double>((*clip)->samples.size())) == doctest::Approx(0.5 / std::sqrt(2)).epsilon(0.15));
    }
}
}

TEST_CASE("without an AudioListener the ears stand on the camera's view axis, as deep as the character nearest to it") {
    using namespace aether;
    scene::World world;
    const auto place = [&](Vec3 at, scene::ComponentValue component) {
        scene::Transform t;
        t.position = at;
        const auto made = world.create({t, component});
        REQUIRE(made);
        return *made;
    };
    const auto move = [&](EntityId id, Vec3 at) {
        scene::Transform t = *world.get<scene::Transform>(id);
        t.position = at;
        REQUIRE(world.set(id, t));
    };
    const EntityId camera = place({0, 0, 10}, scene::Camera{});  // looks along -Z
    CHECK(audio::listener_of(world).position.z == doctest::Approx(10));
    const EntityId hero = place({1, -1, 0}, scene::CharacterController{});
    audio::Ease ease;
    CHECK(audio::listener_of(world, &ease, true).position.z == doctest::Approx(0));
    CHECK(audio::listener_of(world).position.x == doctest::Approx(0));
    // The hero walks: followed at once.
    move(hero, {1, -1, -1});
    CHECK(audio::listener_of(world, &ease, true).position.z == doctest::Approx(-1));
    // Another steps nearer to the axis, 6 m further in: the ears go over in half a second, without a step over 0.3 m.
    const EntityId other = place({0, 0, -7}, scene::CharacterController{});
    float last = -1;
    for (int tick = 0; tick < 31; ++tick) {
        const float now = audio::listener_of(world, &ease, true).position.z;
        CHECK_MESSAGE(std::abs(now - last) < 0.3f, tick << " " << now);
        last = now;
    }
    CHECK(last == doctest::Approx(-7));
    // A cut jumps.
    move(other, {40, 0, 0});
    move(camera, {0, 0, 30});
    CHECK(audio::listener_of(world, &ease, true).position.z == doctest::Approx(-1));
    // Through a character's eyes: the ears are at the camera.
    move(camera, {1, -0.3f, -1});
    CHECK(audio::listener_of(world).position.z == doctest::Approx(-1));
    CHECK(audio::listener_of(world).position.y == doctest::Approx(-0.3));
}
