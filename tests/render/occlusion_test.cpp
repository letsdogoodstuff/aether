// Ambient occlusion against a converged one, standing still and turning.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>

#include "aether/platform/files.h"
#include "aether/scene/serialize.h"
#include "gpu.h"

using namespace test;

namespace {

constexpr float kFps = 60;

struct Shot {
    std::string name;
    std::shared_ptr<const render::RenderScene> scene;
    std::function<render::RenderCamera(float)> camera;  // after so many seconds
    float ev100 = 14;
    std::function<std::shared_ptr<const render::RenderScene>(float)> moving{};  // the scene after so many seconds, instead
};

// Every other effect that needs rays, gathers over time, spreads across the picture or bends its brightness is off.
render::Settings plain() { return {.sky_visibility = false, .occlusion_radius = 1, .tone_curve = render::ToneCurve::linear, .bloom = 0, .local_exposure = 0}; }

std::vector<float> occlusion(const Shot& shot, std::uint32_t frames, bool exact, std::uint32_t width, std::uint32_t height, float seconds = 0) {
    return draw(shot.scene, shot.camera(seconds), {Buffer::occlusion}, [&](auto& q) {
        q.width = width, q.height = height, q.frames = frames, q.ev100 = shot.ev100, q.settings = plain(), q.exact_occlusion = exact;
    }).images[0].values;
}

struct Errors { double mean = 0, rms = 0, broad = 0; };  // broad: rms of the means of 16 x 16 pixels, as blotches and streaks have
template <class T>
Errors errors(const std::vector<T>& a, const std::vector<T>& b, std::uint32_t width, std::uint32_t height, std::size_t channels) {
    Errors out;
    std::vector<double> blocks((width / 16) * std::size_t{height / 16});
    for (std::size_t y = 0; y < height; ++y)
        for (std::size_t x = 0; x < width; ++x) {
            const std::size_t at = (y * width + x) * channels + (channels > 1 ? 1 : 0);
            const double e = static_cast<double>(a[at]) - static_cast<double>(b[at]);
            out.mean += e;
            out.rms += e * e;
            if (x / 16 < width / 16 && y / 16 < height / 16) blocks[y / 16 * (width / 16) + x / 16] += e / 256;
        }
    const double n = static_cast<double>(width) * height;
    for (const double b2 : blocks) out.broad += b2 * b2 / static_cast<double>(blocks.size());
    return {out.mean / n, std::sqrt(out.rms / n), std::sqrt(out.broad)};
}

// What a window shows after 45 frames of motion, against converged pictures of the last two moments.
struct Filmed {
    std::vector<std::uint8_t> last, right;
    Errors errors;
    double flicker = 0;  // rms of how the error changes from one picture to the next
};
Filmed film(const Shot& shot, std::uint32_t width, std::uint32_t height, bool on, std::uint32_t reference_frames) {
    constexpr std::uint32_t kFrames = 45;
    render::Settings settings = plain();
    settings.ambient_occlusion = on;
    std::array<std::vector<std::uint8_t>, 2> shown, right;
    const auto take = [&](const render::LiveResult& r) {
        for (const auto& q : r.pictures) {
            if (q.number + 2 < kFrames) continue;
            auto& to = shown[q.number + 2 - kFrames];
            to.resize(std::size_t{q.width} * q.height * 4);
            for (std::size_t y = 0; y < q.height; ++y) std::memcpy(&to[y * q.width * 4], q.rgba.data() + y * q.pitch, std::size_t{q.width} * 4);
        }
    };
    std::array<std::shared_ptr<const render::RenderScene>, 2> scenes;
    const auto camera = [&](std::uint32_t i) { return shot.camera(static_cast<float>(i) / kFps); };
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        const bool kept = i + 2 >= kFrames;
        const auto scene = shot.moving ? shot.moving(static_cast<float>(i) / kFps) : shot.scene;
        if (kept) scenes[i + 2 - kFrames] = scene;
        take(ok(renderer().live({.scene = scene, .camera = camera(i), .width = width, .height = height, .ev100 = shot.ev100, .settings = settings, .cut = i == 0, .read_back = kept})));
    }
    take(ok(renderer().finish_live()));
    for (std::uint32_t k = 0; k < 2; ++k)
        right[k] = draw(scenes[k], camera(kFrames - 2 + k), {Buffer::final}, [&](auto& q) {
            q.width = width, q.height = height, q.frames = reference_frames, q.ev100 = shot.ev100, q.settings = settings, q.exact_occlusion = on;
        }).images[0].bytes;
    REQUIRE(shown[0].size() == right[0].size());
    REQUIRE(shown[1].size() == right[1].size());
    Filmed out{shown[1], right[1], errors(shown[1], right[1], width, height, 4)};
    for (std::size_t i = 1; i < shown[0].size(); i += 4) {
        const double d = (int{shown[1][i]} - int{right[1][i]}) - (int{shown[0][i]} - int{right[0][i]});
        out.flicker += d * d;
    }
    out.flicker = std::sqrt(out.flicker / (static_cast<double>(width) * height));
    return out;
}

