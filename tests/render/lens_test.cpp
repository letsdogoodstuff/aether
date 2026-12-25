// Bloom and local exposure: on pictures made here, and as parts of a frame.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <numbers>
#include <optional>

#include "aether/radiance/rt_scene.h"
#include "aether/shader/package.h"
#include "blocks.h"
#include "gpu.h"
#include "lens.h"
#include "metering.h"
#include "view.h"

using namespace test;

namespace {

struct Light {  // RGBA per pixel
    std::uint32_t width = 0, height = 0;
    std::vector<float> values;
    Light(std::uint32_t w, std::uint32_t h, float fill = 0) : width(w), height(h), values(std::size_t{w} * h * 4, fill) {}
    float& at(std::uint32_t x, std::uint32_t y, std::size_t channel = 0) { return values[(std::size_t{y} * width + x) * 4 + channel]; }
    double sum() const {
        double out = 0;
        for (std::size_t i = 0; i < values.size(); i += 4) out += static_cast<double>(values[i]);
        return out;
    }
};

float half(std::uint16_t v) {
    const int exponent = v >> 10 & 31, mantissa = v & 1023;
    const float size = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24)
                       : exponent == 31 ? (mantissa != 0 ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity())
                                        : std::ldexp(static_cast<float>(1024 + mantissa), exponent - 25);
    return (v & 0x8000) != 0 ? -size : size;
}

render::Lens& lens() {
    static render::Lens l = ok(render::Lens::create(device(), AETHER_SHADER_DIR));
    return l;
}

// The spread light, at half the size.
Light spread(const Light& picture) {
    ok(lens().resize(picture.width, picture.height));
    const auto texture = ok(device().create_texture({.format = rhi::Format::rgba32_float, .width = picture.width, .height = picture.height, .usage = rhi::TextureUsage::sampled, .label = "picture"}));
    auto list = ok(device().begin_commands(rhi::QueueType::graphics, "lens"));
    list.barrier(texture, rhi::Use::none, rhi::Use::copy_write);
    list.upload_texture(texture, 0, 0, std::as_bytes(std::span(picture.values)));
    list.barrier(texture, rhi::Use::copy_write, rhi::Use::compute_read);
    lens().begin(list, ok(device().texture_descriptor(texture)));
    lens().spread(list);
    const render::Lens::Layer& bloom = lens().bloom();
    Light out(bloom.size[0], bloom.size[1]);
    const std::uint32_t pitch = rhi::copy_row_pitch(rhi::Format::rgba16_float, out.width);
    const auto buffer = ok(device().create_buffer({.size = std::uint64_t{pitch} * out.height, .memory = rhi::MemoryType::readback, .label = "bloom"}));
    list.barrier(bloom.texture, rhi::Use::compute_read, rhi::Use::copy_read);
    list.copy_texture_to_buffer(bloom.texture, 0, 0, buffer, 0);
    list.barrier(bloom.texture, rhi::Use::copy_read, rhi::Use::compute_read);
    ok(device().wait(ok(device().submit(std::move(list)))));
    const auto bytes = ok(device().map(buffer));
    std::vector<std::uint16_t> row(std::size_t{out.width} * 4);
    for (std::uint32_t y = 0; y < out.height; ++y) {
        std::memcpy(row.data(), bytes.data() + std::size_t{y} * pitch, row.size() * 2);
        for (std::size_t i = 0; i < row.size(); ++i) out.values[std::size_t{y} * out.width * 4 + i] = half(row[i]);
    }
    return out;
}
// Of the light that was there.
double kept(const Light& picture) {
    return spread(picture).sum() * 4 / picture.sum();  // a texel covers 2 x 2 pixels
}

double linear(std::uint8_t code) {
    const double v = code / 255.0;
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

}  // namespace

TEST_CASE("bloom neither adds nor loses light") {
    // At any place, as the levels see it at different phases, and in sizes that do not halve evenly.
    for (const auto& [w, h] : {std::pair(1920u, 1080u), std::pair(1280u, 720u), std::pair(641u, 359u), std::pair(257u, 255u)}) {
        double least = 2, most = 0;
        for (std::uint32_t i = 0; i < 8; ++i) {
            Light picture(w, h);
            picture.at(w / 2 + i * 5, h / 2 + i * 3) = 1000;
            const double k = kept(picture);
            least = std::min(least, k);
            most = std::max(most, k);
        }
        MESSAGE(w, "x", h, ": one pixel of 1000 keeps ", least, " to ", most, " of its light");
        // The default setting spreads 1/20 of it, so the picture keeps 99.9 %.
        CHECK(least > 0.98);
        CHECK(most < 1.02);
    }
    const Light even = spread(Light(640, 360, 0.7f));
    const auto [low, high] = std::ranges::minmax(even.values);
    CHECK(std::fabs(low - 0.7f) < 0.002f);  // alpha is 1
    CHECK(high <= 1);
}

