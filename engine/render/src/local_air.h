#pragma once

// Entities with FogVolume: haze and mist in a grid over the view. See shaders/local_air.slang.

#include <array>
#include <filesystem>
#include <span>
#include <vector>

#include "aether/radiance/rt_scene.h"
#include "aether/render/render_scene.h"
#include "aether/rhi/device.h"
#include "gpu_types.h"

namespace aether::render {

struct Frustum;

class LocalAir {
public:
    LocalAir(rhi::Device& device, std::filesystem::path shaders) : device_(&device), shaders_(std::move(shaders)) {}

    // Once per picture, before record(): which are in view of an eye there, which sees so far.
    Result<void> prepare(const RenderScene& scene, const Frustum& frustum, Vec3 eye, float sees);
    bool any() const { return count_ != 0; }
    std::span<const Bounds> bounds() const { return bounds_; }  // of those in view
    std::uint32_t left_out() const { return left_out_; }  // because there are more in view than it can hold

    struct Surroundings {
        gpu::Sky sky{};
        rhi::Descriptor lights{}, state{}, around{}, clamped{}, depth{};  // ready for compute_read
        gpu::float2 range{};      // of the slices of `around`, see glass_light.slang
        std::uint32_t flags = 0;  // of local_air_grid.slang
        const radiance::RtScene* rays = nullptr;  // casts the shadows, if any
        bool anew = false;       // nothing in this picture was in the one before
        bool live = false;       // it belongs to those that a window shows, and not to a capture
        bool same_view = false;  // the camera stands still
        bool settled = false;    // and so does everything else, so what is gathered may take its time
    };
    Result<void> record(rhi::CommandList& list, const gpu::Frame& frame, const Surroundings& from);
    // Then it may be read, in the stages that `use` says.
    void to(rhi::CommandList& list, rhi::Use use) { to(list, seen_, use); }
    gpu::LocalAir view() const { return {.seen = seen_.read, .far = far_}; }

    // So that a capture does not depend on what was drawn before.
    void forget() { known_ = false; }
    Result<void> need();  // makes the pipelines and textures, unless they are there

private:
    struct Layers {
        rhi::Owned<rhi::TextureHandle> texture;
        rhi::Descriptor read{}, write{};
        rhi::Use use = rhi::Use::none;
    };
    Result<Layers> make(std::string label, rhi::Format format, std::array<std::uint32_t, 3> size);
    static void to(rhi::CommandList& list, Layers& layers, rhi::Use next);

    rhi::Device* device_;
    std::filesystem::path shaders_;
    rhi::Owned<rhi::PipelineHandle> reach_pipeline_, widen_, shine_, gather_, sum_;
    std::array<Layers, 2> light_;  // of the latest picture and the one before
    Layers own_, reach_;           // how far each column goes, and with those around it
    Layers glow_, seen_;
    rhi::Owned<rhi::BufferHandle> volumes_;
    std::vector<Bounds> bounds_;
    rhi::Descriptor volumes_read_{};
    std::uint32_t count_ = 0, left_out_ = 0, latest_ = 0, turn_ = 0;
    float far_ = 0, far_before_ = 0;
    std::uint32_t flags_ = 0;  // of the picture before
    bool known_ = false, of_live_ = false;
};

}  // namespace aether::render
