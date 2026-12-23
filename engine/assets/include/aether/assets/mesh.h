#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "aether/assets/settings.h"
#include "aether/assets/types.h"
#include "aether/core/error.h"

namespace aether::assets {

// One primitive before processing: a triangle list, streams parallel to `positions`, optional ones
// empty. Missing normals are generated flat (as glTF requires), missing tangents with MikkTSpace.
struct PrimitiveInput {
    std::int32_t material = -1;
    std::vector<Vec3> positions, normals;
    std::vector<Float4> tangents;
    std::vector<Vec2> uv0, uv1;
    std::vector<Float4> colors;
    std::vector<std::array<std::uint16_t, 4>> joints;
    std::vector<Float4> weights;
    std::vector<std::uint32_t> indices;
};

// Deduplicates vertices, orders for cache and overdraw, and builds LODs, meshlets and the ray proxy.
// A stream that only some primitives have is filled with defaults in the others.
Result<MeshData> build_mesh(std::string name, std::span<PrimitiveInput> primitives, const ImportSettings& settings,
                            std::vector<Warning>& warnings);

}  // namespace aether::assets
