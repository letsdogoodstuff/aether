#pragma once

#include "aether/render/render_scene.h"
#include "gpu_types.h"

namespace aether::render {

// World to clip space with reversed depth: 1 at the near plane, 0 at the far plane. `jitter` moves the sample position,
// in pixels, y down.
Mat4 clip_from_world(const RenderCamera& camera, const Mat4& camera_to_world, std::uint32_t width, std::uint32_t height, gpu::float2 jitter = {});
gpu::Frame make_frame(const RenderCamera& camera, std::uint32_t width, std::uint32_t height, gpu::float2 jitter, float exposure,
                      std::uint32_t index, std::uint32_t light_count);
// Scale from nits to stored values: white is 1.2 * 2^EV100 nits (saturation-based sensitivity, ISO 12232).
float exposure_scale(float ev100);
gpu::float2 frame_jitter(std::uint32_t index);  // within half a pixel; the first is the pixel centre

struct Frustum {
    std::array<std::array<float, 4>, 6> planes;  // inside is positive
    explicit Frustum(const Mat4& clip);
    bool touches(const Bounds& bounds) const;
};

}  // namespace aether::render
