#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "aether/assets/settings.h"
#include "aether/assets/types.h"
#include "aether/core/error.h"
#include "aether/core/jobs.h"

namespace aether::assets {

class TextureStore;

// PNG or JPEG to RGBA8. Dimensions are checked before any pixel is decoded.
Result<Mip> decode_image(std::string_view bytes, const ImportLimits& limits = {}, bool* reduced_precision = nullptr);
// Width and height from the header alone.
Result<std::array<std::uint32_t, 2>> image_size(std::string_view bytes, const ImportLimits& limits = {});

// Fills texture.mips from mips[0] using texture.usage, srgb and alpha_cutoff: colour is averaged in
// linear light (weighted by alpha when `alpha_weighted`), normals are averaged as vectors and
// renormalised, and with a cutoff alpha is rescaled so each level covers as much as the first.
// Then drops levels larger than max_size and sets content_hash.
void build_mips(TextureData& texture, bool alpha_weighted, std::uint32_t max_size = 16384);

// The cook step: every rgba8 texture of the model to bc7 (colour, data) or bc5 (normals). Textures
// that cannot be (top size not a multiple of 4) keep rgba8 and add a warning. `parallelism` bounds the
// workers used (0: all). Setting `stop` abandons the work with `cancelled`, leaving the model as it was.
Result<void> compress_textures(Model& model, TextureCompression level, JobSystem* jobs = nullptr,
                               unsigned parallelism = 0, const std::atomic<bool>* stop = nullptr);

// The same as a new model, without ever holding a second copy of the rgba8 pixels it replaces.
// A texture that `store` already has encoded is taken from it.
Result<Model> compressed(const Model& model, TextureCompression level, JobSystem* jobs = nullptr,
                         unsigned parallelism = 0, const std::atomic<bool>* stop = nullptr, TextureStore* store = nullptr);

// compress_textures for one texture, on the calling thread. False, and unchanged, if it cannot be.
bool compress_texture(TextureData& texture, TextureCompression level);
// The warning for a texture that compression has to leave as it is.
Warning uncompressed_warning(std::size_t texture_index);

// One texel of any format as stored, x and y inside the level. bc5 returns the rebuilt Z in blue.
std::array<std::uint8_t, 4> read_texel(const TextureData& texture, std::size_t level, std::uint32_t x, std::uint32_t y);

// Fraction of texels with alpha >= cutoff. rgba8 only.
float alpha_coverage(const Mip& mip, float cutoff);

}  // namespace aether::assets
