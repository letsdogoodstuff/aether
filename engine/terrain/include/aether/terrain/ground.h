#pragma once

// A layer of ground that is painted pixel by pixel: two tones, and a pattern of soft patches, fine grain, rock bands and
// bumps. Used by Material.layers, by the materials of a Terrain and by the renderer. The pattern lies in the mesh's own
// coordinates, in metres.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "aether/core/error.h"
#include "aether/core/json.h"

namespace aether::terrain {

struct GroundLayer {
    std::array<float, 3> color{0.5f, 0.5f, 0.5f}, second{0.5f, 0.5f, 0.5f};  // linear; broad soft patches run between them
    float roughness = 0.9f;
    float scale = 2.5f;                 // metres, across a patch of tone; the usual 2.5 costs the fewest reads
    float grain = 0.25f;                // 0 to 1: fine detail within about 8 m of the eye, in bump and a little in colour
    float strata = 0;                   // 0 to 1: bands that follow the height
    float bump = 0.5f;                  // 0 to 1: how much the pattern tilts the surface
    float patches = 0;                  // 0 to 1: patches of lighter and darker, a few metres across, and tufts where there are no bands
    std::array<float, 3> emissive{};    // nits
    std::uint32_t id = 0;               // of its borders' noise, so that neighbouring meshes tear a border alike
    friend bool operator==(const GroundLayer&, const GroundLayer&) = default;
};

constexpr std::size_t kMostLayers = 8;  // of one material

// "grass", "earth", "rock", "sand" or "snow"; nothing for another word.
std::optional<GroundLayer> ground_of(std::string_view kind);
// {kind?, base_color?, second_color?, roughness?, scale?, grain?, strata?, bump?, emissive_color?, emissive_nits?}: a
// kind or a base_color there must be. A wrong field is named, an unknown one refused.
Result<GroundLayer> parse_ground_layer(const Json& given, const std::string& path);

}  // namespace aether::terrain
