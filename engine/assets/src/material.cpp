#include "aether/assets/material.h"

#include <algorithm>
#include <cmath>

#include "aether/assets/texture.h"
#include "bake.h"

namespace aether::assets {
namespace {

float srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

struct Table {
    std::array<float, 256> linear{}, srgb{};
    Table() {
        for (std::size_t i = 0; i < 256; ++i) {
            linear[i] = static_cast<float>(i) / 255.0f;
            srgb[i] = srgb_to_linear(linear[i]);
        }
    }
};
const Table& table() {
    static const Table t;
    return t;
}

Float4 texel(const TextureData& texture, const Mip& mip, std::size_t index) {
    const auto level = static_cast<std::size_t>(&mip - texture.mips.data());
    const auto p = read_texel(texture, level, static_cast<std::uint32_t>(index % mip.width),
                              static_cast<std::uint32_t>(index / mip.width));
    const auto& colour = texture.srgb ? table().srgb : table().linear;
    return {colour[p[0]], colour[p[1]], colour[p[2]], table().linear[p[3]]};
}

std::uint32_t wrap(std::int64_t i, std::uint32_t size, Wrap mode) {
    const std::int64_t n = size;
    if (mode == Wrap::clamp) return static_cast<std::uint32_t>(std::clamp<std::int64_t>(i, 0, n - 1));
    const std::int64_t period = mode == Wrap::mirror ? 2 * n : n;
    std::int64_t r = ((i % period) + period) % period;
    if (r >= n) r = period - 1 - r;
    return static_cast<std::uint32_t>(r);
}

Float4 sample(const TextureData& texture, const TextureRef& ref, Vec2 uv0, Vec2 uv1, std::uint32_t level) {
    Vec2 uv = ref.uv_set == 0 ? uv0 : uv1;
    uv = {uv.x * ref.scale.x, uv.y * ref.scale.y};
    const float c = std::cos(ref.rotation), s = std::sin(ref.rotation);
    uv = {c * uv.x + s * uv.y + ref.offset.x, -s * uv.x + c * uv.y + ref.offset.y};
    const Mip& mip = texture.mips[std::min<std::size_t>(level, texture.mips.size() - 1)];
    // Huge or non-finite coordinates would not convert to an integer.
    const auto limit = [](float v) { return std::isfinite(v) ? std::fmod(v, 1024.0f) : 0.0f; };
    const float x = limit(uv.x) * static_cast<float>(mip.width) - 0.5f;
    const float y = limit(uv.y) * static_cast<float>(mip.height) - 0.5f;
    const auto x0 = static_cast<std::int64_t>(std::floor(x)), y0 = static_cast<std::int64_t>(std::floor(y));
    const float fx = x - std::floor(x), fy = y - std::floor(y);
    Float4 out{};
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const float k = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
            const std::size_t index = std::size_t{wrap(y0 + j, mip.height, texture.wrap_v)} * mip.width +
                                      wrap(x0 + i, mip.width, texture.wrap_u);
            const Float4 t = texel(texture, mip, index);
            for (std::size_t n = 0; n < 4; ++n) out[n] += t[n] * k;
        }
    }
    return out;
}

const TextureData* lookup(std::span<const TextureData> textures, const TextureRef& ref) {
    if (ref.texture < 0 || static_cast<std::size_t>(ref.texture) >= textures.size()) return nullptr;
    const TextureData& t = textures[static_cast<std::size_t>(ref.texture)];
    return t.mips.empty() ? nullptr : &t;
}

}  // namespace

HitSample sample_hit_material(const MaterialData& m, std::span<const TextureData> textures, Vec2 uv0, Vec2 uv1,
                              std::uint32_t mip) {
    Float4 base{1, 1, 1, 1}, mr{1, 1, 1, 1}, emissive{1, 1, 1, 1};
    if (const TextureData* t = lookup(textures, m.base_color_texture)) base = sample(*t, m.base_color_texture, uv0, uv1, mip);
    if (const TextureData* t = lookup(textures, m.metallic_roughness_texture)) {
        mr = sample(*t, m.metallic_roughness_texture, uv0, uv1, mip);
    }
    if (const TextureData* t = lookup(textures, m.emissive_texture)) emissive = sample(*t, m.emissive_texture, uv0, uv1, mip);
    HitSample out;
    out.base_color = {m.base_color.x * base[0], m.base_color.y * base[1], m.base_color.z * base[2]};
    out.roughness = m.roughness * mr[1];
    out.metallic = m.metallic * mr[2];
    out.emissive_nits = {m.emissive_color.x * emissive[0] * m.emissive_nits, m.emissive_color.y * emissive[1] * m.emissive_nits,
                         m.emissive_color.z * emissive[2] * m.emissive_nits};
    const float alpha = m.opacity * base[3];
    out.opacity = m.alpha_mode == AlphaMode::opaque  ? 1.0f
                  : m.alpha_mode == AlphaMode::mask ? (alpha >= m.alpha_cutoff ? 1.0f : 0.0f)
                                                    : alpha;
    return out;
}

