#include "aether/render/image.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

#include "vec.h"
#include "view.h"

namespace aether::render {
namespace {

using Bytes = std::vector<std::uint8_t>;

void big_endian(std::string& out, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(v >> shift & 0xFF);
}
template <class T>
void little_endian(std::string& out, T v) {
    static_assert(std::endian::native == std::endian::little);
    std::array<char, sizeof(T)> bytes;
    std::memcpy(bytes.data(), &v, sizeof(T));
    out.append(bytes.data(), bytes.size());
}

std::string deflate_bytes(const Bytes& data, int level) {
    uLongf size = compressBound(static_cast<uLong>(data.size()));
    std::string out(size, '\0');
    compress2(reinterpret_cast<Bytef*>(out.data()), &size, data.data(), static_cast<uLong>(data.size()), level);
    out.resize(size);
    return out;
}

void png_chunk(std::string& out, std::string_view type, std::string_view data) {
    big_endian(out, static_cast<std::uint32_t>(data.size()));
    std::string body(type);
    body += data;
    out += body;
    big_endian(out, static_cast<std::uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(body.data()), static_cast<uInt>(body.size()))));
}

float to_srgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; }
float from_srgb(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
std::uint8_t to_byte(float v) { return static_cast<std::uint8_t>(std::lround(std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f) * 255)); }

// The same steps as shaders/display.slang, which explains them; tests/render/tone_test.cpp compares the two.
Vec3 filmic(Vec3 c) {
    constexpr Vec3 kBrightness{0.272229f, 0.674082f, 0.053690f};
    constexpr float kA = 4.7112f, kB = 0.0619f, kD = 4.6229f, kE = 2.0537f, kStop = 2.9f, kMost = 1e6f;
    const auto lit = [](Vec3 v) { return Vec3{std::max(v.x, 0.0f), std::max(v.y, 0.0f), std::max(v.z, 0.0f)}; };
    c = {std::min(c.x, kMost), std::min(c.y, kMost), std::min(c.z, kMost)};
    c = {dot({0.613097f, 0.339523f, 0.047379f}, c), dot({0.070194f, 0.916354f, 0.013452f}, c), dot({0.020616f, 0.109570f, 0.869815f}, c)};
    const float high = std::max({c.x, c.y, c.z}), low = std::min({c.x, c.y, c.z}), y = std::max(dot(kBrightness, c), 0.0f), cube = y * y * y;
    const float share = (high - low) / std::max(high, 1e-9f) * (cube / (cube + 0.0145f));
    const Vec3 wide{dot({1.4442f, -0.3758f, -0.0684f}, c), dot({-0.0900f, 1.1009f, -0.0109f}, c), dot({-0.0252f, -0.0946f, 1.1198f}, c)};
    c = c + (wide - c) * share;
    c = lit({dot({0.963184f, 0, 0.036816f}, c), dot({0, 0.898476f, 0.101524f}, c), c.z});
    const Vec3 v{dot({0.695452f, 0.140679f, 0.163869f}, c), dot({0.044795f, 0.859671f, 0.095534f}, c), dot({-0.005526f, 0.004025f, 1.001501f}, c)};
    const float most = std::max({v.x, v.y, v.z}), saturation = std::max(most - std::max(std::min({v.x, v.y, v.z}), 1e-10f), 0.0f) / std::max(most, 0.01f);
    const float along = 2 * v.x - v.y - v.z, across = v.y - v.z;
    const float hue = std::acos(std::clamp(along / std::max(std::sqrt(along * along + 3 * across * across), 1e-9f), -1.0f, 1.0f)) * 1.697653f;
    const float rest = std::max(2 - hue, 0.0f), bump = hue < 1 ? 1 + hue * hue * (0.75f * hue - 1.5f) : rest * rest * rest / 4;
    c = lit(c + Vec3{1.451439f, -0.076554f, 0.008316f} * (bump * saturation * (0.03f - v.x) * 0.18f));
    const float grey = dot(kBrightness, c) * 0.04f;
    c = (c * 0.96f + Vec3{grey, grey, grey}) * kStop;
    const auto curve = [](float x) { return x * (kA * x + kB) / (x * (kD * x + kE) + 1); };
    c = {curve(c.x), curve(c.y), curve(c.z)};
    return {dot({1.665365f, -0.596422f, -0.068942f}, c), dot({-0.106713f, 1.228016f, -0.121303f}, c), dot({-0.004120f, -0.086308f, 1.090429f}, c)};
}

}  // namespace

