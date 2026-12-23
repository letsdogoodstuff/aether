#pragma once

#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "aether/radiance/realtime.h"
#include "aether/shader/compiler.h"

// Drives RealtimeGi without the renderer: makes the G-buffer with primary rays, and direct light with shadow rays.
namespace lab {

using aether::Mat4;
using aether::Result;
using aether::Vec3;

using Rgb = std::array<float, 3>;
struct Image {
    std::uint32_t width = 0, height = 0;
    std::vector<Rgb> pixels;
};
inline float luminance(const Rgb& c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

struct Eye {
    aether::radiance::GiView view;
    Mat4 camera_to_world;
};
Eye look(Vec3 position, Vec3 target, float fov_y, float aspect);

// The jitter of a frame, as temporal anti-aliasing uses it: 32 even points per pixel, over and over.
std::array<float, 2> jitter_of(int frame);

std::filesystem::path shader_root();  // the environment variable AETHER_LAB_SHADERS overrides it, for experiments on a copy
Result<aether::rhi::ShaderProgram> load_shader(aether::shader::Compiler& compiler, const std::filesystem::path& path);

class Runner {
public:
    static Result<Runner> create(aether::rhi::Device& device, aether::shader::Compiler& compiler, const aether::radiance::RtScene& scene, std::uint32_t width, std::uint32_t height,
                                 const aether::radiance::GiSettings& settings);

    // Records the G-buffer and one frame of GI. The previous frame's camera is remembered.
    Result<void> frame(aether::rhi::CommandList& commands, const Eye& eye, const aether::radiance::RtFrame& scene, bool cut = false);
    aether::radiance::RealtimeGi& gi() { return *gi_; }

    // These submit and wait. Names: depth, normal, albedo, surface, emissive, motion, result.
    Result<Image> read(const std::string& name);
    Result<Image> show(aether::radiance::GiImage image, float scale = 1);
    // Both average over each pixel's area like the reference does.
    // Reflected analytic light at every pixel in nits, over 8 * passes shadow rays per light.
    Result<Image> direct_light(const Eye& eye, std::uint32_t passes);
    // What the surfaces reflect diffusely: the base color of non-metals less what the reflection on top takes.
    Result<Image> diffuse_layer(const Eye& eye);
    Result<Image> diffuse_layer_once(const Eye& eye) { return draw(eye, layer_, 0); }  // at the sample points of `eye`

private:
    Result<std::vector<std::byte>> parameters(const Eye& eye, aether::rhi::PipelineHandle pipeline, std::uint32_t frame, std::uint32_t samples);
    void record_surfaces(aether::rhi::CommandList& commands, std::span<const std::byte> block);
    Result<Image> draw(const Eye& eye, aether::rhi::PipelineHandle pipeline, std::uint32_t frame);  // the G-buffer, then into "light"
    Result<Image> average(Eye eye, aether::rhi::PipelineHandle pipeline, std::uint32_t passes);     // over each pixel's area
    aether::rhi::Device* device_ = nullptr;
    const aether::radiance::RtScene* scene_ = nullptr;
    std::uint32_t width_ = 0, height_ = 0, number_ = 0;
    std::unique_ptr<aether::radiance::RealtimeGi> gi_;
    aether::rhi::Owned<aether::rhi::PipelineHandle> surfaces_, direct_, layer_;
    std::map<std::string, aether::rhi::Owned<aether::rhi::TextureHandle>> textures_;
    Mat4 previous_{};
};

}  // namespace lab
