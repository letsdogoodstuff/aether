#pragma once

// Meshes made while the game runs: "runtime:<name>" wherever a mesh is named. They are the run's (Simulation::meshes).

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "aether/assets/types.h"

namespace aether::physics { struct Geometry; }
namespace aether::render { class Mesh; }

namespace aether::nexus {

inline constexpr std::string_view kMadePrefix = "runtime:";

struct MadeMesh {
    std::shared_ptr<const physics::Geometry> geometry;
    std::shared_ptr<const render::Mesh> mesh;  // what is drawn; none in a build without a renderer
    std::vector<std::string> materials;        // one per group; empty: none was named
    assets::Bounds bounds{};
    std::uint32_t vertices = 0, triangles = 0;
};
using MadeMeshes = std::map<std::string, MadeMesh, std::less<>>;  // by reference, with the prefix

}  // namespace aether::nexus
