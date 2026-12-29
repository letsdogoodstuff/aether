// Analytic lights in reflections, changes of light, and light of any strength.
#include "truth.h"

#include <format>

using namespace test;
namespace {

RtMaterial block_of(bool metallic) {
    return metallic ? metal(0.6f) : RtMaterial{.base_color = {0, 0, 0}, .roughness = 0.7f, .specular = 1};  // black, but for its reflection
}
// Only the sun shines, on a block that a metal plate shows. It comes from a little below, so it does not meet the plate.
SceneData sunlit(float plate, bool metallic) {
    SceneData d;
    d.add(quad({0, 0, 0}, {1.6f, 0, 0}, {0, 0, -1.6f}), metal(plate));
    d.add(box({-1.2f, 0.5f, -2.4f}, {1.2f, 1.9f, -2}), block_of(metallic));
    const float down = std::sqrt(1 + 0.12f * 0.12f);
    d.light({.type = RtLightType::directional, .direction = {0, 0.12f / down, -1 / down}, .intensity = 10000, .radius = 0.0047f});
    return d;
}
SceneData lamp_room(float roughness, float candela, float albedo = 0.5f) {
    SceneData d;
    d.add(box({-2, 0, -2}, {2, 2.6f, 2}, true), matte(albedo));
    d.add(quad({0, 0.05f, -0.2f}, {1.5f, 0, 0}, {0, 0, -0.9f}), metal(roughness));
    d.light({.type = RtLightType::point, .position = {0.6f, 1.9f, -0.5f}, .intensity = candela, .radius = 0.05f});
    return d;
}
constexpr Vec3 kFrom{0, 1.5f, 1.8f}, kTo{0, 0.3f, -0.5f};

}  // namespace

TEST_CASE("surfaces that shine in the sun do so in reflections too, once") {
    // Roughness 0: thin bundles, for which lights are sampled. 0.34: wide ones, which read the cells; those do not know in which
    // direction a surface reflects, so only the amount is right.
    for (const float plate : {0.0f, 0.34f})
        for (const bool metallic : {true, false}) {
            Stage s(sunlit(plate, metallic), {0, 1.2f, 2.2f}, {0, 0.2f, -0.6f});
            s.frames(80);
            const double r = ratio(reflected(s), truth(s, 512));
            MESSAGE("plate of roughness ", plate, " shows a ", metallic ? "metal" : "black", " block in the sun: ours / reference ", r);
            CHECK(close(r, 1, plate == 0 ? 0.1 : 0.4));
        }
}

TEST_CASE("a painted lamp keeps its specular strength inside a reflection") {
    // The painted host carries the direct specular factor in the spare
    // right axis. The mirrored metal block has no diffuse response.
    const auto light = [](float strength) {
        SceneData scene = sunlit(0, true);
        auto& lamp = scene.lights[0];
        lamp.half_width = lamp.half_height = 1;
        lamp.right = {-2, 2, strength};
        lamp.up = {1, 0, 0};  // disable indirect light to isolate the direct highlight
        Stage s(std::move(scene), {0, 1.2f, 2.2f}, {0, 0.2f, -0.6f});
        s.frames(40);
        double sum = 0;
        for (double sample : reflected(s)) sum += sample;
        return sum;
    };
    const double full = light(1), half = light(0.5f), off = light(0);
    MESSAGE("painted highlight full / half / off: ", full, " / ", half, " / ", off);
    REQUIRE(full > 0);
    CHECK(std::abs(half / full - 0.5) < 0.05);
    CHECK(off < 0.02 * full);
}

