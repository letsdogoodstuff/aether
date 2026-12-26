// Material.unlit: the picture shows the colour that was asked for, whatever the light.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <numbers>

#include "gpu.h"

using namespace test;

namespace {

constexpr std::uint32_t kWidth = 320, kHeight = 200;
using Color = std::array<double, 3>;
using Change = std::function<void(render::RenderRequest&)>;

double srgb(double v) { return 255 * (v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055); }
double linear(double of_255) {
    const double v = of_255 / 255;
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}
Color shown(const Color& c) { return {srgb(c[0]), srgb(c[1]), srgb(c[2])}; }
int byte(const render::Image& i, std::uint32_t x, std::uint32_t y, std::size_t c) { return i.bytes[(std::size_t{y} * i.width + x) * 4 + c]; }
// The farthest that any pixel in a square is from a colour, of 255.
double farthest(const render::Image& i, std::uint32_t x, std::uint32_t y, std::uint32_t half, const Color& from) {
    double out = 0;
    for (std::uint32_t v = y - half; v <= y + half; ++v)
        for (std::uint32_t u = x - half; u <= x + half; ++u)
            for (std::size_t c = 0; c < 3; ++c) out = std::max(out, std::fabs(byte(i, u, v, c) - from[c]));
    return out;
}
Color average(const render::Image& i, std::uint32_t x, std::uint32_t y, std::uint32_t half) {  // of the bytes
    Color out{};
    for (std::uint32_t v = y - half; v <= y + half; ++v)
        for (std::uint32_t u = x - half; u <= x + half; ++u)
            for (std::size_t c = 0; c < 3; ++c) out[c] += byte(i, u, v, c) / ((2.0 * half + 1) * (2.0 * half + 1));
    return out;
}
std::string json_of(const Color& c) { return std::format("[{},{},{}]", c[0], c[1], c[2]); }
// The last picture as a window shows it, after some.
render::Image filmed(int count, std::uint32_t width, std::uint32_t height, const std::function<void(int, render::LiveRequest&)>& at) {
    render::Image out{.buffer = Buffer::final, .width = width, .height = height, .channels = 4};
    const auto take = [&](const render::LiveResult& r) {
        for (const auto& p : r.pictures) {
            out.bytes.resize(std::size_t{width} * height * 4);
            for (std::size_t y = 0; y < height; ++y) std::memcpy(&out.bytes[y * width * 4], p.rgba.data() + y * p.pitch, std::size_t{width} * 4);
        }
    };
    for (int i = 0; i < count; ++i) {
        render::LiveRequest q{.scene = {}, .camera = {}, .width = width, .height = height, .ev100 = 13.0f, .cut = i == 0, .read_back = true};
        q.settings.vignette = 0;
        at(i, q);
        take(ok(renderer().live(q)));
    }
    take(ok(renderer().finish_live()));
    REQUIRE(!out.bytes.empty());
    return out;
}
render::RenderResult shoot(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, std::vector<Buffer> buffers, const Change& change = {}) {
    return draw(scene, camera, std::move(buffers), [&](render::RenderRequest& q) {
        q.width = kWidth, q.height = kHeight, q.frames = 16, q.ev100 = 13;
        q.settings.vignette = 0;
        if (change) change(q);
    });
}

struct Meshes final : render::MeshSource {
    std::map<std::string, std::shared_ptr<const render::Mesh>, std::less<>> all;
    void add(const std::string& name, render::MeshData data) {
        data.normals.assign(data.positions.size(), {0, 0, 1});
        all[name] = ok(render::Mesh::create(name, std::move(data)));
    }
    std::shared_ptr<const render::Mesh> find_mesh(std::string_view reference) override {
        const auto found = all.find(reference);
        return found != all.end() ? found->second : render::builtin_mesh(reference);
    }
};
// 2 x 2 m, facing +Z, with a colour for the left side and one for the right.
render::MeshData sheet(std::array<float, 4> left, std::array<float, 4> right) {
    return {.positions = {{-1, -1, 0}, {1, -1, 0}, {-1, 1, 0}, {1, 1, 0}}, .indices = {0, 1, 2, 2, 1, 3}, .colors = {left, right, left, right}};
}

// Twelve boards before the camera, or none of the scene's things but those.
constexpr std::array<Color, 12> kChart{{{0, 0, 0}, {1, 1, 1}, {0.5, 0.5, 0.5}, {0.18, 0.18, 0.18}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0.02, 0.02, 0.02}, {0.9, 0.6, 0.1}, {0.3, 0.05, 0.5}, {0.8, 0.9, 1}, {0.002, 0.01, 0.05}}};
void chart(Stage& s, bool unlit) {
    for (std::size_t i = 0; i < kChart.size(); ++i)
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},{},0],"scale":[0.8,0.8,0.1]}})", static_cast<double>(i % 4) - 1.5, 1 - static_cast<double>(i / 4))},
               {"Material", std::format(R"({{"base_color":{},"unlit":{}}})", json_of(kChart[i]), unlit)}});
}
const render::RenderCamera kFront = look({0, 0, 6}, {0, 0, 0}, 40);
constexpr double kPerMetre = kHeight / (2 * 5.95 * 0.36397);  // pixels, on the boards' front
double off_chart(const render::Image& image) {
    double out = 0;
    for (std::size_t i = 0; i < kChart.size(); ++i)
        out = std::max(out, farthest(image, static_cast<std::uint32_t>(kWidth / 2 + (static_cast<double>(i % 4) - 1.5) * kPerMetre), static_cast<std::uint32_t>(kHeight / 2 - (1 - static_cast<double>(i / 4)) * kPerMetre), 8, shown(kChart[i])));
    return out;
}
void sun(Stage& s) { s.add({{"DirectionalLight", R"({"lux":60000})"}, {"Transform", R"({"rotation":{"deg":[-42,28,0]}})"}}); }

