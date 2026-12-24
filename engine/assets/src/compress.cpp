// BC7 and BC5 encoding (bc7enc_rdo) and block decoding.

#include <bc7decomp.h>
#include <bc7enc.h>
#include <rgbcx.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

#include "aether/assets/texture.h"

#include <optional>

#include "store.h"

namespace aether::assets {
namespace {

void initialise_encoders() {
    static std::once_flag once;
    std::call_once(once, [] {
        bc7enc_compress_block_init();
        rgbcx::init();
    });
}

// The 16 texels of a block, repeating the edge where the level is smaller than the block.
void gather(const Mip& mip, std::uint32_t bx, std::uint32_t by, std::uint8_t (&block)[64]) {
    for (std::uint32_t y = 0; y < 4; ++y) {
        for (std::uint32_t x = 0; x < 4; ++x) {
            const std::size_t sx = std::min(bx * 4 + x, mip.width - 1), sy = std::min(by * 4 + y, mip.height - 1);
            std::memcpy(&block[(y * 4 + x) * 4], &mip.bytes[(sy * mip.width + sx) * 4], 4);
        }
    }
}

bool compressible(const TextureData& t) {
    return t.format == TextureFormat::rgba8 && !t.mips.empty() && t.mips[0].width % 4 == 0 && t.mips[0].height % 4 == 0;
}

// The encoded levels of each texture that can be compressed, beside the model.
using Encoded = std::vector<std::vector<LargeVector<std::uint8_t>>>;

struct Row {
    const Mip* source;
    std::uint8_t* target;
    std::uint32_t by;
    bool normal;
};

Result<Encoded> encode_textures(const Model& model, TextureCompression level, JobSystem* jobs, unsigned parallelism,
                                const std::atomic<bool>* stop, std::vector<std::size_t>& skipped,
                                const std::vector<bool>& taken = {}) {
    initialise_encoders();
    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params);
    bc7enc_compress_block_params_init_linear_weights(&params);
    params.m_uber_level = level == TextureCompression::slow ? 4 : 0;
    params.m_max_partitions = level == TextureCompression::slow ? 64 : 16;

    // Encoded beside the model and swapped in at the end, so that stopping leaves it whole.
    Encoded encoded(model.textures.size());
    std::vector<Row> rows;
    for (std::size_t i = 0; i < model.textures.size(); ++i) {
        const TextureData& t = model.textures[i];
        if (t.format != TextureFormat::rgba8 || t.mips.empty() || (i < taken.size() && taken[i])) continue;
        if (t.mips[0].width % 4 != 0 || t.mips[0].height % 4 != 0) {
            skipped.push_back(i);
            continue;
        }
        const bool normal = t.usage == TextureUsage::normal;
        const TextureFormat format = normal ? TextureFormat::bc5 : TextureFormat::bc7;
        for (const Mip& mip : t.mips) {  // `t` is const: the shared levels stay where they are
            auto& out = encoded[i].emplace_back(mip_byte_size(format, mip.width, mip.height));
            const std::size_t row_bytes = (std::size_t{mip.width} + 3) / 4 * 16;
            for (std::uint32_t by = 0; by < (mip.height + 3) / 4; ++by) {
                rows.push_back({&mip, out.data() + by * row_bytes, by, normal});
            }
        }
    }

    const auto encode = [&](std::size_t begin, std::size_t end) {
        for (std::size_t r = begin; r < end; ++r) {
            if (stop && stop->load(std::memory_order_relaxed)) return;
            const Row& row = rows[r];
            std::uint8_t block[64];
            for (std::uint32_t bx = 0; bx < (row.source->width + 3) / 4; ++bx) {
                gather(*row.source, bx, row.by, block);
                std::uint8_t* out = row.target + std::size_t{bx} * 16;
                if (row.normal) rgbcx::encode_bc5(out, block, 0, 1, 4);
                else bc7enc_compress_block(out, block, &params);
            }
        }
    };
    if (jobs && !rows.empty()) {
        // One chunk per participant: parallel_for never uses more threads than there are chunks.
        const std::size_t participants = parallelism ? parallelism : rows.size();
        const std::size_t grain = parallelism ? (rows.size() + participants - 1) / participants : 1;
        if (auto done = jobs->parallel_for(rows.size(), grain, encode); !done) {
            return std::unexpected(std::move(done.error()));
        }
    } else {
        encode(0, rows.size());
    }
    if (stop && stop->load()) return fail(ErrorCode::cancelled, "texture compression was stopped");

    return encoded;
}

TextureFormat compressed_format(TextureUsage usage) {
    return usage == TextureUsage::normal ? TextureFormat::bc5 : TextureFormat::bc7;
}

void note_skipped(std::vector<Warning>& warnings, const std::vector<std::size_t>& skipped) {
    for (const std::size_t i : skipped) warnings.push_back(uncompressed_warning(i));
}

}  // namespace

Warning uncompressed_warning(std::size_t texture_index) {
    return {"uncompressed_texture", "size is not a multiple of 4; kept as RGBA8", index_path("textures", texture_index)};
}