TEST_CASE("bloom is wide and smooth, and does not shimmer when a bright pixel moves") {
    constexpr std::uint32_t kW = 960, kH = 540;
    Light one(kW, kH);
    one.at(kW / 2, kH / 2) = 1000;
    Light glow = spread(one);
    // Rings around it, each twice as wide as the one inside.
    std::array<double, 8> light{}, count{};
    for (std::uint32_t y = 0; y < glow.height; ++y)
        for (std::uint32_t x = 0; x < glow.width; ++x) {
            const double r = std::hypot(2 * x + 1.0 - kW / 2 - 0.5, 2 * y + 1.0 - kH / 2 - 0.5);
            const auto ring = static_cast<std::size_t>(std::clamp(std::log2(std::max(r, 1.0)), 0.0, 7.0));
            light[ring] += static_cast<double>(glow.at(x, y)) * 4 / 1000;
            count[ring] += 4;
        }
    std::string text;
    for (std::size_t i = 0; i < light.size(); ++i) text += std::format(" {:.3f}", light[i]);
    MESSAGE("share of the light in rings from 1, 2, 4 ... pixels: ", text);
    for (std::size_t i = 1; i < light.size(); ++i) CHECK(light[i] / count[i] < light[i - 1] / count[i - 1]);  // ever darker outwards
    for (std::size_t i = 1; i < 6; ++i) CHECK(light[i] > 0.05);  // but every size counts

    // Seen from a place nearby, the glow changes little by little.
    double before = 0, largest = 0, jerk = 0, step_before = 0;
    for (std::uint32_t i = 0; i < 24; ++i) {
        Light picture(kW, kH);
        picture.at(kW / 2 + i, kH / 2) = 1000;
        Light now = spread(picture);
        const double seen = static_cast<double>(now.at(kW / 4 + 6, kH / 4 + 8));
        if (i > 0) largest = std::max(largest, std::fabs(seen / before - 1));
        if (i > 1) jerk = std::max(jerk, std::fabs(seen / before - 1 - step_before));
        step_before = i > 0 ? seen / before - 1 : 0;
        before = seen;
    }
    MESSAGE("16 pixels below its path the glow changes by at most ", largest * 100, " % per pixel, and that by ", jerk * 100, " %");
    CHECK(largest < 0.12);
    CHECK(jerk < 0.08);
}

TEST_CASE("broken and extreme pixels do not spread through bloom") {
    Light picture(640, 360, 0.5f);
    picture.at(100, 100) = std::numeric_limits<float>::infinity();
    picture.at(400, 100) = std::numeric_limits<float>::quiet_NaN();
    picture.at(300, 300) = -1000;
    picture.at(500, 300) = std::numeric_limits<float>::max();
    Light glow = spread(picture);
    CHECK(std::ranges::all_of(glow.values, [](float v) { return std::isfinite(v) && v >= 0; }));
    CHECK(glow.at(200, 50) < 1.5f);  // where the NaN was
}

