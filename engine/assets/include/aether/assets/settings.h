#pragma once

#include <cstddef>
#include <cstdint>

#include "aether/core/error.h"

namespace aether::assets {

// Texture compression of the cook step: fast while editing, slow when packaging. A host whose device
// does not report BC support must use `none`, so that textures stay rgba8 for upload.
enum class TextureCompression : std::uint8_t { none, fast, slow };

// What changes the cooked result. All of it is part of the cache key.
struct ImportSettings {
    float scale = 1.0f;                      // applied to positions and translations
    std::uint32_t max_lods = 5;              // including full detail
    float lod_ratio = 0.5f;                  // target index count of each LOD relative to the previous
    float lod_max_error = 0.05f;             // relative to the submesh size
    std::uint32_t meshlet_max_vertices = 64;
    std::uint32_t meshlet_max_triangles = 124;
    float meshlet_cone_weight = 0.25f;
    float ray_proxy_ratio = 0.5f;            // target; 1 disables simplification
    float ray_proxy_max_error = 0.01f;       // relative to the submesh size
    std::uint32_t max_texture_size = 4096;   // larger mips are dropped
    float emissive_nits_per_unit = 1000.0f;  // glTF emissive is unitless; 1 for files that store nits
    TextureCompression compression = TextureCompression::fast;
    friend bool operator==(const ImportSettings&, const ImportSettings&) = default;
};
Result<void> validate(const ImportSettings& settings);
Json to_json(const ImportSettings& settings);

// Bounds on what an untrusted source may make the importer do. Not part of the cache key.
struct ImportLimits {
    std::size_t max_source_bytes = std::size_t{512} << 20;    // one file
    std::size_t max_total_bytes = std::size_t{1} << 30;       // source plus dependencies
    std::size_t max_json_bytes = std::size_t{32} << 20;
    std::size_t max_decoded_bytes = std::size_t{1} << 30;     // geometry and animation expanded from accessors
    std::size_t max_texture_bytes = std::size_t{1} << 30;     // decoded images, without mips
    std::size_t max_decoding_bytes = std::size_t{256} << 20;  // of images being worked on at once, all imports
    std::uint32_t max_image_dimension = 16384;
    std::size_t max_items = 100'000;                          // of any one glTF array
    std::size_t max_files = 4096;                             // external files of one source
    std::size_t max_triangles = 0;                            // of all meshes together; 0: no limit of its own
};

}  // namespace aether::assets
