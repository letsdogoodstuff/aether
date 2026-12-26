#pragma once

// What happens to the finished light on its way to the screen: bloom and local exposure.

#include <array>
#include <filesystem>
#include <optional>
#include <vector>

#include "aether/rhi/device.h"
#include "gpu_types.h"

namespace aether::render {

class Lens {
public:
    struct Layer {
        rhi::Owned<rhi::TextureHandle> texture;
        rhi::Descriptor read{}, write{};
        gpu::uint2 size{};
        rhi::Use use = rhi::Use::none;
    };

    static Result<Lens> create(rhi::Device& device, const std::filesystem::path& shaders);

    // For pictures of this size.
    Result<void> resize(std::uint32_t width, std::uint32_t height);

    // Before the first picture with something unlit: makes the shaders for those.
    Result<void> need_holes();

    // First: halves `picture`, which is ready for compute_read, for what follows. `unlit`: a texture as large, ready as well, whose alpha says
    // how much of the light there is not to count, or is not there (`missing`); then bloom() holds in its alpha how much of its light counts. Empty: all does.
    // `hidden`: the light of the sky behind backdrops, which counts in their place, see behind_backdrops in resolve.slang.
    void begin(rhi::CommandList& list, rhi::Descriptor picture, std::optional<rhi::Descriptor> unlit = std::nullopt, bool missing = false, std::optional<rhi::Descriptor> hidden = std::nullopt);
    // Last, as it works in place: spreads its light.
    void spread(rhi::CommandList& list);
    // Then: that light at half the size, rounded up, as bright in all as the picture, ready for compute_read.
    const Layer& bloom() const { return levels_.front(); }
    // The part of the light to replace by it, for a setting of `amount`. Every octave of distance gets the same, so
    // small pictures, which resolve fewer of them, look like large ones made small.
    float bloom_share(float amount) const;

    // Between the two: measures how bright the surroundings of each pixel are.
    // `blurred`: the share of them that is a plain blur, `width` its standard deviation as a share of the picture's width.
    void look_around(rhi::CommandList& list, float blurred = 0, float width = 0);
    // Then: them, as a line (slope, start) of the pixel's own brightness, ready for compute_read.
    const Layer& surroundings() const { return cells_[0]; }
    gpu::float2 cells_per_pixel() const;  // to its texture coordinates

private:
    Lens(rhi::Device& device, std::filesystem::path shaders) : device_(&device), shaders_(std::move(shaders)) {}
    Result<void> load(bool for_holes);
    void to(rhi::CommandList& list, Layer& layer, rhi::Use next);
    void step(rhi::CommandList& list, rhi::PipelineHandle pipeline, Layer& target, rhi::Descriptor source, gpu::uint2 from, float own, std::uint32_t holes = 0, std::optional<rhi::Descriptor> unlit = std::nullopt, std::optional<rhi::Descriptor> hidden = std::nullopt);
    Result<Layer> make(std::string label, rhi::Format format, std::uint32_t width, std::uint32_t height);

    rhi::Device* device_;
    std::filesystem::path shaders_;
    std::array<rhi::Owned<rhi::PipelineHandle>, 2> halve_, widen_, reduce_, blur_, soften_;  // [1]: for a picture with holes
    rhi::Owned<rhi::SamplerHandle> clamped_;
    rhi::Descriptor clamped_descriptor_{};
    gpu::uint2 size_{};
    std::vector<Layer> levels_;  // each half as large as the one before
    std::array<Layer, 2> cells_, wide_;
    std::uint32_t cell_ = 2;  // side in pixels
    bool holes_ = false;      // in the picture that begin() was given
};

}  // namespace aether::render