TEST_CASE("a picture with bloom is as bright as without, and the setting decides how much spreads") {
    // A dim wall with a bright field, shown without a curve so that light can be added up.
    Stage s;
    const auto wall = [&](double size, double z, double nits) {
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[0,0,{1}],"scale":[{0},{0},0.1]}})", size, z)},
               {"Material", std::format(R"({{"base_color":[0,0,0],"emissive_nits":{}}})", nits)}});
    };
    wall(100, 0, 1000);
    wall(2, 1, 4500);
    render::RenderCamera camera = look({0, 0, 5}, {0, 0, 0});
    camera.orthographic = true;
    camera.ortho_height = 32;
    const auto scene = s.extract();
    const auto shown = [&](float bloom) {
        const auto r = draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = q.height = 512; q.ev100 = std::log2(5000 / 1.2f); q.settings.tone_curve = render::ToneCurve::linear; q.settings.vignette = 0; q.settings.bloom = bloom; q.settings.local_exposure = 0; });
        double all = 0, field = 0;
        for (std::size_t y = 0; y < 512; ++y)
            for (std::size_t x = 0; x < 512; ++x) {
                const double v = linear(r.images[0].bytes[(y * 512 + x) * 4]) - 0.2;
                all += v;
                if (x >= 240 && x < 272 && y >= 240 && y < 272) field += v;
            }
        return std::pair(all, field);
    };
    const auto off = shown(0), usual = shown(0.05f), strong = shown(1);
    MESSAGE("light above the wall's, in all and within the field: off ", off.first, " ", off.second, ", usual ", usual.first, " ", usual.second, ", all spread ", strong.first, " ", strong.second);
    CHECK(relative(usual.first, off.first) < 0.01);
    CHECK(relative(strong.first, off.first) < 0.03);
    CHECK(usual.second < off.second);
    CHECK(usual.second > 0.94 * off.second);
    CHECK(strong.second < 0.8 * off.second);
}

namespace {
// A dim half and a bright half with fine stripes on both, seen at an exposure between them. In stops from middle grey.
struct Halves {
    std::array<std::array<double, 512>, 2> light{};  // of darker and brighter stripes, by column
    double middle(std::size_t from, std::size_t to) const {
        double sum = 0;
        for (std::size_t x = from; x < to; ++x) sum += (light[0][x] + light[1][x]) / 2 / static_cast<double>(to - from);
        return sum;
    }
    double stripes(std::size_t from, std::size_t to) const {
        double sum = 0;
        for (std::size_t x = from; x < to; ++x) sum += (light[1][x] - light[0][x]) / static_cast<double>(to - from);
        return sum;
    }
};
Halves halves(float local, double left = 100, double right = 1600, float compensation = 0, float blur = 0, float width = 0) {
    Stage s;
    const auto panel = [&](double x, double y, double w, double h, double z, double nits) {
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},{},{}],"scale":[{},{},0.01]}})", x, y, z, w, h)},
               {"Material", std::format(R"({{"base_color":[0,0,0],"emissive_nits":{}}})", nits)}});
    };
    panel(-16, 0, 32, 64, 0, left);
    panel(16, 0, 32, 64, 0, right);
    for (int i = -16; i < 16; ++i) {  // 16 of 512 pixels each
        panel(-16, 2 * i + 0.5, 32, 1, 0.1, left * 1.4142);
        panel(16, 2 * i + 0.5, 32, 1, 0.1, right * 1.4142);
    }
    render::RenderCamera camera = look({0, 0, 5}, {0, 0, 0});
    camera.orthographic = true;
    camera.ortho_height = 32;
    // The mean of both, in stops, is shown as middle grey.
    const double grey = std::sqrt(left * right) * std::pow(2, 0.25);
    const auto r = draw(s.extract(), camera, {Buffer::final}, [&](auto& q) {
        q.width = q.height = 512;
        q.ev100 = static_cast<float>(std::log2(grey / 0.18 / 1.2)) ;
        q.settings.tone_curve = render::ToneCurve::linear;
        q.settings.bloom = 0;
        q.settings.local_exposure = local;
        q.settings.local_exposure_blur = blur;
        q.settings.local_exposure_blur_width = width;
        q.settings.vignette = 0;
        q.settings.exposure_compensation = compensation;
    });
    Halves out;
    for (std::size_t x = 0; x < 512; ++x) {
        std::array<double, 2> sum{};
        std::array<int, 2> rows{};
        for (std::size_t y = 128; y < 384; ++y) {
            if (y % 16 < 4 || y % 16 >= 12) continue;  // away from the stripes' borders
            const std::size_t brighter = (y / 16) % 2;
            sum[brighter] += linear(r.images[0].bytes[(y * 512 + x) * 4 + 1]);
            ++rows[brighter];
        }
        const double a = sum[0] / rows[0], b = sum[1] / rows[1];
        out.light[0][x] = std::log2(std::max(std::min(a, b), 1e-5) / 0.18);
        out.light[1][x] = std::log2(std::max(std::max(a, b), 1e-5) / 0.18);
    }
    return out;
}
}  // namespace

