#pragma once

// Where water falls, so that shaders/water.slang knows how fast it is, what it falls into can foam there, and rays see how white it is.

#include <array>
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

// What rays see of flowing water with those falls, which know nothing of streaks: writes the mean over them, as shaders/water.slang has it for
// pixels that are too wide for them, to the vertices of the part.
// `sheet`: of what falls. Alpha is the share of the light that it stops, 0 where the water is level. `level`: of the rest, which rays see
// as all level water; alpha is 1 there and 0 on the sheet.
void mean_colors(const MeshData& mesh, const MeshPart& part, const Mat4& transform, std::span<const Foot> feet, const SurfaceMaterial& water, std::span<std::array<float, 4>> sheet,
                 std::span<std::array<float, 4>> level);

// All falls of a scene. Looks through a mesh only once, as long as it stays where it is.
class Falls {
public:
    struct Fall {
        Foot foot;
        float foam = 0;  // of its material
    };
    void find(const RenderScene& scene);
    std::span<const Fall> nearest_first(Vec3 eye);  // of those that the camera may see
    std::span<const Foot> feet(const RenderScene& scene, const RenderInstance& instance) const;  // of the scene that find() saw last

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
