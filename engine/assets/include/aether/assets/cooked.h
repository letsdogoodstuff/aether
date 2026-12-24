#pragma once

// The cooked file: a header with magic, version, key, size and checksum, then the Model.

#include <functional>
#include <string>
#include <string_view>

#include "aether/assets/types.h"
#include "aether/core/error.h"

namespace aether::assets {

inline constexpr std::uint32_t kCookedVersion = 5;

struct Cooked {
    std::string key;  // the cache key it was written with
    Model model;
};

platform::LargeString write_cooked(const Model& model, std::string_view key);
// The same without the bytes of the textures `elsewhere` accepts: they have files of their own, and whoever reads the
// model fills them in from there (read_cooked returns such a texture with the sizes of its levels only).
platform::LargeString write_cooked(const Model& model, std::string_view key,
                                   const std::function<bool(const TextureData&)>& elsewhere);
// Bounds-checked and validated: a returned Model has no out-of-range index, offset or enum.
Result<Cooked> read_cooked(std::string_view bytes);
// The checks read_cooked applies to a Model.
Result<void> check_model(const Model& model);

}  // namespace aether::assets