TEST_CASE("local exposure brings dark and bright areas together and keeps the detail within them") {
    const Halves off = halves(0), usual = halves(0.2f), strong = halves(0.5f);
    const auto apart = [](const Halves& h) { return h.middle(400, 500) - h.middle(12, 112); };
    MESSAGE("stops between the halves: ", apart(off), ", ", apart(usual), " at 0.2, ", apart(strong), " at 0.5; stripes ", off.stripes(12, 112), ", ", usual.stripes(12, 112), ", ", strong.stripes(12, 112));
    CHECK(std::fabs(apart(off) - 4) < 0.1);
    CHECK(std::fabs(apart(usual) - 3.2) < 0.15);
    CHECK(std::fabs(apart(strong) - 2) < 0.25);
    CHECK(std::fabs(usual.stripes(12, 112) / off.stripes(12, 112) - 1) < 0.06);
    CHECK(std::fabs(usual.stripes(400, 500) / off.stripes(400, 500) - 1) < 0.06);
    // No halo: along each half, up to three pixels from the border, the light stays as it is far away.
    double halo = 0;
    for (std::size_t x = 12; x < 500; ++x) {
        if (x > 252 && x < 260) continue;
        const double far = x < 256 ? usual.middle(12, 60) : usual.middle(452, 500);
        halo = std::max(halo, std::fabs(usual.middle(x, x + 1) - far));
    }
    MESSAGE("largest halo at 0.2: ", halo, " stops");
    CHECK(halo < 0.12);
}

TEST_CASE("the blurred share of local exposure is a Gaussian of the width that was asked for") {
    // Across the border between two halves 4 stops apart, a Gaussian of standard deviation w is their error function. Local exposure takes back 0.2 of it.
    constexpr double w = 0.05;
    const Halves off = halves(0), usual = halves(0.2f), all = halves(0.2f, 100, 1600, 0, 1, static_cast<float>(w)), half = halves(0.2f, 100, 1600, 0, 0.5f, static_cast<float>(w)), no_width = halves(0.2f, 100, 1600, 0, 1, 0);
    double most = 0, between = 0, same = 0;
    for (std::size_t x = 12; x < 500; ++x) {
        const double taken = off.middle(x, x + 1) - all.middle(x, x + 1), from_border = (static_cast<double>(x) + 0.5 - 256) / 512;
        most = std::max(most, std::fabs(taken - 0.2 * 2 * std::erf(from_border / (w * std::numbers::sqrt2))));
        between = std::max(between, std::fabs(half.middle(x, x + 1) - (usual.middle(x, x + 1) + all.middle(x, x + 1)) / 2));
        same = std::max(same, std::fabs(no_width.middle(x, x + 1) - usual.middle(x, x + 1)));
    }
    MESSAGE("off by at most ", most, " stops; half of it lies between by ", between);
    CHECK(most < 0.04);
    CHECK(between < 0.03);
    CHECK(same == 0);
}

TEST_CASE("local exposure leaves an even picture of middle grey alone, and follows the compensation") {
    const Halves off = halves(0, 400, 400), usual = halves(0.2f, 400, 400);
    CHECK(std::fabs(usual.middle(12, 500) - off.middle(12, 500)) < 0.02);
    const Halves darker = halves(0, 400, 400, -1), both = halves(0.2f, 400, 400, -1);
    CHECK(std::fabs(darker.middle(12, 500) - off.middle(12, 500) + 1) < 0.05);
    CHECK(std::fabs(both.middle(12, 500) - darker.middle(12, 500)) < 0.03);
}

