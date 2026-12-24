#pragma once

// The order in which surfaces that let light through are drawn over each other.

#include <cstdint>
#include <span>
#include <vector>

#include "aether/render/mesh.h"

namespace aether::render {

// Numbers into `bounds`, from the farthest to the nearest as seen from `eye`. Where a plane along two axes parts two boxes, the
// one on the side of the eye comes later, whatever their size: a bottle on a wide table of water is in front of it even where the
// middle of the water is nearer. Else the distance of their centres decides. With more than kPartedAtMost boxes, for all.
inline constexpr std::size_t kPartedAtMost = 512;
std::vector<std::uint32_t> far_to_near(std::span<const Bounds> bounds, Vec3 eye);

}  // namespace aether::render
