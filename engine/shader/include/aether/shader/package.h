#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "aether/core/error.h"
#include "aether/rhi/shader.h"

namespace aether::shader {

// A ShaderProgram as one file: what the cache stores and what the shipped Player loads. Needs no Slang.
std::string write_package(const rhi::ShaderProgram& program);
Result<rhi::ShaderProgram> read_package(std::string_view bytes);
Result<rhi::ShaderProgram> load_package(const std::filesystem::path& path);

}  // namespace aether::shader
