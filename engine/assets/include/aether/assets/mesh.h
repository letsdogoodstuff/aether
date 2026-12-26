#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "aether/assets/settings.h"
#include "aether/assets/types.h"
#include "aether/core/error.h"
#include "aether/core/jobs.h"

namespace aether::assets {

// One primitive before processing: a triangle list, streams parallel to `positions`, optional ones
// empty. Missing normals are generated flat (as glTF requires), missing tangents with MikkTSpace
// where there are UVs; a mesh without any UVs gets no tangents.
struct PrimitiveInput {
    std::int32_t material = -1;
    LargeVector<Vec3> positions, normals;
    LargeVector<Float4> tangents;
    LargeVector<Vec2> uv0, uv1;
    LargeVector<Float4> colors;
    LargeVector<std::array<std::uint16_t, 4>> joints;
    LargeVector<Float4> weights;
    LargeVector<std::uint32_t> indices;
};

// Deduplicates vertices, orders for cache and overdraw, and builds the LODs.
// A stream that only some primitives have is filled with defaults in the others. With `jobs` the levels of a large part
// are made side by side; the result is the same, byte for byte.
Result<MeshData> build_mesh(std::string name, std::span<PrimitiveInput> primitives, const ImportSettings& settings,
                            std::vector<Warning>& warnings, JobSystem* jobs = nullptr);

}  // namespace aether::assets
