// Material.unlit: the picture shows the colour that was asked for, whatever the light. MeshRenderer.backdrop: what stands in place of the sky.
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

// ---- Backdrops

namespace {
// Around the origin, eight upright panels, one for each 45 degrees, from below the horizon to 60 degrees above it: panel 0 begins at -Z and goes on towards +X.
constexpr std::array<Color, 8> kPanels{{{0.9, 0.1, 0.1}, {0.1, 0.7, 0.1}, {0.1, 0.2, 0.9}, {0.9, 0.8, 0.1}, {0.1, 0.8, 0.8}, {0.8, 0.1, 0.8}, {0.9, 0.9, 0.9}, {0.05, 0.05, 0.05}}};
render::MeshData panorama() {
    render::MeshData out;
    for (std::size_t i = 0; i < 8; ++i) {
        const auto first = static_cast<std::uint32_t>(out.positions.size());
        for (int k = 0; k <= 4; ++k) {
            const float a = (static_cast<float>(i) + static_cast<float>(k) / 4) * std::numbers::pi_v<float> / 4;
            for (const float y : {-0.3f, 1.7f}) {
                out.positions.push_back({std::sin(a), y, -std::cos(a)});
                out.colors.push_back({static_cast<float>(kPanels[i][0]), static_cast<float>(kPanels[i][1]), static_cast<float>(kPanels[i][2]), 1});
            }
        }
        for (std::uint32_t k = 0; k < 4; ++k) {
            const std::uint32_t n = first + 2 * k;
            out.indices.insert(out.indices.end(), {n, n + 1, n + 2, n + 2, n + 1, n + 3});
        }
    }
    return out;
}
constexpr std::string_view kWhite = R"({"base_color":[1,1,1],"unlit":true})";
Vec3 toward(double yaw, double pitch) {  // degrees, as the panels count them
    const double a = yaw * std::numbers::pi / 180, b = pitch * std::numbers::pi / 180;
    return {static_cast<float>(std::sin(a) * std::cos(b)), static_cast<float>(std::sin(b)), static_cast<float>(-std::cos(a) * std::cos(b))};
}
render::RenderCamera facing(Vec3 from, double yaw, double pitch) {
    const Vec3 d = toward(yaw, pitch);
    return look(from, {from.x + d.x, from.y + d.y, from.z + d.z}, 40);
}
}  // namespace

TEST_CASE("a backdrop stays around the camera, wherever that goes and turns, and nothing cuts it off") {
    Meshes meshes;
    meshes.add("panorama", panorama());
    const auto scene = [&](std::string_view transform, std::string_view material) {
        Stage s;
        s.extractor = render::Extractor(&meshes);
        yard(s);
        s.add({{"MeshRenderer", R"({"mesh":"panorama","backdrop":true})"}, {"Transform", transform}, {"Material", material}});
        return s.extract();
    };
    const auto around = scene("{}", "{\"base_color\":[1,1,1]}");  // which is unlit without saying so
    CHECK(around->issues.empty());
    double worst = 0;
    for (const auto mode : {render::Mode::fast, render::Mode::radiance})
        for (int k = 0; k < 12; ++k) {
            const double yaw = 30 * k + 11, far = std::array{0.0, 5.0, 700.0}[static_cast<std::size_t>(k % 3)];
            render::RenderCamera camera = facing({static_cast<float>(far), 2.5f, static_cast<float>(-far)}, yaw, 20);
            camera.far_plane = 30;
            const auto image = shoot(around, camera, {Buffer::final}, [&](auto& q) { q.settings.mode = mode, q.frames = 4; }).images[0];
            worst = std::max(worst, farthest(image, kWidth / 2, kHeight / 2, 3, shown(kPanels[static_cast<std::size_t>(yaw / 45)])));
        }
    MESSAGE("farthest from the panel that is there: ", worst, " of 255");
    CHECK(worst <= 1);
    const render::RenderCamera camera = facing({0, 2, 4}, 100, 5);
    const auto picture = [&](const auto& s) { return shoot(s, camera, {Buffer::final}).images[0]; };
    const auto one = picture(around);
    CHECK(one.bytes == picture(scene(R"({"position":[30,-20,7],"scale":[50,50,50]})", kWhite)).bytes);
    CHECK(farthest(picture(scene(R"({"rotation":{"deg":[0,-90,0]}})", kWhite)), kWidth / 2, kHeight / 2, 3, shown(kPanels[0])) <= 1);  // turned to the right by two panels
    CHECK(farthest(one, kWidth / 2, kHeight / 2, 3, shown(kPanels[2])) <= 1);
    // Of two the smaller lies before the larger, whichever came first.
    for (const bool larger_first : {false, true}) {
        Stage two;
        two.extractor = render::Extractor(&meshes);
        for (const bool larger : {larger_first, !larger_first})
            two.add({{"MeshRenderer", R"({"mesh":"panorama","backdrop":true})"}, {"Transform", larger ? R"({"scale":[9,9,9]})" : R"({"scale":[2,2,2]})"}, {"Material", larger ? R"({"base_color":[0,0,0]})" : kWhite}});
        CHECK(farthest(picture(two.extract()), kWidth / 2, kHeight / 2, 3, shown(kPanels[2])) <= 1);
    }
    save(one, "unlit_backdrop");
}