Statistics statistics(const Image& image) {
    Statistics out;
    out.pixels = std::uint64_t{image.width} * image.height;
    const std::size_t n = image.channels;
    std::vector<double> sums(n);
    std::vector<std::uint64_t> counts(n);
    out.channels.assign(n, {.min = HUGE_VAL, .max = -HUGE_VAL, .mean = 0});
    const bool bytes = image.buffer == Buffer::final;
    for (std::size_t p = 0; p < out.pixels; ++p) {
        bool nan = false, infinite = false;
        for (std::size_t c = 0; c < n; ++c) {
            const double v = bytes ? image.bytes[p * n + c] / 255.0 : static_cast<double>(image.values[p * n + c]);
            nan = nan || std::isnan(v);
            infinite = infinite || std::isinf(v);
            if (!std::isfinite(v)) continue;
            out.channels[c].min = std::min(out.channels[c].min, v);
            out.channels[c].max = std::max(out.channels[c].max, v);
            sums[c] += v;
            ++counts[c];
        }
        out.nan_count += nan;
        out.infinite_count += infinite;
    }
    for (std::size_t c = 0; c < n; ++c) {
        if (counts[c] == 0) out.channels[c] = {};
        else out.channels[c].mean = sums[c] / static_cast<double>(counts[c]);
    }
    return out;
}

Bytes to_display(const Image& image, float ev100, ToneCurve curve) {
    if (image.buffer == Buffer::final) return image.bytes;
    const std::size_t pixels = std::size_t{image.width} * image.height, n = image.channels;
    Bytes out(pixels * 4, 255);
    float largest = 0;
    if (image.buffer == Buffer::depth || image.buffer == Buffer::motion)
        for (const float v : image.values)
            if (std::isfinite(v)) largest = std::max(largest, std::fabs(v));
    largest = std::max(largest, 1e-6f);
    const float exposure = exposure_scale(ev100);
    for (std::size_t p = 0; p < pixels; ++p) {
        const float* v = image.values.data() + p * n;
        Vec3 c;
        switch (image.buffer) {
            case Buffer::hdr: case Buffer::direct: case Buffer::indirect: case Buffer::emissive: {
                c = {std::max(v[0] * exposure, 0.0f), std::max(v[1] * exposure, 0.0f), std::max(v[2] * exposure, 0.0f)};
                if (curve == ToneCurve::filmic) c = filmic(c);
                c = {to_srgb(std::clamp(c.x, 0.0f, 1.0f)), to_srgb(std::clamp(c.y, 0.0f, 1.0f)), to_srgb(std::clamp(c.z, 0.0f, 1.0f))};
                break;
            }
            case Buffer::albedo: c = {to_srgb(v[0]), to_srgb(v[1]), to_srgb(v[2])}; break;
            case Buffer::normal: c = {v[0] * 0.5f + 0.5f, v[1] * 0.5f + 0.5f, v[2] * 0.5f + 0.5f}; break;
            case Buffer::motion: c = {v[0] / largest * 0.5f + 0.5f, v[1] / largest * 0.5f + 0.5f, 0.5f}; break;
            // Near is bright.
            case Buffer::depth: { const float d = v[0] > 0 ? 1 - std::sqrt(v[0] / largest) * 0.9f : 0; c = {d, d, d}; break; }
            default: c = {v[0], v[0], v[0]}; break;
        }
        out[p * 4] = to_byte(c.x);
        out[p * 4 + 1] = to_byte(c.y);
        out[p * 4 + 2] = to_byte(c.z);
    }
    return out;
}

