#pragma once

// Turning files into Models. Importing never reads anything but the bytes collected here, so the cache
// key covers exactly what was imported.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "aether/assets/settings.h"
#include "aether/assets/types.h"
#include "aether/core/error.h"
#include "aether/core/jobs.h"
#include "aether/platform/pages.h"

namespace aether::assets {

enum class SourceKind : std::uint8_t { gltf, image, stl };

struct SourceBundle {
    SourceKind kind = SourceKind::gltf;
    std::string path;                          // relative to the asset root, '/' separated
    platform::LargeString bytes;
    std::map<std::string, platform::LargeString> files;  // glTF URI as written -> content
    std::vector<std::string> dependencies;     // relative paths of those files, sorted
};

// ".gltf", ".glb", ".stl", ".png", ".jpg", ".jpeg" (any case).
bool is_importable(const std::filesystem::path& path);

// Reads a source and every file it references. URIs that leave `root` (directly, or through a
// symlink) fail with permission_denied. `referenced`, if given, receives the relative paths that the
// source names, also on failure, so that a watcher knows what to wait for.
Result<SourceBundle> read_source(const std::filesystem::path& root, const std::string& path,
                                 const ImportLimits& limits = {}, std::vector<std::string>* referenced = nullptr);

// SHA-256, as hex, of these bytes alone: the identity of a file, whatever imports it.
std::string content_digest(std::string_view bytes);

// SHA-256, as hex, of the importer version, the settings, the source and its dependencies.
std::string cache_key(const SourceBundle& bundle, const ImportSettings& settings);

// Asked before textures are decoded, with the bytes their RGBA8 mip chains will take. False gives a preview:
// each image is reduced to kPreviewTextureSize as soon as it is decoded, so that the full ones are never held,
// and the model carries a "texture_preview" warning. The caller imports again for the full textures.
class TextureStore;  // textures shared between imports (the database's)

inline constexpr std::uint32_t kPreviewTextureSize = 512;
using KeepUncompressed = std::function<bool(std::size_t bytes)>;

// Parses, converts and processes. `jobs`, if given, runs meshes and textures in parallel.
Result<Model> import_source(const SourceBundle& bundle, const ImportSettings& settings = {},
                            const ImportLimits& limits = {}, JobSystem* jobs = nullptr,
                            const KeepUncompressed& keep_uncompressed = {}, TextureStore* store = nullptr);

}  // namespace aether::assets
