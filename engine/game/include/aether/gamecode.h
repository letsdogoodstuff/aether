#pragma once

// The engine's side of a game's C++: compile the folder into a library, load it beside those loaded before.

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "aether/core/error.h"
#include "aether/game_abi.h"

namespace aether::gamecode {

struct Diagnostic {
    std::string file;  // as given to the compiler; in the project, relative to it
    int line = 0, column = 0;
    bool error = false;
    std::string text;
};

struct Built {
    bool ok = false;
    std::vector<Diagnostic> diagnostics;
    AetherGameLoad load = nullptr;  // of the loaded library, when ok
    std::filesystem::path library;
    std::uint64_t headers = 0;  // of what every header of the project and of the engine's interface says
    std::map<std::string, std::uint64_t> units;  // likewise for each source file, of the headers that it includes
    // Each file that went into it, with its time: a change of any of them asks for a new build.
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> watched;
    int compiled = 0;  // files compiled this time; the others were as before
    double seconds = 0, load_seconds = 0;
};

// The code of a project has full access to the computer, so a project is built only after the person at this computer
// has allowed it, once. The answers are kept outside every project, in `user_folder` (empty: AETHER_USER_FOLDER, or else
// the user's own folder for Aether).
bool trusted(const std::filesystem::path& user_folder, const std::filesystem::path& project);
Result<void> trust(const std::filesystem::path& user_folder, const std::filesystem::path& project);

// Whether the project has code to build: a game/ folder.
bool has_code(const std::filesystem::path& project);
// What a change of which asks for a new build, when the last build gave no list: the folders and their files.
std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> sources_now(const std::filesystem::path& project);
// What an export is to take along for the C++ (game/build.json): "files", files and folders of the project that the code
// asks for by name; "not_packed", names in its strings that are none of those, such as a file that it writes.
struct Packing {
    std::vector<std::string> files, not_packed;
    std::string wrong;  // why the lists cannot be read
};
Packing packing_of(const std::filesystem::path& project);
// Every text written in the code of game/, and of the include folders of build.json that are inside the project.
struct Literal {
    std::string file;  // relative to the project
    int line = 0;
    std::string text;
};
std::vector<Literal> literals_of(const std::filesystem::path& project);

// A library that was built before, as an exported game has it. No compiler.
Built load(const std::filesystem::path& library);

// Compiles the changed files of <project>/game (and what game/build.json names), links them, and loads the library.
// It takes about a second for one changed file and may run on any thread; `into` holds objects and libraries, and no
// two builds into it may run at once. Libraries are never unloaded: what was made with an old one stays usable.
// With `release` given, as for an export: optimised, without this computer's folder names in it, and linked to that file
// without being loaded. On Windows the names for a debugger are in the .pdb beside it, which players do not get.
Built build(const std::filesystem::path& project, const std::filesystem::path& into, const std::filesystem::path& release = {});

}  // namespace aether::gamecode