namespace {
// The picture that plain_display.slang makes of this light, as RGBA.
std::vector<std::uint8_t> by_plain_shader(const char* entry, const Light& light, float bloom, float local, float vignette) {
    const std::uint32_t width = light.width, height = light.height;
    static const auto program = ok(shader::load_package(std::filesystem::path(AETHER_TEST_SHADER_DIR) / "plain_display.shader"));
    ok(render::blocks::check<render::blocks::Display>(program));
    const auto pipeline = ok(device().create_compute_pipeline(program, {.entry = entry, .label = entry}));
    const auto sampler = ok(device().create_sampler({.mip = rhi::Filter::nearest, .address = rhi::AddressMode::clamp, .label = "plain"}));
    const auto source = ok(device().create_texture({.format = rhi::Format::rgba32_float, .width = width, .height = height, .usage = rhi::TextureUsage::sampled, .label = "light"}));
    const auto target = ok(device().create_texture({.format = rhi::Format::rgba8_unorm, .width = width, .height = height, .usage = rhi::TextureUsage::storage, .label = "shown"}));
    const auto read = ok(device().texture_descriptor(source));
    const std::uint32_t pitch = rhi::copy_row_pitch(rhi::Format::rgba8_unorm, width);
    const auto buffer = ok(device().create_buffer({.size = std::uint64_t{pitch} * height, .memory = rhi::MemoryType::readback, .label = "shown"}));
    ok(lens().resize(width, height));
    auto list = ok(device().begin_commands(rhi::QueueType::graphics, "plain"));
    list.barrier(source, rhi::Use::none, rhi::Use::copy_write);
    list.upload_texture(source, 0, 0, std::as_bytes(std::span(light.values)));
    list.barrier(source, rhi::Use::copy_write, rhi::Use::compute_read);
    lens().begin(list, read);
    lens().look_around(list);
    lens().spread(list);
    const render::Lens::Layer& glow = lens().bloom();
    list.barrier(target, rhi::Use::none, rhi::Use::compute_write);
    list.bind_pipeline(pipeline);
    list.bind_block(0, render::blocks::Display{.size = {width, height}, .curve = 1, .bloom = lens().bloom_share(bloom), .local = local,
                                               .spread_texel = {1 / static_cast<float>(glow.size[0]), 1 / static_cast<float>(glow.size[1])}, .cells_per_pixel = lens().cells_per_pixel(), .vignette = vignette,
                                               .source = read, .albedo = read, .depth = read, .emissive = read, .target = ok(device().storage_descriptor(target)), .spread = glow.read,
                                               .surroundings = lens().surroundings().read, .clamped = ok(device().sampler_descriptor(sampler))});
    list.dispatch((width + 7) / 8, (height + 7) / 8);
    list.barrier(target, rhi::Use::compute_write, rhi::Use::copy_read);
    list.copy_texture_to_buffer(target, 0, 0, buffer, 0);
    ok(device().wait(ok(device().submit(std::move(list)))));
    const auto bytes = ok(device().map(buffer));
    std::vector<std::uint8_t> out(std::size_t{width} * height * 4);
    for (std::size_t y = 0; y < height; ++y) std::memcpy(out.data() + y * width * 4, bytes.data() + y * pitch, std::size_t{width} * 4);
    return out;
}
}  // namespace

TEST_CASE("an effect that is off leaves the picture byte for byte as if it did not exist") {
    // Dim enough for an exposure of exactly one half, so that the light that is read back is what the shader saw.
    float ev100 = std::log2(2 / 1.2f);
    for (int i = 0; i < 8 && render::exposure_scale(ev100) != 0.5f; ++i) ev100 = std::nextafter(ev100, render::exposure_scale(ev100) > 0.5f ? 10.0f : 0.0f);
    REQUIRE(render::exposure_scale(ev100) == 0.5f);
    Stage s;
    s.add({{"DirectionalLight", R"({"lux":12})"}, {"Transform", R"({"rotation":{"deg":[-40,35,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":0.9})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[0,1,0],"scale":[2,2,2]})"}, {"Material", R"({"base_color":[0.8,0.1,0.05],"roughness":0.2})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-2.4,1,0.5],"scale":[1,2,1]})"}, {"Material", R"({"base_color":[0,0,0],"emissive_nits":400})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[2.4,1,0.5],"scale":[1,2,1]})"}, {"Material", R"({"base_color":[0.02,0.02,0.03]})"}});
    const auto scene = s.extract();
    struct Case { const char* entry; float bloom, local, vignette; };
    std::vector<std::vector<std::uint8_t>> pictures;
    for (const Case& c : {Case{"plain", 0, 0, 0}, Case{"only_bloom", 0.05f, 0, 0}, Case{"only_local_exposure", 0, 0.2f, 0}, Case{"only_vignette", 0, 0, 0.4f}}) {
        CAPTURE(c.entry);
        const auto r = draw(scene, look({3, 2.4f, 7}, {0, 0.9f, 0}), {Buffer::final, Buffer::hdr}, [&](auto& q) {
            q.width = 641;
            q.height = 360;
            q.ev100 = ev100;
            q.settings.mode = render::Mode::fast;
            q.settings.bloom = c.bloom;
            q.settings.local_exposure = c.local;
            q.settings.local_exposure_blur = 0;  // the plain shader has no blurred share: without one the picture must be as before there was any
            q.settings.vignette = c.vignette;
        });
        Light light(641, 360, 1);
        for (std::size_t i = 0; i < light.values.size() / 4; ++i)
            for (std::size_t k = 0; k < 3; ++k) light.values[i * 4 + k] = r.images[1].values[i * 3 + k] / 2;
        const auto plain = by_plain_shader(c.entry, light, c.bloom, c.local, c.vignette);
        REQUIRE(plain.size() == r.images[0].bytes.size());
        std::size_t different = 0;
        for (std::size_t i = 0; i < plain.size(); ++i) different += plain[i] != r.images[0].bytes[i] ? 1 : 0;
        CHECK(different == 0);
        // Nor does it cost anything.
        const auto ran = [&](std::string_view name) { return std::ranges::any_of(r.passes, [&](const auto& p) { return p.name == name; }); };
        CHECK(ran("tone map"));
        CHECK(ran("bloom") == (c.bloom > 0));
        CHECK(ran("local exposure") == (c.local > 0));
        CHECK(ran("half size") == (c.bloom > 0 || c.local > 0));
        pictures.push_back(r.images[0].bytes);
    }
    // All show in this picture, so the comparison means something.
    for (std::size_t i = 1; i < pictures.size(); ++i) CHECK(pictures[0] != pictures[i]);
}

