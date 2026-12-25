// Compiles the programs that the engine asks for by name from source, as engine/render/CMakeLists.txt does.
#pragma once

#include <filesystem>
#include <string_view>
#include <utility>
#include <vector>

#include "aether/shader/compiler.h"

namespace lab {

// "x_wet" is all of x.slang, for scenes with water, and "x" the same without the water. Where the source has none they are alike.
inline aether::shader::CompileRequest engine_program(const std::filesystem::path& folder, std::string_view name, std::vector<std::filesystem::path> include_dirs) {
    aether::shader::CompileRequest request{.source = {}, .include_dirs = std::move(include_dirs)};
    if (name.ends_with("_wet")) name.remove_suffix(4);
    else request.defines.emplace_back("NO_WATER", "1");
    request.source = folder / (std::string(name) + ".slang");
    return request;
}

}  // namespace lab
