#pragma once

#include <cstring>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "aether/rhi/device.h"
#include "aether/shader/compiler.h"
#include "support.h"

// Shared by the GPU tests. Every helper fails the running test when something goes wrong.
namespace test {

namespace rhi = aether::rhi;
using rhi::Use;
using Buffer = rhi::Owned<rhi::BufferHandle>;
using Texture = rhi::Owned<rhi::TextureHandle>;
using Pipeline = rhi::Owned<rhi::PipelineHandle>;
using Accel = rhi::Owned<rhi::AccelHandle>;

// Direct3D 12 has no pointers in shaders, no intersection functions and no upscaler of its own.
inline constexpr bool kD3D12 = aether::shader::kLocalFormat == rhi::ShaderFormat::dxil;

rhi::Device& device();  // one for the whole process
aether::Logger& logger();
aether::shader::Compiler& compiler();
std::filesystem::path shader_path(std::string_view file);  // in tests/rhi/shaders

struct BusyParams { std::uint32_t iterations, pad = 0; std::uint64_t result; };  // of shaders/busy.slang

rhi::ShaderProgram compile(std::string_view file, std::vector<std::pair<std::string, std::string>> defines = {});
Pipeline compute_pipeline(const rhi::ShaderProgram& program, std::string entry, rhi::IntersectionDesc intersection = {});
Pipeline compute_pipeline(std::string_view file, std::string entry = "computeMain");

Buffer upload(std::span<const std::byte> data, std::string label = "input");
template <class T>
Buffer upload(const std::vector<T>& data, std::string label = "input") {
    return upload(std::as_bytes(std::span(data)), std::move(label));
}
Buffer gpu_buffer(std::uint64_t size, std::string label = "gpu");
// Zeroed GPU memory that shaders and copies may write. mapped() then copies it to memory the CPU can read.
Buffer readback(std::uint64_t size, std::string label = "output");
std::span<std::byte> contents(const Buffer& buffer);
// Waits for a copy if the buffer is from readback(). That span shows the state at the last call for this buffer.
template <class T>
std::span<T> mapped(const Buffer& buffer) {
    const auto bytes = contents(buffer);
    return {reinterpret_cast<T*>(bytes.data()), bytes.size() / sizeof(T)};
}
Texture texture(rhi::TextureDesc desc);
std::uint64_t address(rhi::BufferHandle buffer, std::uint64_t offset = 0);

// Records, submits and waits.
rhi::Submission submit(const std::function<void(rhi::CommandList&)>& record, rhi::QueueType queue = rhi::QueueType::graphics);
void run(const std::function<void(rhi::CommandList&)>& record);
// Records and submits something wrong; returns what submit reports.
aether::Errors rejected(const std::function<void(rhi::CommandList&)>& record);
// Tightly packed texels or blocks of one mip and slice of a texture that is in `use`, which it keeps.
std::vector<std::byte> read_texture(rhi::TextureHandle texture, const rhi::TextureDesc& desc, Use use, std::uint32_t mip = 0, std::uint32_t slice = 0);
template <class T>
std::vector<T> read_texture_as(rhi::TextureHandle texture, const rhi::TextureDesc& desc, Use use, std::uint32_t mip = 0, std::uint32_t slice = 0) {
    const auto bytes = read_texture(texture, desc, use, mip, slice);
    std::vector<T> out(bytes.size() / sizeof(T));
    std::memcpy(out.data(), bytes.data(), out.size() * sizeof(T));
    return out;
}

// 8-bit RGBA into tests/rhi/output/<name>.png.
void write_png(std::string_view name, std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba);
double median(std::vector<double> values);

}  // namespace test