TEST_CASE("a plate reflects as much light of small lamps as there is, of one alone and of one among many") {
    // Three errors of 3 to 10% each once hid each other here, so the limits hold on both sides. One run scatters by 0.3 to 0.8% at
    // roughness 0.42, and by 2% at 0.12 with one lamp.
    struct Case { int others; float roughness; double limit; };
    for (const Case& c : {Case{0, 0.12f, 0.06}, Case{0, 0.42f, 0.03}, Case{7, 0.42f, 0.03}}) {
        SceneData d;
        d.add(box({-1.6f, 0, -1.6f}, {1.6f, 2.6f, 2}, true), matte(0));
        d.add(quad({0, 0.02f, 0}, {1.5f, 0, 0}, {0, 0, -1.5f}), metal(c.roughness));
        d.add(quad({0.1f, 1.1f, -1.58f}, {0.06f, 0, 0}, {0, 0.06f, 0}), matte(0, 5000));
        for (int i = 0; i < c.others; ++i) d.add(quad({-1.2f + 0.4f * static_cast<float>(i), 2.3f, 1.98f}, {-0.06f, 0, 0}, {0, 0.06f, 0}), matte(0, 5000));
        Stage s(std::move(d), {0, 1.5f, 1.8f}, {0, 0.1f, -0.2f}, {.probes = false});
        s.frames(80);
        const Truth exact = truth(s, 2048);
        double r = 0;
        for (int i = 0; i < 16; ++i) s.frames(4), r += ratio(reflected(s), exact) / 16;
        MESSAGE("roughness ", c.roughness, ", ", c.others, " other lamps: ours / reference ", r);
        CHECK(close(r, 1, c.limit));
    }
}

// The panel is 0.6 m wide, so that many rays find it: no rays are aimed at what is only seen. One of 0.2 m comes out a fifth darker than in the path tracer
// (backlog.md), which has nothing to do with the fading. Before the path tracer had the rule, its panel was as bright at every roughness.
TEST_CASE("what is only seen is mirrored by smooth surfaces and fades with roughness as in the path tracer") {
    for (const float roughness : {0.3f, 0.42f, 0.6f}) {
        std::array<double, 2> exact{}, ours{};
        for (const bool flame : {false, true}) {
            SceneData d;
            d.add(quad({0, 0.02f, 0}, {1.5f, 0, 0}, {0, 0, -1.5f}), metal(roughness));
            d.uniform_sky(10);
            RtMaterial glow = matte(0, flame ? 555.0f : 0.0f);  // a dark one hides as much of the sky
            glow.emissive_lights = false;
            d.add(quad({0.1f, 0.9f, -1.2f}, {0.3f, 0, 0}, {0, 0.3f, 0}), glow);
            Stage s(std::move(d), {0, 1.5f, 1.8f}, {0, 0.1f, -0.2f});
            s.frames(80);
            const Truth truly = truth(s, 2048);
            for (const double l : truly.light) exact[flame] += l;
            double r = 0;
            for (int i = 0; i < 16; ++i) s.frames(4), r += ratio(reflected(s), truly) / 16;
            ours[flame] = r * exact[flame];
        }
        const double part = (exact[1] - exact[0]) / exact[0], own = (ours[1] - ours[0]) / exact[0];
        MESSAGE("roughness ", roughness, ": the glow adds ", part, " of the light without it in the path tracer, ", own, " in ours");
        if (roughness > 0.5f) {
            CHECK(std::fabs(part) < 0.01);
            CHECK(std::fabs(own) < 0.02);
        } else {
            CHECK(part > 0.3);
            CHECK(own / part > 0.85);
            CHECK(own / part < 1.08);
        }
    }
}

TEST_CASE("a lamp whose glass mirrors a little itself has all its light in glossy surfaces, on both sides of roughness 0.1") {
    // Beside the direction of the mirror, so that only the tail of the lobe shows it, against a dark sky: far brighter than all else there.
    for (const float glass : {1.0f, 0.4f}) {
        for (const float roughness : {0.099f, 0.101f, 0.2f}) {
            SceneData d;
            d.add(quad({0, 0, 0}, {0.8f, 0, 0}, {0, 0.8f, 0}), metal(roughness));
            d.uniform_sky(0.05f);
            RtMaterial glow = matte(0, 9000);
            if (glass < 1) glow.roughness = glass, glow.specular = 1;
            d.add(sphere(0.21f, 32), glow, move({15 * std::sin(0.0873f), 0, 15 * std::cos(0.0873f)}));
            Stage s(std::move(d), {0, 0, 4}, {0, 0, 0});
            s.frames(80);
            const Truth truly = truth(s, 2048);
            double r = 0;
            for (int i = 0; i < 16; ++i) s.frames(4), r += ratio(reflected(s), truly) / 16;
            MESSAGE("glass of roughness ", glass, " in metal of ", roughness, ": ", r, " of the path tracer's light");
            CHECK(close(r, 1, 0.05));
        }
    }
}

