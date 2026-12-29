#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "aether/core/math.h"
#include "aether/terrain/ground.h"

namespace aether::render {

// A texture inside an imported model or image file, both of which the asset database calls models.
struct SurfaceTexture {
    std::uint64_t model = 0;  // assets::AssetHandle::value; 0: no texture
    std::uint32_t index = 0;  // into assets::Model::textures
    explicit operator bool() const { return model != 0; }
    friend bool operator==(const SurfaceTexture&, const SurfaceTexture&) = default;
};

// The built-in texture for ground, as Material.base_color_texture: tiles of 1 m in the world, whatever the mesh's size and UVs.
inline constexpr std::string_view kTiles = "asset:tiles";

// How a surface looks. Each value is a factor of its texture, if there is one.
struct SurfaceMaterial {
    Vec3 base_color{0.8f, 0.8f, 0.8f};
    float opacity = 1;          // 1 unless the surface is blended
    Vec3 emissive{};            // nits
    float roughness = 0.5f;
    float metallic = 0;
    bool emissive_lights = true;  // false: it is seen, also in reflections, but lights nothing
    bool ray_emission_tint = false;  // custom paint: multiply ray-hit emission by linear vertex RGB too
    bool double_sided = false;  // else back faces are not drawn. They cast shadows either way
    bool reads_alpha = false;   // the alpha of the base colour texture counts
    float alpha_cutoff = -1;    // 0 or more: drawn where opacity reaches it, and nowhere else
    // What the alpha mode said, for a mesh whose vertex colours have alpha: see set_alpha.
    bool blends = false;
    // The base includes the gain of a normalized detail map. Until its
    // descriptor arrives, rays can use the already-resident mean texel.
    bool ray_base_average = false;
    float mask_at = -1, mask_opacity = 1;
    float normal_scale = 1, occlusion_strength = 1;
    float emissive_texture_mean = 1;  // luminance, 0 to 1; only steers where rays look for light
    // Base colour and alpha; G roughness and B metallic; normal; emissive; R ambient occlusion.
    enum Slot : std::size_t { base, surface, normal, light, occlusion, slots };
    std::array<SurfaceTexture, slots> textures{};
    using UvTransform = std::array<float, 6>;  // two rows: u' = [0] u + [1] v + [2]
    std::array<UvTransform, slots> uv_transforms = same_for_all({1, 0, 0, 0, 1, 0});
    bool unlit = false;  // the picture has the base colour as it is. For rays it is matt then and gives no light of its own
    bool tiles = false;  // kTiles is on it (shaders/tiles.slang). Its mean is 1, and rays see the base colour alone
    float clear_depth = 0, wave_height = 0;  // metres. As in scene::Material; opacity then only says what rays make of it
    float foam = 0, flow = 0;
    // Ground painted pixel by pixel, by the weights of the mesh's vertices (MeshData::layer_weights). Empty: none. Then
    // the textures and the base colour above say nothing.
    std::vector<terrain::GroundLayer> layers{};
    float border = 0.7f;  // 0 to 1: how ragged the borders between layers are
    bool wants_second_uvs = false;  // a texture was made for them; we have only the first, and draw it with those

    static constexpr std::array<UvTransform, slots> same_for_all(const UvTransform& t) { return {t, t, t, t, t}; }
    // Leaves its colour and opacity, and nothing that light would need.
    void set_unlit() {
        unlit = true;
        emissive = {};
        roughness = 1, metallic = 0;
        for (const Slot s : {surface, normal, light, occlusion}) textures[s] = {}, uv_transforms[s] = uv_transforms[base];
        emissive_texture_mean = 1;
    }
    bool see_through() const { return opacity < 1 || reads_alpha; }
    bool water() const { return clear_depth > 0; }
    // Rays have one transform for the textures they read: that of the first there is.
    static constexpr std::array kReadByRays{base, surface, light};
    UvTransform uv_transform_for_rays() const {
        for (const Slot slot : kReadByRays)
            if (textures[slot]) return uv_transforms[slot];
        return uv_transforms[base];
    }
    bool exact_for_rays() const {
        for (const Slot slot : kReadByRays)
            if (textures[slot] && uv_transforms[slot] != uv_transform_for_rays()) return false;
        return true;
    }
    friend bool operator==(const SurfaceMaterial&, const SurfaceMaterial&) = default;
};
struct SurfaceMaterialHash {
    std::size_t operator()(const SurfaceMaterial& m) const;
};

}  // namespace aether::render