TEST_CASE("automatic exposure goes by the sky that a backdrop hides: the same without one, before a black one and before a white one") {
    Meshes meshes;
    meshes.add("panorama", panorama());
    constexpr std::string_view kBlack = R"({"base_color":[0,0,0]})", kHalf = R"({"base_color":[1,1,1],"alpha_mode":"blend","opacity":0.5})", kDay = R"({"rotation":{"deg":[-42,28,0]}})", kDusk = R"({"rotation":{"deg":[-3,150,0]}})";
    const auto scene = [&](std::string_view light, std::string_view mesh, std::string_view material) {
        Stage s;
        s.extractor = render::Extractor(&meshes);
        const auto put = [&](std::string_view transform, std::string_view look) { s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", transform}, {"Material", look}}); };
        put(R"({"position":[0,-0.5,0],"scale":[8,1,8]})", R"({"base_color":[0.12,0.16,0.08],"roughness":0.9})");
        put(R"({"position":[0,0.75,-2],"scale":[4,1.5,0.2]})", R"({"base_color":[0.3,0.25,0.2],"roughness":0.9})");
        if (light.empty()) s.add({{"PointLight", R"({"lumens":800,"range":12})"}, {"Transform", R"({"position":[1,2,1]})"}});
        else s.add({{"DirectionalLight", R"({"lux":60000})"}, {"Transform", light}});
        if (!mesh.empty()) s.add({{"MeshRenderer", std::format(R"({{"mesh":"{}","backdrop":true}})", mesh)}, {"Material", material}});
        return s.extract();
    };
    const auto live = [&](const auto& shown, const render::RenderCamera& camera, float scale) {
        float ev = 0;
        for (int i = 0; i < 24; ++i) {
            render::LiveRequest q{.scene = shown, .camera = camera, .width = kWidth, .height = kHeight, .cut = i == 0};
            q.settings.resolution_scale = scale;
            ev = ok(renderer().live(q)).ev100;
        }
        ok(renderer().finish_live());
        return ev;
    };
    // At the level of the ground, with the sky above it; and from above, as one looks at a board, with what lies below the horizon all around.
    const std::array cameras{look({1.6f, 1.7f, 6.6f}, {-0.1f, 1.9f, -0.4f}, 45), look({7, 8, 10}, {0, 0, 0}, 45)};
    for (const std::string_view light : {kDay, kDusk, std::string_view{}})
        for (std::size_t c = 0; c < cameras.size(); ++c) {
            const std::string name = std::string(light == kDay ? "day" : light == kDusk ? "dusk" : "no sky") + (c == 0 ? ", from the ground" : ", from above");
            CAPTURE(name);
            const auto ev = [&](std::string_view mesh, std::string_view material, render::Mode mode = render::Mode::fast) {
                return shoot(scene(light, mesh, material), cameras[c], {Buffer::final}, [&](auto& q) { q.ev100.reset(), q.settings.mode = mode; }).ev100;
            };
            const float without = ev("", ""), black = ev("asset:sphere", kBlack), white = ev("asset:sphere", kWhite), part = ev("panorama", kWhite), half = ev("asset:sphere", kHalf);
            MESSAGE(name, ": EV ", without, " without, ", black, " before a black one, ", white, " white, ", part, " one that covers a part, ", half, " one that lets half through");
            for (const float with : {black, white, part, half}) CHECK(std::fabs(with - without) <= 0.02f);
            // What stands in front looks the same as well: bloom and local exposure count that sky too.
            const auto picture = [&](std::string_view mesh, std::string_view material) { return shoot(scene(light, mesh, material), cameras[c], {Buffer::final, Buffer::depth}, [&](auto& q) { q.ev100.reset(); }); };
            const auto alone = picture("", ""), before_black = picture("asset:sphere", kBlack), before_white = picture("asset:sphere", kWhite);
            double off_black = 0, off_white = 0;
            for (std::uint32_t y = 4; y + 4 < kHeight; ++y)
                for (std::uint32_t x = 4; x + 4 < kWidth; ++x) {
                    bool inside = true;
                    for (std::uint32_t v = y - 3; v <= y + 3; ++v)
                        for (std::uint32_t u = x - 3; u <= x + 3; ++u) inside &= alone.images[1].values[std::size_t{v} * kWidth + u] > 0 && alone.images[1].values[std::size_t{v} * kWidth + u] < 1000;
                    if (!inside) continue;
                    off_black = std::max(off_black, farthest(before_black.images[0], x, y, 0, average(alone.images[0], x, y, 0)));
                    off_white = std::max(off_white, farthest(before_white.images[0], x, y, 0, average(alone.images[0], x, y, 0)));
                }
            MESSAGE(name, ": the picture of what stands before a backdrop is off by at most ", off_black, " of 255 before a black one, ", off_white, " before a white one");
            CHECK(off_black <= 2);
            CHECK(off_white == off_black);
            if (c == 1 && !light.empty()) {
                const float r = ev("", "", render::Mode::radiance), r_with = ev("asset:sphere", kBlack, render::Mode::radiance);
                CHECK(std::fabs(r_with - r) <= 0.02f);
                for (const float scale : {1.0f, 0.5f}) {
                    const float l = live(scene(light, "", ""), cameras[c], scale), l_black = live(scene(light, "asset:sphere", kBlack), cameras[c], scale), l_white = live(scene(light, "asset:sphere", kWhite), cameras[c], scale);
                    MESSAGE(name, ", live at scale ", scale, ": EV ", l, " without, ", l_black, " black, ", l_white, " white");
                    CHECK(std::fabs(l_black - l) <= 0.02f);
                    CHECK(std::fabs(l_white - l) <= 0.02f);
                }
            }
        }
}

TEST_CASE("a backdrop changes no light: the board before it is the same, also in a mirror, in either mode") {
    Meshes meshes;
    meshes.add("panorama", panorama());
    const auto scene = [&](std::string_view renderer) {
        Stage s;
        s.extractor = render::Extractor(&meshes);
        yard(s);
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-0.6,0.8,0.5],"scale":[0.8,0.8,0.05],"rotation":{"deg":[20,0,0]}})"}, {"Material", R"({"base_color":[0.95,0.95,0.95],"metallic":1,"roughness":0.05})"}});
        if (!renderer.empty()) s.add({{"MeshRenderer", renderer}, {"Transform", R"({"scale":[20,20,20]})"}, {"Material", kWhite}});
        return s.extract();
    };
    const auto none = scene(""), behind = scene(R"({"mesh":"panorama","backdrop":true})"), ordinary = scene(R"({"mesh":"panorama"})");
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        CAPTURE(static_cast<int>(mode));
        const auto picture = [&](const auto& s) { return shoot(s, kYard, {Buffer::hdr, Buffer::depth, Buffer::final}, [&](auto& q) { q.settings.mode = mode, q.frames = 64; }); };
        const auto without = picture(none), with = picture(behind), other = picture(ordinary);
        // Means of blocks of 8 x 8 pixels that show things in the scene and nothing else.
        const auto apart = [&](const render::RenderResult& r) {
            double worst = 0;
            int n = 0;
            for (std::uint32_t y = 0; y + 8 <= kHeight; y += 8)
                for (std::uint32_t x = 0; x + 8 <= kWidth; x += 8) {
                    bool sky = false;
                    double a = 0, b = 0;
                    for (std::uint32_t v = y; v < y + 8; ++v)
                        for (std::uint32_t u = x; u < x + 8; ++u) {
                            sky |= without.images[1].values[std::size_t{v} * kWidth + u] == 0;
                            a += static_cast<double>(pixel(without.images[0], u, v).y), b += static_cast<double>(pixel(r.images[0], u, v).y);
                        }
                    if (sky) continue;
                    ++n;
                    worst = std::max(worst, std::fabs(b - a) / a);
                }
            CHECK(n > 400);
            return worst;
        };
        const double same = apart(with), changed = apart(other);
        MESSAGE("mode ", static_cast<int>(mode), ": worst block with a backdrop off by ", same, ", with the same mesh as an ordinary one ", changed);
        CHECK(same < 0.03);
        CHECK(changed > 0.1);
        CHECK(farthest(with.images[2], kWidth - 4, 3, 2, average(without.images[2], kWidth - 4, 3, 2)) > 20);  // it is there
        save(with.images[2], std::format("unlit_backdrop_board_{}", static_cast<int>(mode)));
    }
}

