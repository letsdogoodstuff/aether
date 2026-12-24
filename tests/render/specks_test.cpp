// Entities with Particles: embers, drops, dust.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <numbers>
#include <optional>
#include <utility>

#include "aether/shader/package.h"
#include "blocks.h"
#include "gpu.h"
#include "specks.h"

using namespace test;

namespace {

constexpr double kPi = std::numbers::pi;
constexpr std::uint32_t kSide = 256;
constexpr float kAcross = 4;  // metres

// Seen along parallel lines, against black.
render::RenderCamera flat(Vec3 from = {0, 0, 10}, Vec3 at = {0, 0, 0}) {
    render::RenderCamera camera = look(from, at);
    camera.orthographic = true;
    camera.ortho_height = kAcross;
    return camera;
}
render::RenderResult shoot(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, const std::function<void(render::RenderRequest&)>& change = {}) {
    return draw(scene, camera, {Buffer::hdr}, [&](auto& q) {
        q.width = q.height = kSide;
        q.ev100 = 8;
        q.frames = 4;
        if (change) change(q);
    });
}
// Light in all, in nits times square metres of the picture.
double light(const render::Image& image) {
    double sum = 0;
    for (std::uint32_t y = 0; y < kSide; ++y)
        for (std::uint32_t x = 0; x < kSide; ++x) sum += static_cast<double>(pixel(image, x, y).y);
    return sum * std::pow(static_cast<double>(kAcross) / kSide, 2);
}
// What so many send, each a disk that shrinks to nothing, seen at any moment of its life: a third of the full disk on average.
double expected(double alive, double size, double nits) { return alive * kPi * size * size / 4 / 3 * nits; }
bool same(const render::RenderResult& a, const render::RenderResult& b) {
    REQUIRE(!a.images[0].values.empty());
    return a.images[0].values == b.images[0].values;
}
bool has_pass(const render::RenderResult& r, std::string_view name) {
    return std::ranges::any_of(r.passes, [&](const auto& p) { return p.name == name; });
}

constexpr const char* kEmbers = R"({"rate":2000,"lifetime":2,"area":[1,0.2,1],"velocity":[0.3,0.8,0],"gravity":-0.05,"turbulence":0.5,"size":0.02,"emissive_nits":300})";

}  // namespace

TEST_CASE("the same moment looks the same, whether it was reached or jumped to") {
    const auto camera = look({0, 1, 4}, {0, 0.7f, 0});
    Stage walked, jumped;
    for (Stage* s : {&walked, &jumped}) {
        s->add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[10,1,10]})"}});
        s->add({{"PointLight", R"({"lumens":800})"}, {"Transform", R"({"position":[1,2,1]})"}});
        s->add({{"Particles", kEmbers}});
        s->add({{"Particles", R"({"rate":900,"emissive_nits":0,"color":[0.5,0.5,0.5]})"}, {"Transform", R"({"position":[-1,0,0]})"}});
    }
    for (std::uint64_t tick = 0; tick < 90; tick += 9) (void)shoot(walked.running(tick), camera);
    const auto a = shoot(walked.running(90), camera), b = shoot(jumped.running(90), camera), later = shoot(jumped.running(91), camera);
    CHECK(same(a, b));
    CHECK_FALSE(same(a, later));
    CHECK(has_pass(a, "specks"));
    save(a.images[0], "specks", 8);
}

TEST_CASE("nothing is drawn for no specks") {
    Stage s;
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}});
    s.add({{"PointLight", R"({"lumens":800})"}, {"Transform", R"({"position":[1,2,1]})"}});
    const auto camera = look({0, 1, 4}, {0, 0.7f, 0});
    const auto without = shoot(s.extract(), camera);
    const EntityId id = s.add({{"Particles", R"({"rate":0})"}});
    const auto none = shoot(s.extract(), camera);
    s.patch(id, "Particles", R"({"rate":50})");
    s.patch(id, "Transform", R"({"position":[0,0,50]})");  // behind the eye
    const auto unseen = shoot(s.extract(), camera);
    for (const auto* r : {&without, &none, &unseen}) {
        CHECK_FALSE(has_pass(*r, "specks"));
        CHECK(same(*r, without));
    }
}