TEST_CASE("the last of many lights shines in reflections like the first") {
    std::array<double, 2> light{};
    for (const bool last : {false, true}) {
        SceneData d = lamp_room(0, 300, 0.05f);  // the cells of the GI know 64 lights only, so what walls send to each other must not matter
        const RtLight lamp = d.lights[0];
        d.lights.clear();
        if (!last) d.light(lamp);
        for (int i = 0; i < 99; ++i) d.light({.type = RtLightType::point, .position = {-1.5f + 0.03f * static_cast<float>(i), 1, 1.5f}, .intensity = 0.001f, .radius = 0.01f});
        if (last) d.light(lamp);
        Stage s(std::move(d), {0, 0.6f, 0.4f}, {0, 0, -0.4f});  // close, so that the rays' bundles are thin
        s.frames(80);
        light[last] = s.light().mean;
    }
    MESSAGE("reflected light with the lamp first ", light[0], " nits, last ", light[1]);
    CHECK(light[1] > 0.8 * light[0]);  // the little that the walls send to each other is missing
}

TEST_CASE("the noise does not depend on how bright a scene is") {
    for (const float roughness : {0.3f, 0.7f}) {
        std::array<double, 2> noise{};
        for (const bool bright : {false, true}) {
            SceneData d;  // black pillars in front of glowing walls
            d.add(box({-2, 0, -2}, {2, 2.6f, 2}, true), matte(0, bright ? 12000 : 12));
            for (int i = 0; i < 7; ++i) d.add(box({-1.8f + 0.55f * static_cast<float>(i), 0, -1.9f}, {-1.55f + 0.55f * static_cast<float>(i), 2.6f, -1.7f}), matte(0));
            d.add(quad({0, 0.05f, -0.2f}, {1.5f, 0, 0}, {0, 0, -0.9f}), metal(roughness));
            Stage s(std::move(d), kFrom, kTo);
            s.frames(100);
            noise[bright] = grain(s, 32, [] {});
        }
        MESSAGE("roughness ", roughness, ": grain ", noise[0], " at 12 nits, ", noise[1], " at 12000");
        CHECK(close(noise[1], noise[0], 0.1));
    }
}

TEST_CASE("reflections follow a lamp that is switched off or on within 20 frames") {
    // Measured: 9 to 16, of which the GI's cells need 8 to 12 in this room before the rays find the new light. A mirror only waits for those.
    // The limit goes back to 15 with the GI that reacts to a switch in 9 to 13 frames instead of 27 to 58.
    for (const float roughness : {0.0f, 0.2f, 0.4f, 0.7f}) {
        double lit = 0;
        for (const bool on : {false, true}) {  // off first, which also tells how much light there is
            Stage s(lamp_room(roughness, on ? 0 : 500), kFrom, kTo);
            s.frames(100);
            if (!on) lit = s.light().mean;
            s.data.lights[0].intensity = on ? 500 : 0;
            int tenth = 0;
            for (int frame = 1; frame <= 90 && tenth == 0; ++frame) {
                s.frames(1);
                if (std::fabs(s.light().mean - (on ? lit : 0)) < 0.1 * lit) tenth = frame;
            }
            MESSAGE("roughness ", roughness, ", switched ", std::string(on ? "on" : "off"), ": 90% of the change after ", tenth, " frames");
            CHECK(tenth > 0);
            CHECK(tenth <= 20);
        }
    }
}

TEST_CASE("light that changes a little in every frame does not make reflections noisy") {
    for (const float roughness : {0.3f, 0.7f}) {
        Stage s(lamp_room(roughness, 500), kFrom, kTo);
        s.frames(100);
        const double still = grain(s, 32, [] {});
        const double changing = grain(s, 32, [&] { s.data.lights[0].intensity *= 1.001f; });
        MESSAGE("roughness ", roughness, ": grain ", still, " under a steady lamp, ", changing, " under one that gets 0.1% brighter per frame");
        CHECK(changing < 1.3 * still);
    }
}