TEST_CASE("a backdrop moves in the picture as the sky does, and is sharp while the camera turns") {
    Meshes meshes;
    meshes.add("panorama", panorama());
    const auto scene = [&](bool backdrop) {
        Stage s;
        s.extractor = render::Extractor(&meshes);
        yard(s);
        if (backdrop) s.add({{"MeshRenderer", R"({"mesh":"panorama","backdrop":true})"}, {"Material", kWhite}});
        return s.extract();
    };
    const auto none = scene(false), with = scene(true);
    render::RenderCamera camera = facing({0, 2, 4}, 0, 8);
    camera.previous_transform = facing({0.4f, 1.9f, 4.3f}, -2.5, 7).transform;
    const auto a = shoot(none, camera, {Buffer::motion, Buffer::depth}, [](auto& q) { q.frames = 2; }), b = shoot(with, camera, {Buffer::motion}, [](auto& q) { q.frames = 2; });
    double off = 0, most = 0;
    int n = 0;
    for (std::uint32_t y = 0; y < kHeight; ++y)
        for (std::uint32_t x = 0; x < kWidth; ++x) {
            if (a.images[1].values[std::size_t{y} * kWidth + x] != 0) continue;
            const Vec3 p = pixel(a.images[0], x, y), q = pixel(b.images[0], x, y);
            off = std::max(off, static_cast<double>(std::hypot(p.x - q.x, p.y - q.y)));
            most = std::max(most, static_cast<double>(std::hypot(p.x, p.y)));
            ++n;
        }
    MESSAGE("motion of the backdrop is off by at most ", off, " pixels of ", most, ", in ", n, " pixels");
    CHECK(n > 10000);
    CHECK(most > 5);
    CHECK(off < 0.05);

    for (const auto mode : {render::Mode::fast, render::Mode::radiance})
        for (const float scale : {1.0f, 0.5f}) {
            const auto camera_at = [](int i) { return facing({0.05f * static_cast<float>(i), 2, 4}, 9.0 * i, 14); };  // once around in 40 pictures
            constexpr int kPictures = 41;
            const auto live = filmed(kPictures, kWidth, kHeight, [&](int i, render::LiveRequest& q) { q.scene = with, q.camera = camera_at(i), q.settings.mode = mode, q.settings.resolution_scale = scale; });
            const auto ideal = shoot(with, camera_at(kPictures - 1), {Buffer::final}, [&](auto& q) { q.frames = 64, q.settings.mode = mode; }).images[0];
            // The upper half shows panels alone. Away from where two meet every pixel has its panel's colour.
            int wrong = 0;
            for (std::uint32_t y = 0; y < kHeight / 2; ++y)
                for (std::uint32_t x = 3; x + 3 < kWidth; ++x) {
                    const Color c = average(ideal, x, y, 0);
                    if (farthest(ideal, x, y < 3 ? 3 : y, 3, c) <= 2 && farthest(live, x, y, 0, c) > 3) ++wrong;
                }
            MESSAGE("mode ", static_cast<int>(mode), ", scale ", scale, ": ", wrong, " pixels away from borders have another colour while the camera turns by 9 degrees a picture");
            CHECK(wrong == 0);
        }
}