Pixels downscale(Pixels image, std::uint32_t max_size) {
    const std::uint32_t largest = std::max(image.width, image.height);
    if (largest <= max_size || max_size == 0) return image;
    static const auto linear = [] {
        std::array<float, 256> t{};
        for (std::size_t i = 0; i < t.size(); ++i) t[i] = from_srgb(static_cast<float>(i) / 255);
        return t;
    }();
    Pixels out;
    out.width = std::max(1u, static_cast<std::uint32_t>(std::uint64_t{image.width} * max_size / largest));
    out.height = std::max(1u, static_cast<std::uint32_t>(std::uint64_t{image.height} * max_size / largest));
    out.rgba.assign(std::size_t{out.width} * out.height * 4, 255);
    const float sx = static_cast<float>(image.width) / static_cast<float>(out.width), sy = static_cast<float>(image.height) / static_cast<float>(out.height);
    for (std::uint32_t y = 0; y < out.height; ++y) {
        const float y0 = static_cast<float>(y) * sy, y1 = y0 + sy;
        for (std::uint32_t x = 0; x < out.width; ++x) {
            const float x0 = static_cast<float>(x) * sx, x1 = x0 + sx;
            std::array<float, 3> sum{};
            float total = 0;
            for (auto j = static_cast<std::uint32_t>(y0); j < image.height && static_cast<float>(j) < y1; ++j) {
                const float wy = std::min(y1, static_cast<float>(j + 1)) - std::max(y0, static_cast<float>(j));
                for (auto i = static_cast<std::uint32_t>(x0); i < image.width && static_cast<float>(i) < x1; ++i) {
                    const float w = wy * (std::min(x1, static_cast<float>(i + 1)) - std::max(x0, static_cast<float>(i)));
                    const std::uint8_t* p = image.rgba.data() + (std::size_t{j} * image.width + i) * 4;
                    for (std::size_t c = 0; c < 3; ++c) sum[c] += linear[p[c]] * w;
                    total += w;
                }
            }
            for (std::size_t c = 0; c < 3; ++c) out.rgba[(std::size_t{y} * out.width + x) * 4 + c] = to_byte(to_srgb(sum[c] / total));
        }
    }
    return out;
}

std::string encode_png(std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba) {
    const std::size_t row = std::size_t{width} * 3;
    Bytes previous(row), current(row), best(row), attempt(row), data;
    data.reserve((row + 1) * height);
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::size_t x = 0; x < width; ++x)
            for (std::size_t c = 0; c < 3; ++c) current[x * 3 + c] = rgba[(std::size_t{y} * width + x) * 4 + c];
        // The filter whose output is smallest in sum compresses best, usually.
        std::uint64_t least = ~std::uint64_t{0};
        std::uint8_t chosen = 0;
        for (const std::uint8_t filter : {std::uint8_t{1}, std::uint8_t{2}, std::uint8_t{4}}) {
            std::uint64_t sum = 0;
            for (std::size_t i = 0; i < row; ++i) {
                const int left = i >= 3 ? current[i - 3] : 0, up = previous[i], corner = i >= 3 ? previous[i - 3] : 0;
                int guess = filter == 1 ? left : up;
                if (filter == 4) {
                    const int p = left + up - corner, a = std::abs(p - left), b = std::abs(p - up), c = std::abs(p - corner);
                    guess = a <= b && a <= c ? left : b <= c ? up : corner;
                }
                attempt[i] = static_cast<std::uint8_t>(current[i] - guess);
                sum += static_cast<std::uint64_t>(std::abs(static_cast<std::int8_t>(attempt[i])));
            }
            if (sum < least) {
                least = sum;
                chosen = filter;
                best.swap(attempt);
            }
        }
        data.push_back(chosen);
        data.insert(data.end(), best.begin(), best.end());
        previous.swap(current);
    }
    std::string header;
    big_endian(header, width);
    big_endian(header, height);
    header += std::string_view("\x08\x02\x00\x00\x00", 5);  // 8 bits, RGB
    std::string out = "\x89PNG\r\n\x1a\n";
    png_chunk(out, "IHDR", header);
    png_chunk(out, "sRGB", std::string_view("\0", 1));
    png_chunk(out, "IDAT", deflate_bytes(data, 4));
    png_chunk(out, "IEND", "");
    return out;
}

