// Pictures as a window or a video shows them: one frame each, with what earlier ones gathered.
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <numeric>

#include "gpu.h"
#include "testing.h"

using namespace test;

namespace {
struct Film {
    std::vector<std::vector<std::uint8_t>> pictures;
    render::LiveResult last;
    std::vector<float> ev100;

    void take(render::LiveResult r) {
        for (const auto& p : r.pictures) {
            CHECK(p.number == pictures.size());
            std::vector<std::uint8_t> tight(std::size_t{p.width} * p.height * 4);
            for (std::size_t y = 0; y < p.height; ++y) std::memcpy(&tight[y * p.width * 4], p.rgba.data() + y * p.pitch, std::size_t{p.width} * 4);
            pictures.push_back(std::move(tight));
        }
        last = std::move(r);
    }
};
constexpr std::uint32_t kWidth = 480, kHeight = 270;
// `at` changes the request for each picture.
Film film(int count, const std::function<void(int, render::LiveRequest&)>& at) {
    Film out;
    for (int i = 0; i < count; ++i) {
        render::LiveRequest q{.scene = {}, .camera = {}, .width = kWidth, .height = kHeight, .ev100 = 14.0f, .cut = i == 0, .read_back = true};
        at(i, q);
        out.take(ok(renderer().live(q)));
        out.ev100.push_back(out.last.ev100);
    }
    const auto settled = out.last;
    out.take(ok(renderer().finish_live()));
    CHECK(out.pictures.size() == static_cast<std::size_t>(count));
    out.last = settled;
    return out;
}
std::vector<std::uint8_t> converged(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, std::uint32_t frames = 256) {
    return draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = kWidth; q.height = kHeight; q.frames = frames; q.ev100 = 14.0f; }).images[0].bytes;
}
// Mean difference per channel, of 255.
double difference(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    double sum = 0;
    for (std::size_t i = 0; i < a.size(); ++i) sum += std::abs(int{a[i]} - int{b[i]});
    return sum / static_cast<double>(a.size()) * 4 / 3;
}
render::Pixels pixels(const std::vector<std::uint8_t>& p) { return {kWidth, kHeight, p}; }
void keep(const std::vector<std::uint8_t>& p, const std::string& name) {
    const auto x = pixels(p);
    save(render::Image{.buffer = Buffer::final, .width = x.width, .height = x.height, .channels = 4, .bytes = x.rgba}, name);
}
}  // namespace

TEST_CASE("a still view converges to the averaged picture, and says when it has") {
    Stage s;
    benchmark_outdoors(s);
    s.add({{"SkyLight", R"({"cloud_cover":0})"}});  // for clouds see cloud_test.cpp
    const auto scene = s.extract();
    const auto camera = look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45);
    const Film f = film(140, [&](int, auto& q) { q.scene = scene; q.camera = camera; });
    const auto expected = converged(scene, camera);
    MESSAGE("difference after 1, 16 and 140 pictures: ", difference(f.pictures[0], expected), " ", difference(f.pictures[15], expected), " ", difference(f.pictures[139], expected));
    CHECK(difference(f.pictures[139], expected) < 0.03);
    CHECK(f.last.settled);
    CHECK_FALSE(film(20, [&](int, auto& q) { q.scene = scene; q.camera = camera; }).last.settled);
}

TEST_CASE("a picture in which nothing is lit comes to rest too, without a fixed exposure") {
    Stage s;
    const EntityId box = s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}});
    for (const bool visible : {true, false}) {
        s.patch(box, "MeshRenderer", visible ? R"({"visible":true})" : R"({"visible":false})");
        const auto scene = s.extract();
        const Film f = film(140, [&](int, auto& q) { q.scene = scene; q.camera = look({0, 1, 5}, {0, 0, 0}); q.ev100 = {}; });
        CAPTURE(visible);
        CHECK(f.last.settled);
        CHECK(f.ev100.front() == f.ev100.back());
    }
}

TEST_CASE("a moving view is closer to the averaged picture than single frames are, and flickers less") {
    Stage s;
    benchmark_outdoors(s);
    const auto scene = s.extract();
    // A flickering picture is wrong in another way each time; a blurred one is always wrong in the same way.
    struct Errors { double rms = 0, flicker = 0; };
    const auto errors = [](const std::array<std::vector<std::uint8_t>, 2>& p, const std::array<std::vector<std::uint8_t>, 2>& right) {
        double square = 0, change = 0;
        for (std::size_t i = 0; i < p[0].size(); ++i) {
            const int e0 = int{p[0][i]} - int{right[0][i]}, e1 = int{p[1][i]} - int{right[1][i]};
            square += e1 * e1;
            change += (e1 - e0) * (e1 - e0);
        }
        const double n = static_cast<double>(p[0].size()) * 3 / 4;
        return Errors{std::sqrt(square / n), std::sqrt(change / n)};
    };
    for (const float speed : {0.002f, 0.012f}) {  // 7 and 41 degrees per second at 60 pictures per second
        const auto camera = [&](int i) {
            const float a = 0.6f + static_cast<float>(i - 40) * speed;
            return look({7.2f * std::sin(a), 1.7f, 7.2f * std::cos(a)}, {0, 0.9f, 0}, 45);
        };
        const std::array right{converged(scene, camera(39)), converged(scene, camera(40))};
        const Errors single = errors({converged(scene, camera(39), 1), converged(scene, camera(40), 1)}, right);
        const Film f = film(41, [&](int i, auto& q) { q.scene = scene; q.camera = camera(i); });
        const Errors moving = errors({f.pictures[39], f.pictures[40]}, right);
        MESSAGE(speed, " per picture, of 255: rms ", moving.rms, " (single frames ", single.rms, "), flicker ", moving.flicker, " (", single.flicker, ")");
        CHECK(moving.rms < 0.75 * single.rms);
        CHECK(moving.flicker < 0.65 * single.flicker);
        keep(f.pictures[40], std::format("live_moving_{}", static_cast<int>(speed * 1000)));
        keep(right[1], std::format("live_expected_{}", static_cast<int>(speed * 1000)));
    }
}

