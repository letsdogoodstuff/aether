// How much light gets through thin walls, how far that depends on the random numbers, and which way it takes.
#include <algorithm>
#include <cstdlib>
#include <format>

#include "gi_gpu.h"
#include "stage.h"

using namespace test;
namespace {

constexpr float kInner = 1.93f, kTop = 2.5f;  // the cells there reach from 1.875 to 2 m

SceneData room(float wall) {  // the one of "no light gets through thin walls"
    const RtMaterial white = matte(0.8f);
    const float in = kInner, out = in + wall;
    SceneData d;
    d.add(box({-20, -0.2f, -20}, {20, 0, 20}), white);
    d.add(box({-out, 0, -out}, {-in, kTop, out}), white);
    d.add(box({in, 0, -out}, {out, kTop, out}), white);
    d.add(box({-in, 0, -out}, {in, kTop, -in}), white);
    d.add(box({-in, 0, in}, {in, kTop, out}), white);
    d.add(box({-out, kTop, -out}, {out, kTop + wall, out}), white);
    d.light({.type = RtLightType::directional, .direction = {0.4f, -0.8f, -0.45f}, .intensity = 100000, .radius = 0.0047f});
    d.uniform_sky(5000);
    return d;
}

// Of leak.slang.
struct Counters {
    std::uint32_t cells, both, lit_outside, first, crowded, unsure, clear;  // valid cells; those of the floor with parts of both sides; of them lit from outside: just now, ...
    std::uint32_t bright, most, direct;                                     // cells with a point inside that have light; the most light, * 100; those that have it from the sun
    std::uint32_t old, sky, gone, second, straight;                         // where the brightest link leads: nowhere bright, sky, to a cell given up or split since, one lit inside, one lit outside
    std::uint32_t solid, solid_bright, solid_most, from_solid;             // cells whose rays start in the solid of the walls; those with light; the most; and brightest links that lead there
    std::uint32_t copies;                                                   // cells that another place of the same bucket holds already
};

class Looker {
public:
    explicit Looker(Stage& stage) : stage_(stage), pipeline_(compute_pipeline(compile_gi(shader_path("leak.slang")), "look")) {}
    Counters look(float wall, float dark) {
        struct {
            std::array<std::uint32_t, 28> cache{};
            float inner, outer, top, dark;
            rhi::Descriptor counters;
            std::array<std::uint32_t, 2> pad{};
        } block{{}, kInner, kInner + wall, kTop, dark, {}, {}};
        const GiLookupView view = stage_.runner.gi().lookup();
        std::copy_n(view.words.begin(), block.cache.size(), block.cache.begin());  // GiLookup begins with it
        const Buffer out = readback(sizeof(Counters));
        block.counters = ok(device().buffer_descriptor(out));
        run([&](rhi::CommandList& c) {
            c.bind_pipeline(pipeline_);
            c.bind_block(0, block);
            c.dispatch(GiSettings{}.cache_cells / 64);
        });
        return mapped<Counters>(out)[0];
    }

private:
    Stage& stage_;
    Pipeline pipeline_;
};

struct Leak { double mean = 0, worst = 0; std::uint32_t solid = 0, bright = 0, frames = 0, copies = 0; };  // inside / outside; most cells in the walls, and with light; frames with any
// Goes in and out 40 times like the test, whose figures are those of the last 20 visits.
Leak visit(float wall, std::uint32_t first_frame, bool explain) {
    Stage s(room(wall), {-1.5f, 1.6f, 1.5f}, {1, 0.2f, -1}, {.first_frame = first_frame});
    Looker looker(s);
    const lab::Eye inside = s.eye, outside = lab::look({4, 1.5f, 3.5f}, {2, 0, 0}, 1.2f, 320.0f / 192);
    Leak leak;
    double bright = 0;
    int said = 0, lit = 0;
    for (int i = 0; i < 40; ++i) {
        s.eye = outside;
        s.frames(3, true);
        if (i == 19 || i == 39) bright = s.light().mean + 100000 * 0.8 / 3.14159;
        s.eye = inside;
        for (int k = 0; k < 3; ++k) {
            s.frames(1, k == 0);
            const Counters c = looker.look(wall, 1);
            leak.solid = std::max(leak.solid, c.solid), leak.bright = std::max(leak.bright, c.solid_bright), leak.frames += c.solid > 0 ? 1 : 0, leak.copies = std::max(leak.copies, c.copies);
            if (!explain && (k < 2 || i < 20)) continue;
            const auto light = s.light();
            if (k == 2 && i >= 20) leak.mean += light.mean / 20, leak.worst = std::max(leak.worst, light.high);
            if (!explain || light.high < 1) continue;
            ++lit;
            if (said >= 10) continue;
            ++said;
            MESSAGE(std::format("LEAK   visit {}.{}: image mean {:.2f}, brightest {:.1f}; floor cells with both sides {}, lit from outside {} (just now {}, crowded {}, unsure {}, clear {}); "
                                "cells inside with light {} (most {:.1f}, from the sun {}), their brightest link: dark {}, sky {}, gone {}, room {}, solid of the walls {}, outside {}; cells in that solid {}, with light {} (most {:.1f})",
                                i, k, light.mean, light.high, c.both, c.lit_outside, c.first, c.crowded, c.unsure, c.clear, c.bright, c.most / 100.0, c.direct, c.old, c.sky, c.gone, c.second, c.from_solid, c.straight, c.solid, c.solid_bright, c.solid_most / 100.0));
        }
    }
    leak.mean /= bright, leak.worst /= bright;
    MESSAGE(std::format("LEAK walls of {} m, random numbers from {}: mean inside / outside {:.3g}, brightest pixel ever {:.3g}; cells in the walls: {} at most, {} of them with light, in {} of 120 frames; copies of cells {}, rays without room {}{}", wall, first_frame, leak.mean, leak.worst, leak.solid, leak.bright, leak.frames, leak.copies, s.refused,
                        explain ? std::format("; {} of 120 frames lit", lit) : std::string()));
    return leak;
}

}  // namespace

TEST_CASE("no ray of a cell starts inside a thin wall") {
    // Where the leaks through such walls began. Measured in 30 runs each: in 20 if points were rounded to 1/512 of the cell, in 6 if
    // exact but left where the ray hit, in none as they are now. One run in three misses the fault, four in a row 1 in 80.
    for (std::uint32_t run = 0; run < 4; ++run) {
        const Leak leak = visit(0.04f, run * 1009, false);
        CHECK(leak.solid == 0);
        CHECK(leak.mean < 1e-3);
        CHECK(leak.worst < 1e-2);
    }
}

TEST_CASE("measure: which way light takes through a thin wall" * doctest::skip()) {
    const char* wall = std::getenv("AETHER_LEAK_WALL");
    const char* runs = std::getenv("AETHER_LEAK_RUNS");
    const int count = runs != nullptr ? std::atoi(runs) : 30;
    for (int run = 0; run < count; ++run) visit(wall != nullptr ? std::strtof(wall, nullptr) : 0.04f, static_cast<std::uint32_t>(run) * 1009, run < 1);
}