TEST_CASE("the box claimed for specks holds them all their lives, and is hardly larger than what they fly through") {
    constexpr std::uint32_t kThreads = 1 << 14;  // for 64 specks each, see specks_flight.slang
    static const auto program = ok(shader::load_package(std::filesystem::path(AETHER_TEST_SHADER_DIR) / "specks_flight.shader"));
    ok(render::blocks::check<render::blocks::SpecksLight>(program));
    const auto pipeline = ok(device().create_compute_pipeline(program, {.entry = "flight", .label = "flight"}));
    struct Kind { std::string_view name, particles, transform = R"({"position":[3,-2,5]})"; };
    constexpr std::string_view kTurned = R"({"position":[3,-2,5],"rotation":{"deg":[40,25,70]}})";
    constexpr std::string_view kFountain = R"({"lifetime":0.75,"area":[0.04,0,0.04],"velocity":[0,3.4,0],"spread":0.13,"gravity":1,"turbulence":0.05,"size":0.022})";
    for (const auto& [name, particles, transform] : {
             Kind{"as they come", "{}"}, Kind{"embers", kEmbers}, Kind{"a fountain", kFountain}, Kind{"a fountain, turned", kFountain, kTurned},
             Kind{"a burst", R"({"lifetime":1,"area":[0,0,0],"velocity":[0,4,0],"spread":{"deg":180},"gravity":0.5,"turbulence":0,"size":0.05})"},
             Kind{"snow, turned", R"({"lifetime":5,"area":[20,8,20],"velocity":[1,-1.5,0],"spread":0.2,"gravity":0,"turbulence":1,"size":0.02})", kTurned},
             Kind{"dust", R"({"lifetime":4,"area":[0,0,0],"velocity":[0,0,0],"spread":0,"gravity":0,"turbulence":0.5,"size":0.01})"},
             Kind{"sparks, turned", R"({"lifetime":0.3,"area":[0,0,0],"velocity":[3,3,0],"spread":0.5,"gravity":1,"turbulence":2,"size":0.01})", kTurned}}) {
        CAPTURE(std::string(name));
        Stage s;
        s.add({{"Particles", particles}, {"Transform", transform}});
        const auto scene = s.extract();
        REQUIRE(scene->specks.size() == 1);
        const render::Emitter emitter = render::emitter_of(scene->specks[0], 0);
        const render::Bounds claimed = render::reach_of(scene->specks[0]);
        std::vector<std::array<float, 4>> ends(std::size_t{kThreads} * 2);  // the least and the most of each thread
        const std::uint64_t size = ends.size() * sizeof(ends[0]);
        const auto in = ok(device().create_buffer({.size = 256, .memory = rhi::MemoryType::upload, .label = "emitter"}));
        const auto out = ok(device().create_buffer({.size = size, .label = "ends"}));
        const auto copy = ok(device().create_buffer({.size = size, .memory = rhi::MemoryType::readback, .label = "copy of ends"}));
        std::memcpy(ok(device().map(in)).data(), &emitter, sizeof(emitter));
        auto list = ok(device().begin_commands(rhi::QueueType::graphics, "flight"));
        list.bind_pipeline(pipeline);
        list.bind_block(0, render::blocks::SpecksLight{.emitters = ok(device().buffer_descriptor(in)), .lit = ok(device().buffer_descriptor(out)), .count = kThreads});
        list.dispatch(kThreads / 64, 1);
        list.barrier(rhi::Use::compute_write, rhi::Use::copy_read);
        list.copy_buffer(out, 0, copy, 0, size);
        ok(device().wait(ok(device().submit(std::move(list)))));
        std::memcpy(ends.data(), ok(device().map(copy)).data(), size);
        std::array<float, 3> low = {ends[0][0], ends[0][1], ends[0][2]}, high = {ends[1][0], ends[1][1], ends[1][2]};
        for (std::size_t i = 0; i < ends.size(); i += 2)
            for (std::size_t a = 0; a < 3; ++a) {
                low[a] = std::min(low[a], ends[i][a]);
                high[a] = std::max(high[a], ends[i + 1][a]);
            }
        const std::array from{claimed.min.x, claimed.min.y, claimed.min.z}, to{claimed.max.x, claimed.max.y, claimed.max.z};
        std::array<float, 3> wider{};
        for (std::size_t a = 0; a < 3; ++a) {
            CAPTURE(a);
            CHECK(from[a] <= low[a] + 1e-4f);
            CHECK(to[a] >= high[a] - 1e-4f);
            wider[a] = (to[a] - from[a]) / (high[a] - low[a]);
            CHECK(wider[a] < 1.3f);
        }
        MESSAGE(std::string(name), ": they fly through ", high[0] - low[0], " x ", high[1] - low[1], " x ", high[2] - low[2], " m, and the box is ", wider[0], ", ", wider[1], ", ", wider[2], " times as wide");
    }
}

