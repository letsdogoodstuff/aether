#pragma once

#include <algorithm>
#include <cmath>

#include "../reference/scenes.h"
#include "lab/runner.h"

namespace test {

// The whole realtime GI in a scene of the test's making.
struct Stage {
    SceneData data;
    RtScene scene;
    lab::Runner runner;
    lab::Eye eye;
    std::uint32_t refused = 0;  // rays of one frame that found no room for a cell, at most

    Stage(SceneData d, Vec3 from, Vec3 to, GiSettings settings = {}, std::uint32_t width = 320, std::uint32_t height = 192)
        : data(std::move(d)), scene(make_scene(data)), runner(ok(lab::Runner::create(device(), compiler(), scene, width, height, settings))),
          eye(lab::look(from, to, 1.2f, static_cast<float>(width) / static_cast<float>(height))) {}
    void frames(int count, bool cut = false) {
        const std::uint32_t before = refused;
        for (int i = 0; i < count; ++i) {
            auto c = ok(device().begin_commands());
            const RtFrame changes = ok(scene.update(c, data.input()));
            ok(runner.frame(c, eye, changes, cut && i == 0));
            runner.gi().copy_stats(c);
            ok(device().wait(ok(device().submit(std::move(c)))));
            refused = std::max(refused, ok(runner.gi().read_stats()).cells_refused);
        }
        if (refused > before) CHECK(refused == 0);  // such rays bring no light, and nothing in an image shows why
    }
    struct Range { double low = 1e30, mean = 0, high = 0; std::size_t low_x = 0, low_y = 0; };
    Range light() {  // irradiance / pi over the visible surfaces
        const lab::Image image = ok(runner.read("result")), depth = ok(runner.read("depth"));
        Range r;
        double count = 0;
        for (std::size_t i = 0; i < image.pixels.size(); ++i) {
            if (depth.pixels[i][0] <= 0) continue;
            const double v = static_cast<double>(lab::luminance(image.pixels[i]));
            if (v < r.low) r.low = v, r.low_x = i % image.width, r.low_y = i / image.width;
            r.mean += v, r.high = std::max(r.high, v);
            count += 1;
        }
        r.mean /= std::max(count, 1.0);
        return r;
    }
};
inline RtMaterial matte(float albedo, float nits = 0) { return {.base_color = {albedo, albedo, albedo}, .emissive = {nits, nits, nits}, .roughness = 1, .specular = 0}; }

}  // namespace test