Shot room_shot(const std::string& name, const std::filesystem::path& file, Vec3 from, Vec3 at, float fov, float ev100) {
    scene::World world = ok(scene::load_scene(ok(platform::read_file(file))));
    render::Extractor extractor;
    // Turns by 20 degrees per second about the eye.
    return {name, extractor.extract(world, 1, 0), [=](float t) {
        const float a = t * 0.349f, x = at.x - from.x, z = at.z - from.z;
        return look(from, {from.x + x * std::cos(a) - z * std::sin(a), at.y, from.z + x * std::sin(a) + z * std::cos(a)}, fov);
    }, ev100};
}

}  // namespace

TEST_CASE("occlusion has the values that geometry gives") {
    // Seen from above: an open floor, and a floor that meets a wall. Close to the wall it hides half of the hemisphere.
    Stage s;
    s.add({{"SkyLight", R"({"nits":1000})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.5,0],"scale":[40,1,40]})"}});
    const EntityId wall = s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-5,5,0],"scale":[10,10,40]})"}});
    const auto measured = [&](bool exact, render::RenderCamera camera) {
        const auto r = draw(s.extract(), camera, {Buffer::occlusion}, [&](auto& q) { q.frames = 32, q.settings = plain(), q.exact_occlusion = exact; });
        return r.images[0];
    };
    // The wall is on the left, where the floor starts at x = 0.
    const auto camera = look({0.9f, 3, 0}, {0.9f, 0, 0}, 60);
    std::array<double, 4> right{};
    for (const bool exact : {true, false}) {
        CAPTURE(exact);
        s.patch(wall, "MeshRenderer", R"({"visible":true})");
        const auto image = measured(exact, camera);
        const auto at = [&](double x) { return static_cast<double>(mean(image, static_cast<std::uint32_t>(128 + (x - 0.9) / (3 * 0.57735) * 128), 128, 0).x); };
        MESSAGE("beside a wall, exact ", exact, ", values: ", at(0.03), " ", at(0.1), " ", at(0.3), " ", at(0.6), " ", at(1.5));
        if (exact) CHECK(std::fabs(at(0.03) - 0.5) < 0.05);
        const std::array now{at(0.03), at(0.1), at(0.3), at(0.6)};
        if (exact) right = now;
        // The first is 2 pixels from the wall, less than what is averaged.
        for (std::size_t i = 0; i < now.size(); ++i) CHECK(std::fabs(now[i] - right[i]) < (i == 0 ? 0.06 : 0.02));
        CHECK(at(0.1) < at(0.3));
        CHECK(at(0.3) < at(0.6));
        CHECK(at(1.5) == doctest::Approx(1).epsilon(0.001));
        s.patch(wall, "MeshRenderer", R"({"visible":false})");
        for (const auto& c : {camera, look({0, 1.7f, 0}, {8, 0, 3}, 60)}) {  // also at a low angle
            const auto open = render::statistics(measured(exact, c));
            CHECK(open.channels[0].min > 0.999);
        }
    }
}