std::string encode_exr(const Image& image) {
    // Channels are stored in alphabetical order.
    static constexpr std::array<std::string_view, 5> kNames{"", "Y", "YX", "BGR", "ABGR"};
    const std::string_view names = image.channels == 2 ? "YX" : kNames[image.channels];
    const auto source = [&](std::size_t stored) -> std::size_t { return image.channels - 1 - stored; };
    std::string out;
    little_endian(out, std::uint32_t{20000630});
    little_endian(out, std::uint32_t{2});
    const auto attribute = [&](std::string_view name, std::string_view type, const std::string& value) {
        out.append(name).push_back('\0');
        out.append(type).push_back('\0');
        little_endian(out, static_cast<std::uint32_t>(value.size()));
        out += value;
    };
    std::string channels;
    for (std::size_t c = 0; c < image.channels; ++c) {
        channels.push_back(names[c]);
        channels.push_back('\0');
        little_endian(channels, std::uint32_t{2});  // 32-bit float
        little_endian(channels, std::uint32_t{0});
        little_endian(channels, std::uint32_t{1});
        little_endian(channels, std::uint32_t{1});
    }
    channels.push_back('\0');
    std::string window;
    for (const std::uint32_t v : {0u, 0u, image.width - 1, image.height - 1}) little_endian(window, v);
    std::string one, center;
    little_endian(one, 1.0f);
    little_endian(center, 0.0f);
    little_endian(center, 0.0f);
    attribute("channels", "chlist", channels);
    attribute("compression", "compression", std::string(1, '\3'));  // ZIP, 16 rows
    attribute("dataWindow", "box2i", window);
    attribute("displayWindow", "box2i", window);
    attribute("lineOrder", "lineOrder", std::string(1, '\0'));
    attribute("pixelAspectRatio", "float", one);
    attribute("screenWindowCenter", "v2f", center);
    attribute("screenWindowWidth", "float", one);
    out.push_back('\0');

    constexpr std::uint32_t kRows = 16;
    const std::uint32_t blocks = (image.height + kRows - 1) / kRows;
    const std::size_t table = out.size();
    out.resize(table + std::size_t{blocks} * 8);
    for (std::uint32_t b = 0; b < blocks; ++b) {
        const std::uint64_t offset = out.size();
        std::memcpy(out.data() + table + std::size_t{b} * 8, &offset, 8);
        const std::uint32_t first = b * kRows, rows = std::min(kRows, image.height - first);
        std::vector<float> values;
        values.reserve(std::size_t{image.width} * rows * image.channels);
        for (std::uint32_t y = first; y < first + rows; ++y)
            for (std::size_t c = 0; c < image.channels; ++c)
                for (std::size_t x = 0; x < image.width; ++x) values.push_back(image.values[(std::size_t{y} * image.width + x) * image.channels + source(c)]);
        // Even bytes, then odd ones, then differences.
        const auto* raw = reinterpret_cast<const std::uint8_t*>(values.data());
        const std::size_t size = values.size() * 4;
        Bytes split(size);
        for (std::size_t i = 0; i < size; ++i) split[i % 2 == 0 ? i / 2 : (size + 1) / 2 + i / 2] = raw[i];
        for (std::size_t i = size - 1; i > 0; --i) split[i] = static_cast<std::uint8_t>(split[i] - split[i - 1] + 128);
        std::string packed = deflate_bytes(split, 4);
        if (packed.size() >= size) packed.assign(reinterpret_cast<const char*>(raw), size);  // stored as is
        little_endian(out, first);
        little_endian(out, static_cast<std::uint32_t>(packed.size()));
        out += packed;
    }
    return out;
}

std::string base64(std::string_view bytes) {
    static constexpr std::string_view kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 3; ++k) v = v << 8 | (i + k < bytes.size() ? static_cast<unsigned char>(bytes[i + k]) : 0u);
        for (std::size_t k = 0; k < 4; ++k) out += i + k > bytes.size() ? '=' : kDigits[v >> (18 - 6 * k) & 63];
    }
    return out;
}

}  // namespace aether::render
