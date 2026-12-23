#pragma once

#include <vector>

#include "view.h"

namespace aether::render {

// Where lights need shadow maps. Sun views follow the camera; the others depend only on the scene.
struct ShadowView {
    gpu::ShadowView gpu;
    Frustum frustum;
};

inline constexpr std::uint32_t kCascades = 4;
inline constexpr std::uint32_t kSunMapSize = 2048;
inline constexpr std::uint32_t kMaxShadowedSuns = 2;
inline constexpr float kSunShadowReach = 300;  // metres from the camera

struct LocalShadows {
    std::vector<ShadowView> views;
    std::vector<std::uint32_t> first_view;  // per light of the scene, counting the sun views first; ~0 without
    std::uint32_t sun_views = 0;
    std::uint32_t size = 0;                 // of a map: smaller with many lights, to stay within 96 MB
    std::uint32_t without = 0;              // lights that should cast shadows but do not
};
LocalShadows local_shadows(const RenderScene& scene, std::uint32_t light_count);

// kCascades views for each directional light with shadows.
std::vector<ShadowView> sun_shadows(const RenderScene& scene, const RenderCamera& camera, float aspect);

}  // namespace aether::render
