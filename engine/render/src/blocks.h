#pragma once

// The parameter block of each shader file, checked against its reflection when it is loaded.

#include <array>
#include <string_view>

#include "aether/radiance/realtime.h"
#include "aether/rhi/device.h"
#include "gpu_types.h"

namespace aether::render::blocks {

using rhi::Descriptor;
#define F(member) AETHER_HOST_FIELD(Self, member)

struct BrdfTable {
    Descriptor target{};
    using Self = BrdfTable;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(target)}); }
};

struct SkyTables {
    gpu::float4 sun{}, haze{};
    Descriptor transmittance{}, scattering{}, clamped{}, target{};
    std::uint32_t first_row = 0;
    std::array<std::uint32_t, 3> end_padding{};
    using Self = SkyTables;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(sun), F(haze), F(transmittance), F(scattering), F(clamped), F(target), F(first_row)});
    }
};

struct SkyLight {
    gpu::Sky sky{};
    Descriptor panorama{}, clamped{}, state{}, map{};
    std::uint32_t first_layer = 0, first_row = 0, end_row = 32;  // all rows
    std::uint32_t end_padding = 0;  // blocks end at a multiple of 16 bytes
    using Self = SkyLight;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(sky), F(panorama), F(clamped), F(state), F(map), F(first_layer), F(first_row), F(end_row)});
    }
};

struct SkyBlend {
    Descriptor from_panorama{}, from_map{}, from_state{}, to_panorama{}, to_map{}, to_state{}, panorama{}, map{}, state{};
    float share = 1;
    std::uint32_t end_padding = 0;
    using Self = SkyBlend;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(from_panorama), F(from_map), F(from_state), F(to_panorama), F(to_map), F(to_state), F(panorama), F(map), F(state), F(share)});
    }
};

struct MeshVertices {  // vertices.slang
    Descriptor positions{}, attributes{}, posed{}, colors{};
};
struct Skin {
    static constexpr std::uint32_t kRow = 1024;
    Descriptor groups{}, jobs{}, matrices{}, positions{}, attributes{}, posed{};
    std::uint32_t group_count = 0, end_padding = 0;
    using Self = Skin;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(groups), F(jobs), F(matrices), F(positions), F(attributes), F(posed), F(group_count)});
    }
};
struct Geometry {
    gpu::Frame frame{};
    Descriptor instances{}, visible{}, materials{};
    MeshVertices vertices{};
    float footprint = 1, bias = 0;  // other blocks go on behind it, at 16 bytes
};
struct GBuffer {
    Geometry geometry{};
    rhi::Descriptor noise{}, noise_sampler{}, layers{};
    std::uint64_t pad = 0;  // the block ends on 16 bytes
    using Self = GBuffer;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(geometry), F(noise), F(noise_sampler), F(layers)}); }
};

struct DirectInputs {
    gpu::Frame frame{};
    Descriptor lights{}, depth{}, normal{}, albedo{}, surface{}, brdf_table{}, clamped{}, target{};
};
struct LampMemory {
    Descriptor before{}, after{}, wanted{}, told{}, motion{}, showed{}, shows{};
    gpu::uint2 tiles{};
    std::uint32_t words = 0, others = 0, turn = 0, forget = 0, boxes = 0, still = 0;
    gpu::float2 jitter{};
};
struct DirectRays {
    radiance::RtSceneView scene{};
    DirectInputs inputs{};
    LampMemory memory{};  // only the entries that remember lamps read it
    using Self = DirectRays;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(scene), F(inputs), F(memory)}); }
};
struct RtSky {
    gpu::Sky sky{};
    Descriptor state{}, panorama{}, clamped{}, target{};
    gpu::uint2 size{}, pad{};
    using Self = RtSky;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(sky), F(state), F(panorama), F(clamped), F(target), F(size), F(pad)});
    }
};