TEST_CASE("specks are drawn wherever they fly, and cost nothing where they do not") {
    // Seen from 5 m away, 2.7 m across: the emitter at 0 is out of the picture.
    const auto seen = [](std::string_view particles, std::string_view transform, Vec3 at) {
        Stage s;
        s.add({{"Particles", std::format(R"({{"rate":2000,"area":[0,0,0],"turbulence":0,"size":0.05,"color":[1,1,1],"emissive_nits":100,{}}})", particles)}, {"Transform", transform}});
        const auto r = shoot(s.extract(), look({at.x, at.y, at.z + 5}, at, 30));
        const bool drawn = has_pass(r, "specks");
        CHECK(drawn == (light(r.images[0]) > 0));  // no more is taken for in view than has to be
        return drawn;
    };
    const char *still = R"({})", *over = R"({"rotation":{"deg":[0,0,90]}})";
    // A jet flies up, or turned over to the left.
    const char* jet = R"("lifetime":1,"velocity":[0,10,0],"spread":0.1,"gravity":0)";
    CHECK(seen(jet, still, {0, 6, 0}));
    CHECK_FALSE(seen(jet, still, {6, 0, 0}));
    CHECK_FALSE(seen(jet, still, {0, -6, 0}));
    CHECK(seen(jet, over, {-6, 0, 0}));
    CHECK_FALSE(seen(jet, over, {0, 6, 0}));
    // All around, and falling.
    const char* burst = R"("lifetime":1,"velocity":[0,10,0],"spread":{"deg":180},"gravity":0)";
    for (const Vec3 at : {Vec3{6, 0, 0}, Vec3{-6, 0, 0}, Vec3{0, 6, 0}, Vec3{0, -6, 0}}) CHECK(seen(burst, over, at));
    const char* drops = R"("lifetime":2,"velocity":[0,0,0],"gravity":1)";
    CHECK(seen(drops, still, {0, -10, 0}));
    CHECK_FALSE(seen(drops, still, {0, 4, 0}));
    // 10 m/s up is 5.1 m high at most, and 3.5 m below the start at the end of the longest life.
    const char* thrown = R"("lifetime":1.8,"velocity":[0,10,0],"spread":0,"gravity":1)";
    CHECK(seen(thrown, still, {0, 4, 0}));
    CHECK_FALSE(seen(thrown, still, {0, 8, 0}));
    CHECK(seen(thrown, still, {0, -3, 0}));
    CHECK_FALSE(seen(thrown, still, {0, -8, 0}));
}

TEST_CASE("specks send as much light as their number, size and brightness say") {
    // Large and far below a pixel (16 mm); as they are, and drawn out along their way.
    for (const double size : {0.1, 0.004})
        for (const double stretch : {0.0, 0.1}) {
            Stage s;
            s.add({{"Particles", std::format(R"({{"rate":8000,"lifetime":2,"area":[2,2,2],"velocity":[0,0.2,0],"spread":3.14,"turbulence":0.5,"size":{},"color":[1,1,1],"emissive_nits":100,"stretch":{}}})", size, stretch)}});
            const double found = light(shoot(s.running(600), flat()).images[0]), right = expected(16000, size, 100);
            MESSAGE(size, " m, stretch ", stretch, " s: ", found, ", expected ", right);
            CHECK(relative(found, right) < 0.03);
        }
}