TEST_CASE("asset:tiles does not shimmer far away while the camera walks") {
    // How the error of a picture, against the averaged one from the same place, changes from one picture to the next. The true
    // motion of the pattern is in both, so it does not count.
    constexpr std::uint32_t w = 1920, h = 1080, first = 410, last = 745;  // rows from the horizon to 5 m ahead
    constexpr int kBefore = 40, kSeen = 5;
    Stage s;
    s.add({{"DirectionalLight", "{}"}, {"Transform", R"({"rotation":{"deg":[-35,-80,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"},
           {"Material", R"({"base_color":[0.21,0.21,0.21],"roughness":0.565,"base_color_texture":"asset:tiles"})"}});
    const auto scene = s.extract();
    const auto camera = [](int i) {  // aslant to the joints, 0.5 m/s at 60 pictures per second
        const float along = static_cast<float>(i) * 0.0059f;
        const Vec3 from{along, 1.7f, 6 - along};
        return look(from, {from.x + 0.4185f, from.y - 0.1392f, from.z - 0.8975f}, 60);
    };
    Film film;
    for (int i = 0; i < kBefore + kSeen; ++i)
        film.take(ok(renderer().live({.scene = scene, .camera = camera(i), .width = w, .height = h, .ev100 = 14.0f, .cut = i == 0, .read_back = true})));
    film.take(ok(renderer().finish_live()));
    REQUIRE(film.pictures.size() == static_cast<std::size_t>(kBefore + kSeen));
    std::vector<int> before, now((last - first) * w);
    double sum = 0;
    for (int i = kBefore; i < kBefore + kSeen; ++i) {
        const auto exact = draw(scene, camera(i), {Buffer::final}, [&](auto& q) { q.width = w; q.height = h; q.frames = 64; q.ev100 = 14.0f; }).images[0].bytes;
        for (std::size_t p = 0; p < now.size(); ++p) {
            const std::size_t green = (std::size_t{first} * w + p) * 4 + 1;
            now[p] = int{film.pictures[static_cast<std::size_t>(i)][green]} - int{exact[green]};
            if (!before.empty()) sum += (now[p] - before[p]) * (now[p] - before[p]);
        }
        before = now;
    }
    const double flicker = std::sqrt(sum / (static_cast<double>(now.size()) * (kSeen - 1)));
    MESSAGE("flicker of the far tiles, of 255: ", flicker);
    CHECK(flicker < 0.5);
}

TEST_CASE("a moving object leaves nothing behind") {
    // The same film twice: the ball comes from the left, or has been where it ends all along. All else is alike, the noise too, so what
    // differs on the left is what it left behind. Measured in light, as a share of the exposure's white, so that the tone curve has no say.
    // Held against the averaged picture instead, as this test did at first, it counted the far edge of the ground, which is not smooth yet
    // while the scene changes.
    const auto camera = look({0, 4, 9}, {0, 0.5f, 0}, 45);
    const auto seen = [&](bool moves, render::ToneCurve curve) {
        Stage s;
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-60,20,0]}})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}, {"Material", R"({"base_color":[0.3,0.3,0.3]})"}});
        const EntityId ball = s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[-3,1,0],"scale":[1.5,1.5,1.5]})"}, {"Material", R"({"base_color":[0.9,0.1,0.05]})"}});
        std::shared_ptr<const render::RenderScene> scene;
        const Film f = film(30, [&](int i, auto& q) {
            s.patch(ball, "Transform", std::format(R"({{"position":[{},1,0]}})", -3 + (moves ? i : 29) * 0.2));
            scene = s.extract(static_cast<std::uint64_t>(i));
            q.scene = scene;
            q.camera = camera;
            q.settings.tone_curve = curve;
        });
        return std::pair{f.pictures.back(), scene};
    };
    const auto light = [](int code) { const double v = code / 255.0; return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    const auto moved = seen(true, render::ToneCurve::linear).first, never = seen(false, render::ToneCurve::linear).first;
    std::size_t ghosts = 0;
    double most = 0;
    for (std::size_t y = 0; y < kHeight; ++y)
        for (std::size_t x = 0; x < kWidth / 2; ++x) {  // the ball is on the right by now
            const std::size_t i = (y * kWidth + x) * 4;
            double off = 0;
            for (std::size_t c = 0; c < 3; ++c) off = std::max(off, std::fabs(light(moved[i + c]) - light(never[i + c])));
            most = std::max(most, off);
            ghosts += off > 0.02;
        }
    MESSAGE("left behind, as a share of the exposure's white: at most ", most, ", over 0.02 in ", ghosts, " pixels");
    CHECK(ghosts < 20);
    const auto [shown, scene] = seen(true, render::ToneCurve::filmic);
    keep(shown, "live_object");
    CHECK(difference(shown, converged(scene, camera)) < 1.5);
}

TEST_CASE("automatic exposure follows the light with a delay and without overshoot") {
    Stage s;
    const EntityId sun = s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-60,20,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}});
    auto scene = s.extract();
    const Film f = film(480, [&](int i, auto& q) {
        if (i == 20 || i == 300) {
            s.patch(sun, "DirectionalLight", i == 20 ? R"({"lux":6250})" : R"({"lux":100000})");  // four stops
            scene = s.extract();
        }
        q.scene = scene;
        q.camera = look({0, 4, 9}, {0, 0.5f, 0}, 45);
        q.ev100 = {};
    });
    MESSAGE("EV100 before ", f.ev100[19], ", 0.5, 1, 2 and 4 seconds after the light fell ", f.ev100[50], " ", f.ev100[80], " ", f.ev100[140], " ", f.ev100[260], ", and after it rose ",
            f.ev100[330], " ", f.ev100[360], " ", f.ev100[420]);
    CHECK(std::fabs(f.ev100[19] - f.ev100[0]) < 0.05f);
    for (std::size_t i = 20; i < f.ev100.size(); ++i) CHECK(std::fabs(f.ev100[i] - f.ev100[i - 1]) < 4.0f / 60 + 0.001f);  // also a third of a second after the world began
    for (std::size_t i = 24; i < 300; ++i) CHECK(f.ev100[i] <= f.ev100[i - 1] + 0.003f);
    for (std::size_t i = 304; i < f.ev100.size(); ++i) CHECK(f.ev100[i] >= f.ev100[i - 1] - 0.003f);
    CHECK(std::fabs(f.ev100[260] - (f.ev100[19] - 4)) < 0.1f);
    CHECK(std::fabs(f.ev100[420] - f.ev100[19]) < 0.1f);  // in half the time
}

namespace {
// Squares of 1 m that face +Z, of 259,200 triangles each: more than the scene for rays takes in with one picture. "slab:3" is another mesh
// than "slab:4". They are still being loaded until `arrived`.
class Slabs final : public render::MeshSource {
public:
    bool arrived = true;
    std::shared_ptr<const render::Mesh> find_mesh(std::string_view name) override {
        if (!arrived || !name.starts_with("slab:")) return nullptr;
        auto& made = made_[std::string(name)];
        if (made) return made;
        constexpr std::uint32_t n = 360;
        render::MeshData m;
        for (std::uint32_t y = 0; y <= n; ++y)
            for (std::uint32_t x = 0; x <= n; ++x) {
                m.positions.push_back({static_cast<float>(x) / n - 0.5f, static_cast<float>(y) / n - 0.5f, 0});
                m.normals.push_back({0, 0, 1});
            }
        for (std::uint32_t y = 0; y < n; ++y)
            for (std::uint32_t x = 0; x < n; ++x) {
                const std::uint32_t a = y * (n + 1) + x, b = a + 1, c = a + n + 1, d = c + 1;
                for (const std::uint32_t v : {a, b, d, a, d, c}) m.indices.push_back(v);
            }
        return made = ok(render::Mesh::create(std::string(name), std::move(m)));
    }
    bool expects(std::string_view name) override { return !arrived && name.starts_with("slab:"); }

private:
    std::map<std::string, std::shared_ptr<const render::Mesh>> made_;
};
double brightness(const std::vector<std::uint8_t>& p) { return std::accumulate(p.begin(), p.end(), 0.0) / static_cast<double>(p.size()); }
}  // namespace

