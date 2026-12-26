#pragma once

// The layout of shaders/common.slang, sky.slang and air.slang.

#include <array>
#include <cstdint>

#include "aether/core/math.h"
#include "aether/rhi/types.h"

namespace aether::render::gpu {

using float4 = std::array<float, 4>;
using uint2 = std::array<std::uint32_t, 2>;
using float2 = std::array<float, 2>;

// Whether every member gets a value when a T is made. One that gets none holds what happened to be in memory, so blocks that are
// compared to find out whether anything changed would seem to change. Reading such a member is no constant expression.
template <class T>
consteval bool starts_defined() {
    T made;
    const T copy = made;
    return sizeof(copy) != 0;
}

struct Frame {
    Mat4 clip_from_world, clip_from_world_still, previous_clip_from_world;
    float4 eye, forward, right, up;
    uint2 size;
    float2 jitter;
    float exposure;
    std::uint32_t index, light_count, flags = 0;
};
static_assert(sizeof(Frame) == 288);

struct Instance {
    std::array<float4, 3> world, previous;
    std::uint32_t material, base_vertex;
    std::uint32_t posed = 0, posed_count = 0;
    std::uint32_t color = 0;
    std::uint32_t flags = 0;  // 1: only the camera sees it
    std::array<std::uint32_t, 2> pad{};
};
static_assert(sizeof(Instance) == 128);

struct SkinJob {  // skin.slang
    std::uint32_t source = 0, skin = 0, target = 0, count = 0, joints = 0, before = 0, hidden = 0, pad = 0;
};
static_assert(sizeof(SkinJob) == 32);

struct Material {
    float4 base_color, emissive;
    float roughness, metallic, normal_scale, occlusion_strength;
    std::array<float4, 5> uv_u, uv_v;  // these and the next in the order of SurfaceMaterial::Slot
    std::uint32_t flags = 0;
    float clear_depth = 0, wave_height = 0, foam = 0, flow = 0;
    std::uint32_t layer_first = 0, layer_count = 0;
    float border = 0;
    std::array<rhi::Descriptor, 5> textures{}, samplers{};
};
static_assert(sizeof(Material) == 320);

// A layer of ground, as gbuffer.slang reads it. w: roughness, scale, the seed of its borders, 0.
struct Ground {
    float4 color, second, knobs, emissive;  // emissive.w: patches
};
static_assert(sizeof(Ground) == 64);

struct Light {
    float4 position, direction, color, right, up;
    std::uint32_t type, casts_shadows, two_sided, shadow;  // two_sided, on a point or spot lamp: it throws `pattern`
    rhi::Descriptor pattern{}, pattern_sampler{};
};
static_assert(sizeof(Light) == 112);

struct ShadowView {
    float4 x, y, z, w, right, up;
    float texel, near, far;
    std::uint32_t kind;
};
static_assert(sizeof(ShadowView) == 112);

struct Sky {
    float4 sun{}, disk{}, light{}, scale{};
    std::uint32_t kind = 0;
    float stored = 1;
    float haze = 0, cover = 0;
    float4 low{0, 0, 1, 0};
};
static_assert(sizeof(Sky) == 96 && starts_defined<Sky>());

struct LocalAir {  // local_air.slang
    rhi::Descriptor seen{};
    float far = 0;
    std::uint32_t pad = 0;
};
struct Air {
    float4 fog{0, 1, 0, 0}, fog_color{}, sun{};
    LocalAir local{};
};
static_assert(sizeof(Air) == 64);

}  // namespace aether::render::gpu
