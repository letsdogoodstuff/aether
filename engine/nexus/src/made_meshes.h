#pragma once

// Meshes made while the game runs: "runtime:<name>" wherever a mesh is named. They are the run's (Simulation::meshes).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "aether/assets/types.h"
#include "aether/core/json.h"
#include "aether/core/error.h"

namespace aether::physics { struct Geometry; }
namespace aether::render { class Mesh; }

namespace aether::nexus {

inline constexpr std::string_view kMadePrefix = "runtime:";
// What one mesh may have, how many there may be, and the vertices of all of them together.
inline constexpr std::size_t kMadeVertices = 262'144, kMadeIndices = 1'572'864, kMadeMeshes = 1024;
inline constexpr std::uint64_t kMadeTogether = 4'000'000;
inline constexpr std::size_t kMadeName = 96;
bool made_name(std::string_view name);  // without the prefix

struct MadeMesh {
    std::shared_ptr<const physics::Geometry> geometry;
    std::shared_ptr<const render::Mesh> mesh;  // what is drawn; none in a build without a renderer
    std::vector<std::string> materials;        // one per group; empty: none was named
    assets::Bounds bounds{};
    std::uint32_t vertices = 0, triangles = 0;
};
using MadeMeshes = std::map<std::string, MadeMesh, std::less<>>;  // by reference, with the prefix

// The triangles alone, by reference. A saved run has those that its colliders use, because the bodies are put back before the game
// is asked to make its meshes again: Simulation::solids keeps them until it does. Nothing is drawn of them, and mesh.list does not
// name them.
using MadeShapes = std::map<std::string, std::shared_ptr<const physics::Geometry>, std::less<>>;

// Whole, as a saved game holds them. Null is passed over, here and below: a mesh that a collider names and nobody has made.
Json shapes_for_save(const MadeShapes& shapes);
// Out of a saved game, or out of a snapshot whose pieces are in `folder`. Those that cannot be had are named in `problems`, with why.
MadeShapes shapes_from(const Json& saved, const std::filesystem::path& folder, std::map<std::string, std::string>& problems);

// The pieces beside the snapshots, piece-<hash of what is in it>.mesh: written once, however many snapshots name them. For one thread
// at a time: the one that writes the snapshot.
class ShapeFiles {
public:
    // Puts them beside `snapshot`, which is about to be written, and gives what it says of them.
    Result<Json> write(const std::filesystem::path& snapshot, const MadeShapes& shapes);
    // Removes those that none of these snapshots names, which are all that the folder has. None if one of them cannot be read.
    void clean(const std::filesystem::path& folder, const std::vector<std::filesystem::path>& snapshots);

private:
    std::map<std::shared_ptr<const physics::Geometry>, std::string> there_;  // of the last snapshot: the hash each was written under
    std::map<std::filesystem::path, std::set<std::string>> named_;           // by snapshot
};

}  // namespace aether::nexus