// A corner of a yard, lit from the left behind the camera, whose far half is in the shade of a wall.
void yard(Stage& s) {
    const auto put = [&](std::string_view transform, std::string_view look) { s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", transform}, {"Material", look}}); };
    put(R"({"position":[0,-0.5,0],"scale":[14,1,14]})", R"({"base_color":[0.5,0.5,0.45],"roughness":0.9})");
    put(R"({"position":[0,0.75,-2],"scale":[4,1.5,0.2]})", R"({"base_color":[0.7,0.5,0.4],"roughness":0.9})");
    sun(s);
}
const render::RenderCamera kYard = look({1.6f, 1.7f, 4.6f}, {-0.1f, 0.5f, -0.4f}, 45);

}  // namespace

TEST_CASE("an unlit colour is what was asked for: in the dark, in the sun, in fog, at any exposure, in either mode") {
    for (const bool sunny : {false, true}) {
        Stage s, lit;
        chart(s, true), chart(lit, false);
        if (sunny) {
            for (Stage* t : {&s, &lit}) sun(*t);
            s.add({{"HeightFog", R"({"density":0.2})"}});
        }
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        for (const auto mode : {render::Mode::fast, render::Mode::radiance})
            for (const float ev100 : {3.0f, 10.0f, 16.0f})
                for (const float scale : {1.0f, 0.5f}) {
                    if (scale < 1 && ev100 != 10) continue;
                    CAPTURE(sunny);
                    CAPTURE(ev100);
                    CAPTURE(scale);
                    CAPTURE(static_cast<int>(mode));
                    const auto r = shoot(scene, kFront, {Buffer::final}, [&](auto& q) { q.settings.mode = mode, q.settings.resolution_scale = scale, q.ev100 = ev100; });
                    const double off = off_chart(r.images[0]);
                    MESSAGE(std::string(sunny ? "sun and fog" : "dark"), ", mode ", static_cast<int>(mode), ", EV ", ev100, ", scale ", scale, ": farthest from its colour ", off, " of 255");
                    CHECK(off <= 1);
                    const auto live = filmed(12, kWidth, kHeight, [&](int, render::LiveRequest& q) { q.scene = scene, q.camera = kFront, q.ev100 = ev100, q.settings.mode = mode, q.settings.resolution_scale = scale; });
                    CHECK(off_chart(live) <= 1);
                }
        const auto other = shoot(lit.extract(), kFront, {Buffer::final});
        CHECK(off_chart(other.images[0]) > 40);  // so the check would find it
    }
    // A colour of 8 bits is that same colour in every pixel, without grain.
    Stage s;
    const Color wanted{200, 100, 50};
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"scale":[30,30,0.1]})"}, {"Material", std::format(R"({{"base_color":{},"unlit":true}})", json_of({linear(wanted[0]), linear(wanted[1]), linear(wanted[2])}))}});
    CHECK(farthest(shoot(s.extract(), kFront, {Buffer::final}).images[0], kWidth / 2, kHeight / 2, 90, wanted) == 0);
}