TEST_CASE("the first picture of a world has all of its shadows, and the exposure that belongs to it") {
    // A lamp of two million lumens in a closed box: whoever draws before all six sides are in the scene for rays sees its light everywhere.
    Slabs slabs;
    Stage s;
    s.extractor = render::Extractor(&slabs);
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    s.add({{"PointLight", R"({"lumens":3000})"}, {"Transform", R"({"position":[1,3,1]})"}});
    s.add({{"PointLight", R"({"lumens":2000000})"}, {"Transform", R"({"position":[-1.5,1.5,-3]})"}});
    int number = 0;
    for (const auto& [at, turned] : {std::pair("[-1.5,1.5,-2]", "[0,0,0]"), std::pair("[-1.5,1.5,-4]", "[0,180,0]"), std::pair("[-0.5,1.5,-3]", "[0,90,0]"), std::pair("[-2.5,1.5,-3]", "[0,-90,0]"),
                                     std::pair("[-1.5,2.5,-3]", "[-90,0,0]"), std::pair("[-1.5,0.5,-3]", "[90,0,0]")}) {
        const std::string mesh = std::format(R"({{"mesh":"slab:{}"}})", number++), place = std::format(R"({{"position":{},"rotation":{{"deg":{}}},"scale":[2.02,2.02,1]}})", at, turned);
        s.add({{"MeshRenderer", mesh}, {"Transform", place}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1,"double_sided":true})"}});
    }
    for (const render::Mode mode : {render::Mode::fast, render::Mode::radiance}) {
        s.extractor.replace();
        const auto scene = s.extract();
        const Film f = film(240, [&](int, auto& q) {
            q.scene = scene;
            q.camera = look({0, 1.6f, 6}, {0, 1, 0}, 45);
            q.ev100 = {};
            q.settings.mode = mode;
        });
        float first = 0, later = 0;
        double shown = 0;
        for (std::size_t i = 0; i < 240; ++i) {
            (i < 64 ? first : later) = std::max(i < 64 ? first : later, std::fabs(f.ev100[i] - f.ev100[239]));
            shown = std::max(shown, std::fabs(brightness(f.pictures[i]) - brightness(f.pictures[239])));
        }
        // A cut in the same world, to the ground under the lamp, which is brighter.
        const Film cut = film(60, [&](int, auto& q) {
            q.scene = scene;
            q.camera = look({1, 2.5f, 1.01f}, {1, 0, 1}, 45);
            q.ev100 = {};
            q.settings.mode = mode;
        });
        float after_cut = 0;
        for (const float e : cut.ev100) after_cut = std::max(after_cut, std::fabs(e - cut.ev100.back()));
        MESSAGE(std::string(to_string(mode)), ": EV100 ", f.ev100[0], " ", f.ev100[1], " ", f.ev100[4], " ", f.ev100[16], " ", f.ev100[64], ", settled ", f.ev100[239], "; at most ", first, " stops from it in the first 64 pictures, ", later,
                " after; shown brightness off by at most ", shown, " of 255; after the cut ", cut.ev100.front(), ", settled ", cut.ev100.back(), ", off by at most ", after_cut);
        CHECK(first < 0.2f);
        CHECK(later < 0.1f);
        CHECK(shown < 3);
        CHECK(after_cut < 0.1f);
        CHECK(cut.ev100.back() > f.ev100.back() + 1);
    }
}

TEST_CASE("what is loaded later is shown with the exposure that belongs to it at once, and light that changes then is not") {
    Slabs slabs;
    Stage s;
    s.extractor = render::Extractor(&slabs);
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}, {"Material", R"({"base_color":[0.03,0.03,0.03],"roughness":1})"}});
    s.add({{"MeshRenderer", R"({"mesh":"slab:0"})"}, {"Transform", R"({"position":[0,2,0],"scale":[20,4,1]})"}, {"Material", R"({"base_color":[0.9,0.9,0.9],"roughness":1})"}});
    const EntityId lamp = s.add({{"PointLight", R"({"lumens":3000})"}, {"Transform", R"({"position":[0,2.5,2]})"}});
    const auto view = [](auto& q) { q.camera = look({0, 1.6f, 6}, {0, 1.4f, 0}, 45), q.ev100 = {}; };
    const auto complete = s.extract();
    const Film right = film(10, [&](int, auto& q) { q.scene = complete; view(q); });
    s.extractor.replace();
    slabs.arrived = false;
    auto scene = s.extract();
    CHECK(scene->awaits);
    const Film f = film(200, [&](int i, auto& q) {
        if (i == 20) slabs.arrived = true;
        if (i == 100) s.patch(lamp, "PointLight", R"({"lumens":300})");
        if (i == 20 || i == 100) scene = s.extract();
        q.scene = scene;
        view(q);
    });
    CHECK_FALSE(scene->awaits);
    MESSAGE("EV100 ", f.ev100[0], " to ", f.ev100[19], " without the wall, then ", f.ev100[20], " ", f.ev100[21], " ", f.ev100[24], " to ", f.ev100[99], "; from the start with it ", right.ev100.front(), " to ", right.ev100.back(),
            "; after the lamp was dimmed ", f.ev100[106], " ", f.ev100[130], " ", f.ev100[199]);
    CHECK(f.ev100[19] < f.ev100[99] - 1);
    for (std::size_t i = 20; i < 100; ++i) CHECK(std::fabs(f.ev100[i] - right.ev100.front()) < 0.1f);
    CHECK(f.ev100[106] > f.ev100[99] - 0.3f);  // 2 stops per second
    CHECK(f.ev100[199] < f.ev100[99] - 2);
}

TEST_CASE("a model that a running world asks for later is light that changes: exposure adapts to it") {
    // The same wall, but nobody named it when the world began: once it is there at once, once it is loaded for a while.
    for (const bool waits : {false, true}) {
        Slabs slabs;
        Stage s;
        s.extractor = render::Extractor(&slabs);
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}, {"Material", R"({"base_color":[0.03,0.03,0.03],"roughness":1})"}});
        s.add({{"PointLight", R"({"lumens":3000})"}, {"Transform", R"({"position":[0,2.5,2]})"}});
        auto scene = s.extract();
        (void)film(10, [&](int, auto& q) { q.scene = scene, q.camera = look({0, 1.6f, 6}, {0, 1.4f, 0}, 45); });  // so that the next begins with a cut and not with a new world
        const Film f = film(200, [&](int i, auto& q) {
            if (i == 20) {
                slabs.arrived = !waits;
                s.add({{"MeshRenderer", R"({"mesh":"slab:0"})"}, {"Transform", R"({"position":[0,2,0],"scale":[20,4,1]})"}, {"Material", R"({"base_color":[0.9,0.9,0.9],"roughness":1})"}});
            }
            if (i == 40) slabs.arrived = true;
            if (i == 20 || i == 40) scene = s.extract();
            CHECK_FALSE(scene->awaits);
            q.scene = scene;
            q.camera = look({0, 1.6f, 6}, {0, 1.4f, 0}, 45);
            q.ev100 = {};
        });
        const std::size_t at = waits ? 40 : 20;
        float step = 0;
        for (std::size_t i = at; i < 200; ++i) step = std::max(step, std::fabs(f.ev100[i] - f.ev100[i - 1]));
        MESSAGE("EV100 ", f.ev100[at - 1], " before, then ", f.ev100[at], " ", f.ev100[at + 6], " ", f.ev100[at + 30], " to ", f.ev100[199], "; the largest step ", step);
        CHECK(f.ev100[199] > f.ev100[at - 1] + 1);
        CHECK(step < 4.0f / 60 + 0.001f);
    }
}

