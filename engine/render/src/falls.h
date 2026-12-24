#pragma once

// Where water falls, so that shaders/water.slang knows how fast it is, and what it falls into can foam there.

#include <memory>
#include <span>
#include <vector>

#include "aether/render/render_scene.h"

namespace aether::render {

// The lower edge of a sheet of water, in the world.
struct Foot {
    Vec3 a, b;
    float height = 0;  // that the water falls
};
// One for each connected stretch of the part that is steeper than about 40 degrees and at least 0.3 m high. A river may run level
// before it and after it.
std::vector<Foot> feet_of(const MeshData& mesh, const MeshPart& part, const Mat4& transform);

// All falls of a scene. Looks through a mesh only once, as long as it stays where it is.
class Falls {
public:
    struct Fall {
        Foot foot;
        float foam = 0;  // of its material
    };
    void find(const RenderScene& scene);
    std::span<const Fall> nearest_first(Vec3 eye);

private:
    struct Known {
        std::shared_ptr<const Mesh> mesh;
        std::uint32_t part = 0;
        Mat4 transform{};
        std::vector<Foot> feet;
    };
    std::vector<Known> known_;
    std::vector<Fall> falls_;
};

}  // namespace aether::render