// One of two panels under the ceiling changes. A smooth floor shows the wall behind, not the panels, so it can only be as fast as the light there.
// Without word of the change the averages of the reflections take it for noise at first, since a part of the light stays: 16 to 27 frames.
// At roughness 0.7 pixels that a panel gives little light still do, when it goes out (radiance.md): 29 to 31 frames, 42 to 44 without word.
TEST_CASE("a metal floor follows a glowing panel that comes, goes or changes its glow") {
    for (const bool comes : {false, true})
        for (const float roughness : {0.0f, 0.3f, 0.7f})
            for (const bool off : {true, false}) {
                SceneData d;
                d.add(box({-3, 0, -2.5f}, {3, 3, 2.5f}, true), matte(0.6f));
                d.add(quad({0, 0.05f, -0.95f}, {2.5f, 0, 0}, {0, 0, -1.25f}), metal(roughness));
                for (const float x : {-1.6f, 1.6f}) d.add(box({x - 0.3f, 2.9f, -0.3f}, {x + 0.3f, 2.95f, 0.3f}), matte(0, 2000));
                const SceneData::Object panel = d.objects.back();
                const auto turn = [comes, panel](SceneData& scene, bool on) {
                    if (!comes) scene.materials[3].emissive = on ? Vec3{2000, 2000, 2000} : Vec3{};
                    else {
                        std::erase_if(scene.objects, [&](const SceneData::Object& o) { return o.id == panel.id; });
                        if (on) scene.objects.push_back(panel);
                    }
                };
                turn(d, off);
                constexpr int kStarts = 3;  // one start alone scatters by a few frames
                double before = 0, after = 0;
                std::vector<double> light(120);
                for (int start = 0; start < kStarts; ++start) {
                    Stage s(SceneData(d), {0, 1.6f, 2.2f}, {0, 0.05f, -0.9f});
                    s.frames(120 + 17 * start);
                    for (int i = 0; i < 10; ++i) s.frames(1), before += s.light().mean / 10 / kStarts;
                    turn(s.data, !off);
                    for (double& l : light) s.frames(1), l += s.light().mean / kStarts;
                    for (int i = 0; i < 20; ++i) s.frames(1), after += s.light().mean / 20 / kStarts;
                }
                int until = 0;
                while (until < 120 && std::fabs(light[static_cast<std::size_t>(until)] - before) < 0.9 * std::fabs(after - before)) ++until;
                MESSAGE(std::string(comes ? "a panel that comes and goes" : "a panel's glow"), " goes ", std::string(off ? "off" : "on"), ", roughness ", roughness,
                        ": light from ", before, " to ", after, " nits; 90% after ", until + 1, " frames");
                CHECK(std::fabs(before / after - 1) > 0.25);
                CHECK(until + 1 <= (roughness > 0.5f ? 35 : 15));
            }
}

TEST_CASE("a panel whose glow changes a little in every frame does not make reflections noisy") {
    for (const float roughness : {0.3f, 0.7f}) {
        SceneData d;
        d.add(box({-2, 0, -2}, {2, 2.6f, 2}, true), matte(0.5f));
        d.add(quad({0, 0.05f, -0.2f}, {1.5f, 0, 0}, {0, 0, -0.9f}), metal(roughness));
        d.add(box({0.3f, 2.5f, -0.3f}, {0.9f, 2.55f, 0.3f}), matte(0, 2000));
        Stage s(std::move(d), kFrom, kTo);
        s.frames(100);
        const double still = grain(s, 32, [] {});
        const double changing = grain(s, 32, [&] { s.data.materials[2].emissive.x *= 1.001f, s.data.materials[2].emissive.y *= 1.001f, s.data.materials[2].emissive.z *= 1.001f; });
        MESSAGE("roughness ", roughness, ": grain ", still, " under a steady panel, ", changing, " under one that gets 0.1% brighter per frame");
        CHECK(changing < 1.3 * still);
    }
}

