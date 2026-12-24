#pragma once

#include <filesystem>

namespace aether::cli {

// `aether new DIR`: a project that runs at once. `self` is this program, for the project's .mcp.json.
int new_project(const std::filesystem::path& directory, const std::filesystem::path& self);

}  // namespace aether::cli