TEST_CASE("a backdrop of several ridges in one mesh: the later ones of the mesh lie before the earlier, with soft upper edges") {
    constexpr std::array<Color, 3> kRidges{{{0.55, 0.65, 0.8}, {0.3, 0.42, 0.55}, {0.08, 0.16, 0.14}}};  // from far to near
    constexpr std::array<float, 3> kHigh{0.5f, 0.32f, 0.15f}, kFar{3, 2, 1};
    const auto ridges = [&](bool far_first) {
        render::MeshData out;
        for (std::size_t k = 0; k < 3; ++k) {
            const std::size_t i = far_first ? k : 2 - k;
            const auto first = static_cast<std::uint32_t>(out.positions.size());
            for (int j = 0; j <= 24; ++j) {
                const float a = (static_cast<float>(j) * 5 - 60) * std::numbers::pi_v<float> / 180;
                for (const auto& [y, alpha] : {std::pair{-0.2f, 1.0f}, std::pair{kHigh[i], 1.0f}, std::pair{kHigh[i] + 0.04f, 0.0f}}) {
                    out.positions.push_back({kFar[i] * std::sin(a), kFar[i] * y, -kFar[i] * std::cos(a)});
                    out.colors.push_back({static_cast<float>(kRidges[i][0]), static_cast<float>(kRidges[i][1]), static_cast<float>(kRidges[i][2]), alpha});
                }
            }
            for (std::uint32_t j = 0; j < 24; ++j)
                for (std::uint32_t row = 0; row < 2; ++row) {
                    const std::uint32_t n = first + 3 * j + row;
                    out.indices.insert(out.indices.end(), {n, n + 1, n + 3, n + 3, n + 1, n + 4});
                }
        }
        return out;
    };
    const auto picture = [&](bool far_first, bool there = true) {
        Meshes meshes;
        meshes.add("ridges", ridges(far_first));
        Stage s;
        s.extractor = render::Extractor(&meshes);
        sun(s);
        if (there) s.add({{"MeshRenderer", R"({"mesh":"ridges","backdrop":true})"}, {"Material", R"({"base_color":[1,1,1],"alpha_mode":"blend"})"}});
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        return shoot(scene, look({0, 1, 0}, {0, 1.2f, -1}, 50), {Buffer::final}, [](auto& q) { q.frames = 64; }).images[0];
    };
    const auto image = picture(true), sky = picture(true, false), turned = picture(false);
    // The row in the middle column that sees a height at 1 m: the camera looks up by atan 0.2.
    const auto row = [](double high) { return static_cast<std::uint32_t>(kHeight / 2 - std::tan(std::atan(high) - std::atan(0.2)) * kHeight / 2 / std::tan(25 * std::numbers::pi / 180)); };
    CHECK(farthest(image, kWidth / 2, row(0.05), 2, shown(kRidges[2])) <= 1);
    CHECK(farthest(image, kWidth / 2, row(0.25), 2, shown(kRidges[1])) <= 1);
    CHECK(farthest(image, kWidth / 2, row(0.43), 2, shown(kRidges[0])) <= 1);
    CHECK(farthest(image, kWidth / 2, row(0.6), 2, average(sky, kWidth / 2, row(0.6), 2)) <= 3);
    CHECK(farthest(turned, kWidth / 2, row(0.05), 2, shown(kRidges[0])) <= 1);  // so the order counts
    // In the soft edge of the nearest: a mixture of it and the one behind, and never anything darker or brighter than both.
    int between = 0;
    for (std::uint32_t y = row(0.22); y < row(0.12); ++y) {
        const double v = byte(image, kWidth / 2, y, 1), low = srgb(kRidges[2][1]), high = srgb(kRidges[1][1]);
        CHECK(v >= low - 1.5);
        CHECK(v <= high + 1.5);
        between += v > low + 5 && v < high - 5 ? 1 : 0;
    }
    CHECK(between >= 5);
    save(image, "unlit_ridges");
}

