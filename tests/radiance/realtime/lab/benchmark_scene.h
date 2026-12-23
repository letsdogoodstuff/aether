#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "aether/radiance/rt_scene.h"

namespace lab {

using aether::Mat4;
using aether::Vec3;

struct Camera {
    std::string name;
    Vec3 position{}, target{};
    float fov_y = 1;
    float exposure = 1;
};
struct Region {
    std::string name, camera;
    std::vector<std::array<float, 2>> polygon;  // in 0 to 1 across the image
};

// A scene written by benchmarks/gen, with its animation. Owns what the RtSceneInput points to.
class BenchmarkScene {
public:
    static aether::Result<BenchmarkScene> load(const std::filesystem::path& json);

    // The state at an animation frame. Valid until the next call.
    aether::radiance::RtSceneInput at(int frame);
    const Camera* camera(std::string_view name) const;

    std::string name;
    std::vector<Camera> cameras;
    std::vector<Region> regions;
    int frames = 1;
    std::optional<int> hold;                   // moving objects stay where they are in this frame, while lights are switched
    std::map<std::string, float> light_scale;  // by light name; for switching lights by hand
    std::map<std::string, Vec3> offset;        // by object name, metres; for moving objects by hand

private:
    struct Mesh {
        std::vector<Vec3> positions, normals;
        std::vector<std::array<float, 2>> uvs;
        std::vector<std::uint32_t> indices;
        std::vector<aether::radiance::RtGeometry> geometries;
        std::vector<std::uint64_t> materials;
    };
    struct Object {
        std::string name;
        std::size_t mesh = 0;
        Vec3 position{};
        aether::Quat rotation{};
        bool cast_shadows = true;
    };
    struct Key {
        float frame = 0;
        Vec3 position{};
        aether::Quat rotation{};
    };
    struct Switch {
        float frame = 0;
        bool on = true;
    };
    std::vector<Mesh> meshes_;
    std::vector<Object> objects_;
    std::vector<std::string> light_names_, material_names_;
    std::vector<aether::radiance::RtMaterial> material_views_;
    std::map<std::string, std::vector<Key>> moves_;
    std::map<std::string, std::vector<Switch>> switches_;
    std::vector<aether::radiance::RtMaterial> materials_;
    std::vector<aether::radiance::RtLight> lights_;
    std::vector<std::array<float, 4>> sky_texels_;
    aether::radiance::RtSky sky_;

    std::vector<aether::radiance::RtMesh> mesh_views_;
    std::vector<aether::radiance::RtInstance> instance_views_;
    std::vector<aether::radiance::RtLight> light_views_;
};

}  // namespace lab