TEST_CASE("after a black picture, the first light is shown with the exposure that belongs to it") {
    Stage s;
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    const EntityId lamp = s.add({{"PointLight", R"({"lumens":0})"}, {"Transform", R"({"position":[0,2.5,2]})"}});
    const auto view = [](auto& q) { q.camera = look({0, 1.6f, 6}, {0, 0.5f, 0}, 45), q.ev100 = {}; };
    auto scene = s.extract();
    const Film f = film(60, [&](int i, auto& q) {
        if (i == 20) {
            s.patch(lamp, "PointLight", R"({"lumens":3000})");
            scene = s.extract();
        }
        q.scene = scene;
        view(q);
    });
    s.extractor.replace();
    const auto lit = s.extract();
    const Film right = film(10, [&](int, auto& q) { q.scene = lit; view(q); });
    MESSAGE("EV100 ", f.ev100[19], " in the dark, then ", f.ev100[20], " ", f.ev100[22], " ", f.ev100[24], " to ", f.ev100[59], "; from the start with the lamp on ", right.ev100.front());
    CHECK(f.ev100[59] < f.ev100[19] - 8);
    for (std::size_t i = 24; i < 60; ++i) CHECK(std::fabs(f.ev100[i] - right.ev100.front()) < 0.1f);  // it is measured two pictures later
}

TEST_CASE("when a sky comes or goes, night gets dark or bright without a jump") {
    // Ground under a lamp, where exposure follows less far as soon as there is a sky. The sun that makes it is too weak to see.
    Stage s;
    const EntityId sky = s.add({{"DirectionalLight", R"({"lux":0.0001})"}, {"Transform", R"({"rotation":{"deg":[-45,30,0]}})"}, {"SkyLight", "{}"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[100,1,100]})"}, {"Material", R"({"base_color":[0.18,0.18,0.18],"roughness":1})"}});
    s.add({{"PointLight", R"({"lumens":4524})"}, {"Transform", R"({"position":[0,6,0]})"}});
    const auto with = s.extract();
    s.patch(sky, "SkyLight", R"({"intensity":0})");
    const auto without = s.extract();
    const Film f = film(500, [&](int i, auto& q) {
        q.scene = i < 20 || i >= 260 ? with : without;
        q.camera = look({0, 3, 0.01f}, {0, 0, 0});
        q.ev100 = {};
    });
    std::vector<double> bright;
    for (const auto& p : f.pictures) bright.push_back(std::accumulate(p.begin(), p.end(), 0.0) / static_cast<double>(p.size()));
    float exposed = 0;
    double shown = 0;
    for (std::size_t i = 1; i < f.pictures.size(); ++i) {
        exposed = std::max(exposed, std::fabs(f.ev100[i] - f.ev100[i - 1]));
        shown = std::max(shown, std::fabs(bright[i] - bright[i - 1]));
    }
    MESSAGE("EV100 ", f.ev100[19], " under a sky, ", f.ev100[259], " without, ", f.ev100.back(), " under it again; shown ", bright[19], ", ", bright[259], ", ", bright.back(),
            " of 255; the largest step ", exposed, " stops, ", shown, " of 255");
    CHECK(f.ev100[19] - f.ev100[259] > 0.9f);
    CHECK(std::fabs(f.ev100.back() - f.ev100[19]) < 0.02f);
    CHECK(bright[259] > bright[19] + 15);
    CHECK(std::fabs(bright.back() - bright[19]) < 0.5);
    CHECK(exposed < 4.0f / 60 + 0.001f);  // the speed at which eyes get used to more light
    CHECK(shown < 2.5);
}

TEST_CASE("exposure adapts alike at any frame rate, and to more light sooner than to less") {
    const auto after = [](float from, float to, float seconds, int steps) {
        for (int i = 0; i < steps; ++i) from = render::adapted_ev100(from, to, seconds / static_cast<float>(steps));
        return from;
    };
    for (const auto& [from, to] : {std::pair(5.0f, 14.0f), std::pair(14.0f, 5.0f), std::pair(8.0f, 9.0f), std::pair(3.0f, 3.0f)})
        for (const float seconds : {0.1f, 1.0f, 3.0f}) {
            CAPTURE(to);
            const float once = after(from, to, seconds, 1), often = after(from, to, seconds, 200);
            CHECK(std::fabs(once - often) < 0.01f);
            CHECK((once - from) * (to - from) >= 0);
            CHECK((to - once) * (to - from) >= 0);  // never past it
        }
    CHECK(after(5, 9, 1, 1) > 8);
    CHECK(after(9, 5, 1, 1) > 6.5f);
    CHECK(render::adapted_ev100(5, 9, 0) == 5);
    CHECK(render::adapted_ev100(5, 9, 1e6f) == 9);
}

TEST_CASE("a live view switches between the modes without a cut") {
    Stage s;
    room_at_night(s);
    const auto scene = s.extract();
    const auto camera = look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48);
    double slowest = 0;
    auto before = std::chrono::steady_clock::now();
    const Film f = film(360, [&](int i, auto& q) {
        const auto now = std::chrono::steady_clock::now();
        if (i == 61) slowest = std::chrono::duration<double, std::milli>(now - before).count();  // the call that switched
        before = now;
        q.scene = scene;
        q.camera = camera;
        q.ev100 = 5.0f;
        q.settings.mode = i >= 60 && i < 260 ? render::Mode::radiance : render::Mode::fast;
    });
    const auto still = [&](render::Mode mode) {
        return draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = kWidth; q.height = kHeight; q.frames = 128; q.ev100 = 5.0f; q.settings.mode = mode; }).images[0].bytes;
    };
    const auto fast = still(render::Mode::fast), radiance = still(render::Mode::radiance);
    MESSAGE("of 255: the modes differ by ", difference(fast, radiance), "; live from the averaged picture of its mode: fast ", difference(f.pictures[59], fast), ", radiance after 1, 10, 30 and 200 pictures ",
            difference(f.pictures[60], radiance), " ", difference(f.pictures[69], radiance), " ", difference(f.pictures[89], radiance), " ", difference(f.pictures[259], radiance), ", fast again after 1 and 100 ",
            difference(f.pictures[260], fast), " ", difference(f.pictures[359], fast), "; the switch took ", slowest, " ms");
    keep(f.pictures[59], "live_mode_fast");
    keep(f.pictures[259], "live_mode_radiance");
    CHECK(difference(fast, radiance) > 1);
    CHECK(difference(f.pictures[59], fast) < 0.3);
    CHECK(difference(f.pictures[259], radiance) < 0.3);
    CHECK(difference(f.pictures[359], fast) < 0.3);
}

