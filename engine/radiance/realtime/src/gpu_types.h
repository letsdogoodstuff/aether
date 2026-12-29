#pragma once

// The layout of shaders/radiance/realtime/gi.slang and gi_cache.slang. create() compares it with the shaders' reflection, and
// tests/shader/blocks_test.cpp without a GPU.

#include <array>
#include <cstddef>
#include <cstdint>

#include "aether/core/math.h"
#include "aether/radiance/rt_scene.h"
#include "aether/rhi/shader.h"

namespace aether::radiance::gpu {

using float2 = std::array<float, 2>;
using float4 = std::array<float, 4>;
using uint2 = std::array<std::uint32_t, 2>;

struct Cache {
    rhi::Descriptor tags, keys, touched, updated, points, light, counters, history, links, lots;
    float4 eye{};
    float level_distance = 0;
    std::uint32_t bucket_mask = 0, frame = 0, pad = 0;
};
static_assert(sizeof(Cache) == 112);

struct View {
    Mat4 clip_from_world, previous_clip_from_world;
    float4 eye{}, forward{}, right{}, up{};
    uint2 size{};
    float2 jitter{};
};
static_assert(sizeof(View) == 208);

struct Relit {
    float4 place{};
    float strength = 0, moved = 0;
    std::uint32_t first = 0, last = 0;
};
constexpr std::size_t kMaxRelit = 32;
struct Swept {
    std::array<float, 3> low{};
    float reach = 0;
    std::array<float, 3> high{};
    std::uint32_t last = 0;
};
static_assert(sizeof(Swept) == 32);
constexpr std::size_t kMaxSwept = 16;

constexpr std::uint32_t kSpacing = 16, kWideSpacing = 24;
constexpr uint2 probe_grid(std::uint32_t width, std::uint32_t height, std::uint32_t spacing) {
    return {1 + (width - 1) / spacing, 1 + (height - 1) / spacing};  // validated, nonzero dimensions
}
// R2 picks a position inside each tile. The high word gives the original top four bits exactly at spacing 16.
constexpr uint2 probe_offset(std::uint32_t frame, std::uint32_t spacing) {
    const std::uint32_t x = 0x80000000u + frame * 3242174889u, y = 0x80000000u + frame * 2447445414u;
    const auto scale = [spacing](std::uint32_t u) { return static_cast<std::uint32_t>((std::uint64_t{u} * spacing) >> 32); };
    return {scale(x), scale(y)};
}

struct Gi {
    RtSceneView scene;
    Cache cache;
    View view;
    rhi::Descriptor depth, normal, albedo, surface, motion;
    rhi::Descriptor waiting, chosen;
    rhi::Descriptor probes, previous_probes, tiles, probe_counters, rays, hits, radiance, filtered, previous_radiance, harmonics, aimed, aiming, texel_basis, held, glows, gaps, agreed;
    rhi::Descriptor gathered, gathered_out, change, change_out, old_change, history, history_out, trend, trend_out, old_surface, surface_out, view_out;
    std::uint32_t frame = 0, reset = 0;
    uint2 grid{}, offset{}, previous_offset{};
    std::uint32_t max_adaptive = 0, bounce_rays = 0, shown = 0, flags = 0;
    float scale = 1, max_history = 0;
    std::uint32_t relit = 0, sky_changed = 0, relit_lights = 0, relit_emitters = 0;
    std::uint32_t switched = 0, swept_count = 0, unswept = 0, glow_count = 0;
    std::uint32_t spacing = kSpacing;
    float inverse_spacing = 1.0f / kSpacing;
    std::array<Relit, kMaxRelit> relits{};
    std::array<Swept, kMaxSwept> swept{};
};
static_assert(offsetof(Gi, relits) % 16 == 0);  // as the shader places an array of blocks with a float4

struct Manage {
    Cache cache;
    rhi::Descriptor waiting, chosen;
    std::uint32_t budget = 0, keep_frames = 0, active_frames = 0, pad = 0;
};
static_assert(sizeof(Manage) == 144);

constexpr std::uint32_t kRays = 64, kTileSlots = 16, kAimed = 2;
constexpr std::uint32_t kTileWords = kTileSlots + 1 + 2;  // list and two placement counters at the end of the buffer
// Places per bucket of the cache. With 8, a table that is 55 % full, as in a village, had no room for 1 cell in 70.
constexpr std::uint32_t kSlots = 16;
constexpr std::uint32_t kCacheCounters = 80, kListArgs = 8 * 4, kLightArgs = 12 * 4;
constexpr std::uint32_t kProbeCounters = 16, kProbeAimArgs = 5 * 4, kProbeArgs = 8 * 4;

#define F(member) AETHER_HOST_FIELD(Gi, member)
#define M(member) AETHER_HOST_FIELD(Manage, member)
inline Result<void> check_layout(const rhi::ShaderProgram& program) {
    for (const rhi::ShaderBinding& block : program.bindings) {
        Result<void> same;
        if (block.name == "gi")
            same = rhi::check_block(block, sizeof(Gi), {F(scene), F(cache), F(view), F(depth), F(normal), F(albedo), F(surface), F(motion), F(waiting), F(chosen),
            F(probes), F(previous_probes), F(tiles), F(probe_counters), F(rays), F(hits), F(radiance), F(filtered), F(previous_radiance), F(harmonics), F(aimed), F(aiming), F(texel_basis), F(held), F(glows), F(gaps), F(agreed),
            F(gathered), F(gathered_out), F(change), F(change_out), F(old_change), F(history), F(history_out), F(trend), F(trend_out), F(old_surface), F(surface_out),
            F(view_out), F(frame), F(reset), F(grid), F(offset), F(previous_offset), F(max_adaptive), F(bounce_rays), F(shown), F(flags), F(scale), F(max_history), F(relit), F(sky_changed), F(relit_lights), F(relit_emitters), F(switched), F(swept_count), F(unswept), F(glow_count), F(spacing), F(inverse_spacing), F(relits), F(swept)});
        else if (program.name == "gi_cache_manage" && block.name == "params")
            same = rhi::check_block(block, sizeof(Manage), {M(cache), M(waiting), M(chosen), M(budget), M(keep_frames), M(active_frames), M(pad)});
        else
            same = fail(ErrorCode::internal, "shader " + program.name + " has a block that no C++ struct is known for", block.name);
        if (!same) return same;
    }
    return {};
}
#undef F
#undef M

}  // namespace aether::radiance::gpu
