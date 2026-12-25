#pragma once
// The compiler for a game's C++ and what it is told: compiler_posix.cpp and compiler_windows.cpp. Only who makes a game needs one.

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"

namespace aether::gamecode {

struct Compiler {
    std::filesystem::path cpp, c;
    std::string missing;  // if there is none: what to install, and where it was looked for
};
// `into` is a folder for what is written on the way.
Compiler find_compiler(const std::filesystem::path& into);

// Of game/build.json.
struct Options {
    std::vector<std::filesystem::path> includes;
    std::vector<std::string> defines;
    std::string sanitize;  // "", "address" or "undefined"
    int optimize = 1;
    std::filesystem::path release_of;  // a build for players: the project, whose folder's name is left out of the library. Else empty
};
// Why these options cannot be had here; empty if they can.
std::string unsupported(const Options& options);

extern const std::string_view kObjectSuffix;
struct Files {
    std::filesystem::path source, object, dependencies;
};
// The words that compile one file, C++ or C. Its mistakes come as "file:line:column: error: text", and `dependencies` becomes a rule for make.
std::vector<std::string> compile_words(const Compiler& compiler, const Options& options, const Files& files);
// The words that make the library.
Result<std::vector<std::string>> link_words(const Compiler& compiler, const Options& options, const std::vector<std::filesystem::path>& objects,
                                            const std::filesystem::path& library, const std::filesystem::path& into);
// Why this process cannot load a library built with these options; empty if it can.
std::string unloadable(const Options& options);

}  // namespace aether::gamecode