namespace {
// A closed room of 6 x 3 x 5 m with a lamp in each half, both of which shine at the floor. The view is of what they do not reach.
std::array<EntityId, 2> room_with_two_lamps(Stage& s) {
    for (const char* t : {R"({"position":[0,-0.1,0],"scale":[6.4,0.2,5.4]})", R"({"position":[0,3.1,0],"scale":[6.4,0.2,5.4]})", R"({"position":[-3.1,1.5,0],"scale":[0.2,3.4,5.4]})",
                          R"({"position":[3.1,1.5,0],"scale":[0.2,3.4,5.4]})", R"({"position":[0,1.5,-2.6],"scale":[6.4,3.4,0.2]})", R"({"position":[0,1.5,2.6],"scale":[6.4,3.4,0.2]})"})
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", t}, {"Material", R"({"base_color":[0.6,0.6,0.6],"roughness":1})"}});
    std::array<EntityId, 2> lamps{};
    for (int i = 0; i < 2; ++i)
        lamps[static_cast<std::size_t>(i)] = s.add({{"SpotLight", R"({"lumens":4000,"range":10,"inner_angle":{"deg":20},"outer_angle":{"deg":30},"source_radius":0.05})"},
                                                    {"Transform", std::format(R"({{"position":[{},2.8,0],"rotation":{{"deg":[-90,0,0]}}}})", i == 0 ? -1.6 : 1.6)}});
    return lamps;
}
const render::RenderCamera kUpperWall = look({0, 1.6f, 2.2f}, {0.6f, 2.1f, -2.5f}, 40);
constexpr float kRoomEv = 5;
void as_measured(render::LiveRequest& q) {
    q.ev100 = kRoomEv;
    q.settings = {.mode = render::Mode::radiance, .tone_curve = render::ToneCurve::linear, .bloom = 0, .local_exposure = 0};
}
std::vector<std::uint8_t> fresh(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, std::uint32_t frames) {
    render::LiveRequest like;
    as_measured(like);
    return draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = kWidth; q.height = kHeight; q.frames_before = 256; q.frames = frames; q.ev100 = like.ev100; q.settings = like.settings; }).images[0].bytes;
}
double light_in(const std::vector<std::uint8_t>& p) {
    double sum = 0;
    for (std::size_t i = 1; i < p.size(); i += 4) {
        const double v = p[i] / 255.0;
        sum += v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    }
    return sum / static_cast<double>(p.size() / 4);
}
}  // namespace

TEST_CASE("after a light was switched, a still view comes to rest without the light of before") {
    Stage s;
    const auto lamps = room_with_two_lamps(s);
    const auto both = s.extract();
    s.patch(lamps[1], "SpotLight", R"({"lumens":0})");
    const auto one = s.extract();
    constexpr int kBefore = 200, kAfter = 280;
    // `trembling`: the camera moves by a hundredth of a millimetre, so that no long average is made. This is how fast the light itself is.
    const auto switched = [&](const auto& from, const auto& to, bool trembling, int& rested) {
        Film out;
        for (int i = 0; i < kBefore + kAfter; ++i) {
            render::LiveRequest q{.scene = i < kBefore ? from : to, .camera = kUpperWall, .width = kWidth, .height = kHeight, .cut = i == 0, .read_back = true};
            as_measured(q);
            if (trembling && i >= kBefore) q.camera.transform.m[12] += i % 2 == 0 ? 1e-5f : 0.0f;
            out.take(ok(renderer().live(q)));
            if (rested == 0 && i > kBefore && out.last.settled) rested = i - kBefore + 1;
        }
        out.take(ok(renderer().finish_live()));
        return out;
    };
    for (const bool off : {true, false}) {
        CAPTURE(off);
        const auto &from = off ? both : one, &to = off ? one : both;
        const double old = light_in(fresh(from, kUpperWall, 64)), expected = light_in(fresh(to, kUpperWall, 512));
        int rested = 0, never = 0;
        const Film still = switched(from, to, false, rested), trembling = switched(from, to, true, never);
        REQUIRE(rested > 0);
        CHECK(never == 0);
        const auto at = [&](const Film& f, int picture) { return light_in(f.pictures[static_cast<std::size_t>(kBefore + picture - 1)]); };
        const auto reaches = [&](const Film& f) {
            for (int i = 1; i <= kAfter; ++i)
                if (std::fabs(at(f, i) - expected) < 0.1 * std::fabs(old - expected)) return i;
            return kAfter + 1;
        };
        const auto percent = [&](const Film& f, int picture) { return (at(f, picture) / expected - 1) * 100; };
        const int itself = reaches(trembling), picture = reaches(still);
        MESSAGE("a lamp goes ", std::string(off ? "off" : "on"), ": light ", old, " to ", expected, "; 90 % after ", itself, " frames, in a still picture ", picture, "; off by ", percent(still, 129), " % in picture 129 (the light itself ",
                percent(trembling, 129), " %) and by ", percent(still, rested), " % in picture ", rested, ", when it is at rest (", percent(trembling, rested), " %)");
        CHECK(std::fabs(old / expected - 1) > 0.3);
        CHECK(itself <= 15);
        CHECK(picture <= itself + 15);
        CHECK(std::fabs(percent(still, 129)) < 1);
        CHECK(std::fabs(percent(still, 129) - percent(trembling, 129)) < 2);
        CHECK(std::fabs(percent(still, rested)) < 1.5);
    }
}

namespace {
// Floor, three walls and a table with a lantern on it, under a sky (the first) and a sun (the second).
std::array<EntityId, 2> board_with_a_lantern(Stage& s) {
    for (const char* t : {R"({"position":[0,-0.1,0],"scale":[8.4,0.2,6.4]})", R"({"position":[0,1.25,-3.1],"scale":[8.4,2.5,0.2]})", R"({"position":[-4.1,1.25,0],"scale":[0.2,2.5,6.4]})",
                          R"({"position":[4.1,1.25,0],"scale":[0.2,2.5,6.4]})", R"({"position":[0,0.74,0],"scale":[1.8,0.08,1]})"})
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", t}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    s.add({{"PointLight", R"({"lumens":75,"range":20,"source_radius":0.03})"}, {"Transform", R"({"position":[0.5,1.05,0]})"}});
    return {s.add({{"SkyLight", R"({"nits":5000})"}}), s.add({{"DirectionalLight", R"({"lux":80000})"}, {"Transform", R"({"rotation":{"deg":[-50,40,0]}})"}})};
}
struct NoRoom {
    NoRoom() { rhi::testing::limit_buffers("render tests", 2u << 20); }
    ~NoRoom() { rhi::testing::limit_buffers("render tests", 0); }
};
const render::RenderCamera kBoard = look({0, 5.5f, 6.5f}, {0, 0.6f, -0.6f}, 45);
}  // namespace