struct DirectMaps {
    DirectInputs inputs{};
    Descriptor views{}, sun_maps{}, local_maps{}, compare{};
    std::uint32_t sun_views = 0, enabled = 1;
    std::uint64_t end_padding = 0;
    using Self = DirectMaps;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(inputs), F(views), F(sun_maps), F(local_maps), F(compare), F(sun_views), F(enabled)});
    }
};
// Surfaces that let light through, see glass_pass.slang.
struct GlassInputs {
    Geometry geometry{};
    gpu::Sky sky{};
    gpu::Air air{};
    Descriptor state{}, lights{}, panorama{}, map{}, brdf_table{}, clamped{}, air_light{}, around{};
    std::uint32_t flags = 0;
    float time = 0;
    Descriptor depth{}, direct{}, indirect{}, emissive{}, old_lit{};
    gpu::float2 range{};
    std::uint32_t remembers = 0, feet = 0;
    float passed = 0;
    std::array<std::uint32_t, 3> pad{};
    std::array<gpu::float4, 8> foot{};
};
struct GlassRays {
    radiance::RtSceneView scene{};
    GlassInputs inputs{};
    using Self = GlassRays;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(scene), F(inputs)}); }
};
struct GlassMaps {
    GlassInputs inputs{};
    Descriptor views{}, sun_maps{}, local_maps{}, compare{};
    std::uint32_t sun_views = 0, enabled = 1;
    std::uint64_t end_padding = 0;
    using Self = GlassMaps;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(inputs), F(views), F(sun_maps), F(local_maps), F(compare), F(sun_views), F(enabled)});
    }
};
struct GlassGather {
    radiance::RtSceneView scene{};
    radiance::GiLookupView gi{};
    gpu::Frame frame{};
    gpu::Air air{};
    Descriptor depth{}, clamped{}, before{}, grid{}, around{}, air_light{}, nearest{}, matt{}, layer{}, old_light{}, old_mirror{}, new_light{}, new_mirror{}, lit{}, lights{};
    std::uint32_t turn = 0, known = 0;
    float limit = 1, quick = 1;
    gpu::float2 range{}, before_range{};
    std::uint32_t calm = 0, end = 0;
    using Self = GlassGather;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(scene), F(gi), F(frame), F(air), F(depth), F(clamped), F(before), F(grid), F(around), F(air_light),
                                                  F(nearest), F(matt), F(layer), F(old_light), F(old_mirror), F(new_light), F(new_mirror), F(lit), F(lights), F(turn), F(known), F(limit), F(quick), F(range),
                                                  F(before_range), F(calm), F(end)});
    }
};

struct LocalAirGrid {
    radiance::RtSceneView scene{};
    gpu::Frame frame{};
    gpu::Sky sky{};
    Descriptor volumes{}, lights{}, state{}, around{}, clamped{}, depth{}, reaches{}, reach{}, before{}, light{}, lit{}, seen{}, glow{}, glowing{};
    std::uint32_t count = 0, flags = 0, turn = 0, known = 0;
    float far = 0, far_before = 0, limit = 1;
    std::uint32_t pad = 0;
    gpu::float2 range{};
    std::uint32_t pad1 = 0, pad2 = 0;
    using Self = LocalAirGrid;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(scene), F(frame), F(sky), F(volumes), F(lights), F(state), F(around), F(clamped), F(depth), F(reaches), F(reach), F(before), F(light), F(lit), F(seen), F(glow), F(glowing),
                                                  F(count), F(flags), F(turn), F(known), F(far), F(far_before), F(limit), F(pad), F(range), F(pad1), F(pad2)});
    }
};
struct SpecksDraw {
    gpu::Frame frame{};
    gpu::Air air{};
    Descriptor emitters{}, lit{}, depth{}, clamped{}, air_light{};
    std::array<float, 2> depth_scale{1, 1}, depth_shift{};
    float around = 0.5f, end_padding = 0;
    using Self = SpecksDraw;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(frame), F(air), F(emitters), F(lit), F(depth), F(clamped), F(air_light), F(depth_scale), F(depth_shift), F(around)}); }
};
struct SpecksLight {
    radiance::RtSceneView scene{};
    gpu::Frame frame{};
    gpu::Sky sky{};
    Descriptor emitters{}, lights{}, state{}, around{}, clamped{}, lit{};
    std::uint32_t emitter = 0, count = 0, flags = 0, pad = 0;
    gpu::float2 range{};
    std::uint32_t pad1 = 0, pad2 = 0;
    using Self = SpecksLight;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(scene), F(frame), F(sky), F(emitters), F(lights), F(state), F(around), F(clamped), F(lit), F(emitter), F(count), F(flags), F(pad), F(range), F(pad1), F(pad2)});
    }
};

