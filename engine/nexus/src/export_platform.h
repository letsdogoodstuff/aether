#pragma once

// What an export does differently on each system: the shape of an application, and compiling its shaders. export_macos.cpp and
// export_windows.cpp have it; a build without a window cannot export (export_none.cpp).

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"

namespace aether::nexus {

struct Bundle {
    std::filesystem::path app;        // what the user starts
    std::filesystem::path program;    // the player inside it
    std::filesystem::path resources;  // everything else
    std::filesystem::path library;    // the game's C++, if it has any
};

// A file in the application that others made and that has terms of its own.
struct Foreign {
    std::string file;  // within the application
    std::string of, licence;
};

// Whether macOS and Windows both take this for the name of a file; it is no path, and in Windows no device. In export.cpp.
bool fits_every_system(std::string_view name);

Result<Bundle> bundle(const std::filesystem::path& out, const std::string& title, const std::string& id);
// Keeps what a report of a crash needs to name lines in `symbols`, takes it out of the library and signs that.
Result<void> finish_library(const std::filesystem::path& library, const std::filesystem::path& symbols);
// The player that was built with this program.
std::filesystem::path built_player();
// What the system wants in the application or to know about it, once the other files are there. `player` is where the player came from.
Result<std::vector<Foreign>> finish_bundle(const Bundle& made, const std::string& title, const std::string& id, const std::filesystem::path& player);
// Compiles the shaders in `shaders` that are built as source, keeping what it makes in `work`. False where this computer
// has no compiler for them; they then go along as they are.
Result<bool> precompile_shaders(const std::filesystem::path& shaders, const std::filesystem::path& work);
// Compiles the renderer's pipelines from those shaders into `folder`, for the type of GPU that this computer has or for that of
// every Mac from M1 to M5, so that the game need not do it on its first start. The program `player` makes them, so that a crash
// in the system's compiler does not end this one. A game without them is only slower to start the first time, so nothing here is
// an error.
struct ReadyPipelines {
    bool made = false;
    std::string said;  // what came of it, for people
};
ReadyPipelines ready_pipelines(const std::filesystem::path& player, const std::filesystem::path& shaders, const std::filesystem::path& folder,
                            const std::filesystem::path& work, bool all_macs);

}  // namespace aether::nexus