TEST_CASE("a day that is switched off is gone when a fixed exposure opens to night") {
    // An open board of three walls, as a game shows it from above. Sun and sky go off and a lantern stays, in the picture in which the exposure
    // opens by 14.5 stops: of 255, what is left of the day may be off by no more than 2 after a second.
    Stage s;
    const auto lights = board_with_a_lantern(s);
    const auto day = s.extract();
    s.patch(lights[0], "SkyLight", R"({"intensity":0})");
    s.patch(lights[1], "DirectionalLight", R"({"lux":0})");
    const auto night = s.extract();
    CHECK(day->world == night->world);
    static constexpr float kDay = 13.8f, kNight = -0.7f;
    constexpr int kBefore = 150, kAfter = 90;
    const auto shown = [&](const auto& before, float ev100) {
        const Film f = film(kBefore + kAfter, [&](int i, auto& q) {
            as_measured(q);
            q.scene = i < kBefore ? before : night;
            q.camera = kBoard;
            q.ev100 = i < kBefore ? ev100 : kNight;
        });
        return std::vector(f.pictures.end() - kAfter, f.pictures.end());
    };
    // Squares of 30 x 30 pixels: the picture as a whole, and the square that is off by most.
    const auto apart = [&](const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
        constexpr std::uint32_t kSide = 30;
        std::array<double, 2> off{};
        for (std::uint32_t y = 0; y < kHeight; y += kSide)
            for (std::uint32_t x = 0; x < kWidth; x += kSide) {
                double sum = 0;
                for (std::uint32_t i = 0; i < kSide * kSide; ++i) {
                    const std::size_t at = ((y + i / kSide) * std::size_t{kWidth} + x + i % kSide) * 4 + 1;
                    sum += int{a[at]} - int{b[at]};
                }
                off[0] += sum / (kWidth * kHeight);
                off[1] = std::max(off[1], std::fabs(sum) / (kSide * kSide));
            }
        return off;
    };
    renderer().trim();
    const auto alone = shown(night, kNight), after = shown(day, kDay);
    std::string course;
    for (const std::size_t picture : {1u, 2u, 4u, 8u, 10u, 16u, 30u, 60u, 90u}) {
        const auto off = apart(after[picture - 1], alone.back());
        course += std::format(" {}: {:+.2f}/{:.1f}", picture, off[0], off[1]);
    }
    keep(after[0], "live_night_1");
    keep(after[59], "live_night_60");
    MESSAGE("night after a day, off by of 255, whole picture/worst square, after so many pictures:", course);
    const double lit = std::accumulate(alone.back().begin(), alone.back().end(), 0.0) / static_cast<double>(alone.back().size());
    CHECK(lit > 80);  // alpha is 64 of it: the lantern is seen
    CHECK(std::fabs(apart(after[9], alone.back())[0]) < 2);
    CHECK(apart(after[59], alone.back())[1] < 2);

    // No other exposure is such a cut: while nothing else changes, the pictures of a still view are counted on.
    const auto counted = [&](const std::function<std::optional<float>(int)>& ev100) {
        return film(40, [&](int i, auto& q) {
            as_measured(q);
            q.scene = night;
            q.camera = kBoard;
            q.ev100 = ev100(i);
        }).last.still;
    };
    const std::uint32_t all = counted([](int) { return kNight; });
    CHECK(all >= 30);
    CHECK(counted([](int i) { return i < 20 ? kNight : kDay; }) == all);                                    // back into the day
    CHECK(counted([](int i) { return std::clamp(kDay - 1.5f * static_cast<float>(i - 19), kNight, kDay); }) == all);  // gliding
    CHECK(counted([](int i) { return i < 20 ? kNight + 5 : kNight; }) == all);                              // by less than 6 stops
    CHECK(counted([](int) { return std::optional<float>(); }) == all);                                      // measured
    // And one that is keeps the store of the geometry, as every cut does: here not even the smallest could be made anew.
    std::optional<NoRoom> no_room;
    CHECK(counted([&](int i) {
        if (i == 20) no_room.emplace();
        return i < 20 ? kDay : kNight;
    }) == 19);
    CHECK_FALSE(device().create_buffer({.size = 65536 * 36, .label = "as the smallest store"}).has_value());
}

TEST_CASE("another scene starts without the light of the one before") {
    // From a white court in the sun into a room with a weak lamp, at the same place in the world and without a cut.
    Stage court, room;
    court.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-60,20,0]}})"}});
    court.add({{"SkyLight", "{}"}});
    for (const char* t : {R"({"position":[0,-0.1,0],"scale":[6.4,0.2,5.4]})", R"({"position":[0,1.5,-2.6],"scale":[6.4,3.4,0.2]})"})
        court.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", t}, {"Material", R"({"base_color":[0.9,0.9,0.9],"roughness":1})"}});
    room_with_two_lamps(room);
    const auto sunny = court.extract(), dim = room.extract();
    CHECK(sunny->world != dim->world);
    for (const render::Mode mode : {render::Mode::radiance, render::Mode::fast}) {
        const auto shown = [&](int before) {
            Film out;
            for (int i = 0; i < before + 48; ++i) {
                render::LiveRequest q{.scene = i < before ? sunny : dim, .camera = kUpperWall, .width = kWidth, .height = kHeight, .cut = i == 0, .read_back = true};
                as_measured(q);
                q.settings.mode = mode;
                out.take(ok(renderer().live(q)));  // checks that the pictures are numbered on
            }
            out.take(ok(renderer().finish_live()));
            return light_in(out.pictures.back());
        };
        renderer().trim();
        const double alone = shown(0), after = shown(64);
        MESSAGE(std::string(render::to_string(mode)), ": ", after, " after the court, ", alone, " without it");
        CHECK(std::fabs(after - alone) < 0.02 * alone + 0.0005);
        if (mode == render::Mode::radiance) CHECK(alone > 0.01);
    }
}

namespace {
// Ground, a red block and a metal ball under an open sky, which fills the upper third of the view.
struct SunnyYard {
    Stage s;
    EntityId sun, air;
    std::uint64_t tick = 0;
    const render::RenderCamera camera = look({0.5f, 1.7f, 6}, {0, 1.6f, 0}, 50);

    SunnyYard() {
        air = s.add({{"SkyLight", "{}"}});
        sun = s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", "{}"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.1,0],"scale":[30,0.2,30]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-1.4,1.5,-1],"scale":[1,3,4]})"}, {"Material", R"({"base_color":[0.8,0.3,0.2],"roughness":1})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[1,0.8,0],"scale":[1.6,1.6,1.6]})"}, {"Material", R"({"base_color":[0.9,0.9,0.9],"metallic":1,"roughness":0.1})"}});
    }
    std::shared_ptr<const render::RenderScene> under(double height) {
        s.patch(sun, "Transform", std::format(R"({{"rotation":{{"deg":[{},-52,0]}}}})", -height));
        return s.extract(++tick);
    }
};
}  // namespace

TEST_CASE("a sun that moved leaves the light of a sun that never did") {
    // Every frame has another sky, which the rays read on the GPU, with two pictures under way. A still view of clouds stays 0.08 from
    // their average, each time another way: cloud_test.cpp.
    for (const auto& [sky, limit] : {std::pair(R"({"cloud_cover":0})", 0.15), std::pair("{}", 0.25)}) {
        SunnyYard yard;
        yard.s.patch(yard.air, "SkyLight", sky);
        const auto under = [&](double height) { return yard.under(height); };
        constexpr int kMoving = 240, kResting = 260;
        constexpr double kFrom = 10, kTo = 60;
        const auto last = under(kTo);
        const auto shown = [&](int moving) {
            return film(moving + kResting, [&](int i, auto& q) {
                q.scene = i < moving ? under(kFrom + (kTo - kFrom) * i / moving) : last;
                q.camera = yard.camera;
                q.settings.mode = render::Mode::radiance;
            });
        };
        const Film moved = shown(kMoving), still = shown(0), again = shown(0);
        const auto &a = moved.pictures.back(), &b = still.pictures.back(), &c = again.pictures.back();
        const double off = difference(a, b), noise = difference(b, c), whole = difference(moved.pictures[kMoving - 1], moved.pictures[0]);
        MESSAGE("of 255: ", off, " from a sun that stood there all the time, two runs of which differ by ", noise, "; the way of the sun changed the picture by ", whole);
        keep(moved.pictures[kMoving - 1], "live_sun_moving");
        keep(a, "live_sun_moved");
        CHECK(whole > 5);
        CHECK(off < noise + limit);
    }
}

