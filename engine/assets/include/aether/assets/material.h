#pragma once

#include <span>

#include "aether/assets/types.h"

namespace aether::assets {

// What a ray hit needs, at a cost independent of the source material: at most three texture fetches.
struct HitSample {
    Vec3 base_color{};
    Vec3 emissive_nits{};
    float roughness = 1;
    float metallic = 0;
    float opacity = 1;
};

// The reference evaluation (bilinear on one mip). Vertex colour, if the mesh has it, multiplies
// base colour and opacity and is not included. `textures` is Model::textures.
HitSample sample_hit_material(const MaterialData& material, std::span<const TextureData> textures, Vec2 uv0, Vec2 uv1,
                              std::uint32_t mip = 0);

// Fills material.hit: texture means times factors, and the error of using them.
void bake_hit_material(MaterialData& material, std::span<const TextureData> textures);

}  // namespace aether::assets
