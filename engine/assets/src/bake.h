#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "aether/assets/types.h"

namespace aether::assets {

// What baking needs to know about a texture's largest mip.
struct TextureStatistics {
    Float4 mean{1, 1, 1, 1};
    Float4 deviation{};
    std::array<std::uint32_t, 256> alpha{};  // histogram of the stored alpha byte
};
TextureStatistics texture_statistics(const TextureData& texture);

// bake_hit_material with the texels already summarised, so that many materials sharing a texture do
// not each scan it. `statistics` is parallel to `textures`.
void bake_hit_material(MaterialData& material, std::span<const TextureData> textures,
                       std::span<const TextureStatistics> statistics);

}  // namespace aether::assets
