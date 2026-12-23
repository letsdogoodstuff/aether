#pragma once

#include <string_view>

#include "aether/assets/settings.h"
#include "aether/core/error.h"
#include "aether/core/json_value.h"

namespace aether::assets {

inline constexpr std::uint32_t kImporterVersion = 1;  // raise when the same input cooks differently

// The JSON document of a .gltf or .glb, after checking the GLB framing and the JSON strictly.
Result<Json> gltf_document(std::string_view bytes, const ImportLimits& limits);

}  // namespace aether::assets