TEST_CASE("occlusion is close to a converged one, at once, over time and while the camera turns") {
    Stage s;
    shapes_outdoors(s);
    constexpr std::uint32_t kWidth = 640, kHeight = 360;
    const Shot shot{"shapes", s.extract(), [](float t) { const float a = t * 0.349f; return look({5 * std::cos(a) + 9 * std::sin(a), 3.2f, 9 * std::cos(a) - 5 * std::sin(a)}, {0, 0.9f, 0}, 38); }};
    const auto reference = occlusion(shot, 64, true, kWidth, kHeight);
    for (const std::uint32_t frames : {1u, 32u}) {
        const auto e = errors(occlusion(shot, frames, false, kWidth, kHeight), reference, kWidth, kHeight, 1);
        MESSAGE(frames, " frames, values: mean ", e.mean, " rms ", e.rms, " broad ", e.broad);
        CHECK(std::fabs(e.mean) < 0.005);
        CHECK(e.rms < 0.04);
        CHECK(e.broad < 0.015);
    }
    const Filmed on = film(shot, kWidth, kHeight, true, 64), off = film(shot, kWidth, kHeight, false, 32);
    MESSAGE("turning, of 255: rms ", on.errors.rms, " broad ", on.errors.broad, " flicker ", on.flicker, ", without occlusion ", off.errors.rms, " ", off.errors.broad, " ", off.flicker);
    CHECK(on.errors.rms < off.errors.rms + 0.5);
    CHECK(on.errors.broad < off.errors.broad + 0.5);
    CHECK(on.flicker < off.flicker + 0.5);
}

TEST_CASE("occlusion follows what moves and leaves nothing behind") {
    Stage s;
    s.add({{"SkyLight", R"({"nits":4000})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.5,0],"scale":[40,1,40]})"}});
    const EntityId box = s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-1.5,0.4,0],"scale":[0.8,0.8,0.8]})"}});
    std::uint64_t tick = 0;
    const Shot shot{"moving", nullptr, [](float) { return look({0, 2.5f, 5}, {0, 0.3f, 0}, 45); }, 12, [&](float t) {
        s.patch(box, "Transform", std::format(R"({{"position":[{},0.4,0]}})", -1.5f + 4 * t));
        return s.extract(++tick);
    }};
    const Filmed on = film(shot, 640, 360, true, 64), off = film(shot, 640, 360, false, 32);
    save(render::Image{.buffer = Buffer::final, .width = 640, .height = 360, .channels = 4, .bytes = on.last}, "ao_moving");
    save(render::Image{.buffer = Buffer::final, .width = 640, .height = 360, .channels = 4, .bytes = on.right}, "ao_moving_reference");
    MESSAGE("a moving box, of 255: mean ", on.errors.mean, " rms ", on.errors.rms, " broad ", on.errors.broad, ", without occlusion ", off.errors.mean, " ", off.errors.rms, " ", off.errors.broad);
    CHECK(std::fabs(on.errors.mean) < 0.5);
    CHECK(on.errors.broad < 1.25);  // 1.66 when history was told apart by distance alone, 0.94 now
}

// A leaf has few pixels, and often one of them alone in its plane. Taken for the range of what is likely, its noise threw away what
// earlier frames had gathered, and leaves swelled and faded as long as anything moved anywhere.
TEST_CASE("leaves do not flicker while something else moves") {
    Stage s;
    s.add({{"SkyLight", R"({"nits":4000})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.5,0],"scale":[40,1,40]})"}});
    std::uint32_t seed = 1;
    const auto next = [&](float low, float high) { return seed = seed * 1664525u + 1013904223u, low + (high - low) * static_cast<float>(seed >> 8) / 16777216.0f; };
    for (int i = 0; i < 400; ++i) {
        const float x = next(-1, 1), y = next(0.05f, 1.2f), z = next(-1, 1), pitch = next(-80, 80), yaw = next(0, 360);
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},{},{}],"rotation":{{"deg":[{},{},0]}},"scale":[0.2,0.004,0.1]}})", x, y, z, pitch, yaw)}});
    }
    const EntityId far = s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0.1,30],"scale":[0.1,0.1,0.1]})"}});  // behind the eye
    std::uint64_t tick = 0;
    const Shot shot{"leaves", nullptr, [](float) { return look({0, 2.5f, 5}, {0, 0.5f, 0}, 30); }, 12, [&](float t) {
        s.patch(far, "Transform", std::format(R"({{"position":[{},0.1,30]}})", t));
        return s.extract(++tick);
    }};
    const Filmed on = film(shot, 640, 360, true, 64), off = film(shot, 640, 360, false, 32);
    save(render::Image{.buffer = Buffer::final, .width = 640, .height = 360, .channels = 4, .bytes = on.last}, "ao_leaves");
    MESSAGE("leaves, of 255: rms ", on.errors.rms, " broad ", on.errors.broad, " flicker ", on.flicker, ", without occlusion ", off.errors.rms, " ", off.errors.broad, " ", off.flicker);
    CHECK(on.flicker < 2.5);  // 4.43 before, 1.82 now
}

