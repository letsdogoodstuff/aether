// Bloom: on pictures made here, and as part of a frame.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>

#include "gpu.h"
#include "lens.h"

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
    lens().spread(list, ok(device().texture_descriptor(texture)));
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
    // A dim wall with a bright field, shown without a curve so that light can be added up. Off must be exactly as before,
    // which "the shader shows what the CPU copy of the curve computes" checks.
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
        const auto r = draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = q.height = 512; q.ev100 = std::log2(5000 / 1.2f); q.settings.tone_curve = render::ToneCurve::linear; q.settings.bloom = bloom; });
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
