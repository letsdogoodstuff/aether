#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "aether/core/math.h"

namespace aether::render {

// A texture inside an imported model or image file, both of which the asset database calls models.
struct SurfaceTexture {
    std::uint64_t model = 0;  // assets::AssetHandle::value; 0: no texture
    std::uint32_t index = 0;  // into assets::Model::textures
    explicit operator bool() const { return model != 0; }
    friend bool operator==(const SurfaceTexture&, const SurfaceTexture&) = default;
};

// How a surface looks. Each value is a factor of its texture, if there is one.
struct SurfaceMaterial {
    Vec3 base_color{0.8f, 0.8f, 0.8f};
    float opacity = 1;          // 1 unless the surface is blended
    Vec3 emissive{};            // nits
    float roughness = 0.5f;
    float metallic = 0;
    bool double_sided = false;  // else back faces are not drawn. They cast shadows either way
    bool reads_alpha = false;   // the alpha of the base colour texture counts
    float alpha_cutoff = -1;    // 0 or more: drawn where opacity reaches it, and nowhere else
    float normal_scale = 1, occlusion_strength = 1;
    float emissive_texture_mean = 1;  // luminance, 0 to 1; only steers where rays look for light
    std::array<float, 6> uv_transform{1, 0, 0, 0, 1, 0};  // two rows, for all textures: u' = [0] u + [1] v + [2]
    // Base colour and alpha; G roughness and B metallic; normal; emissive; R ambient occlusion.
    enum Slot : std::size_t { base, surface, normal, light, occlusion, slots };
    std::array<SurfaceTexture, slots> textures{};

    bool see_through() const { return opacity < 1 || reads_alpha; }
    friend bool operator==(const SurfaceMaterial&, const SurfaceMaterial&) = default;
};
struct SurfaceMaterialHash {
    std::size_t operator()(const SurfaceMaterial& m) const;
};

}  // namespace aether::render