TEST_CASE("the vignette darkens what is unlit as it does everything else, and nothing blooms from it") {
    Stage s;
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"scale":[30,30,0.1]})"}, {"Material", R"({"base_color":[1,1,1],"unlit":true})"}});
    const auto image = shoot(s.extract(), kFront, {Buffer::final}, [](auto& q) { q.settings.vignette = 1; }).images[0];
    CHECK(farthest(image, kWidth / 2, kHeight / 2, 2, {255, 255, 255}) <= 1);
    CHECK(byte(image, 1, 1, 1) < 235);
    // Automatic exposure of a picture that shows nothing else.
    const auto alone = shoot(s.extract(), kFront, {Buffer::final}, [](auto& q) { q.ev100.reset(); });
    CHECK(std::isfinite(alone.ev100));
    CHECK(farthest(alone.images[0], kWidth / 2, kHeight / 2, 90, {255, 255, 255}) <= 1);
    // White beside black: with light the black would get a share of it.
    const auto dark = [&](std::string_view material) {
        Stage t;
        t.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-3,0,0],"scale":[6,30,0.1]})"}, {"Material", material}});
        t.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[3,0,0],"scale":[6,30,0.1]})"}, {"Material", R"({"base_color":[0,0,0],"roughness":1})"}});
        return average(shoot(t.extract(), kFront, {Buffer::final}, [](auto& q) { q.settings.bloom = 0.3f; }).images[0], kWidth / 2 + 8, kHeight / 2, 3)[1];
    };
    CHECK(dark(R"({"base_color":[1,1,1],"unlit":true})") <= 1);
    CHECK(dark(R"({"base_color":[0,0,0],"emissive_nits":20000})") > 10);
}

TEST_CASE("the colours of vertices make a gradient, times the base colour") {
    Meshes meshes;
    meshes.add("gradient", sheet({0, 0, 0.2f, 1}, {1, 1, 0.6f, 1}));
    Stage s;
    s.extractor = render::Extractor(&meshes);
    s.add({{"MeshRenderer", R"({"mesh":"gradient"})"}, {"Material", R"({"base_color":[1,0.5,1],"unlit":true})"}});
    sun(s);
    const auto image = shoot(s.extract(), look({0, 0, 5}, {0, 0, 0}, 25), {Buffer::final}).images[0];
    const double per_metre = kHeight / (2 * 5 * std::tan(12.5 * std::numbers::pi / 180));
    double off = 0;
    for (const double x : {-0.9, -0.6, -0.3, 0.0, 0.3, 0.6, 0.9}) {
        const auto column = static_cast<std::uint32_t>(kWidth / 2 + x * per_metre);
        const double t = ((column + 0.5 - kWidth / 2) / per_metre + 1) / 2;
        off = std::max(off, farthest(image, column, kHeight / 2, 0, shown({t, 0.5 * t, 0.2 + 0.4 * t})));
    }
    MESSAGE("farthest from the gradient: ", off, " of 255");
    CHECK(off <= 1.5);
}

