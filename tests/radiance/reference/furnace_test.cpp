// Energy: places where the answer is the same everywhere, whatever the geometry.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "scenes.h"

using namespace test;
namespace {

using Sampling = ReferenceSettings::Sampling;

// A room around the origin whose walls emit and reflect.
SceneData closed_room(RtMaterial walls) {
    SceneData data;
    data.add(box({-1, -1, -1}, {1, 1, 1}, true), walls);
    return data;
}
const ReferenceCamera kInside{.transform = look({0.5f, 0.3f, 0.7f}, {-0.4f, -0.2f, -1}), .fov_y = 1.4f};
const ReferenceCamera kWall{.transform = look({0, 0, 0.5f}, {0, 0, -1}), .orthographic = true, .ortho_height = 1};  // 0.5 m from its edges

}  // namespace

TEST_CASE("closed furnace: walls that emit E and reflect a share a of it glow with E / (1 - a)") {
    for (const float albedo : {0.2f, 0.5f, 0.8f, 0.95f}) {
        SceneData data = closed_room({.base_color = {albedo, albedo, albedo}, .emissive = {10, 10, 10}, .specular = 0});
        const Render r{.settings = {.width = 64, .height = 64}, .camera = kInside, .samples = 512};
        check_mean("Lambert, albedo " + std::to_string(albedo).substr(0, 4), mean(render(data, r)), 10 / (1 - static_cast<double>(albedo)));
    }
}

TEST_CASE("each bounce in the closed furnace adds its power of the albedo") {
    SceneData data = closed_room({.base_color = {0.7f, 0.7f, 0.7f}, .emissive = {10, 10, 10}, .specular = 0});
    const RtScene scene = make_scene(data);
    ReferenceTracer tracer = make_tracer(scene);
    for (const Sampling way : {Sampling::combined, Sampling::lights_only, Sampling::surfaces_only})
        for (const std::uint32_t bounce : {0u, 1u, 2u, 5u}) {
            // Points chosen on a wall that the shaded point nearly touches have weights without bound, and the variance over
            // a view with corners is infinite. So lights only is judged from the middle of a wall for one bounce, where it
            // is finite, and gets more samples for the others.
            const bool lights = way == Sampling::lights_only;
            const Render r{.settings = {.width = 64, .height = 64, .first_bounce = bounce, .last_bounce = bounce, .sampling = way}, .camera = lights && bounce == 1 ? kWall : kInside, .samples = lights ? 8192u : 512u};
            check_mean("bounce " + std::to_string(bounce) + ", " + std::string(name_of(way)), mean(render(tracer, r)), 10 * std::pow(0.7, bounce), 2e-4, 1e-2);
        }
}

TEST_CASE("white furnace: white surfaces vanish in a uniform sky") {
    // A box open to two sides, so that most light arrives after several bounces between all roughnesses. In a nearly closed
    // one, paths between white rough metals would grow so long that chance dominates: each reflection keeps the energy
    // only on average.
    for (const float metallic : {0.0f, 1.0f})
        for (const float roughness : {0.05f, 0.2f, 0.4f, 0.7f, 1.0f}) {
            SceneData data;
            Mesh room = box({-1, -1, -1}, {1, 1, 1}, true);
            room.indices.resize(room.indices.size() - 6);  // the side at +Z
            room.indices.erase(room.indices.begin() + 18, room.indices.begin() + 24);  // the top
            // White rough metal keeps energy only on average at each reflection, so the spread grows with every bounce: here
            // from 0.01 to 0.3% between 1 and 32. With only the floor and the back wall it falls with the samples as it should.
            const bool noisy = metallic > 0 && roughness > 0.9f;
            if (noisy) room.indices.erase(room.indices.begin(), room.indices.begin() + 12);
            data.add(room, {.base_color = {1, 1, 1}, .roughness = roughness, .metallic = metallic});
            data.add(box({-0.3f, -1, -0.5f}, {0.3f, -0.2f, 0.1f}), {.base_color = {1, 1, 1}, .roughness = 1 - roughness / 2, .metallic = 1 - metallic});
            data.uniform_sky(100);
            const Render r{.settings = {.width = 64, .height = 64}, .camera = {.transform = look({0.3f, 0.2f, 0.9f}, {-0.2f, -0.4f, -1}), .fov_y = 1.3f}, .samples = metallic > 0 && roughness > 0.6f ? 8192u : 512u};
            // The table's error, below, is counted several times over by the bounces.
            check_mean("room, metallic " + std::to_string(static_cast<int>(metallic)) + ", roughness " + std::to_string(roughness).substr(0, 4), mean(render(data, r)), 100, 1e-2);
        }
}

TEST_CASE("one reflection of a uniform sky, by angle") {
    // The surface model alone. What differs from 1 is the brdf table's error, not the tracer's.
    double worst = 0;
    for (const float metallic : {0.0f, 1.0f})
        for (const float roughness : {0.05f, 0.1f, 0.25f, 0.5f, 0.75f, 1.0f})
            for (const float cosine : {0.1f, 0.3f, 0.6f, 0.95f}) {
                SceneData data;
                data.add(quad({0, 0, 0}, {100, 0, 0}, {0, 0, -100}), {.base_color = {1, 1, 1}, .roughness = roughness, .metallic = metallic});
                data.uniform_sky(1);
                const float sine = std::sqrt(1 - cosine * cosine);
                const Render r{.settings = {.width = 64, .height = 64}, .camera = {.transform = look({5 * sine, 5 * cosine, 0}, {0, 0, 0}), .orthographic = true, .ortho_height = 0.5f}, .samples = 512};
                const Mean m = mean(render(data, r));
                worst = std::max(worst, std::fabs(m.value - 1));
                if (std::fabs(m.value - 1) > 2e-3) std::printf("  metallic %g, roughness %.2f, cosine %.2f: %.5f +- %.5f\n", static_cast<double>(metallic), static_cast<double>(roughness), static_cast<double>(cosine), m.value, m.error);
                CHECK(m.value < 1 + 5e-3);
                CHECK(m.value > 1 - 1e-2);
            }
    std::printf("  white surfaces return 1 within %.3f%% at worst\n", worst * 100);
}
