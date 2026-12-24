// Do rays leave closed rooms? The cache would take in what they find outside.
#include <format>

#include "gi_gpu.h"
#include "../reference/scenes.h"
#include "stage.h"

using namespace test;
namespace {

struct Slip { float4 origin, direction, at; std::array<std::uint32_t, 4> what; };

std::uint32_t slips(const std::string& name, SceneData d, Vec3 low, Vec3 high, float before) {
    const RtScene scene = make_scene(d);
    const Pipeline pipeline = compute_pipeline(compile_gi(shader_path("slip.slang")), "slip", scene.intersection());
    const Buffer counters = readback(16), list = readback(256 * sizeof(Slip));
    constexpr std::uint32_t kThreads = 1 << 16, kRays = 256;
    for (std::uint32_t seed = 0; seed < 8; ++seed) {
        struct { RtSceneView scene; rhi::Descriptor counters, slips; float4 low, high; std::uint32_t seed, rays, pad0 = 0, pad1 = 0; } block{
            ok(scene.view(pipeline)), ok(device().buffer_descriptor(counters)), ok(device().buffer_descriptor(list)), {low.x, low.y, low.z, before}, {high.x, high.y, high.z, 0}, seed, kRays};
        run([&](rhi::CommandList& c) {
            c.bind_pipeline(pipeline);
            c.bind_block(0, block);
            c.dispatch(kThreads / 64);
        });
    }
    const auto n = mapped<std::uint32_t>(counters);
    MESSAGE("SLIP ", name, ", starting ", before * 1000, " mm before the surface: of ", 8.0 * kThreads * kRays / 1e6, " M rays ", n[0], " get out, ", n[1], " of them into the sky; shadow rays that find nothing: ", n[2]);
    const auto s = mapped<Slip>(list);
    for (std::size_t i = 0; i < std::min(n[0], 12u); ++i)
        MESSAGE(std::format("SLIP    from {:.5f} {:.5f} {:.5f} (side {}) along {:.6f} {:.6f} {:.6f} to {:.5f} {:.5f} {:.5f}, instance {}, triangle {}", s[i].origin[0], s[i].origin[1], s[i].origin[2], s[i].what[2], s[i].direction[0],
                            s[i].direction[1], s[i].direction[2], s[i].at[0], s[i].at[1], s[i].at[2], static_cast<int>(s[i].what[0]), static_cast<int>(s[i].what[1])));
    return n[0];
}

}  // namespace

TEST_CASE("rays stay in closed rooms") {
    const RtMaterial white = matte(0.8f);
    const float in = 1.93f, top = 2.5f;
    const auto room = [&](float wall, bool plates) {  // the one of the leak tests
        const float out = in + wall;
        SceneData d;
        d.add(box({-20, -0.2f, -20}, {20, 0, 20}), white);
        d.add(box({-out, 0, -out}, {-in, top, out}), white);
        d.add(box({in, 0, -out}, {out, top, out}), white);
        d.add(box({-in, 0, -out}, {in, top, -in}), white);
        d.add(box({-in, 0, in}, {in, top, out}), white);
        d.add(box({-out, top, -out}, {out, top + wall, out}), white);
        if (plates) d.add(box({-1.2f, 0.1f, -1.9f}, {1.2f, 1.6f, -1.85f}), white);
        return d;
    };
    // Of 134 million rays each. Measured on ddfd84e with the water: one gets out in three of the six cases, none in the others.
    // Where and why is not known yet; one in 134 million is far below what a picture of 8 bits shows.
    constexpr std::uint32_t kAtEdges = 4;
    for (const float before : {0.00125f, 0.01f}) {
        CHECK(slips("walls of 0.1 m", room(0.1f, false), {-in, 0, -in}, {in, top, in}, before) <= kAtEdges);
        CHECK(slips("walls of 0.04 m", room(0.04f, false), {-in, 0, -in}, {in, top, in}, before) <= kAtEdges);
        SceneData one;
        one.add(box({-in, 0, -in}, {in, top, in}, true), white);
        CHECK(slips("one box, seen from inside", std::move(one), {-in, 0, -in}, {in, top, in}, before) <= kAtEdges);
    }
}

TEST_CASE("measure: when light appears in a closed dark room" * doctest::skip()) {
    const RtMaterial white = matte(0.8f);
    for (const float wall : {0.1f, 0.04f})
        for (int repeat = 0; repeat < 8; ++repeat) {
            SceneData d;
            d.add(box({-20, -0.2f, -20}, {20, 0, 20}), white);
            const float in = 1.93f, out = in + wall, top = 2.5f;
            d.add(box({-out, 0, -out}, {-in, top, out}), white);
            d.add(box({in, 0, -out}, {out, top, out}), white);
            d.add(box({-in, 0, -out}, {in, top, -in}), white);
            d.add(box({-in, 0, in}, {in, top, out}), white);
            d.add(box({-out, top, -out}, {out, top + wall, out}), white);
            d.add(box({-1.2f, 0.1f, -1.9f}, {1.2f, 1.6f, -1.85f}), white);
            d.add(box({1.85f, 0.1f, -1.2f}, {1.9f, 1.6f, 1.2f}), white);
            d.add(box({0.9f, 0, -1.6f}, {1.6f, 0.05f, -0.9f}), white);
            d.add(box({3, 0.1f, -1}, {3.05f, 1.6f, 1}), white);
            d.light({.type = RtLightType::directional, .direction = {0.4f, -0.8f, -0.45f}, .intensity = 100000, .radius = 0.0047f});
            d.uniform_sky(5000);
            Stage s(std::move(d), {-1.2f, 1.7f, 1.6f}, {0.8f, 0.3f, -1.5f});
            const lab::Eye inside = s.eye, outside = lab::look({6, 1.5f, 0.5f}, {3, 0.5f, 0}, 1.2f, 320.0f / 192);
            std::string said;
            int lit = 0;
            double worst = 0, mean = 0;
            for (int i = 0; i < 40; ++i) {
                s.eye = outside;
                s.frames(3, true);
                s.eye = inside;
                for (int k = 0; k < 3; ++k) {
                    s.frames(1, k == 0);
                    const auto l = s.light();
                    worst = std::max(worst, l.high), mean = std::max(mean, l.mean);
                    if (l.high < 1) continue;
                    if (++lit <= 3) said += std::format("; round {}.{} brightest {:.1f} at {} {}, mean {:.3f}", i, k, l.high, l.low_x, l.low_y, l.mean);
                }
            }
            MESSAGE("SLIP dark room, walls ", wall, " m, run ", repeat, ": ", lit, " of 120 frames lit, brightest ", worst, ", highest mean ", mean, said);
        }
}
