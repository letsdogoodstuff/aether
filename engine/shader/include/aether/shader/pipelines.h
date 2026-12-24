#pragma once

// Compiling pipelines before a program runs, with the tools that Apple has for it (macOS). For exports and tests, not for games.

#include <filesystem>
#include <string>
#include <vector>

#include "aether/core/error.h"

namespace aether::shader {

// An error where this computer has no such tools. It says how to get them.
Result<void> can_compile_pipelines();
// Compiles what rhi::Device::write_pipeline_script wrote for these types of GPU, each into a file in `folder` for
// rhi::DeviceDesc::ready. What it needs on the way goes into the folder `work`.
Result<void> compile_pipelines(const std::filesystem::path& script, const std::vector<std::string>& gpu_types, const std::filesystem::path& folder,
                               const std::filesystem::path& work);

}  // namespace aether::shader
