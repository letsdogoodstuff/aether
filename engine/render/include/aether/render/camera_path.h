#pragma once

// Cameras that move along a path, for videos.

#include <span>
#include <vector>

#include "aether/render/framing.h"

namespace aether::render {

struct PathKey {
    double time = 0;  // seconds, ascending
    Vec3 position{}, look_at{};
    float fov_y = 0.7f;
};
// Smooth through all keys, starting and ending at rest. Before the first and after the last key it stands still.
RenderCamera along(std::span<const PathKey> keys, double time);

// `camera` turned by `radians` around the vertical axis through `center`; positive moves it to its right.
RenderCamera orbit(const RenderCamera& camera, Vec3 center, float radians);

}  // namespace aether::render
