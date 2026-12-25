#include "aether/assets/texture.h"

// What the decoder allocates is as large as the images; it has to go back to the system too.
#include "aether/platform/pages.h"
#include "watch.h"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
namespace {
// The largest buffer the picture being decoded on this thread can need. A PNG's compressed data may unpack to
// gigabytes whatever size the picture says it has, and stb grows its buffer for as long as data comes.
thread_local std::size_t stb_allowance = std::numeric_limits<std::size_t>::max();
bool stb_may(std::size_t size, std::size_t more) {
    return size <= stb_allowance && aether::assets::unpack(more) && aether::assets::carry_on();
}
void* stb_malloc(std::size_t size) { return stb_may(size, size) ? aether::platform::aether_large_malloc(size) : nullptr; }
void* stb_realloc(void* memory, std::size_t before, std::size_t size) {
    return stb_may(size, size > before ? size - before : 0) ? aether::platform::aether_large_realloc(memory, size) : nullptr;
}

// The decoder reads through this, so that a picture that takes long can be left: it sees the file end.
struct Source {
    const char* at;
    const char* end;
    bool left = false;
};
int read_source_bytes(void* from, char* out, int size) {
    Source& s = *static_cast<Source*>(from);
    if (s.left || !aether::assets::carry_on()) return s.left = true, 0;
    const auto n = std::min<std::ptrdiff_t>(size, s.end - s.at);
    std::memcpy(out, s.at, static_cast<std::size_t>(n));
    s.at += n;
    return static_cast<int>(n);
}
void skip_source_bytes(void* from, int n) {
    Source& s = *static_cast<Source*>(from);
    s.at += std::clamp<std::ptrdiff_t>(n, 0, s.end - s.at);
}
int source_ended(void* from) {
    const Source& s = *static_cast<Source*>(from);
    return s.left || s.at == s.end;
}
}  // namespace
#define STBI_MALLOC(size) stb_malloc(size)
#define STBI_REALLOC_SIZED(memory, before, size) stb_realloc(memory, before, size)
#define STBI_FREE(memory) aether::platform::aether_large_free(memory)
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include <stb_image.h>
#pragma clang diagnostic pop

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <memory>

#include "hash.h"
#include "store.h"

