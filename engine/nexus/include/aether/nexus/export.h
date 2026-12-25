#pragma once

// A project made into an application that runs without the engine, its tools or a terminal. See export.cpp.

#include <cstdint>
#include <filesystem>
#include <string>

#include "aether/core/error.h"
#include "aether/core/json_value.h"

namespace aether::nexus {

struct ExportOptions {
    std::filesystem::path project = ".";
    std::filesystem::path out;     // the folder that <title>.app is written into, on Windows the folder <title>
    // What is not given here is taken from the project's export.json, {"name", "id", "scene", "mode", "include": [...]}.
    // "include" names files that only a computed name would find: paths, folders ending in "/", or patterns with * and ?.
    std::string title;             // else the project folder's name
    // Of the bundle, which names the folder of saved games, in lower case; else "local.<title>", with a hash behind a title that is not all
    // ASCII. The one used is written to export.json, so that a later export under another title finds the same saved games.
    std::string id;
    std::string scene;             // the one it starts with; empty: main.scene, or the only one
    std::string mode;              // fast (else) or radiance
    std::uint32_t width = 1280, height = 720;  // of the window
    // Pipelines are compiled for every Mac from M1 to M5, as for a release, and not only for this one's type of GPU. Takes longer.
    bool all_macs = false;
    bool ready_pipelines = true;   // false: not at all, and no GPU is used
    std::filesystem::path player;  // the aether_player program; empty: the one built with this program, beside it
    std::filesystem::path shaders;  // empty: those of this build
    std::filesystem::path licences;  // the text that goes into the application; empty: LICENSES.txt beside `player`
    // A project with C++ (game/) is compiled by its export, so it must have been allowed, as for a run: see EngineOptions.
    bool trust_code = false;
    std::filesystem::path user_folder{};
};

// What it wrote: {"app", "id", "id_is": given or made from the title, "scene", "files": copied, "cooked": models and textures, "scripts": compiled, "shaders" and "pipelines": what
// became of them, "ready_pipelines": whether it has some, "libraries": made by others and put beside the game,
// {"file", "of", "licence"} each, "bytes"}.
Result<Json> export_game(const ExportOptions& options);

}  // namespace aether::nexus
