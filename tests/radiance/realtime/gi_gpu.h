#pragma once

#include <array>

#include "gpu.h"

// Shared by the realtime GI tests: programs that import the modules in shaders/radiance/realtime.
namespace test {

using float2 = std::array<float, 2>;
using float3 = std::array<float, 3>;
using float4 = std::array<float, 4>;

inline std::filesystem::path gi_shader_dir() { return std::filesystem::path(AETHER_GI_SHADER_DIR); }

inline rhi::ShaderProgram compile_gi(const std::filesystem::path& file) {
    auto out = compiler().compile({.source = file, .include_dirs = {gi_shader_dir(), gi_shader_dir().parent_path() / "rt_scene", gi_shader_dir().parent_path().parent_path()}});
    for (const auto& d : out.diagnostics) MESSAGE(d.file, ":", d.line, ": ", d.message);
    REQUIRE(out.program.has_value());
    return std::move(*out.program);
}

inline float dot(float3 a, float3 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline float3 xyz(float4 v) { return {v[0], v[1], v[2]}; }

}  // namespace test