TEST_CASE("the vignette takes two fifths of the light in the corners and none in the centre") {
    Stage s;
    s.add({{"SkyLight", R"({"nits":100})"}});
    for (const auto& [width, height] : {std::pair{640u, 360u}, std::pair{360u, 360u}}) {
        const auto shown = [&](float vignette) {
            const auto r = draw(s.extract(), look({0, 0, 0}, {0, 0, -1}), {Buffer::final}, [&](auto& q) {
                q.width = width;
                q.height = height;
                q.ev100 = std::log2(200 / 1.2f);  // shows it at half of white
                q.settings.tone_curve = render::ToneCurve::linear;
                q.settings.bloom = q.settings.local_exposure = 0;
                q.settings.vignette = vignette;
            });
            const auto at = [&](std::size_t x, std::size_t y) { return linear(r.images[0].bytes[(y * width + x) * 4 + 1]); };
            return std::array{at(width / 2, height / 2), at(0, 0), at(width - 1, height - 1)};
        };
        const auto off = shown(0), usual = shown(render::Settings{}.vignette);
        MESSAGE(width, " x ", height, ": centre ", usual[0] / off[0], ", corners ", usual[1] / off[1], " ", usual[2] / off[2]);
        CHECK(std::fabs(usual[0] / off[0] - 1) < 0.015);
        for (const std::size_t corner : {1u, 2u}) CHECK(std::fabs(usual[corner] / off[corner] - 0.595) < 0.02);
    }
}

TEST_CASE("automatic exposure makes up for what the vignette takes, a set one stays") {
    Stage s;
    s.add({{"SkyLight", R"({"nits":100})"}});
    const auto shown = [&](float vignette, std::optional<float> ev100) {
        const auto r = draw(s.extract(), look({0, 0, 0}, {0, 0, -1}), {Buffer::final}, [&](auto& q) {
            q.width = 640;
            q.height = 360;
            q.ev100 = ev100;
            q.settings.tone_curve = render::ToneCurve::linear;
            q.settings.bloom = q.settings.local_exposure = 0;
            q.settings.vignette = vignette;
        });
        REQUIRE(r.measured_ev100.has_value());
        return std::array{r.ev100, *r.measured_ev100, static_cast<float>(linear(r.images[0].bytes[(180 * 640 + 320) * 4 + 1]))};
    };
    const float usual = render::Settings{}.vignette;
    const auto off = shown(0, {}), on = shown(usual, {}), set = shown(usual, 9.0f);
    MESSAGE("EV100 without ", off[0], ", with ", on[0], "; the middle is ", on[2] / off[2], " times as bright");
    CHECK(std::fabs(off[0] - on[0] - render::metering::kThroughLens * usual) < 0.01f);
    CHECK(std::fabs(on[1] - on[0]) < 0.01f);  // what it measures afterwards is what it chose
    CHECK(std::fabs(on[2] / off[2] - std::exp2(render::metering::kThroughLens * usual)) < 0.03f);
    CHECK(set[0] == 9.0f);
}
