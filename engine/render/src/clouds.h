#pragma once

// The clouds of a computed sky: a sharp picture of them behind the scene, and one of the whole sky with them, which lights it.

#include <array>
#include <filesystem>

#include "aether/rhi/device.h"
#include "gpu_types.h"

namespace aether::render {

class Clouds {
public:
    struct Picture {
        rhi::Owned<rhi::TextureHandle> texture;
        rhi::Descriptor read{}, write{};
        rhi::Use use = rhi::Use::none;
    };
    // The sky that lights them. All is ready for compute_read.
    struct Light {
        gpu::Sky sky;
        rhi::Descriptor state{}, panorama{};  // see sky_light.slang; the panorama is that without clouds
        rhi::Descriptor transmittance{};
    };
    using Place = std::array<double, 2>;  // east and south, in km

    static constexpr std::uint32_t kSkyWidth = 512, kSkyHeight = 256;

    static Result<Clouds> create(rhi::Device& device, const std::filesystem::path& shaders);

    // Where an eye is among the clouds, which the wind carries along. seconds: of the simulation.
    static Place place_of(const Vec3& eye, double seconds);

    // Makes what they consist of, once. Before all else.
    void prepare(rhi::CommandList& list);
    // Rows of 8 texels of the whole sky, into a picture of kSkyWidth x kSkyHeight that is ready for compute_write.
    void draw_sky(rhi::CommandList& list, const Light& light, Place place, rhi::Descriptor target, std::uint32_t first_row, std::uint32_t end_row);

    enum class After { nothing, moved, same };  // the picture before: unknown, of another view, or of the same one with nothing changed
    // Adds a turn to the picture behind the scene. depth: of the frame, ready for compute_read.
    Result<void> record(rhi::CommandList& list, const Light& light, Place place, const gpu::Frame& frame, rhi::Descriptor depth, After after);
    // At half the size of the frame, ready for compute_read.
    rhi::Descriptor picture() const { return pictures_[latest_].read; }
    // The next picture has nothing to do with those before. Also gives their memory back if `all`.
    void forget(bool all = false);

private:
    explicit Clouds(rhi::Device& device) : device_(&device) {}
    Result<Picture> make(std::string label, rhi::Format format, std::uint32_t width, std::uint32_t height, std::uint32_t depth = 1);
    void to(rhi::CommandList& list, Picture& picture, rhi::Use next);

    rhi::Device* device_;
    rhi::Owned<rhi::PipelineHandle> base_noise_, detail_noise_, cover_map_, whole_sky_, trace_, rebuild_;
    rhi::Owned<rhi::SamplerHandle> clamped_, repeats_;
    rhi::Descriptor clamped_descriptor_{}, repeats_descriptor_{};
    Picture base_, detail_, map_;
    bool made_ = false;

    std::uint32_t width_ = 0, height_ = 0;
    Picture rays_;
    std::array<Picture, 2> pictures_, ages_;
    std::size_t latest_ = 0;
    bool known_ = false;  // the latest picture holds something
    std::uint32_t turn_ = 0;
    Place place_{};       // of the latest picture
    gpu::Sky sky_{};      // that lit it
    float exposure_ = 1;
};

}  // namespace aether::render