TEST_CASE("nothing dark lies around a thin post before a bright backdrop, at rest and in motion, also upscaled") {
    Meshes meshes;
    render::MeshData plain = panorama();
    plain.colors.clear();
    meshes.add("plain", std::move(plain));
    Stage s;
    s.extractor = render::Extractor(&meshes);
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,2,0],"scale":[0.05,4,0.05],"rotation":{"deg":[0,0,4]}})"}, {"Material", R"({"base_color":[0,0,0],"roughness":1,"emissive_nits":12000})"}});  // as bright on all sides
    s.add({{"MeshRenderer", R"({"mesh":"plain","backdrop":true})"}, {"Material", R"({"base_color":[0.54,0.54,0.54]})"}});
    const auto scene = s.extract();
    const auto camera_at = [](float z) { return look({4, 2, z}, {0, 2.4f, z * 0.6f}, 38); };
    const Color behind = shown({0.54, 0.54, 0.54});
    for (const float scale : {1.0f, 0.5f})
        for (const bool moves : {false, true}) {
            const auto image = filmed(48, kWidth, kHeight, [&](int i, render::LiveRequest& q) { q.scene = scene, q.ev100 = 14, q.camera = camera_at(moves ? 0.01f * static_cast<float>(i) - 0.45f : 0.2f), q.settings.resolution_scale = scale; });
            double darkest = 255, brightest = 0;
            for (std::uint32_t y = 40; y < 160; ++y)
                for (std::uint32_t x = 60; x < 260; ++x) {
                    const double v = byte(image, x, y, 1);
                    darkest = std::min(darkest, v), brightest = std::max(brightest, v);
                }
            MESSAGE("scale ", scale, std::string(moves ? ", in motion" : ", at rest"), ": backdrop ", behind[1], ", post ", brightest, ", darkest pixel ", darkest);
            CHECK(brightest > behind[1] + 15);  // the post is there, and brighter
            CHECK(darkest >= behind[1] - 2);
            save(image, std::format("unlit_post_{}_{}", moves ? "moving" : "rest", static_cast<int>(scale * 100)));
        }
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