TEST_CASE("matt specks are lit as matt balls, and not through walls") {
    // So few and small that they hardly hide each other: 1 % of the picture.
    const char* dust = R"({"rate":8000,"lifetime":2,"area":[2,2,2],"velocity":[0,0,0],"turbulence":0.1,"size":0.004,"color":[0.5,0.5,0.5],"emissive_nits":0})";
    // The sun behind the eye, beside it, and nearly against it. Without a sky.
    for (const double turn : {0.0, 90.0, 150.0}) {
        Stage s;
        s.add({{"SkyLight", R"({"intensity":0})"}});
        s.add({{"Particles", dust}});
        s.add({{"DirectionalLight", R"({"lux":1000,"color":[1,1,1]})"}, {"Transform", std::format(R"({{"rotation":{{"deg":[0,{},0]}}}})", turn)}});
        const double a = turn * kPi / 180, phase = (std::sin(a) + (kPi - a) * std::cos(a)) / kPi * 2 / 3;
        const double found = light(shoot(s.running(600), flat()).images[0]), right = expected(16000, 0.004, 0.5 * 1000 / kPi * phase);
        MESSAGE("light from ", turn, " degrees: ", found, ", expected ", right);
        CHECK(relative(found, right) < 0.03);
        // A wall between them and the sun, out of view.
        s.add({{"MeshRenderer", R"({"mesh":"asset:box","camera_visible":false})"}, {"Transform", std::format(R"({{"position":[{},0,{}],"rotation":{{"deg":[0,{},0]}},"scale":[8,8,0.1]}})", 20 * std::sin(a), 20 * std::cos(a), turn)}});
        CHECK(light(shoot(s.running(601), flat()).images[0]) < 0.01 * right);
    }
    // In even light from all sides each shows its albedo, in both modes. From so far that it is as flat() shows it.
    const render::RenderCamera far = look({0, 0, 40}, {0, 0, 0}, static_cast<float>(2 * std::atan(static_cast<double>(kAcross) / 80) * 180 / kPi));
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        const auto in_even_light = [&](bool specks) {
            Stage s;
            s.add({{"SkyLight", R"({"nits":100})"}});
            s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-300,0]})"}});
            if (specks) s.add({{"Particles", dust}});
            return light(shoot(s.running(600), far, [&](auto& q) { q.settings.mode = mode; }).images[0]);
        };
        const double hidden = in_even_light(false) - in_even_light(true), right = expected(16000, 0.004, 100 - 50);
        MESSAGE(render::to_string(mode), ", in even light: they take away ", hidden, ", expected ", right);
        CHECK(relative(hidden, right) < 0.05);
    }
    // By a lamp, in both modes.
    const auto near_wall = [&](const char* wall, render::Mode mode) {
        Stage s;
        s.add({{"Particles", dust}});
        s.add({{"PointLight", R"({"lumens":5000})"}, {"Transform", R"({"position":[1.5,0,0]})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box","camera_visible":false})"}, {"Transform", R"({"position":[-2.2,0,0],"scale":[0.1,8,8]})"}, {"Material", wall}});
        return light(shoot(s.running(600), far, [&](auto& q) { q.settings.mode = mode; }).images[0]);
    };
    const char* black = R"({"base_color":[0,0,0],"roughness":1})";
    const double fast = near_wall(black, render::Mode::fast), radiance = near_wall(black, render::Mode::radiance);
    MESSAGE("a lamp opposite a black wall: fast ", fast, ", radiance ", radiance);
    CHECK(relative(radiance, fast) < 0.03);
    // In radiance mode also by its light from a wall, 1.10 times as bright is right.
    const double bounced = near_wall(R"({"base_color":[0.9,0.9,0.9],"roughness":1})", render::Mode::radiance);
    MESSAGE("opposite a white wall: ", bounced);
    CHECK(bounced > 1.03 * radiance);
}

TEST_CASE("surfaces hide the specks behind them, and those in glass stay visible") {
    const auto seen = [](const char* wall) {
        Stage s;
        s.add({{"Particles", R"({"rate":1000,"lifetime":1,"area":[1,1,0.2],"velocity":[0,0,0],"turbulence":0,"size":0.02,"color":[1,1,1],"emissive_nits":100})"}});
        if (wall != nullptr) s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0,2],"scale":[6,6,0.1]})"}, {"Material", wall}});
        return light(shoot(s.extract(), flat()).images[0]);
    };
    const double open = seen(nullptr);
    CHECK(seen(R"({"base_color":[0,0,0]})") < 1e-6 * open);
    CHECK(relative(seen(R"({"base_color":[0,0,0],"alpha_mode":"blend","opacity":0.5})"), open) < 0.01);  // they are drawn over it
}

