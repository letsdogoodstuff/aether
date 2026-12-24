#pragma once

#include <cmath>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "aether/core/json.h"
#include "aether/render/image.h"
#include "aether/render/render_scene.h"
#include "aether/render/renderer.h"
#include "aether/scene/schema.h"
#include "aether/scene/world.h"
#include "support.h"

// Shared by the renderer's GPU tests.
namespace test {

using namespace aether;
using render::Buffer;

rhi::Device& device();
render::Renderer& renderer();

// Builds worlds from component JSON, as commands do.
struct Stage {
    scene::World world;
    render::Extractor extractor;
    EntityId add(std::initializer_list<std::pair<std::string_view, std::string_view>> components, EntityId parent = {});
    void patch(EntityId id, std::string_view component, std::string_view json);
    std::shared_ptr<const render::RenderScene> extract(std::uint64_t tick = 0);  // the clock stands at 0
    std::shared_ptr<const render::RenderScene> running(std::uint64_t tick);      // and here 60 ticks are a second
};

// Scenes used by several tests.
void shapes_outdoors(Stage& s);  // seen from (5, 3.2, 9) to (0, 0.9, 0), 38 degrees
void room_at_night(Stage& s);    // a point, a spot and a rectangular light; from (0.4, 1.6, 5.6) to (0, 1.1, -0.5), 48 degrees
// The arrangement of benchmarks/gen/scenes.py `outdoor` in built-in shapes: the same materials, sun and camera, which is
// at (0.6, 1.7, 7.2) looking to (0, 0.9, 0), 45 degrees, EV100 14.
void benchmark_outdoors(Stage& s);

render::RenderCamera look(Vec3 from, Vec3 at, float fov_y_degrees = 40);
render::RenderResult draw(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, std::vector<Buffer> buffers,
                          const std::function<void(render::RenderRequest&)>& change = {});
// How far a value is from what it should be. doctest::Approx also allows an absolute difference.
inline double relative(double found, double expected) { return std::fabs(found - expected) / std::fabs(expected); }
// Values of a one- to three-channel image at a pixel.
Vec3 pixel(const render::Image& image, std::uint32_t x, std::uint32_t y);
// Mean over a square of the given half size.
Vec3 mean(const render::Image& image, std::uint32_t x, std::uint32_t y, std::uint32_t half);
// Median time on the GPU of a picture at 1920 x 1080 as a window shows it, each alone, while the simulation runs from this tick on.
double live_ms(Stage& s, const render::RenderCamera& camera, const render::Settings& settings, std::uint64_t tick, int pictures = 60);
void save(const render::Image& image, std::string_view name, float ev100 = 12);

// Any 8-bit RGB or RGBA PNG without interlacing, as RGBA. Independent of the encoder.
render::Pixels decode_png(std::string_view file);
// Compares with tests/render/references/<name>.png: the mean difference per channel is at most `mean` of 255, and at
// most `share` of the channels differ by more than 12. With AETHER_UPDATE_REFERENCES set, writes the reference instead.
void check_reference(const render::Pixels& image, const std::string& name, double mean, double share);

}  // namespace test
