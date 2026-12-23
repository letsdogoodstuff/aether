#pragma once

// What happens to the finished light on its way to the screen: bloom.

#include <filesystem>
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

    // Spreads the light of `picture`, which is ready for compute_read.
    void spread(rhi::CommandList& list, rhi::Descriptor picture);
    // Then: that light at half the size, rounded up, as bright in all as the picture, ready for compute_read.
    const Layer& bloom() const { return levels_.front(); }
    // The part of the light to replace by it, for a setting of `amount`. Every octave of distance gets the same, so
    // small pictures, which resolve fewer of them, look like large ones made small.
    float bloom_share(float amount) const;

private:
    explicit Lens(rhi::Device& device) : device_(&device) {}
    void to(rhi::CommandList& list, Layer& layer, rhi::Use next);
    Result<Layer> make(std::string label, rhi::Format format, std::uint32_t width, std::uint32_t height);

    rhi::Device* device_;
    rhi::Owned<rhi::PipelineHandle> halve_, widen_;
    rhi::Owned<rhi::SamplerHandle> clamped_;
    rhi::Descriptor clamped_descriptor_{};
    gpu::uint2 size_{};
    std::vector<Layer> levels_;  // each half as large as the one before
};

}  // namespace aether::render