namespace aether::assets {
namespace {

float srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
std::uint8_t to_byte(float v) { return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

// The nearest sRGB byte of a linear value, found among the 255 midpoints rather than with pow per texel.
std::uint8_t linear_to_srgb_byte(float linear) {
    static const std::array<float, 255> midpoints = [] {
        std::array<float, 255> out{};
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = srgb_to_linear((static_cast<float>(i) + 0.5f) / 255.0f);
        return out;
    }();
    return static_cast<std::uint8_t>(std::ranges::upper_bound(midpoints, linear) - midpoints.begin());
}

bool is_png(std::string_view b) { return b.starts_with("\x89PNG\r\n\x1a\n"); }
bool is_jpeg(std::string_view b) { return b.starts_with("\xff\xd8\xff"); }

// The source texels that one destination texel covers along one axis, with their share of it.
struct Span {
    std::uint32_t first = 0, count = 0;
    std::array<float, 3> weight{};
};
std::vector<Span> spans(std::uint32_t source, std::uint32_t target) {
    std::vector<Span> out(target);
    const double step = static_cast<double>(source) / target;  // in [1, 3]
    for (std::uint32_t i = 0; i < target; ++i) {
        const double begin = i * step, end = (i + 1) * step;
        Span& s = out[i];
        s.first = static_cast<std::uint32_t>(begin);
        for (std::uint32_t x = s.first; x < source && x < end && s.count < 3; ++x) {
            const double overlap = std::min(end, x + 1.0) - std::max(begin, static_cast<double>(x));
            if (overlap > 1e-9) s.weight[s.count++] = static_cast<float>(overlap / step);
        }
    }
    return out;
}

using Image = LargeVector<Float4>;

// `source(i)` is texel i of the w x h level above, decoded.
template <class Source>
Image downsample(const Source& source, std::uint32_t w, std::uint32_t h, std::uint32_t tw, std::uint32_t th,
                 bool weighted) {
    const auto columns = spans(w, tw);
    const auto rows = spans(h, th);
    Image out(std::size_t{tw} * th);
    for (std::uint32_t y = 0; y < th; ++y) {
        for (std::uint32_t x = 0; x < tw; ++x) {
            Float4 sum{}, plain{};
            float colour_weight = 0;
            for (std::uint32_t j = 0; j < rows[y].count; ++j) {
                for (std::uint32_t i = 0; i < columns[x].count; ++i) {
                    const Float4 t = source(std::size_t{rows[y].first + j} * w + columns[x].first + i);
                    const float k = rows[y].weight[j] * columns[x].weight[i];
                    const float ck = weighted ? k * t[3] : k;
                    for (std::size_t c = 0; c < 3; ++c) sum[c] += t[c] * ck, plain[c] += t[c] * k;
                    colour_weight += ck;
                    sum[3] += t[3] * k;
                }
            }
            for (std::size_t c = 0; c < 3; ++c) sum[c] = colour_weight > 1e-6f ? sum[c] / colour_weight : plain[c];
            out[std::size_t{y} * tw + x] = sum;
        }
    }
    return out;
}

// The factor for alpha that makes `image` cover `wanted` of its texels at `cutoff` once stored in 8
// bits. Ties in alpha make exact coverage impossible; the closer side is taken.
float coverage_scale(const Image& image, float cutoff, float wanted) {
    if (cutoff <= 0) return 1;
    const float threshold = std::ceil(cutoff * 255.0f - 1e-3f);
    const auto coverage = [&](float scale) {
        std::size_t n = 0;
        for (const Float4& t : image) n += to_byte(t[3] * scale) >= threshold ? 1 : 0;
        return static_cast<float>(n) / static_cast<float>(image.size());
    };
    float low = 0, high = 16;
    for (int i = 0; i < 16; ++i) {
        const float middle = (low + high) / 2;
        (coverage(middle) < wanted ? low : high) = middle;
    }
    const float below = std::abs(coverage(low) - wanted), above = std::abs(coverage(high) - wanted);
    if (std::abs(coverage(1) - wanted) <= std::min(below, above)) return 1;
    return above <= below ? high : low;
}

}  // namespace

std::size_t TextureData::byte_size() const {
    std::size_t n = 0;
    for (const Mip& m : mips) n += m.bytes.size();
    return n;
}

Result<std::array<std::uint32_t, 2>> image_size(std::string_view bytes, const ImportLimits& limits) {
    if (!is_png(bytes) && !is_jpeg(bytes)) return fail(ErrorCode::capability_missing, "only PNG and JPEG images are supported");
    if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return fail(ErrorCode::limit_exceeded, "image file is too large");
    }
    // Read from the PNG header directly, so that an absurd size is reported as one.
    if (is_png(bytes) && bytes.size() >= 24) {
        const auto big = [&](std::size_t at) {
            std::uint32_t v = 0;
            for (std::size_t i = 0; i < 4; ++i) v = v << 8 | static_cast<std::uint8_t>(bytes[at + i]);
            return v;
        };
        if (big(16) > limits.max_image_dimension || big(20) > limits.max_image_dimension) {
            return fail(ErrorCode::limit_exceeded, std::format("image is {}x{}; the limit is {} per side", big(16),
                                                               big(20), limits.max_image_dimension));
        }
    }
    int w = 0, h = 0, channels = 0;
    const auto* data = reinterpret_cast<const stbi_uc*>(bytes.data());
    if (!stbi_info_from_memory(data, static_cast<int>(bytes.size()), &w, &h, &channels) || w <= 0 || h <= 0) {
        return fail(ErrorCode::invalid_value, "not a readable image");
    }
    const auto width = static_cast<std::uint32_t>(w), height = static_cast<std::uint32_t>(h);
    if (width > limits.max_image_dimension || height > limits.max_image_dimension) {
        return fail(ErrorCode::limit_exceeded, std::format("image is {}x{}; the limit is {} per side", width, height,
                                                           limits.max_image_dimension));
    }
    return std::array{width, height};
}

namespace {

// Every scan of a JPEG goes over the whole picture, and needs no more than 15 bytes to say so: a few KB can be
// minutes of work, inside one call that nothing can end. Walks the markers as the decoder meets them.
std::size_t jpeg_scans(std::string_view bytes) {
    const auto at = [&](std::size_t i) { return static_cast<unsigned char>(bytes[i]); };
    std::size_t scans = 0;
    for (std::size_t i = 2; i + 1 < bytes.size();) {
        const unsigned char marker = at(i + 1);
        if (at(i) != 0xFF || marker == 0xFF) {
            ++i;
        } else if (marker == 0x00 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) {
            i += 2;
        } else if (marker == 0xD9 || i + 3 >= bytes.size()) {
            break;
        } else {
            scans += marker == 0xDA;
            i += 2 + std::max<std::size_t>(2, std::size_t{at(i + 2)} << 8 | at(i + 3));
        }
    }
    return scans;
}

// A progressive JPEG has some 10. The second bound is what the largest pictures may have: 16 at 16384 a side.
constexpr std::size_t kMostScans = 100;
constexpr std::uint64_t kMostScanTexels = std::uint64_t{16} * 16384 * 16384;

}  // namespace

Result<Mip> decode_image(std::string_view bytes, const ImportLimits& limits, bool* reduced_precision) {
    auto size = image_size(bytes, limits);
    if (!size) return std::unexpected(std::move(size.error()));
    if (std::size_t{(*size)[0]} * (*size)[1] * 4 > limits.max_texture_bytes) {
        return fail(ErrorCode::limit_exceeded, "image exceeds the texture memory limit");
    }
    if (bytes.starts_with("\xFF\xD8")) {
        const std::size_t scans = jpeg_scans(bytes);
        if (scans > kMostScans || scans * std::uint64_t{(*size)[0]} * (*size)[1] > kMostScanTexels)
            return fail(ErrorCode::limit_exceeded, std::format("the JPEG has {} scans, too many for its size", scans));
    }
    const auto* data = reinterpret_cast<const stbi_uc*>(bytes.data());
    const int length = static_cast<int>(bytes.size());
    if (reduced_precision) *reduced_precision = stbi_is_16_bit_from_memory(data, length) != 0;
    int w = 0, h = 0, channels = 0;
    // 16-bit colour with alpha is 8 bytes a texel and the buffer grows by doubling; the file's own data is collected too.
    stb_allowance = std::size_t{(*size)[0]} * (*size)[1] * 20 + bytes.size() * 2 + (std::size_t{1} << 20);
    Source source{bytes.data(), bytes.data() + bytes.size()};
    const stbi_io_callbacks through{&read_source_bytes, &skip_source_bytes, &source_ended};
    const std::unique_ptr<stbi_uc, void (*)(void*)> pixels(
        stbi_load_from_callbacks(&through, &source, &w, &h, &channels, 4), &stbi_image_free);
    stb_allowance = std::numeric_limits<std::size_t>::max();
    if (!pixels || static_cast<std::uint32_t>(w) != (*size)[0] || static_cast<std::uint32_t>(h) != (*size)[1]) {
        return fail(ErrorCode::invalid_value, "image data is damaged");
    }
    Mip mip{(*size)[0], (*size)[1], {}};
    mip.bytes.assign(pixels.get(), pixels.get() + std::size_t{mip.width} * mip.height * 4);
    return mip;
}

bool reduced_precision(std::string_view bytes) {
    return bytes.size() <= static_cast<std::size_t>(std::numeric_limits<int>::max()) &&
           stbi_is_16_bit_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size())) != 0;
}

