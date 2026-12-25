// Where the clouds are, for the shadows that they cast on the ground: see lamp_picture.slang.
#pragma once
#include <cstdint>
#include <memory>

#include "aether/assets/types.h"

namespace aether::render {

// No asset has this number.
inline constexpr std::uint64_t kCloudMap = ~std::uint64_t{0};
// A square that repeats, made once: the large shapes of the sky's clouds (cover_map in cloud_noise.slang), each texel
// holding the share of all texels that are less cloudy than it. So the texels above 1 - cover are exactly that share.
std::shared_ptr<const assets::Model> cloud_map();

}
