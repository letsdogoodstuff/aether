#pragma once

// Entities with Particles: what is seen of them in one picture. Nothing is kept from one picture to the next.

#include <array>
#include <filesystem>
#include <functional>
#include <span>
#include <vector>

#include "aether/radiance/rt_scene.h"
#include "aether/render/render_scene.h"
#include "aether/rhi/device.h"
#include "gpu_types.h"

namespace aether::render {

struct Frustum;

struct Emitter {  // specks.slang
    std::array<gpu::float4, 3> place{};
    gpu::float4 area{}, velocity{}, falls{}, color{};
    std::uint32_t newest = 0, seed = 0, first = 0, matt = 0;
    float since = 0, interval = 0, lifetime = 0, size = 0;
};
static_assert(sizeof(Emitter) == 144);
Emitter emitter_of(const RenderSpecks& s, double seconds);  // all but `first`
// Holds all of its specks as long as they live, and little more: what gathers the light around them fits itself to it.
Bounds reach_of(const RenderSpecks& s);

class Specks {
public:
    Specks(rhi::Device& device, std::filesystem::path shaders) : device_(&device), shaders_(std::move(shaders)) {}

    // Some of them are lit by what is around them, wherever they are.
    static bool any_matt(const RenderScene& scene);

    // Once per picture, before the others: which are in view of an eye there.
    Result<void> prepare(const RenderScene& scene, const Frustum& frustum, Vec3 eye);
    bool any() const { return !draws_.empty(); }
    bool any_matt() const { return matt_ != 0; }
    std::span<const Bounds> matt() const { return matt_bounds_; }  // where those in view can be

    struct Surroundings {
        gpu::Sky sky{};
        rhi::Descriptor lights{}, state{}, around{}, clamped{};  // ready for compute_read
        gpu::float2 range{};      // of the slices of `around`, see glass_light.slang
        std::uint32_t flags = 0;  // of specks_light.slang
        const radiance::RtScene* rays = nullptr;  // casts the shadows, if any
    };
    Result<void> light(rhi::CommandList& list, const gpu::Frame& frame, const Surroundings& from);

    struct View {
        gpu::Air air{};
        rhi::Descriptor depth{}, air_light{}, clamped{};
        std::array<float, 2> depth_scale{1, 1}, depth_shift{};  // from pixels of the picture to those of the depth
    };
    // Between begin_rendering, over the layer of glass_pass.slang or over a finished picture, and end_rendering. The view is ready for fragment_read and vertex_read.
    Result<void> fly(rhi::CommandList& list, const gpu::Frame& frame, const View& view);
    // The same onto a picture that earlier ones are added to. The second target, in 8 bits, is where those do not count.
    Result<void> fly_live(rhi::CommandList& list, const gpu::Frame& frame, const View& view);
    Result<void> need(bool matt);  // makes the pipelines, unless they are there

private:
    struct Draw {
        std::uint32_t first_instance = 0, count = 0;
    };
    Result<void> draw(rhi::CommandList& list, rhi::PipelineHandle pipeline, const gpu::Frame& frame, const View& view);

    rhi::Device* device_;
    std::filesystem::path shaders_;
    rhi::Owned<rhi::PipelineHandle> fly_, fly_live_, light_;
    rhi::Owned<rhi::BufferHandle> emitters_, lit_;
    std::uint64_t lit_size_ = 0;
    rhi::Descriptor emitters_read_{}, lit_read_{};
    std::vector<Bounds> matt_bounds_;
    std::vector<Draw> draws_, matts_;  // of the emitters in view: from the farthest to the nearest; the matt ones
    std::uint32_t matt_ = 0;           // specks of theirs
};

}  // namespace aether::render
