#pragma once
// Code that is loaded while the program runs: a game's C++.

#include <filesystem>
#include <string>
#include <string_view>

#include "aether/core/error.h"

namespace aether::platform {

// How this system calls a library of that name: "game.dylib", "game.so" or "game.dll".
std::string library_file(std::string_view name);

// Loads it for as long as the process lives; nothing of it is ever given back. `path` is absolute. While it is loaded, Windows
// lets nobody write or delete the file: a new build has a new name.
Result<void*> load_library(const std::filesystem::path& path);

// A function that the library exports, or null if it has none of that name.
void* library_symbol(void* library, const char* name);

}  // namespace aether::platform
