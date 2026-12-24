#pragma once

#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <random>

#include "aether/radiance/reference.h"
#include "aether/radiance/rt_scene.h"
#include "gpu.h"

// Small scenes built in memory, and shortcuts to trace them.
namespace test {

using namespace aether;
using namespace aether::radiance;

struct Mesh {
    std::vector<Vec3> positions, normals;
    std::vector<std::array<float, 2>> uvs;
    std::vector<std::uint32_t> indices;
    std::vector<RtGeometry> geometries{};
    std::vector<std::array<float, 4>> colors{};  // vertex colours, or none

    void append(const Mesh& other);  // as one more geometry
};
Mesh quad(Vec3 center, Vec3 half_x, Vec3 half_y);  // faces cross(half_x, half_y); uv 0 to 1
Mesh box(Vec3 min, Vec3 max, bool inward = false);
Mesh sphere(float radius, std::uint32_t rings, bool flat = false);  // around the origin, faces outward

Mat4 move(Vec3 by);
Mat4 look(Vec3 eye, Vec3 target, Vec3 up = {0, 1, 0});  // camera to world

// Owns what an RtSceneInput points to.
class SceneData {
public:
    std::uint64_t mesh(Mesh m, bool deforming = false);  // returns ids
    std::uint64_t material(RtMaterial m);
    std::uint64_t instance(std::uint64_t mesh, std::vector<std::uint64_t> materials, Mat4 transform = {});
    std::uint64_t add(Mesh m, RtMaterial material, Mat4 transform = {}) { return instance(mesh(std::move(m)), {this->material(material)}, transform); }
    std::uint64_t light(RtLight l);
    void uniform_sky(float nits) { sky = {.kind = RtSky::Kind::uniform, .radiance = {nits, nits, nits}}; }
    void panorama(std::uint32_t width, std::uint32_t height, const std::function<Vec3(Vec3 direction)>& radiance);

    struct Object {
        std::uint64_t id, mesh;
        std::vector<std::uint64_t> materials;
        Mat4 transform;
        bool cast_shadows = true;
    };
    struct Geometry {
        std::uint64_t id;
        Mesh data;
        bool deforming = false;
        std::uint64_t version = 1, pose = 1;
    };
    std::vector<Geometry> meshes;
    std::vector<RtTexture> textures;
    std::vector<RtMaterial> materials;
    std::vector<Object> objects;
    std::vector<RtLight> lights;
    RtSky sky;
    std::vector<std::array<float, 4>> sky_texels;
    bool reset_history = false;

    RtSceneInput input();  // valid until the next change or call

private:
    std::uint64_t next_ = 1;
    std::vector<RtMesh> mesh_views_;
    std::vector<RtInstance> instance_views_;
};

rhi::ShaderProgram compile_radiance(const std::filesystem::path& source);  // with the include directories of the engine
RtFrame update(RtScene& scene, SceneData& data);                           // records, submits and waits
RtScene make_scene(SceneData& data, RtSceneDesc desc = {});                // updated until nothing waits

// Renders `samples` and returns the image.
struct Render {
    ReferenceSettings settings;
    ReferenceCamera camera;
    std::uint32_t samples = 256;
};
ReferenceTracer make_tracer(const RtScene& scene);
ReferenceImage render(ReferenceTracer& tracer, const Render& r);
ReferenceImage render(SceneData& data, const Render& r);

struct Mean {
    double value = 0, error = 0;  // luminance averaged over a rectangle, and its standard error
};
Mean mean(const ReferenceImage& image, std::uint32_t x0 = 0, std::uint32_t y0 = 0, std::uint32_t x1 = ~0u, std::uint32_t y1 = ~0u);
double luminance(const std::array<float, 3>& c);

}  // namespace test

namespace test {

// Compares a mean with a known value: within 4 standard errors plus `bias` (relative), and with a standard error small
// enough (relative) for that to mean something. Prints a line either way.
void check_mean(const std::string& what, const Mean& measured, double expected, double bias = 2e-4, double needed_precision = 3e-3);
// Within `tolerance` of the expected value, relative to it. doctest::Approx adds 1 to the scale, which doubles what it says
// for values around 1.
inline bool close(double value, double expected, double tolerance) { return std::fabs(value - expected) <= tolerance * std::fabs(expected); }
// 0 to 255 per channel, sRGB, after `gain`; into output/<name>.png.
void write_image(const std::string& name, const ReferenceImage& image, float gain);

inline std::string_view name_of(ReferenceSettings::Sampling s) {
    return s == ReferenceSettings::Sampling::combined ? "combined" : s == ReferenceSettings::Sampling::lights_only ? "lights only" : "surfaces only";
}

// A room lit by every kind of source, with surfaces from mirror-like to rough, and a view of it.
SceneData mixed_room();
inline const ReferenceCamera kView{.transform = look({0.4f, 1.4f, 3.6f}, {0, 0.9f, 0}), .fov_y = 0.8f};

}  // namespace test