struct ShadowMap {
    gpu::ShadowView view{};
    Descriptor instances{}, visible{};
    MeshVertices vertices{};
    Descriptor materials{};
    std::uint64_t end_padding = 0;
    using Self = ShadowMap;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(view), F(instances), F(visible), F(vertices), F(materials)});
    }
};

struct Occlusion {
    gpu::Frame frame{};
    float radius = 1;
    std::uint32_t turn = 0, has_history = 0, still = 0;
    Descriptor depth{}, normal{}, motion{}, distances{}, found{}, history{}, corners{}, target{}, picked{}, albedo{};
    using Self = Occlusion;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(frame), F(radius), F(turn), F(has_history), F(still), F(depth), F(normal), F(motion), F(distances), F(found), F(history), F(corners),
                                                  F(target), F(picked), F(albedo)});
    }
};

struct Openness {
    radiance::RtSceneView scene{};
    gpu::Frame frame{};
    Descriptor depth{}, normal{}, cells{}, target{};
    gpu::uint2 tiles{};
    std::uint32_t turn = 0, limit = 0;
    using Self = Openness;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(scene), F(frame), F(depth), F(normal), F(cells), F(target), F(tiles), F(turn), F(limit)});
    }
};

struct Ambient {
    gpu::Frame frame{};
    gpu::Sky sky{};
    Descriptor state{}, panorama{}, map{}, depth{}, normal{}, albedo{}, surface{}, occlusion{}, brdf_table{}, clamped{}, target{}, openness{};
    std::uint32_t turn = 0, flags = 0;  // flags: 1 openness is there, 2 occlusion is, 4 and keeps its negative values
    Descriptor clear{};
    using Self = Ambient;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(frame), F(sky), F(state), F(panorama), F(map), F(depth), F(normal), F(albedo), F(surface),
                                                  F(occlusion), F(brdf_table), F(clamped), F(target), F(openness), F(turn), F(flags), F(clear)});
    }
};

struct Bounced {
    gpu::Frame frame{};
    std::array<std::uint32_t, 4> style{};
    gpu::Sky sky{};
    Descriptor state{}, panorama{}, map{}, depth{}, normal{}, albedo{}, surface{}, gathered{}, brdf_table{}, clamped{}, target{}, reflected{};
    using Self = Bounced;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(frame), F(style), F(sky), F(state), F(panorama), F(map), F(depth), F(normal), F(albedo), F(surface),
                                                  F(gathered), F(brdf_table), F(clamped), F(target), F(reflected)});
    }
};

struct Aerial {
    gpu::Frame frame{};
    gpu::Sky sky{};
    gpu::Air air{};
    Descriptor transmittance{}, scattering{}, state{}, clamped{}, target{};
    std::array<std::uint32_t, 2> end_padding{};
    using Self = Aerial;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(frame), F(sky), F(air), F(transmittance), F(scattering), F(state), F(clamped), F(target)});
    }
};

struct CloudLayer {  // part of the next two
    gpu::Sky sky{};
    gpu::float4 over{};
    Descriptor state{}, panorama{}, transmittance{}, base{}, detail{}, map{}, clamped{}, repeats{};
};
struct CloudSky {
    CloudLayer layer{};
    Descriptor target{};
    gpu::uint2 size{};
    std::uint32_t first_row = 0;
    std::array<std::uint32_t, 3> end_padding{};
    using Self = CloudSky;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(layer), F(target), F(size), F(first_row)}); }
};
struct Clouds {
    gpu::Frame frame{};
    CloudLayer layer{};
    gpu::float2 moved{};
    float rescale = 1;
    std::uint32_t turn = 0, flags = 0, pad = 0;
    Descriptor depth{}, traced{}, history{}, ages{}, clamped{}, target{}, ages_target{};
    using Self = Clouds;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(frame), F(layer), F(moved), F(rescale), F(turn), F(flags), F(pad), F(depth), F(traced), F(history), F(ages), F(clamped), F(target), F(ages_target)});
    }
};
struct CloudNoise {
    Descriptor volume{}, map{};
    std::uint32_t size = 0, end_padding = 0;
    using Self = CloudNoise;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(volume), F(map), F(size)}); }
};

