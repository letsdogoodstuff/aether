#pragma once

// Viewpoints that are not entities.

#include "aether/render/render_scene.h"

namespace aether::render {

// A perspective camera at `from`, upright, looking at `at`. It shows what is 5 cm to 10 km away.
RenderCamera look_at(Vec3 from, Vec3 at, float fov_y = 0.7f);
// Far enough along `direction` from the middle of `bounds` to show all of it.
RenderCamera frame(const Bounds& bounds, Vec3 direction, float fov_y, float aspect);
// What a picture of the scene should show: everything but things far larger than all the rest, such as the ground.
// Empty without anything to draw.
std::optional<Bounds> subject(const RenderScene& scene);

}  // namespace aether::render