TEST_CASE("what is unlit and lets something through mixes with the finished picture, by opacity or the alpha of vertices") {
    Meshes meshes;
    meshes.add("fading", sheet({1, 1, 1, 0}, {1, 1, 1, 1}));
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        CAPTURE(static_cast<int>(mode));
        const auto picture = [&](std::string_view mesh, std::string_view material) {
            Stage s;
            s.extractor = render::Extractor(&meshes);
            yard(s);
            if (!mesh.empty()) s.add({{"MeshRenderer", std::format(R"({{"mesh":"{}","light_visible":false}})", mesh)}, {"Transform", R"({"position":[0,0.1,0.6],"rotation":{"deg":[-90,0,0]}})"}, {"Material", material}});
            return shoot(s.extract(), look({0, 6, 0.61f}, {0, 0, 0.6f}, 30), {Buffer::final}, [&](auto& q) { q.settings.mode = mode; }).images[0];
        };
        const auto without = picture("", "");
        const auto even = picture("fading", R"({"base_color":[0.9,0.2,0.1],"unlit":true,"alpha_mode":"blend","opacity":0.4})"), full = picture("fading", R"({"base_color":[0.9,0.2,0.1],"unlit":true,"alpha_mode":"blend"})");
        const double per_metre = kHeight / (2 * 5.9 * std::tan(15 * std::numbers::pi / 180));
        double off = 0;
        for (const auto& [image, opacity] : {std::pair{&even, 0.4}, std::pair{&full, 1.0}})
            for (const double x : {-0.8, -0.4, 0.0, 0.5, 0.9}) {
                const auto column = static_cast<std::uint32_t>(kWidth / 2 + x * per_metre);
                const double alpha = opacity * ((column + 0.5 - kWidth / 2) / per_metre + 1) / 2;
                const Color below = average(without, column, kHeight / 2, 0), color{0.9, 0.2, 0.1};
                Color mixed{};
                for (std::size_t c = 0; c < 3; ++c) mixed[c] = srgb(linear(below[c]) * (1 - alpha) + color[c] * alpha);
                off = std::max(off, farthest(*image, column, kHeight / 2, 0, mixed));
            }
        MESSAGE("mode ", static_cast<int>(mode), ": farthest from the mixture: ", off, " of 255");
        CHECK(off <= 2.5);
        save(even, std::format("unlit_blend_{}", static_cast<int>(mode)));
    }
}

TEST_CASE("the exposure takes no notice of what is unlit: no band lies beside it") {
    const auto picture = [](std::string_view material, bool measured) {
        Stage s;
        yard(s);
        if (!material.empty()) s.add({{"MeshRenderer", R"({"mesh":"asset:box","light_visible":false})"}, {"Transform", R"({"position":[-0.6,0.8,0.9],"scale":[1.4,1,0.05]})"}, {"Material", material}});
        return shoot(s.extract(), kYard, {Buffer::final, Buffer::depth}, [&](auto& q) { if (measured) q.ev100.reset(); });
    };
    constexpr std::string_view kUnlit = R"({"base_color":[1,0.97,0.9],"unlit":true})", kGlows = R"({"base_color":[0,0,0],"emissive_color":[1,0.97,0.9],"emissive_nits":60000})",
                               kDark = R"({"base_color":[0.03,0.03,0.03],"roughness":1})", kUnlitDark = R"({"base_color":[0.03,0.03,0.03],"unlit":true})";
    const auto without = picture("", false), with = picture(kUnlit, false), glows = picture(kGlows, false);
    const auto beside = [&](const render::RenderResult& r) {
        double worst = 0;
        std::size_t n = 0;
        for (std::uint32_t y = 2; y + 2 < kHeight; ++y)
            for (std::uint32_t x = 2; x + 2 < kWidth; ++x) {
                bool at_edge = false;
                for (std::uint32_t v = y - 2; v <= y + 2; ++v)
                    for (std::uint32_t u = x - 2; u <= x + 2; ++u) at_edge |= with.images[1].values[std::size_t{v} * kWidth + u] != without.images[1].values[std::size_t{v} * kWidth + u];
                if (at_edge) continue;
                ++n;
                worst = std::max(worst, farthest(r.images[0], x, y, 0, average(without.images[0], x, y, 0)));
            }
        CHECK(n > 40000);
        return worst;
    };
    const double unlit = beside(with), bright = beside(glows);
    const float ev = picture("", true).ev100, ev_with = picture(kUnlit, true).ev100, ev_with_dark = picture(kUnlitDark, true).ev100, ev_dark = picture(kDark, true).ev100;
    MESSAGE("beside a white sheet, farthest from the picture without it: ", unlit, " of 255, beside one that glows ", bright, "; measured EV ", ev, " without, ", ev_with, " with, ", ev_with_dark, " with a dark one, ", ev_dark, " with a dark one that is lit");
    CHECK(unlit <= 3);
    CHECK(bright > 8);
    CHECK(std::fabs(ev_with - ev) < 0.05f);
    CHECK(ev_with_dark == ev_with);
    // Seen through a sheet over the whole picture that covers half, there is as much light as before.
    const auto half = [](bool there) {
        Stage s;
        yard(s);
        if (there) s.add({{"MeshRenderer", R"({"mesh":"asset:box","light_visible":false})"}, {"Transform", R"({"position":[1.2,1.4,3.6],"scale":[9,9,0.01]})"}, {"Material", R"({"base_color":[1,1,1],"unlit":true,"alpha_mode":"blend","opacity":0.5})"}});
        return shoot(s.extract(), kYard, {Buffer::final}, [](auto& q) { q.ev100.reset(); }).ev100;
    };
    const float bare = half(false), covered = half(true);
    MESSAGE("measured EV ", bare, " without a sheet over everything that covers half, ", covered, " with it");
    CHECK(std::fabs(covered - bare) < 0.02f);
    CHECK(std::fabs(ev_dark - ev_with) > 0.05f);
    save(with.images[0], "unlit_sheet");
}