struct alignas(16) Combine {
    gpu::Frame frame{};
    std::array<std::uint32_t, 4> style{};
    gpu::float4 shade{}, response{}, haze{};
    gpu::Sky sky{};
    gpu::Air air{};
    Descriptor state{}, panorama{}, clamped{}, depth{}, direct{}, indirect{}, emissive{}, motion{}, sum{}, air_light{}, clouds{};
    std::uint32_t average = 1, half_floats = 0;
    Descriptor layer{}, nearest{}, normal{}, albedo{}, surface{}, gathered{}, reflected{}, brdf_table{}, unlit{};
    std::uint32_t covered = 0, soft_sun = 0;
    Descriptor lights{};
    using Self = Combine;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(frame), F(style), F(shade), F(response), F(haze), F(sky), F(air), F(state), F(panorama), F(clamped), F(depth), F(direct), F(indirect), F(emissive),
                                                  F(motion), F(sum), F(air_light), F(clouds), F(average), F(half_floats), F(layer), F(nearest),
                                                  F(normal), F(albedo), F(surface), F(gathered), F(reflected), F(brdf_table), F(unlit), F(covered), F(soft_sun), F(lights)});
    }
};

struct Temporal {
    gpu::Frame frame{};
    std::uint32_t has_history = 0, still = 0;
    float rescale = 1, least = 0;
    Descriptor current{}, depth{}, motion{}, surface{}, history{}, clamped{}, target{}, reactive{};
    std::uint32_t has_reactive = 0, end_padding[3]{};
    using Self = Temporal;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(frame), F(has_history), F(still), F(rescale), F(least), F(current), F(depth), F(motion), F(surface), F(history), F(clamped), F(target), F(reactive), F(has_reactive)});
    }
};

struct Upscale {
    gpu::uint2 drawn{}, shown{};
    gpu::float2 jitter{};
    std::uint32_t has_history = 0, still = 0;
    float rescale = 1, least = 0, counts = 0, toward = 0;
    Descriptor current{}, depth{}, motion{}, surface{}, history{}, other{}, clamped{}, target{}, reactive{};
    std::uint32_t has_reactive = 0, end_padding = 0;
    using Self = Upscale;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(drawn), F(shown), F(jitter), F(has_history), F(still), F(rescale), F(least), F(counts), F(toward), F(current), F(depth), F(motion), F(surface), F(history), F(other), F(clamped), F(target), F(reactive), F(has_reactive)});
    }
};

struct Painted {
    gpu::Frame frame{};
    Descriptor color{}, depth{}, normal{}, motion{};
    gpu::float2 jitter_before{};
    float glow = 1;
    std::uint32_t pad = 0;
    using Self = Painted;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(frame), F(color), F(depth), F(normal), F(motion), F(jitter_before), F(glow), F(pad)}); }
};
struct Present {
    Descriptor picture{};
    gpu::uint2 size{};
    using Self = Present;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(picture), F(size)}); }
};

struct Overlay {
    Descriptor quads{}, atlas{}, image{};
    gpu::float2 size{};
    std::uint32_t first = 0, unused = 0;
    using Self = Overlay;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(quads), F(atlas), F(image), F(size), F(first), F(unused)}); }
};