// A figure with glowing eyes changes the light a little wherever it walks, but nothing was switched. If its steps counted as that, reflections would
// be restless for as long as it walks. Nor may those of a dark one count. Limit, measured: with that rule both scatter 1.08 to 1.22 times as much
// as at rest, without it 1.00 to 1.02 (one start each).
TEST_CASE("something that glows evenly while it is carried about does not make reflections noisy") {
    // One start says little: other random numbers change it by 1.1 % at roughness 0.3 (standard deviation of 20 starts). So the mean of five counts, and each
    // looks at 32 pictures of its own. The true figure there is 1.048 +- 0.002, on versions eleven and twelve alike; the 1.00 of the time when this was
    // written came from one start. The fault to be caught, a changed place that counts as a switched light, gave 1.20 there and 1.08 to 1.10 at 0.7.
    struct Case {
        float roughness;
        double limit;
    };
    constexpr int kStarts = 5;
    for (const auto [roughness, limit] : {Case{0.3f, 1.07}, Case{0.7f, 1.05}}) {
        std::array<double, 3> noise{};  // at rest, a dark one is carried, a glowing one
        for (const std::size_t kind : {0u, 1u, 2u})
            for (int start = 0; start < kStarts; ++start) {
                SceneData d;
                d.add(box({-2, 0, -2}, {2, 2.6f, 2}, true), matte(0.5f));
                d.add(quad({0, 0.05f, -0.2f}, {1.5f, 0, 0}, {0, 0, -0.9f}), metal(roughness));
                d.add(box({0.3f, 2.5f, -0.3f}, {0.9f, 2.55f, 0.3f}), matte(0, 2000));
                d.add(box({-0.05f, -0.05f, -0.05f}, {0.05f, 0.05f, 0.05f}), matte(0, kind == 2 ? 200.0f : 0.0f), move({0, 0.4f, 1.6f}));  // below the camera, not in the picture
                Stage s(std::move(d), kFrom, kTo);
                float way = 0;
                const auto carry = [&] {
                    if (kind != 0) way += 0.02f, s.data.objects.back().transform = move({std::sin(way), 0.4f, 1.6f});  // 2 cm a frame
                };
                s.frames(100 + 32 * start);
                for (int i = 0; i < 40; ++i) carry(), s.frames(1);
                noise[kind] += grain(s, 32, carry) / kStarts;
            }
        MESSAGE("roughness ", roughness, ": grain ", noise[0], " at rest, ", noise[1], " while something dark is carried, ", noise[2], " while it glows");
        CHECK(std::max(noise[1], noise[2]) < limit * noise[0]);
    }
}

TEST_CASE("light that no cell knows yet does not enter the averages as black") {
    // Two closed rooms. After the cut the reflections run for 4 frames without the GI, so their rays find no light.
    for (const float roughness : {0.2f, 0.4f}) {
        std::array<double, 2> light{};
        for (const bool blind : {false, true}) {
            SceneData d;
            for (const float x : {0.0f, 30.0f}) {
                d.add(box({x - 2, 0, -2}, {x + 2, 2.6f, 2}, true), matte(0.3f));
                d.add(quad({x, 0.05f, -0.2f}, {1.5f, 0, 0}, {0, 0, -0.9f}), metal(roughness));
                d.light({.type = RtLightType::point, .position = {x + 0.6f, 1.9f, -0.5f}, .intensity = 500, .radius = 0.05f});
            }
            Stage s(std::move(d), kFrom, kTo);
            s.frames(60);
            s.eye = lab::look({kFrom.x + 30, kFrom.y, kFrom.z}, {kTo.x + 30, kTo.y, kTo.z}, Stage::kFovY, static_cast<float>(s.width) / static_cast<float>(s.height));
            if (blind) s.frames(4, true, false);
            s.frames(9, !blind);
            light[blind] = s.light().mean;
        }
        MESSAGE("roughness ", roughness, ": light 9 frames after the cut ", light[0], " nits, and ", light[1], " if there was none for 4 frames before");
        CHECK(light[1] / light[0] > 0.97);
    }
}

TEST_CASE("far from the origin of the world reflections look the same") {
    // Rounding there must not look like motion, in which the history is held to noisy values and loses light of rare bright rays.
    // Rays that aim at the lamp would find it always, so they are off.
    std::array<double, 2> light{};
    for (const bool far : {false, true}) {
        const float away = far ? 1500 : 0;
        const auto put = [&](Mesh m) {
            for (Vec3& p : m.positions) p = {p.x + away, p.y, p.z + away};
            return m;
        };
        SceneData d;
        d.add(put(box({-2, 0, -2}, {2, 2.6f, 2}, true)), matte(0.1f));
        d.add(put(quad({0, 1.6f, -1.95f}, {0.06f, 0, 0}, {0, 0.06f, 0})), matte(0, 16000));
        d.add(put(quad({0, 0.05f, -0.2f}, {1.5f, 0, 0}, {0, 0, -0.9f})), metal(0.3f));
        Stage s(std::move(d), {kFrom.x + away, kFrom.y, kFrom.z + away}, {kTo.x + away, kTo.y, kTo.z + away}, {.emissive_rays = false}, 1280, 768);
        s.frames(80);
        for (int i = 0; i < 12; ++i) s.frames(8), light[far] += s.light().mean / 12;
    }
    MESSAGE("light at the origin ", light[0], " nits, 2 km away ", light[1]);
    CHECK(close(light[1], light[0], 0.04));
}