namespace {
// Means of 10 x 10 pixels, over which the noise of single pixels averages out. Green, of 255.
std::vector<double> blocks_of(const std::vector<std::uint8_t>& p) {
    std::vector<double> out(std::size_t{kWidth / 10} * (kHeight / 10));
    for (std::size_t y = 0; y < kHeight; ++y)
        for (std::size_t x = 0; x < kWidth; ++x) out[y / 10 * (kWidth / 10) + x / 10] += p[(y * kWidth + x) * 4 + 1] / 100.0;
    return out;
}
// The largest change of a block from one picture to the next: in the upper third, which is sky, and below it.
std::array<double, 2> largest_steps(const Film& f, std::size_t from, std::size_t to) {
    std::array<double, 2> out{};
    auto before = blocks_of(f.pictures[from]);
    for (std::size_t i = from + 1; i < to; ++i) {
        const auto now = blocks_of(f.pictures[i]);
        for (std::size_t k = 0; k < now.size(); ++k) {
            double& most = out[k < now.size() / 3 ? 0 : 1];
            most = std::max(most, std::fabs(now[k] - before[k]));
        }
        before = now;
    }
    return out;
}
// The same for the mean of all of the sky, and of all below it, in which noise cannot hide a jump: the largest change, and the median.
struct Change { double largest = 0, usual = 0; };
std::array<Change, 2> area_steps(const Film& f, std::size_t from, std::size_t to) {
    const auto means = [&](std::size_t i) {
        const auto blocks = blocks_of(f.pictures[i]);
        const auto sky = blocks.begin() + static_cast<std::ptrdiff_t>(blocks.size() / 3);
        return std::array{std::accumulate(blocks.begin(), sky, 0.0) / static_cast<double>(sky - blocks.begin()), std::accumulate(sky, blocks.end(), 0.0) / static_cast<double>(blocks.end() - sky)};
    };
    std::array<std::vector<double>, 2> steps;
    auto before = means(from);
    for (std::size_t i = from + 1; i < to; ++i) {
        const auto now = means(i);
        for (std::size_t k = 0; k < 2; ++k) steps[k].push_back(std::fabs(now[k] - before[k]));
        before = now;
    }
    std::array<Change, 2> out;
    for (std::size_t k = 0; k < 2; ++k) {
        std::ranges::sort(steps[k]);
        out[k] = {steps[k].back(), steps[k][steps[k].size() / 2]};
    }
    return out;
}
constexpr double kDegree = 1.0 / 60;  // per picture: one per second
}  // namespace

TEST_CASE("the sky follows a moving sun without jumps, and arrives at exactly the sky that is made at once") {
    SunnyYard yard;
    const auto in_fast_mode = [](auto& q) { q.settings.mode = render::Mode::fast; q.ev100 = 13.0f; };
    const auto capture = [&](const auto& scene) {
        return draw(scene, yard.camera, {Buffer::final}, [&](auto& q) { in_fast_mode(q); q.width = kWidth; q.height = kHeight; q.frames = 16; });
    };
    constexpr int kMoving = 90;
    constexpr double kFrom = 8;
    const auto last = yard.under(kFrom + kMoving * kDegree);
    const Film f = film(kMoving + 200, [&](int i, auto& q) {
        in_fast_mode(q);
        q.scene = i < kMoving ? yard.under(kFrom + i * kDegree) : last;
        q.camera = yard.camera;
    });
    CHECK(f.last.settled);
    const auto resting = film(kMoving + 60, [&](int i, auto& q) {
        in_fast_mode(q);
        q.scene = last;
        q.camera = yard.camera;
        q.camera.transform.m[12] += i % 2 == 0 ? 1e-5f : 0.0f;  // so that no long average is made of it either
    });
    const auto blocks = largest_steps(f, 20, kMoving + 60), noise = largest_steps(resting, 20, kMoving + 60);
    MESSAGE("largest step of a block, of 255: ", blocks[0], " in the sky, ", blocks[1], " below; with a sun at rest ", noise[0], " and ", noise[1]);
    // The light in the clouds changes too, and what is known of them holds the older one: 3.0 at most, at a day of six minutes.
    CHECK(blocks[0] < noise[0] + 1.5);
    CHECK(blocks[1] < noise[1] + 1.5);  // shadows move there
    const auto moving = area_steps(f, 20, kMoving), arriving = area_steps(f, kMoving, kMoving + 60);
    for (std::size_t k = 0; k < 2; ++k) {
        MESSAGE(std::string(k == 0 ? "the mean of the sky" : "the mean below it"), ", of 255 per picture: ", moving[k].usual, " usually, ", moving[k].largest, " at most, ", arriving[k].largest, " at most after the sun has stopped");
        CHECK(moving[k].largest < 3 * moving[k].usual + 0.03);  // a set of tables shown at once is a step of six
        CHECK(arriving[k].largest < 3 * moving[k].usual + 0.03);
    }
    // The way has ended, so this capture finds the tables ready. After a capture of another sky they are made at once.
    const auto arrived = capture(last);
    CHECK(std::ranges::none_of(arrived.passes, [](const render::PassTime& p) { return p.name == "sky"; }));
    (void)capture(yard.under(60));  // another sky
    const auto at_once = capture(last);
    CHECK(std::ranges::any_of(at_once.passes, [](const render::PassTime& p) { return p.name == "sky"; }));
    CHECK(arrived.images[0].bytes == at_once.images[0].bytes);
}

TEST_CASE("another time of day is shown at once") {
    // The first picture of clouds has dots, and between those the filter over time lets more of what was before pass.
    for (const auto& [sky_light, limit] : {std::pair(R"({"cloud_cover":0})", 0.5), std::pair("{}", 3.0)}) {
        SunnyYard yard;
        yard.s.patch(yard.air, "SkyLight", sky_light);
        const auto morning = yard.under(4), noon = yard.under(60);
        const auto shown = [&](int before) {
            return film(before + 12, [&](int i, auto& q) {
                q.scene = i < before ? morning : noon;
                q.camera = yard.camera;
                q.settings.mode = render::Mode::fast;
                q.ev100 = 14.0f;
            });
        };
        const Film jumped = shown(30), fresh = shown(0);
        // The mean of the upper third. At the edges of the box the filter over time keeps a little of the light of before.
        const auto sky = [](const std::vector<std::uint8_t>& p) {
            const auto blocks = blocks_of(p);
            return std::accumulate(blocks.begin(), blocks.begin() + static_cast<std::ptrdiff_t>(blocks.size() / 3), 0.0) / static_cast<double>(blocks.size() / 3);
        };
        const double before = sky(jumped.pictures[29]);
        for (const std::size_t n : {0u, 1u}) {
            const double off = sky(jumped.pictures[30 + n]) - sky(fresh.pictures[n]), whole = sky(fresh.pictures[n]) - before;
            MESSAGE("of 255, ", n, " pictures after the jump: the sky is off by ", off, "; the time of day changes it by ", whole);
            CHECK(std::fabs(whole) > 10);
            CHECK(std::fabs(off) < limit);
        }
    }
}