struct Display {
    gpu::uint2 size{};
    float to_nits = 1, gain = 1;
    std::uint32_t curve = 0;
    float bloom = 0, local = 0, middle = 0;
    gpu::float2 spread_texel{}, cells_per_pixel{};
    float vignette = 0;
    std::uint32_t covered = 0, backdrops = 0, pad = 0;
    Descriptor source{}, albedo{}, depth{}, emissive{}, target{}, spread{}, surroundings{}, clamped{};
    gpu::uint2 drawn{};  // the size of albedo, depth and emissive
    Descriptor unlit{};
    using Self = Display;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(size), F(to_nits), F(gain), F(curve), F(bloom), F(local), F(middle), F(spread_texel), F(cells_per_pixel), F(vignette), F(covered), F(backdrops), F(pad), F(source), F(albedo), F(depth), F(emissive), F(target), F(spread), F(surroundings), F(clamped), F(drawn), F(unlit)});
    }
};

struct Unlit {  // unlit.slang
    Geometry geometry{};
    Descriptor glass{}, nearest{};
    std::uint32_t has_glass = 0, pad = 0;
    std::uint64_t end_padding = 0;
    using Self = Unlit;
    static Result<void> check(const rhi::ShaderBinding& b) { return rhi::check_block(b, sizeof(Self), {F(geometry), F(glass), F(nearest), F(has_glass), F(pad)}); }
};
struct UnlitLayer {
    gpu::uint2 drawn{}, shown{};
    gpu::float2 jitter{};
    std::uint32_t has_history = 0, still = 0;
    float least = 0;
    std::uint32_t has_layer = 0, fills = 0, pad = 0;
    Descriptor current{}, depth{}, motion{}, history{}, counts{}, clamped{}, emissive{}, layer{}, picture{}, target{}, new_counts{};
    gpu::uint2 end{};
    using Self = UnlitLayer;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(drawn), F(shown), F(jitter), F(has_history), F(still), F(least), F(has_layer), F(fills), F(pad), F(current), F(depth), F(motion),
                                                  F(history), F(counts), F(clamped), F(emissive), F(layer), F(picture), F(target), F(new_counts), F(end)});
    }
};

struct Bloom {
    gpu::uint2 size{};
    gpu::float2 texel{};
    float own = 0;
    std::uint32_t holes = 0, has_hidden = 0, pad = 0;
    Descriptor source{}, clamped{}, target{}, unlit{}, hidden{};
    gpu::uint2 end{};
    using Self = Bloom;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(size), F(texel), F(own), F(holes), F(has_hidden), F(pad), F(source), F(clamped), F(target), F(unlit), F(hidden), F(end)});
    }
};

struct LocalExposure {
    gpu::uint2 size{}, from{};
    std::uint32_t cell = 1;
    std::int32_t radius = 1;
    std::uint32_t down = 0, fit = 0;
    float share = 0, spread = 1;
    std::uint32_t last = 0, pad = 0;
    Descriptor source{}, wide{}, target{}, clamped{};
    using Self = LocalExposure;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(size), F(from), F(cell), F(radius), F(down), F(fit), F(share), F(spread), F(last), F(pad), F(source), F(wide), F(target), F(clamped)});
    }
};

struct Inspect {
    gpu::Frame frame{};
    std::uint32_t kind = 0, pad0 = 0, pad1 = 0, pad2 = 0;
    Descriptor depth{}, normal{}, albedo{}, surface{}, emissive{}, motion{}, direct{}, indirect{}, target{};
    std::uint64_t end_padding = 0;
    using Self = Inspect;
    static Result<void> check(const rhi::ShaderBinding& b) {
        return rhi::check_block(b, sizeof(Self), {F(frame), F(kind), F(pad0), F(pad1), F(pad2), F(depth), F(normal), F(albedo), F(surface), F(emissive), F(motion), F(direct),
                                                  F(indirect), F(target)});
    }
};

#undef F

template <class Block>
Result<void> check(const rhi::ShaderProgram& program, std::string_view name = "params") {
    const rhi::ShaderBinding* binding = program.binding(name);
    if (binding == nullptr) return fail(ErrorCode::internal, "shader " + program.name + " has no block " + std::string(name));
    auto ok = Block::check(*binding);
    if (!ok) ok.error().front().message = "shader " + program.name + ": " + ok.error().front().message;
    return ok;
}

}  // namespace aether::render::blocks