float alpha_coverage(const Mip& mip, float cutoff) {
    std::size_t n = 0;
    for (std::size_t i = 3; i < mip.bytes.size(); i += 4) n += static_cast<float>(mip.bytes[i]) >= cutoff * 255.0f - 1e-3f;
    return static_cast<float>(n) / static_cast<float>(mip.bytes.size() / 4);
}

void build_mips(TextureData& texture, bool alpha_weighted, std::uint32_t max_size) {
    texture.mips.resize(1);
    std::uint32_t w = texture.mips[0].width, h = texture.mips[0].height;
    const bool normal = texture.usage == TextureUsage::normal;

    std::array<float, 256> decode{};
    for (std::size_t i = 0; i < 256; ++i) {
        const float v = static_cast<float>(i) / 255.0f;
        decode[i] = texture.srgb ? srgb_to_linear(v) : v;
    }
    // The top level is decoded as it is read: as floats it would take four times its bytes.
    const std::uint8_t* top = texture.mips[0].bytes.data();
    const auto top_texel = [&](std::size_t i) -> Float4 {
        const std::uint8_t* p = top + i * 4;
        const float alpha = static_cast<float>(p[3]) / 255.0f;
        if (normal) return {p[0] / 127.5f - 1, p[1] / 127.5f - 1, p[2] / 127.5f - 1, alpha};
        return {decode[p[0]], decode[p[1]], decode[p[2]], alpha};
    };
    Image level;
    const float coverage = texture.alpha_cutoff >= 0 ? alpha_coverage(texture.mips[0], texture.alpha_cutoff) : 0;

    while (w > 1 || h > 1) {
        const std::uint32_t tw = std::max(1u, w / 2), th = std::max(1u, h / 2);
        const bool weighted = alpha_weighted && !normal;
        level = level.empty() ? downsample(top_texel, w, h, tw, th, weighted)
                              : downsample([&](std::size_t i) { return level[i]; }, w, h, tw, th, weighted);
        top = nullptr;  // the mips below move it
        w = tw, h = th;
        // Renormalised for storage only; the unrenormalised average feeds the next level.
        const float scale = texture.alpha_cutoff >= 0 ? coverage_scale(level, texture.alpha_cutoff, coverage) : 1;
        Mip mip{w, h, LargeVector<std::uint8_t>(level.size() * 4)};
        for (std::size_t i = 0; i < level.size(); ++i) {
            Float4 t = level[i];
            if (normal) {
                const float length = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
                const Float4 n = length > 1e-6f ? Float4{t[0] / length, t[1] / length, t[2] / length, 0} : Float4{0, 0, 1, 0};
                for (std::size_t c = 0; c < 3; ++c) t[c] = n[c] * 0.5f + 0.5f;
            }
            for (std::size_t c = 0; c < 3; ++c) {
                mip.bytes[i * 4 + c] = !normal && texture.srgb ? linear_to_srgb_byte(t[c]) : to_byte(t[c]);
            }
            mip.bytes[i * 4 + 3] = to_byte(t[3] * scale);
        }
        texture.mips.push_back(std::move(mip));
    }
    auto first = texture.mips.begin();
    while (std::next(first) != texture.mips.end() && (first->width > max_size || first->height > max_size)) ++first;
    texture.mips.erase(texture.mips.begin(), first);

    Sha256 hash;
    const std::array<std::uint32_t, 6> how{static_cast<std::uint32_t>(texture.usage), texture.srgb ? 1u : 0u,
                                           static_cast<std::uint32_t>(texture.wrap_u),
                                           static_cast<std::uint32_t>(texture.wrap_v), texture.nearest ? 1u : 0u,
                                           texture.mips[0].width};
    hash.update(how.data(), sizeof how);
    for (const Mip& m : texture.mips) hash.update(m.bytes.data(), m.bytes.size());
    texture.content_hash = hash.hex();
}

}  // namespace aether::assets