TEST_CASE("other air is shown at once, also while the sun moves") {
    // The tables of the air are then made anew, and the sky under way was made with those before. No clouds: they hide the difference.
    SunnyYard yard;
    constexpr int kChange = 30;
    const auto shown = [&](int before) {
        return film(before + 2, [&](int i, auto& q) {
            const int at = kChange - before + i;
            yard.s.patch(yard.air, "SkyLight", at < kChange ? R"({"visual_range":54000,"cloud_cover":0})" : R"({"visual_range":20000,"cloud_cover":0})");
            q.scene = yard.under(8 + at * kDegree);
            q.camera = yard.camera;
            q.settings.mode = render::Mode::fast;
            q.ev100 = 13.0f;
        });
    };
    const Film changed = shown(kChange), fresh = shown(0);
    const auto sky = [](const std::vector<std::uint8_t>& p) {  // the mean of the upper third
        const auto blocks = blocks_of(p);
        return std::accumulate(blocks.begin(), blocks.begin() + static_cast<std::ptrdiff_t>(blocks.size() / 3), 0.0) / static_cast<double>(blocks.size() / 3);
    };
    const double before = sky(changed.pictures[kChange - 1]);
    for (const std::size_t n : {0u, 1u}) {
        const double off = sky(changed.pictures[kChange + n]) - sky(fresh.pictures[n]), whole = sky(fresh.pictures[n]) - before;
        MESSAGE("of 255, ", n, " pictures after the change: the sky is off by ", off, "; the other air changes it by ", whole);
        CHECK(std::fabs(whole) > 3);
        CHECK(std::fabs(off) < 0.5);
    }
}

TEST_CASE("measure: steps of the picture while the sun moves" * doctest::skip()) {
    for (const render::Mode mode : {render::Mode::fast, render::Mode::radiance})
        for (const auto& [height, ev] : {std::pair{45.0, 14.5f}, {8.0, 13.0f}, {1.0, 10.0f}}) {
            SunnyYard yard;
            constexpr int kMoving = 240;
            const auto still = yard.under(height);
            const auto shown = [&](bool moves) {
                return film(kMoving, [&](int i, auto& q) {
                    q.scene = moves ? yard.under(height + i * kDegree) : still;
                    q.camera = yard.camera;
                    q.camera.transform.m[12] += i % 2 == 0 ? 1e-5f : 0.0f;  // so that no long average is made of either
                    q.settings.mode = mode;
                    q.ev100 = ev;
                });
            };
            const Film with = shown(true), without = shown(false);
            const auto moving = largest_steps(with, 60, kMoving), noise = largest_steps(without, 60, kMoving);
            const auto area = area_steps(with, 60, kMoving), rest = area_steps(without, 60, kMoving);
            MESSAGE(std::string(render::to_string(mode)), ", sun ", height, " degrees high, 1 degree per second: largest step of a block ", moving[0], " of 255 in the sky, ", moving[1], " below; with a sun at rest ", noise[0], " and ", noise[1]);
            MESSAGE("   the means of both, usual and largest step: sky ", area[0].usual, " ", area[0].largest, ", below ", area[1].usual, " ", area[1].largest, "; at rest sky ", rest[0].usual, " ", rest[0].largest, ", below ", rest[1].usual, " ", rest[1].largest);
        }
}

TEST_CASE("measure: noise of a still picture" * doctest::skip()) {
    Stage lamps, day;
    room_with_two_lamps(lamps);
    benchmark_outdoors(day);
    struct Case { const char* name; std::shared_ptr<const render::RenderScene> scene; render::RenderCamera camera; float ev100; render::Mode mode; };
    for (const Case& c : {Case{"lamps, radiance", lamps.extract(), kUpperWall, kRoomEv, render::Mode::radiance}, Case{"outdoors, radiance", day.extract(), look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), 14, render::Mode::radiance},
                          Case{"outdoors, fast", day.extract(), look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), 14, render::Mode::fast}}) {
        const auto set = [&](auto& q) { as_measured(q); q.ev100 = c.ev100; q.settings.mode = c.mode; };
        render::LiveRequest like;
        set(like);
        const auto right = draw(c.scene, c.camera, {Buffer::final}, [&](auto& q) { q.width = kWidth; q.height = kHeight; q.frames_before = 256; q.frames = 2048; q.ev100 = like.ev100; q.settings = like.settings; }).images[0].bytes;
        for (const bool cut : {false, true}) {  // or the camera, which had looked a little to the side, comes to rest
            const int before = cut ? 0 : 200;
            auto aside = c.camera;
            aside.transform.m[12] += 0.05f;
            const Film f = film(before + 257, [&](int i, auto& q) { set(q); q.scene = c.scene; q.camera = i < before ? aside : c.camera; });
            std::string text;
            for (const int n : {4, 16, 64, 128, 256}) {
                const auto& p = f.pictures[static_cast<std::size_t>(before + n)];
                double square = 0, fine = 0;
                std::vector<double> d(std::size_t{kWidth} * kHeight);
                for (std::size_t i = 0; i < d.size(); ++i) d[i] = int{p[i * 4 + 1]} - int{right[i * 4 + 1]}, square += d[i] * d[i];
                for (std::size_t i = 1; i < d.size(); ++i) fine += (d[i] - d[i - 1]) * (d[i] - d[i - 1]) / 2;
                text += std::format("  {}: {:.3f} / {:.3f}", n, std::sqrt(square / static_cast<double>(d.size())), std::sqrt(fine / static_cast<double>(d.size())));
            }
            MESSAGE(std::string(c.name), std::string(cut ? ", after a cut" : ", after a move"), ", rms of 255, all / from pixel to pixel, frame", text);
        }
    }
}

TEST_CASE("a window that only draws live has its picture in 16 bits, and no 32-bit average") {
    auto device = ok(rhi::Device::create({}));
    auto own = ok(render::Renderer::create(device, {.shaders = AETHER_SHADER_DIR}));
    Stage s;
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}});
    const auto scene = s.extract();
    constexpr std::uint32_t width = 1920, height = 1080;
    for (int i = 0; i < 4; ++i)
        ok(own->live({.scene = scene, .camera = look({0, 1, 5}, {0, 0, 0}), .width = width, .height = height, .ev100 = 14.0f, .cut = i == 0}));
    ok(own->finish_live());
    const double per_pixel = static_cast<double>(device.memory()[rhi::MemoryCategory::render_target].bytes) / (width * height);
    MESSAGE("render targets, bytes per pixel: ", per_pixel);
    CHECK(per_pixel < 108);  // a second average of 16 bytes per pixel would not fit
}
