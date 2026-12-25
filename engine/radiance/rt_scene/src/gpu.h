#pragma once

// The layout of shaders/radiance/rt_scene/rt_scene.slang.

#include <array>
#include <cstddef>
#include <cstdint>

#include "aether/radiance/rt_scene.h"

namespace aether::radiance::gpu {

using float4 = std::array<float, 4>;
using uint2 = std::array<std::uint32_t, 2>;

struct Instance {
    std::array<float4, 3> world{}, previous{};
    std::uint32_t first_geometry = 0, flags = 0, generation = 0, pad = 0;
};
static_assert(sizeof(Instance) == 112);

struct Geometry {
    rhi::Descriptor data;
    std::uint32_t indices = 0, positions = 0, attributes = 0, material = 0, first_emissive = 0, previous = 0;
};
static_assert(sizeof(Geometry) == 32);

struct Material {
    float4 base_color{}, emissive{};
    float roughness = 0, metallic = 0, specular = 0, alpha_cutoff = 0;
    float4 uv_u{}, uv_v{};
    rhi::Descriptor base_color_texture, surface_texture, emissive_texture, sampler;
    std::uint32_t flags = 0;
    float emissive_texels = 0, clear_depth = 0;
    std::uint32_t pad = 0;
};
static_assert(sizeof(Material) == 128);

struct Light {
    float4 position{}, direction{}, color{}, right{}, up{};
    std::uint32_t type = 0, casts_shadows = 0, two_sided = 0, camera_visible = 0;  // two_sided, on a point or spot lamp: it throws `pattern`
    rhi::Descriptor pattern{}, pattern_sampler{};
};
static_assert(sizeof(Light) == 112);

struct Emissive {
    float4 origin{}, edge1{}, edge2{}, radiance{};
    std::uint32_t alias = 0, instance = 0, geometry = 0, primitive = 0;
};
static_assert(sizeof(Emissive) == 80);

struct Change {
    float4 low{}, high{};
    std::uint32_t kind = 0, slot = 0;
    uint2 pad{};
};
static_assert(sizeof(Change) == 48);

struct SkyTexel {
    float keep = 1;
    std::uint32_t alias = 0;
    float density = 0;
    std::uint32_t pad = 0;
};
static_assert(sizeof(SkyTexel) == 16);

struct AlphaTables {
    rhi::Descriptor instances, geometries, materials, colors;  // colors: zero without any
};

static_assert(sizeof(RtSceneView) == 160);
static_assert(offsetof(RtSceneView, sky_radiance) == 96 && offsetof(RtSceneView, sky_kind) == 112 && offsetof(RtSceneView, emissive_power) == 144);

}  // namespace aether::radiance::gpu