// AETHER_SCENES=directory with window_room.scene.json render_tests -ns -tc="measure: occlusion"
TEST_CASE("measure: occlusion" * doctest::skip()) {
    const char* folder = std::getenv("AETHER_SCENES");
    REQUIRE(folder != nullptr);
    const char* tag = std::getenv("AETHER_TAG");
    const std::string label = tag ? tag : "now";
    constexpr std::uint32_t kWidth = 1920, kHeight = 1080;
    std::vector<Shot> shots{room_shot("window_room", std::filesystem::path(folder) / "window_room.scene.json", {4.7f, 1.65f, 3.8f}, {1.6f, 0.85f, 1.1f}, 66, 12.6f)};
    Stage outdoors;
    shapes_outdoors(outdoors);
    shots.push_back({"shapes", outdoors.extract(), [](float t) { const float a = t * 0.349f; return look({5 * std::cos(a) + 9 * std::sin(a), 3.2f, 9 * std::cos(a) - 5 * std::sin(a)}, {0, 0.9f, 0}, 38); }, 14});
    Stage benchmark;
    benchmark_outdoors(benchmark);
    shots.push_back({"outdoors", benchmark.extract(), [](float t) { const float a = t * 0.349f; return look({0.6f + 7.2f * std::sin(a), 1.7f, 7.2f * std::cos(a)}, {0, 0.9f, 0}, 45); }, 14});
    for (const Shot& shot : shots) {
        const auto reference = occlusion(shot, 64, true, kWidth, kHeight);
        const auto check = occlusion(shot, 32, true, kWidth, kHeight);
        const auto noise = errors(check, reference, kWidth, kHeight, 1);
        MESSAGE(shot.name, ": reference with half the frames, rms ", noise.rms);
        const auto picture = [&](const std::vector<float>& v, std::string_view kind) {
            render::Image image{.buffer = Buffer::occlusion, .width = kWidth, .height = kHeight, .channels = 1, .values = v};
            for (float& x : image.values) x = x * x;  // about how a display shows it
            save(image, std::format("ao_{}_{}_{}", shot.name, kind, label), 0);
        };
        picture(reference, "reference");
        for (const std::uint32_t frames : {1u, 16u, 64u}) {
            const auto now = occlusion(shot, frames, false, kWidth, kHeight);
            const auto e = errors(now, reference, kWidth, kHeight, 1);
            MESSAGE(shot.name, " still, ", frames, " frames: mean ", e.mean, " rms ", e.rms, " broad ", e.broad);
            if (frames != 16) picture(now, std::format("{}f", frames));
        }
        for (const bool on : {true, false}) {
            const Filmed f = film(shot, kWidth, kHeight, on, on ? 128 : 32);
            MESSAGE(shot.name, " turning, occlusion ", std::string(on ? "on" : "off"), ", of 255: mean ", f.errors.mean, " rms ", f.errors.rms, " broad ", f.errors.broad, " flicker ", f.flicker);
            if (!on) continue;
            save(render::Image{.buffer = Buffer::final, .width = kWidth, .height = kHeight, .channels = 4, .bytes = f.last}, std::format("ao_{}_turning_{}", shot.name, label));
            save(render::Image{.buffer = Buffer::final, .width = kWidth, .height = kHeight, .channels = 4, .bytes = f.right}, std::format("ao_{}_turning_reference", shot.name));
        }
        const auto r = draw(shot.scene, shot.camera(0), {Buffer::final}, [&](auto& q) { q.width = kWidth, q.height = kHeight, q.frames = 64, q.ev100 = shot.ev100, q.settings = plain(); });
        for (const auto& p : r.passes)
            if (p.name == "ambient occlusion" || p.name == "sky ambient") MESSAGE(shot.name, " gpu ms: ", p.name, " ", p.ms, ", frame ", r.gpu_ms);
    }
}