TEST_CASE("the edges of what is unlit are as smooth as those of other meshes, at rest and in motion, also upscaled") {
    // The same board twice, once in the sun and once unlit in the colour that this gives it.
    const auto scene = [](std::string_view material) {
        Stage s;
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.5,-3],"scale":[30,1,30]})"}, {"Material", R"({"base_color":[0.05,0.05,0.05],"roughness":1})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box","light_visible":false})"}, {"Transform", R"({"position":[0,1,0],"scale":[1.6,1,0.02],"rotation":{"deg":[0,0,17]}})"}, {"Material", material}});
        sun(s);
        return s.extract();
    };
    const render::RenderCamera at_rest = look({0, 2.2f, 4}, {0, 0.9f, 0}, 38);
    const auto lit = scene(R"({"base_color":[0.8,0.8,0.8],"roughness":1})");
    const Color bright = average(shoot(lit, at_rest, {Buffer::final}, [](auto& q) { q.frames = 64; }).images[0], kWidth / 2, kHeight / 2 - 4, 3);
    const auto unlit = scene(std::format(R"({{"base_color":{},"unlit":true}})", json_of({linear(bright[0]), linear(bright[1]), linear(bright[2])})));
    const auto camera_at = [&](int i) { return look({0.02f * static_cast<float>(i), 2.2f, 4}, {0.013f * static_cast<float>(i), 0.9f, 0}, 38); };
    constexpr int kPictures = 40;
    // What both should look like, from 256 pictures; and how far others are from that where the board's edge is.
    const auto distance = [&](const render::Image& a, const render::Image& ideal) {
        double sum = 0;
        int n = 0;
        for (std::uint32_t y = 2; y + 2 < kHeight; ++y)
            for (std::uint32_t x = 2; x + 2 < kWidth; ++x) {
                int low = 255, high = 0;
                for (std::uint32_t v = y - 1; v <= y + 1; ++v)
                    for (std::uint32_t u = x - 1; u <= x + 1; ++u) low = std::min(low, byte(ideal, u, v, 1)), high = std::max(high, byte(ideal, u, v, 1));
                if (high - low < 60) continue;
                sum += std::pow(linear(byte(a, x, y, 1)) - linear(byte(ideal, x, y, 1)), 2);
                ++n;
            }
        REQUIRE(n > 300);
        return std::sqrt(sum / n) / (linear(bright[1]));
    };
    for (const float scale : {1.0f, 0.5f})
        for (const bool moves : {false, true}) {
            const auto error = [&](const std::shared_ptr<const render::RenderScene>& which) {
                const auto ideal = shoot(which, moves ? camera_at(kPictures - 1) : at_rest, {Buffer::final}, [](auto& q) { q.frames = 256; });
                const auto live = filmed(moves ? kPictures : 128, kWidth, kHeight, [&](int i, render::LiveRequest& q) { q.scene = which, q.camera = moves ? camera_at(i) : at_rest, q.settings.resolution_scale = scale; });
                if (which == unlit) save(live, std::format("unlit_edge_{}_{}", moves ? "moving" : "rest", static_cast<int>(scale * 100)));
                return distance(live, ideal.images[0]);
            };
            const double of_lit = error(lit), of_unlit = error(unlit);
            MESSAGE("scale ", scale, std::string(moves ? ", in motion" : ", at rest"), ": edge pixels are off by ", of_lit, " of the contrast in the sun, ", of_unlit, " unlit");
            CHECK(of_unlit < std::max(1.25 * of_lit, moves ? 0.0 : 0.03));
        }
}