TEST_CASE("a pixel that gets a single ray shows its light and not its weight") {
    // On the rim of a plate only one ray of the lobe may fit a pixel, and its weight says nothing about the light: it lies between 0
    // and 4. That happens in some pictures only, so several are looked at. The glowing walls send 100 from everywhere.
    for (const float roughness : {0.3f, 0.42f}) {
        SceneData d;
        d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(0, 100));
        d.add(quad({0, 0.3f, 0}, {1.2f, 0, 0}, {0, 0, -1.2f}), metal(roughness));
        Stage s(std::move(d), {0, 1.8f, 1.9f}, {0, 0.3f, 0});
        s.frames(59);
        double low = 1e30, high = 0;
        for (int i = 0; i < 16; ++i) {
            s.frames(1);
            const auto r = s.light();
            low = std::min(low, r.low), high = std::max(high, r.high);
        }
        MESSAGE("roughness ", roughness, ": from ", low, " to ", high, " in 16 pictures");
        CHECK(low > 65);  // also a lone ray may lack the share that aimed ones find
        CHECK(high < 125);
    }
}

// The sky may count less for matte surfaces (RtSky::diffuse). Rough reflections read the probes of the GI, which hold that lesser light, smoother
// ones trace rays: the picture of the sky must be the same in both. All else is black, so nothing but the sky is seen.
TEST_CASE("metal shows all of the sky, however much of it counts for matte surfaces") {
    enum class Place { open, ground, wall, window };
    for (const Place place : {Place::open, Place::ground, Place::wall, Place::window}) {
        std::string line;
        for (const float roughness : {0.3f, 0.4f, 0.5f, 0.8f}) {
            double light[2] = {}, noise[2] = {};
            for (const bool less : {false, true}) {
                SceneData d;
                if (place == Place::open) d.add(sphere(0.6f, 48), metal(roughness), move({0, 1, 0}));
                else d.add(quad({0, 0, 0}, {1.2f, 0, 0}, {0, 0, -1.2f}), metal(roughness));
                if (place == Place::wall) d.add(box({-3, -1, -1.8f}, {3, 1.2f, -1.5f}), matte(0));
                if (place == Place::window) {  // 1 m wide and high, in the wall that the plate shows
                    d.add(box({-2, -0.1f, 1.9f}, {2, 2.6f, 2}), matte(0));
                    d.add(box({-2, -0.1f, -2}, {-1.9f, 2.6f, 2}), matte(0));
                    d.add(box({1.9f, -0.1f, -2}, {2, 2.6f, 2}), matte(0));
                    d.add(box({-2, 2.5f, -2}, {2, 2.6f, 2}), matte(0));
                    d.add(box({-2, -0.1f, -2}, {2, 0.8f, -1.9f}), matte(0));
                    d.add(box({-2, 1.8f, -2}, {2, 2.6f, -1.9f}), matte(0));
                    d.add(box({-2, 0.8f, -2}, {-0.5f, 1.8f, -1.9f}), matte(0));
                    d.add(box({0.5f, 0.8f, -2}, {2, 1.8f, -1.9f}), matte(0));
                }
                d.uniform_sky(3000);
                // Ten times as bright below the horizon, which a plate on the ground must not show.
                if (place == Place::ground) d.panorama(64, 32, [](Vec3 to) { const float nits = to.y > 0 ? 1000.0f : 10'000.0f; return Vec3{nits, nits, nits}; });
                d.sky.diffuse = less ? 0.75f : 1.0f;
                Stage s(std::move(d), {0, 1.5f, 1.7f}, place == Place::open ? Vec3{0, 1, 0} : Vec3{0, 0, -0.2f});
                s.frames(60);
                for (int i = 0; i < 30; ++i) s.frames(1), light[less] += s.light().mean / 30;
                noise[less] = grain(s, 32, [] {});
            }
            line += std::format(" {:.4f} ({:.0f} nits, grain {:.4f} and {:.4f})", light[1] / light[0], light[0], noise[0], noise[1]);
            CHECK(close(light[1], light[0], 0.02));
        }
        MESSAGE(std::string(place == Place::open ? "sphere in the open" : place == Place::ground ? "plate on the ground" : place == Place::wall ? "plate before a wall" : "plate in a room with a window"), ": light with a factor of 0.75 over that with 1, roughness 0.3, 0.4, 0.5, 0.8:", line);
    }
}