TEST_CASE("no more fly at once than a scene may have, and it says so") {
    Stage s;
    s.add({{"Particles", R"({"rate":10000,"lifetime":1.5})"}});
    const EntityId second = s.add({{"Particles", R"({"rate":2000,"lifetime":1.5})"}}), third = s.add({{"Particles", R"({"rate":1,"lifetime":1})"}});
    const auto scene = s.extract();
    REQUIRE(scene->specks.size() == 2);
    CHECK(scene->specks[0].look.rate == 10000);
    CHECK(scene->specks[1].look.rate * 1.5f == doctest::Approx(1384));
    REQUIRE(scene->issues.size() == 2);
    CHECK(scene->issues[0].entity == second);
    CHECK(scene->issues[0].message == "only 1384 of its 3000 Particles are shown, because a scene has at most 16384 at once");
    CHECK(scene->issues[1].entity == third);
}

TEST_CASE("between two ticks specks are where they are at that time") {
    Stage s;
    const EntityId id = s.add({{"Particles", kEmbers}});
    const auto first = s.running(10);
    CHECK(render::between(first, 0.5f) == first);
    s.patch(id, "Transform", R"({"position":[1,0,0]})");
    const auto second = s.running(12), half = render::between(second, 0.5f);
    CHECK(half->seconds == doctest::Approx(11.0 / 60));
    CHECK(half->specks[0].transform.m[12] == doctest::Approx(0.5));
    CHECK(render::between(second, 1) == second);
    // At rest too, since they fly on their own.
    const auto third = s.running(13);
    CHECK(render::between(third, 0.25f)->seconds == doctest::Approx(12.25 / 60));
}

namespace {
struct Film {
    double trails = 0, light = 0, peak = 0;  // of what should be there: light where there should be none, all light, the brightest pixel
    render::Upscaler upscaler{};
};
// Specks fly past a wall. Each of the last pictures is compared, in linear light, with a still one of the same moment.
Film film(render::Renderer& by, float scale, float nits, std::string_view name) {
    constexpr std::uint32_t w = 640, h = 360, last = 48;
    constexpr float ev100 = 6;
    Stage s;
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0,-3],"scale":[20,20,0.1]})"}, {"Material", R"({"base_color":[0.2,0.2,0.2],"roughness":1})"}});
    s.add({{"PointLight", R"({"lumens":400})"}, {"Transform", R"({"position":[0,0,1]})"}});
    const auto camera = look({0, 0, 4}, {0, 0, 0}, 45);
    const render::Settings plain{.resolution_scale = scale, .tone_curve = render::ToneCurve::linear, .bloom = 0, .local_exposure = 0, .vignette = 0};
    const auto still = [&](std::uint64_t tick) {
        return draw(s.running(tick), camera, {Buffer::final}, [&](auto& q) { q.width = w; q.height = h; q.frames = 64; q.ev100 = ev100; q.settings = plain; q.settings.resolution_scale = 1; }).images[0];
    };
    const auto empty = still(0);
    s.add({{"Particles", std::format(R"({{"rate":60,"lifetime":1.5,"velocity":[2,1,0],"turbulence":0.5,"gravity":0.3,"size":0.03,"color":[1,1,1],"emissive_nits":{}}})", nits)}, {"Transform", R"({"position":[-1.5,0,0]})"}});
    std::map<std::uint64_t, std::vector<std::uint8_t>> pictures;
    const auto keep = [&](const render::LiveResult& r) {
        for (const auto& p : r.pictures) {
            auto& to = pictures[p.number];
            to.resize(std::size_t{w} * h * 4);
            for (std::size_t y = 0; y < h; ++y) std::memcpy(&to[y * w * 4], p.rgba.data() + y * p.pitch, std::size_t{w} * 4);
        }
    };
    Film out;
    for (std::uint32_t i = 0; i < last; ++i) {
        const auto r = ok(by.live({.scene = s.running(100 + i), .camera = camera, .width = w, .height = h, .ev100 = ev100, .settings = plain, .cut = i == 0, .read_back = i + 4 >= last}));
        out.upscaler = r.upscaler;
        keep(r);
    }
    keep(ok(by.finish_live()));
    REQUIRE(pictures.size() == 4);
    const auto linear = [](std::uint8_t v) { const double c = v / 255.0; return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
    double trail = 0, there = 0, wanted = 0, brightest = 0, bright = 0;
    for (const auto& [number, shown] : pictures) {
        const auto right = still(100 + number);
        const auto added = [&](const std::vector<std::uint8_t>& picture, std::size_t i) { return linear(picture[i]) - linear(empty.bytes[i]); };
        for (std::size_t i = 0; i < shown.size(); i += 4) {
            // Nothing within two pixels of here.
            bool clear = true;
            const std::size_t x = i / 4 % w, y = i / 4 / w;
            for (std::size_t v = y < 2 ? 0 : y - 2; v <= std::min<std::size_t>(y + 2, h - 1) && clear; ++v)
                for (std::size_t u = x < 2 ? 0 : x - 2; u <= std::min<std::size_t>(x + 2, w - 1); ++u)
                    if (int{right.bytes[(v * w + u) * 4]} - int{empty.bytes[(v * w + u) * 4]} > 1) { clear = false; break; }
            const double a = added(shown, i);
            if (clear) trail += int{shown[i]} - int{empty.bytes[i]} > 2 ? a : 0;
            else there += a, wanted += added(right.bytes, i);
            brightest = std::max(brightest, linear(shown[i])), bright = std::max(bright, linear(right.bytes[i]));
        }
        save(render::Image{.buffer = Buffer::final, .width = w, .height = h, .channels = 4, .bytes = shown}, std::format("specks_film_{}", name));
        save(right, "specks_film_expected");
    }
    out.trails = trail / wanted, out.light = there / wanted, out.peak = brightest / bright;
    return out;
}
}  // namespace

