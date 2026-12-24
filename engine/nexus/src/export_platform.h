#pragma once

// What an export does differently on each system: the shape of an application, and compiling its shaders. export_macos.cpp
// has it for macOS; a system without its own file, and a build without a window, cannot export (export_none.cpp).

#include <filesystem>
#include <string>

#include "aether/core/error.h"

namespace aether::nexus {

struct Bundle {
    std::filesystem::path app;        // what the user starts
    std::filesystem::path program;    // the player inside it
    std::filesystem::path resources;  // everything else
};

Result<Bundle> bundle(const std::filesystem::path& out, const std::string& title);
// What the system wants to know about the application, once its files are there.
Result<void> finish_bundle(const Bundle& made, const std::string& title, const std::string& id);
// Compiles the shaders in `shaders` that are built as source, keeping what it makes in `work`. False where this computer
// has no compiler for them; they then go along as they are.
Result<bool> precompile_shaders(const std::filesystem::path& shaders, const std::filesystem::path& work);

}  // namespace aether::nexus
