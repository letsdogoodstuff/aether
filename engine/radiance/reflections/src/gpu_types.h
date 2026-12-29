#pragma once

// The layout of shaders/radiance/reflections/refl.slang. create() compares it with the shaders' reflection, and
// tests/shader/blocks_test.cpp without a GPU.

#include <array>
#include <cstdint>

#include "aether/core/math.h"
#include "aether/radiance/realtime.h"
#include "aether/radiance/rt_scene.h"
#include "aether/rhi/shader.h"

namespace aether::radiance::gpu_refl {

using float2 = std::array<float, 2>;
using float4 = std::array<float, 4>;
using uint2 = std::array<std::uint32_t, 2>;

struct View {
    Mat4 clip_from_world;
    float4 eye{}, forward{}, right{}, up{};
};
static_assert(sizeof(View) == 128);

struct alignas(16) Refl {
    RtSceneView scene;
    GiLookupView gi;
    View view, previous;
    rhi::Descriptor depth, normal, albedo, surface, motion, light_change, irradiance;
    rhi::Descriptor rays, counters, blurred, kernel, onward, tiles, kinds, old_kinds;
    rhi::Descriptor traced, traced_out, traced_ray, traced_ray_out, traced_motion, traced_motion_out;
    rhi::Descriptor history, history_out, trend, trend_out, soft, soft_out, packed, old_packed, packed_out, result, result_out, view_out, linear, table, table_out;
    uint2 size{};
    float2 jitter{}, previous_jitter{};
    std::uint32_t frame = 0, reset = 0;
    std::uint32_t max_rays = 0, resolve_samples = 0, probe_samples = 0, flags = 0;
    float max_history = 0, scale = 1;
    std::uint32_t shown = 0, relit = 0;
    std::uint32_t bounces = 0, tile_count = 0, max_onward = 0, moving = 0;
};

constexpr std::uint32_t kStillRelit = 8;  // see refl.slang
constexpr std::uint32_t kMapTexels = 64, kTaps = 9, kOnwardBytes = 52;  // of refl.slang and the realtime GI
constexpr std::uint32_t kCounters = 32, kArgs = 4 * 4, kRayTileArgs = 12 * 4, kRoughTileArgs = 16 * 4, kOnwardArgs = 24 * 4, kSoftTileArgs = 28 * 4;

#define F(member) AETHER_HOST_FIELD(Refl, member)
inline Result<void> check_layout(const rhi::ShaderProgram& program) {
    for (const rhi::ShaderBinding& block : program.bindings) {
        if (block.name != "refl") return fail(ErrorCode::internal, "shader " + program.name + " has a block that no C++ struct is known for", block.name);
        if (auto same = rhi::check_block(block, sizeof(Refl), {F(scene), F(gi), F(view), F(previous), F(depth), F(normal), F(albedo), F(surface), F(motion), F(light_change), F(irradiance), F(rays), F(counters), F(blurred), F(kernel), F(onward), F(tiles), F(kinds), F(old_kinds),
            F(traced), F(traced_out), F(traced_ray), F(traced_ray_out), F(traced_motion), F(traced_motion_out), F(history), F(history_out), F(trend), F(trend_out), F(soft), F(soft_out), F(packed), F(old_packed), F(packed_out), F(result), F(result_out), F(view_out), F(linear), F(table), F(table_out), F(size), F(jitter), F(previous_jitter),
            F(frame), F(reset), F(max_rays), F(resolve_samples), F(probe_samples), F(flags), F(max_history), F(scale), F(shown), F(relit), F(bounces), F(tile_count), F(max_onward), F(moving)}); !same) return same;
    }
    return {};
}
#undef F

}  // namespace aether::radiance::gpu_refl