bool compress_texture(TextureData& texture, TextureCompression level) {
    if (level == TextureCompression::none || !compressible(texture)) return false;
    Model one;
    one.textures.push_back(std::move(texture));
    const bool done = compress_textures(one, level).has_value();
    texture = std::move(one.textures[0]);
    return done;
}

Result<void> compress_textures(Model& model, TextureCompression level, JobSystem* jobs, unsigned parallelism,
                               const std::atomic<bool>* stop) {
    if (level == TextureCompression::none) return {};
    std::vector<std::size_t> skipped;
    auto encoded = encode_textures(model, level, jobs, parallelism, stop, skipped);
    if (!encoded) return std::unexpected(std::move(encoded.error()));
    for (std::size_t i = 0; i < model.textures.size(); ++i) {
        if ((*encoded)[i].empty()) continue;
        TextureData& t = model.textures[i];
        t.format = compressed_format(t.usage);
        std::vector<Mip> levels;
        const MipChain& from = t.mips;
        for (std::size_t m = 0; m < from.size(); ++m) levels.push_back({from[m].width, from[m].height, std::move((*encoded)[i][m])});
        t.mips = std::move(levels);
    }
    note_skipped(model.warnings, skipped);
    return {};
}

Result<Model> compressed(const Model& model, TextureCompression level, JobSystem* jobs, unsigned parallelism,
                         const std::atomic<bool>* stop, TextureStore* store) {
    if (level == TextureCompression::none) return Model(model);
    std::vector<std::optional<TextureData>> found(model.textures.size());
    std::vector<bool> taken(model.textures.size());
    for (std::size_t i = 0; store && i < model.textures.size(); ++i) {
        const TextureData& t = model.textures[i];
        if (t.format != TextureFormat::rgba8 || t.key.empty()) continue;
        auto have = store->find(t.key);
        if (!have || have->texture.format == TextureFormat::rgba8) continue;
        have->texture.name = t.name;
        found[i] = std::move(have->texture);
        taken[i] = true;
    }
    std::vector<std::size_t> skipped;
    auto encoded = encode_textures(model, level, jobs, parallelism, stop, skipped, taken);
    if (!encoded) return std::unexpected(std::move(encoded.error()));
    // Every member by name, so that a new one cannot be forgotten.
    const auto& [meshes, materials, textures, nodes, lights, cameras, skins, animations, warnings, pixels] = model;
    Model out{meshes, materials, {}, nodes, lights, cameras, skins, animations, warnings, pixels};
    out.textures.reserve(textures.size());
    for (std::size_t i = 0; i < textures.size(); ++i) {
        const TextureData& from = textures[i];
        if (found[i]) {
            out.textures.push_back(std::move(*found[i]));
            continue;
        }
        if ((*encoded)[i].empty()) {
            out.textures.push_back(from);
            continue;
        }
        TextureData to{.name = from.name, .usage = from.usage, .format = compressed_format(from.usage),
                       .srgb = from.srgb, .wrap_u = from.wrap_u, .wrap_v = from.wrap_v, .nearest = from.nearest,
                       .alpha_cutoff = from.alpha_cutoff, .mips = {}, .content_hash = from.content_hash, .key = from.key};
        for (std::size_t m = 0; m < from.mips.size(); ++m) {
            to.mips.push_back({from.mips[m].width, from.mips[m].height, std::move((*encoded)[i][m])});
        }
        out.textures.push_back(std::move(to));
    }
    note_skipped(out.warnings, skipped);
    return out;
}

std::array<std::uint8_t, 4> read_texel(const TextureData& texture, std::size_t level, std::uint32_t x, std::uint32_t y) {
    const Mip& mip = texture.mips[level];
    std::array<std::uint8_t, 4> out{};
    if (texture.format == TextureFormat::rgba8) {
        std::memcpy(out.data(), &mip.bytes[(std::size_t{y} * mip.width + x) * 4], 4);
        return out;
    }
    const std::uint8_t* block = &mip.bytes[(std::size_t{y / 4} * ((mip.width + 3) / 4) + x / 4) * 16];
    bc7decomp::color_rgba pixels[16]{};
    const std::size_t at = (y % 4) * 4 + x % 4;
    if (texture.format == TextureFormat::bc7) {
        // A damaged block decodes to zero.
        if (!bc7decomp::unpack_bc7(block, pixels)) return out;
        std::memcpy(out.data(), &pixels[at], 4);
    } else {
        initialise_encoders();
        rgbcx::unpack_bc5(block, pixels, 0, 1, 4);
        std::memcpy(out.data(), &pixels[at], 2);
        const float nx = out[0] / 127.5f - 1, ny = out[1] / 127.5f - 1;
        const float nz = std::sqrt(std::max(0.0f, 1 - nx * nx - ny * ny));
        out[2] = static_cast<std::uint8_t>(std::clamp((nz * 0.5f + 0.5f) * 255 + 0.5f, 0.0f, 255.0f));
        out[3] = 255;
    }
    return out;
}

}  // namespace aether::assets
