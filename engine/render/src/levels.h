// Which level of detail each mesh of a scene is shown with, and the scene that shows it. The picture and the rays take
// the same one, so a surface never shadows itself with another shape than its own.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "aether/render/render_scene.h"

namespace aether::render {

// A camera, as far as the choice of levels asks for it.
struct LevelView {
    Vec3 eye{};
    float near_plane = 0.1f;
    float focal = 1;  // pixels of the output that a metre covers at a metre's distance, or anywhere if orthographic
    bool orthographic = false;
};
LevelView level_view(const RenderCamera& camera, std::uint32_t height);
// How many pixels a metre of the mesh covers, at most, in any of the views. Of the nearest point of the bounds, seen or not:
// what only a mirror shows or only its shadow is never nearer to the eye by a shorter way than the straight one.
float pixels_per_metre(std::span<const LevelView> views, const Mat4& transform, const Bounds& bounds);

// What a window that must not stall asks for: a mesh is shown only once the GPU has it, for the picture and for rays.
// Until then whatever was shown in its place stays, and a new thing is not there yet.
struct Staging {
    std::function<bool(const Mesh&)> ready{};            // the GPU has it
    bool on_time = true;                                 // the picture before kept up with the display
    std::vector<std::shared_ptr<const Mesh>> ahead{};    // out: what to get ready, the first first
    bool waiting = false;                                // out: something is not yet shown as asked for
};

// How much of the shared geometry the meshes of a scene can fill: each in full and with each of its levels.
class LevelRoom {
public:
    // Vertices and indices of the scene's meshes together. A mesh is counted once, and forgotten when the scene no longer has
    // it: a game that remakes its ground gets a mesh with a new id each time.
    std::array<std::uint64_t, 2> of(const RenderScene& scene);
    std::size_t held() const { return counted_.size(); }

private:
    std::unordered_map<std::uint64_t, std::array<std::uint64_t, 2>> counted_;  // by the id of a mesh
};

class Levels {
public:
    // Triangles of meshes that are new that one staged picture takes at once: about what a CPU sends in 2 to 3 ms.
    static constexpr std::size_t kAtOnce = 65'000;
    // Pictures for which something finer waits for one that was on time, before it comes regardless.
    static constexpr int kPatience = 15;
    // Changes of level that one picture asks for, together, nearest first. Each costs the picture's thread its making, its upload
    // and its ray structure, about a quarter of a millisecond for a small one (M4), and rays build 100,000 triangles in about
    // 4 ms of the GPU (interpolated). A mesh that is larger comes alone.
    static constexpr std::size_t kFinerMeshes = 10, kFinerTriangles = 100'000, kFinerBytes = 8u << 20;
    // Triangles of levels that one staged picture puts together on its own thread; large ones go to another thread.
    static constexpr std::size_t kMadePerPicture = 100'000;
    // Pictures after which what still is not there is taken at once: a mesh that is replaced faster than it arrives
    // would never be shown otherwise.
    static constexpr int kLate = 60;

    // `scene` itself if every mesh is shown in full, else one that is like it and names what is shown. The same object again
    // for the same scene and choice. `live`: pictures follow one another, so a mesh gets coarser only once it is well under
    // the limit. With `staging` as above; without it everything that the views and the limit ask for is named at once.
    std::shared_ptr<const RenderScene> choose(const std::shared_ptr<const RenderScene>& scene, std::span<const LevelView> views, float error_pixels, bool live,
                                              Staging* staging = nullptr);

private:
    struct Made {
        std::weak_ptr<const Mesh> base;
        std::vector<std::shared_ptr<const Mesh>> levels;  // [k - 1] is level k; null until wanted
        std::vector<std::future<std::shared_ptr<const Mesh>>> coming;
    };
    // Without `wait`, null if it is not there yet: another thread still makes it, or this picture has made enough, or `make`
    // is not asked for.
    std::shared_ptr<const Mesh> mesh_of(const std::shared_ptr<const Mesh>& base, std::uint32_t level, bool wait, bool make = true);
    std::size_t made_left_ = 0;

    std::map<std::uint64_t, Made> made_;  // by the id of the full mesh
    // Live, of the picture before: the level of each entity (by entity and mesh), the mesh of each instance, and their ids.
    std::unordered_map<std::uint64_t, std::uint32_t> shown_;
    std::unordered_map<std::uint64_t, std::shared_ptr<const Mesh>> last_;
    std::unordered_set<std::uint64_t> present_;
    std::unordered_map<std::uint64_t, int> late_;  // pictures for which an instance has waited for what it should show
    int waited_ = 0;  // pictures for which something finer has waited
    std::shared_ptr<const RenderScene> from_, to_;
    std::vector<const Mesh*> of_;  // what each instance of from_ is shown with; null: not yet
};

}  // namespace aether::render