TEST_CASE("fast specks keep their light in a film and leave no trails") {
    // 60 nits are 0.8 of white here: the picture holds all of it.
    const auto own = ok(render::Renderer::create(device(), {.shaders = AETHER_SHADER_DIR, .metalfx = false}));
    struct Way { render::Renderer* by; float scale; const char* name; };
    for (const Way& way : {Way{&renderer(), 1, "native"}, Way{&renderer(), 0.67f, "metalfx_67"}, Way{&renderer(), 0.5f, "metalfx_50"}, Way{own.get(), 0.67f, "own_67"}}) {
        const Film f = film(*way.by, way.scale, 60, way.name);
        MESSAGE(std::string(way.name), " (", render::to_string(f.upscaler), "): ", f.light, " of the light, the brightest ", f.peak, ", trails ", f.trails);
        CHECK(f.trails < 0.02);
        CHECK(f.light > (f.upscaler == render::Upscaler::own ? 0.6 : 0.9));  // ours makes what is so small and bright a little darker
        CHECK(f.light < 1.1);
    }
}

namespace {
struct Pan {
    std::vector<std::vector<std::uint8_t>> pictures;  // the last ones
    render::Upscaler upscaler{};
    float ev100 = 0;
};
constexpr std::uint32_t kPanWidth = 640, kPanHeight = 360, kPanLength = 40, kPanSeen = 8;
render::RenderCamera panned(std::uint64_t i) { return look({0, 0, 4}, {-0.4f + 0.02f * static_cast<float>(i), 0, 0}, 45); }
// The eye turns by about 17 degrees per second past a pillar and a pane of glass, with specks behind both.
void pillar_and_pane(Stage& s) {
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0,-3],"scale":[20,20,0.1]})"}, {"Material", R"({"base_color":[0.2,0.2,0.2],"roughness":1})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0.3,0,1],"scale":[0.25,4,0.25]})"}, {"Material", R"({"base_color":[0.3,0.3,0.3],"roughness":1})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-0.5,0,1],"scale":[0.6,1.5,0.02]})"}, {"Material", R"({"base_color":[0.1,0.3,0.2],"roughness":0.1,"alpha_mode":"blend","opacity":0.4})"}});
    s.add({{"PointLight", R"({"lumens":400})"}, {"Transform", R"({"position":[1,1,2.5]})"}});
}
Pan pan(Stage& s, const render::Settings& settings, std::optional<float> ev100, render::Renderer& by = renderer()) {
    Pan out;
    const auto keep = [&](const render::LiveResult& r) {
        for (const auto& p : r.pictures) {
            auto& to = out.pictures.emplace_back(std::size_t{p.width} * p.height * 4);
            for (std::size_t y = 0; y < p.height; ++y) std::memcpy(&to[y * p.width * 4], p.rgba.data() + y * p.pitch, std::size_t{p.width} * 4);
        }
    };
    for (std::uint64_t i = 0; i < kPanLength; ++i) {
        const auto r = ok(by.live({.scene = s.running(100 + i), .camera = panned(i), .width = kPanWidth, .height = kPanHeight, .ev100 = ev100, .settings = settings, .cut = i == 0, .read_back = i + kPanSeen >= kPanLength}));
        out.upscaler = r.upscaler;
        out.ev100 = r.ev100;
        keep(r);
    }
    keep(ok(by.finish_live()));
    REQUIRE(out.pictures.size() == kPanSeen);
    return out;
}
double to_linear(std::uint8_t v) {
    const double c = v / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}
}  // namespace