TEST_CASE("before glass, behind glass and among sparks an unlit surface is where it stands") {
    const auto picture = [](double board, std::string_view pane, double pane_z, const Change& change = {}) {
        Stage s;
        sun(s);
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"scale":[2,2,0.1]})"}, {"Material", std::format(R"({{"base_color":[{0},{0},{0}],"unlit":true}})", board)}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[0,0,{}],"scale":[1,1,0.02]}})", pane_z)}, {"Material", pane}});
        return average(shoot(s.extract(), kFront, {Buffer::final}, change).images[0], kWidth / 2, kHeight / 2, 4);
    };
    constexpr std::string_view kGlass = R"({"base_color":[0.2,0.5,0.8],"roughness":0.4,"alpha_mode":"blend","opacity":0.5})", kPane = R"({"base_color":[1,0,0],"unlit":true,"alpha_mode":"blend","opacity":0.25})";
    CHECK(picture(0.5, kGlass, -0.5)[1] == doctest::Approx(srgb(0.5)).epsilon(0.005));  // behind
    const Color on_white = picture(1, kGlass, 0.5), on_black = picture(0, kGlass, 0.5);
    const double passes = linear(on_white[1]) - linear(on_black[1]);
    MESSAGE("glass of opacity 0.5 lets ", passes, " of what is unlit behind it through");
    CHECK(passes > 0.15);
    CHECK(passes < 0.52);
    CHECK(on_black[2] > 10);
    CHECK(picture(0.5, kPane, -0.5)[0] == doctest::Approx(srgb(0.5)).epsilon(0.005));
    const Color mixed = picture(0.5, kPane, 0.5);
    CHECK(std::fabs(mixed[0] - srgb(0.625)) <= 1);
    CHECK(std::fabs(mixed[1] - srgb(0.375)) <= 1);

    // An unlit pane before glass hides it, and behind glass is dimmed by it.
    const auto pane = [&](double glass_z) {
        Stage s;
        sun(s);
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"scale":[2,2,0.02]})"}, {"Material", R"({"base_color":[1,1,1],"unlit":true,"alpha_mode":"blend","opacity":0.9})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[0,0,{}],"scale":[1,1,0.02]}})", glass_z)}, {"Material", kGlass}});
        return linear(average(shoot(s.extract(), kFront, {Buffer::final}).images[0], kWidth / 2, kHeight / 2, 4)[1]);
    };
    const double dimmed = pane(0.5), before = pane(-0.5);
    MESSAGE("an unlit white pane shows ", before, " before glass and ", dimmed, " behind it");
    CHECK(before > 0.9);
    CHECK(dimmed < before - 0.1);

    const auto sparks = [](double z, bool live) {
        Stage s;
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"scale":[4,4,0.1]})"}, {"Material", R"({"base_color":[0,0,0],"unlit":true})"}});
        s.add({{"Particles", R"({"rate":600,"lifetime":2,"area":[1.5,1.5,0.05],"velocity":[0,0.2,0],"size":0.06,"emissive_nits":30000})"}, {"Transform", std::format(R"({{"position":[0,0,{}]}})", z)}});
        const auto image = live ? filmed(6, kWidth, kHeight, [&](int, render::LiveRequest& q) { q.scene = s.running(600), q.camera = kFront; }) : shoot(s.running(600), kFront, {Buffer::final}).images[0];
        double out = 0;
        for (std::uint32_t y = 60; y < 140; ++y)
            for (std::uint32_t x = 120; x < 200; ++x) out = std::max(out, static_cast<double>(byte(image, x, y, 0)));
        return out;
    };
    for (const bool live : {false, true}) {
        CHECK(sparks(1, live) > 120);
        CHECK(sparks(-1, live) <= 1);
    }
}

