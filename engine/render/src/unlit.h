#pragma once

// Surfaces that show their colour whatever the light (Material.unlit), and backdrops: a layer of their own that the last step
// lays over the finished picture. See shaders/unlit.slang and unlit_layer.slang.

#include <array>
#include <filesystem>
#include <functional>
#include <vector>

#include "aether/render/render_scene.h"
#include "aether/rhi/device.h"
#include "blocks.h"

namespace aether::render {

struct Frustum;

class Unlit {
public:
    Unlit(rhi::Device& device, std::filesystem::path shaders) : device_(&device), shaders_(std::move(shaders)) {}

    // What of a scene it draws; nobody else does.
    static bool draws(const RenderScene& scene, const RenderInstance& i) { return i.backdrop || scene.materials[i.material].unlit; }
    void find(const RenderScene& scene);

    struct Draw { std::uint32_t first_index = 0, index_count = 0, first_instance = 0, count = 0, kind = 0; };
    struct InView {
        std::vector<Draw> solid, panes;  // opaque ones, then the backdrops from the largest to the smallest; what lets light through, from far to near
        bool any() const { return !solid.empty() || !panes.empty(); }
    };
    // Appends the numbers of the instances in view. `first_index`: where the indices of a mesh begin.
    InView in_view(const RenderScene& scene, const Frustum& frustum, Vec3 eye, std::vector<std::uint32_t>& numbers, const std::function<std::uint32_t(std::uint64_t mesh)>& first_index) const;

    Result<void> need();  // makes the pipelines, unless they are there
    // Makes the layer, unless it is there; a new one goes on from nothing.
    Result<void> need(std::uint32_t width, std::uint32_t height, std::uint32_t shown_width, std::uint32_t shown_height);

    struct Onto {
        rhi::TextureHandle depth{}, emissive{}, motion{};  // ready for depth_target and color_target
        rhi::Descriptor some{}, some_numbers{};            // textures of floats and of integers: bound, though not read
    };
    void draw(rhi::CommandList& list, const blocks::Geometry& geometry, rhi::BufferHandle indices, const std::vector<Draw>& draws, const Onto& onto);
    struct Glass { rhi::TextureHandle depth{}; rhi::Descriptor layer{}, nearest{}; bool any = false; };  // ready for depth_read and fragment_read
    void draw_panes(rhi::CommandList& list, const blocks::Geometry& geometry, rhi::BufferHandle indices, const std::vector<Draw>& draws, const Glass& glass);
    // `picture`: ready for compute_write if it fills its holes, else it is bound and not read. The others: ready for compute_read.
    struct Before { rhi::Descriptor emissive{}, layer{}, picture{}, clamped{}; bool has_layer = false, fills = false; };
    void in_front(rhi::CommandList& list, const Before& before);
    // `depth` and `motion` as drawn. anew: earlier pictures say nothing. least: as of upscale.slang.
    struct Settled { rhi::Descriptor depth{}, motion{}, clamped{}; gpu::float2 jitter{}; bool anew = false, still = false; float least = 0; };
    void settle(rhi::CommandList& list, const Settled& how);

    // The layer as it was drawn, and gathered at the size shown. Ready for compute_read, or what `to` asked for.
    rhi::Descriptor drawn() const { return layer_.read; }
    rhi::Descriptor shown() const { return gathered_[latest_].read; }
    void to(rhi::CommandList& list, rhi::Use use) { to(list, layer_, use); }
    // Whether there was a backdrop among what was drawn last, and for that the light of the sky behind it on the grid of automatic exposure.
    bool backdrops() const { return backdrops_drawn_; }
    rhi::Descriptor behind_to_write(rhi::CommandList& list) { return to(list, behind_, rhi::Use::compute_write), behind_.write; }
    rhi::Descriptor behind(rhi::CommandList& list) { return to(list, behind_, rhi::Use::compute_read), behind_.read; }

    // Once per picture without any in view: then the memory goes after a while.
    void rest();
    void release();
    bool holds() const { return static_cast<bool>(layer_.texture); }

private:
    struct Target {
        rhi::Owned<rhi::TextureHandle> texture;
        rhi::Descriptor read{}, write{};
        rhi::Use use = rhi::Use::none;
    };
    Result<Target> make(std::string label, rhi::Format format, std::array<std::uint32_t, 2> size, bool drawn_to);
    static void to(rhi::CommandList& list, Target& target, rhi::Use next);
    void bind_and_draw(rhi::CommandList& list, const blocks::Unlit& block, rhi::BufferHandle indices, const std::vector<Draw>& draws);

    rhi::Device* device_;
    std::filesystem::path shaders_;
    std::array<rhi::Owned<rhi::PipelineHandle>, 8> pipelines_;  // by Draw::kind
    rhi::Owned<rhi::PipelineHandle> in_front_, settle_;
    std::vector<std::uint32_t> solid_, panes_, backdrops_;  // of the scene's instances
    Target layer_, behind_;
    std::array<Target, 2> gathered_, counts_;
    std::array<std::uint32_t, 2> size_{}, shown_{};
    std::size_t latest_ = 0;
    bool known_ = false;  // gathered_[latest_] is of the picture before
    std::uint32_t rested_ = 0;
    bool backdrops_drawn_ = false;
};

}  // namespace aether::render