TEST_CASE("while the eye turns, specks over a scaled picture are those of a full one") {
    if (!device().has(rhi::Capability::temporal_upscaler)) return;
    const render::Settings plain{.tone_curve = render::ToneCurve::linear, .bloom = 0, .local_exposure = 0, .vignette = 0};
    // As large as embers near the eye, and a fifth of a pixel.
    for (const bool tiny : {false, true}) {
        const char* look_of = tiny ? R"({"rate":80,"lifetime":2,"area":[2.4,1,0.3],"velocity":[0,0.4,0],"turbulence":0.3,"size":0.002,"stretch":0,"color":[1,1,1],"emissive_nits":1500})"
                                   : R"({"rate":80,"lifetime":2,"area":[2.4,1,0.3],"velocity":[0,0.4,0],"turbulence":0.3,"size":0.05,"color":[1,0.35,0.05],"emissive_nits":60})";
        Stage with, without;
        for (Stage* s : {&with, &without}) pillar_and_pane(*s);
        with.add({{"Particles", look_of}, {"Transform", R"({"position":[0,-0.4,0]})"}});
        for (const float scale : {1.0f, 0.67f}) {
            render::Settings settings = plain;
            settings.resolution_scale = scale;
            const Pan shown = pan(with, settings, 6.0f), empty = pan(without, settings, 6.0f);
            double all = 0, wanted = 0, stray = 0;
            std::vector<double> shares;
            for (std::uint32_t k = 0; k < kPanSeen; ++k) {
                const std::uint64_t i = kPanLength - kPanSeen + k;
                const auto still = [&](Stage& s) {
                    return draw(s.running(100 + i), panned(i), {Buffer::final}, [&](auto& q) { q.width = kPanWidth; q.height = kPanHeight; q.frames = 32; q.ev100 = 6; q.settings = plain; }).images[0].bytes;
                };
                const auto a = still(with), b = still(without);
                double here = 0, right = 0;
                for (std::size_t n = 0; n < a.size(); n += 4) {
                    const double added = to_linear(shown.pictures[k][n]) - to_linear(empty.pictures[k][n]);
                    const std::size_t x = n / 4 % kPanWidth, y = n / 4 / kPanWidth;
                    bool clear = true;  // no speck within a pixel of here: behind the pillar, for one
                    for (std::size_t v = y < 1 ? 0 : y - 1; v <= std::min<std::size_t>(y + 1, kPanHeight - 1) && clear; ++v)
                        for (std::size_t u = x < 1 ? 0 : x - 1; u <= std::min<std::size_t>(x + 1, kPanWidth - 1); ++u) clear = clear && int{a[(v * kPanWidth + u) * 4]} - int{b[(v * kPanWidth + u) * 4]} <= 1;
                    if (clear) stray += std::abs(added) > 0.002 ? std::abs(added) : 0;
                    here += added;
                    right += to_linear(a[n]) - to_linear(b[n]);
                }
                all += here, wanted += right;
                shares.push_back(here / right);
            }
            const auto [low, high] = std::ranges::minmax(shares);
            MESSAGE(std::string(tiny ? "a fifth of a pixel" : "embers"), ", scale ", scale, " (", render::to_string(shown.upscaler), "): ", all / wanted, " of the light, in single pictures ", low, " to ", high, ", where there should be none ", stray / wanted);
            CHECK(relative(all, wanted) < 0.05);
            CHECK(high - low < 0.1);  // it does not blink
            CHECK(stray < 0.02 * wanted);
        }
    }
}