TEST_CASE("for rays an unlit surface is matt, of its colour") {
    const auto floor = [](std::string_view material) {
        Stage s;
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.5,0],"scale":[14,1,14]})"}, {"Material", R"({"base_color":[0.8,0.8,0.8],"roughness":1})"}});
        if (!material.empty()) s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,1,-1.5],"scale":[4,2,0.2]})"}, {"Material", material}});
        sun(s);
        const auto r = shoot(s.extract(), look({0, 2, 4}, {0, 0, -0.6f}, 40), {Buffer::indirect, Buffer::direct}, [](auto& q) { q.settings.mode = render::Mode::radiance, q.frames = 64; });
        return mean(r.images[0], kWidth / 2, 130, 12);
    };
    const Vec3 matt = floor(R"({"base_color":[0.9,0.1,0.1],"roughness":1})"), unlit = floor(R"({"base_color":[0.9,0.1,0.1],"unlit":true,"emissive_nits":5000,"roughness":0.1,"metallic":1})"), none = floor("");
    MESSAGE("bounced light on the floor, red over green: ", matt.x / matt.y, " before a matt wall, ", unlit.x / unlit.y, " before an unlit one, ", none.x / none.y, " without");
    CHECK(relative(static_cast<double>(unlit.x), static_cast<double>(matt.x)) < 0.02);
    CHECK(relative(static_cast<double>(unlit.y), static_cast<double>(matt.y)) < 0.02);
    CHECK(relative(static_cast<double>(none.x / none.y), static_cast<double>(matt.x / matt.y)) > 0.1);
}

TEST_CASE("the memory for what is unlit is there while it is in view, and a while longer") {
    Stage s, plain;
    yard(s), yard(plain);
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0.8,0.9],"scale":[1,1,0.05]})"}, {"Material", R"({"unlit":true})"}});
    const auto with = s.extract(), without = plain.extract();
    const auto held = [] { return device().memory()[rhi::MemoryCategory::render_target].bytes; };
    std::array<std::uint64_t, 4> bytes{};
    (void)filmed(420, 640, 360, [&](int i, render::LiveRequest& q) {
        q.scene = i < 10 || i >= 20 ? without : with, q.camera = kYard;
        if (i == 9) bytes[0] = held();
        if (i == 19) bytes[1] = held();
        if (i == 40) bytes[2] = held();
        if (i == 419) bytes[3] = held();
    });
    const double each = 640.0 * 360 * (8 * 3 + 2 * 2);
    MESSAGE("render targets: ", bytes[0], " bytes without, ", bytes[1], " with an unlit surface in view, ", bytes[2], " soon after, ", bytes[3], " later");
    CHECK(static_cast<double>(bytes[1] - bytes[0]) >= each);
    CHECK(static_cast<double>(bytes[1] - bytes[0]) < 1.5 * each);
    CHECK(bytes[2] == bytes[1]);
    CHECK(bytes[3] == bytes[0]);
}

TEST_CASE("clear_depth and layers with unlit are reported") {
    Stage s;
    const EntityId id = s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Material", R"({"unlit":true,"clear_depth":2})"}});
    CHECK(s.extract(1)->issue_count == 1);
    s.patch(id, "Material", R"({"clear_depth":0})");
    const auto scene = s.extract(2);
    CHECK(scene->issue_count == 0);
    CHECK(scene->materials[scene->instances[0].material].unlit);
}
