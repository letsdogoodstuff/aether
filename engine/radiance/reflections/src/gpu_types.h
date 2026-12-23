#pragma once

// The layout of shaders/radiance/reflections/refl.slang. create() compares it with the shaders' reflection.

#include <array>
#include <cstdint>

#include "aether/core/math.h"
#include "aether/radiance/realtime.h"
#include "aether/radiance/rt_scene.h"

namespace aether::radiance::gpu_refl {

using float2 = std::array<float, 2>;
using float4 = std::array<float, 4>;
using uint2 = std::array<std::uint32_t, 2>;

struct View {
    Mat4 clip_from_world;
    float4 eye{}, forward{}, right{}, up{};
};
static_assert(sizeof(View) == 128);

struct Refl {
    RtSceneView scene;
    GiLookupView gi;
    View view, previous;
    rhi::Descriptor depth, normal, albedo, surface, motion;
    rhi::Descriptor rays, counters, blurred, kernel, onward, tiles;
    rhi::Descriptor traced, traced_out, traced_ray, traced_ray_out, traced_motion, traced_motion_out;
    rhi::Descriptor history, history_out, trend, trend_out, packed, old_packed, packed_out, result, result_out, view_out, linear, table, table_out;
    uint2 size{};
    float2 jitter{}, previous_jitter{};
    std::uint32_t frame = 0, reset = 0;
    std::uint32_t max_rays = 0, resolve_samples = 0, probe_samples = 0, flags = 0;
    float max_history = 0, scale = 1;
    std::uint32_t shown = 0, relit = 0;
    std::uint32_t bounces = 0, tile_count = 0, max_onward = 0, moving = 0;
};

constexpr std::uint32_t kStillRelit = 8;  // see refl.slang
constexpr std::uint32_t kMapTexels = 64, kTaps = 9, kOnwardBytes = 52, kProbeSpacing = 16;  // of refl.slang and the realtime GI
constexpr std::uint32_t kCounters = 28, kArgs = 4 * 4, kRayTileArgs = 12 * 4, kRoughTileArgs = 16 * 4, kOnwardArgs = 24 * 4;

}  // namespace aether::radiance::gpu_refl