TEST_CASE("an ember has the same colour at full size and scaled, with bloom and the tone curve") {
    if (!device().has(rhi::Capability::temporal_upscaler)) return;
    Stage with, without;
    for (Stage* s : {&with, &without}) pillar_and_pane(*s);
    with.add({{"Particles", R"({"rate":80,"lifetime":2,"area":[2.4,1,0.3],"velocity":[0,0.4,0],"turbulence":0.3,"size":0.05,"color":[1,0.35,0.05],"emissive_nits":2000})"}, {"Transform", R"({"position":[0,-0.4,0]})"}});
    // What specks add to the picture as it is shown, by channel; and only around them, which is bloom.
    const auto added = [&](float scale, float bloom) {
        const render::Settings settings{.resolution_scale = scale, .bloom = bloom};
        const Pan shown = pan(with, settings, 6.0f), empty = pan(without, settings, 6.0f);
        std::array<double, 3> sum{};
        for (std::uint32_t k = 0; k < kPanSeen; ++k)
            for (std::size_t n = 0; n < shown.pictures[k].size(); ++n)
                if (n % 4 < 3) sum[n % 4] += to_linear(shown.pictures[k][n]) - to_linear(empty.pictures[k][n]);
        return sum;
    };
    for (const float bloom : {0.0f, 0.05f}) {
        const auto full = added(1, bloom), scaled = added(0.67f, bloom);
        MESSAGE("bloom ", bloom, ": scaled over full size: red ", scaled[0] / full[0], ", green ", scaled[1] / full[1], ", blue ", scaled[2] / full[2]);
        for (std::size_t c = 0; c < 3; ++c) CHECK(relative(scaled[c], full[c]) < 0.03);
    }
    const float full = pan(with, {}, std::nullopt).ev100, scaled = pan(with, {.resolution_scale = 0.67f}, std::nullopt).ev100;
    MESSAGE("measured exposure: EV ", full, ", scaled ", scaled);
    CHECK(std::abs(full - scaled) < 0.04f);  // 3 %
}

TEST_CASE("film: a turn past embers" * doctest::skip()) {
    Stage s;
    pillar_and_pane(s);
    s.add({{"Particles", R"({"rate":80,"lifetime":2,"area":[2.4,1,0.3],"velocity":[0,0.4,0],"turbulence":0.3,"size":0.02})"}, {"Transform", R"({"position":[0,-0.4,0]})"}});
    s.add({{"Particles", R"({"rate":60,"lifetime":2,"area":[2.4,1,0.3],"velocity":[0,0.2,0],"turbulence":0.2,"size":0.002,"color":[0.4,0.7,1],"emissive_nits":60000})"}, {"Transform", R"({"position":[0,0.3,0]})"}});
    constexpr std::uint32_t w = 1280, h = 720;
    const auto keep = [&](const render::LiveResult& r) {
        for (const auto& p : r.pictures) {
            render::Image image{.buffer = Buffer::final, .width = w, .height = h, .channels = 4, .bytes = std::vector<std::uint8_t>(std::size_t{w} * h * 4)};
            for (std::size_t y = 0; y < h; ++y) std::memcpy(&image.bytes[y * w * 4], p.rgba.data() + y * p.pitch, std::size_t{w} * 4);
            save(image, std::format("specks_pan_{:03}", p.number));
        }
    };
    for (std::uint64_t i = 0; i < 150; ++i)
        keep(ok(renderer().live({.scene = s.running(100 + i), .camera = panned(i < 75 ? i / 2 : (150 - i) / 2), .width = w, .height = h, .ev100 = 5.0f, .settings = {.resolution_scale = 0.67f}, .cut = i == 0, .read_back = true})));
    keep(ok(renderer().finish_live()));
}

TEST_CASE("measure: 2000 embers and 2000 lit specks" * doctest::skip()) {
    const auto camera = look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48);
    for (const auto mode : {render::Mode::fast, render::Mode::radiance})
        for (const float scale : {1.0f, 0.67f}) {
            auto cost = [&, tick = std::uint64_t{0}](const char* specks) mutable {
                Stage s;
                room_at_night(s);
                if (specks != nullptr) s.add({{"Particles", specks}, {"Transform", R"({"position":[0,0.5,0.5]})"}});
                return live_ms(s, camera, {.mode = mode, .resolution_scale = scale}, tick += 100);
            };
            for (int i = 0; i < 3; ++i) {
                const double before = cost(nullptr), glowing = cost(R"({"rate":1333.3,"lifetime":1.5,"area":[2,0.5,2],"size":0.01})"), matt = cost(R"({"rate":1333.3,"lifetime":1.5,"area":[2,0.5,2],"size":0.01,"emissive_nits":0})"), without = (before + cost(nullptr)) / 2;
                MESSAGE(render::to_string(mode), " at 1920 x 1080, scale ", scale, ", ms a picture: ", without, ", embers add ", glowing - without, ", lit specks ", matt - without);
            }
        }
}