TextureStatistics texture_statistics(const TextureData& texture) {
    TextureStatistics out;
    if (texture.mips.empty()) return out;
    const Mip& mip = texture.mips.front();
    const std::size_t count = std::size_t{mip.width} * mip.height;
    std::array<double, 4> sum{}, square{};
    for (std::size_t i = 0; i < count; ++i) {
        const Float4 t = texel(texture, mip, i);
        for (std::size_t c = 0; c < 4; ++c) {
            const auto v = static_cast<double>(t[c]);
            sum[c] += v, square[c] += v * v;
        }
        ++out.alpha[static_cast<std::size_t>(std::lround(t[3] * 255.0f))];
    }
    for (std::size_t c = 0; c < 4; ++c) {
        const double mean = sum[c] / static_cast<double>(count);
        out.mean[c] = static_cast<float>(mean);
        out.deviation[c] = static_cast<float>(std::sqrt(std::max(0.0, square[c] / static_cast<double>(count) - mean * mean)));
    }
    return out;
}

void bake_hit_material(MaterialData& material, std::span<const TextureData> textures) {
    std::vector<TextureStatistics> statistics(textures.size());
    for (const TextureRef* ref : {&material.base_color_texture, &material.metallic_roughness_texture,
                                  &material.emissive_texture}) {
        if (const TextureData* t = lookup(textures, *ref)) {
            statistics[static_cast<std::size_t>(ref->texture)] = texture_statistics(*t);
        }
    }
    bake_hit_material(material, textures, statistics);
}

void bake_hit_material(MaterialData& m, std::span<const TextureData> textures,
                       std::span<const TextureStatistics> statistics) {
    const auto of = [&](const TextureRef& ref) {
        return lookup(textures, ref) ? statistics[static_cast<std::size_t>(ref.texture)] : TextureStatistics{};
    };
    const TextureStatistics base = of(m.base_color_texture);
    const TextureStatistics mr = of(m.metallic_roughness_texture);
    const TextureStatistics emissive = of(m.emissive_texture);
    HitMaterial& h = m.hit;
    h = HitMaterial{};
    h.base_color = {m.base_color.x * base.mean[0], m.base_color.y * base.mean[1], m.base_color.z * base.mean[2]};
    const auto rms = [](float a, float b, float c) { return std::sqrt((a * a + b * b + c * c) / 3); };
    h.base_color_error = rms(m.base_color.x * base.deviation[0], m.base_color.y * base.deviation[1],
                             m.base_color.z * base.deviation[2]);
    h.roughness = m.roughness * mr.mean[1];
    h.roughness_error = m.roughness * mr.deviation[1];
    h.metallic = m.metallic * mr.mean[2];
    h.metallic_error = m.metallic * mr.deviation[2];
    h.emissive_nits = {m.emissive_color.x * m.emissive_nits * emissive.mean[0],
                       m.emissive_color.y * m.emissive_nits * emissive.mean[1],
                       m.emissive_color.z * m.emissive_nits * emissive.mean[2]};
    h.emissive_error_nits = m.emissive_nits * rms(m.emissive_color.x * emissive.deviation[0],
                                                  m.emissive_color.y * emissive.deviation[1],
                                                  m.emissive_color.z * emissive.deviation[2]);
    h.opacity = m.alpha_mode == AlphaMode::opaque ? 1.0f : m.opacity * base.mean[3];
    h.opacity_error = m.alpha_mode == AlphaMode::opaque ? 0.0f : m.opacity * base.deviation[3];
    if (m.alpha_mode == AlphaMode::mask) {
        // A constant cannot express a mask; its mean is the fraction that passes.
        float passing = m.opacity >= m.alpha_cutoff ? 1.0f : 0.0f;
        if (lookup(textures, m.base_color_texture) && m.opacity > 0) {
            std::uint64_t n = 0, total = 0;
            for (std::size_t a = 0; a < 256; ++a) {
                total += base.alpha[a];
                if (table().linear[a] * m.opacity >= m.alpha_cutoff) n += base.alpha[a];
            }
            passing = static_cast<float>(n) / static_cast<float>(total);
        }
        h.opacity = passing;
        h.opacity_error = std::sqrt(passing * (1 - passing));
    }
}

}  // namespace aether::assets
