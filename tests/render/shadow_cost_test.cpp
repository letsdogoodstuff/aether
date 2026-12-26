// Shadow rays: those of lights that hardly show are traced only now and then (shaders/lights.slang), and what that may change; and how evenly
// the others are spread over a lamp.
#include <cmath>
#include <format>

#include "gpu.h"

using namespace test;

namespace {
// Four lamps with a size over a floor with blocks, so that there are shadows with wide borders.
void lamps_and_blocks(Stage& s, float lumens) {
    s.add({{"SkyLight", R"({"intensity":0})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[12,1,12]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":0.8})"}});
    for (const float x : {-2.0f, 2.0f})
        for (const float z : {-2.0f, 2.0f}) {
            s.add({{"PointLight", std::format(R"({{"lumens":{},"range":25,"source_radius":1}})", lumens)}, {"Transform", std::format(R"({{"position":[{},3,{}]}})", x * 1.5f, z * 1.5f)}});
            s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},0.8,{}],"scale":[1,1.6,1]}})", x * 0.6f, z * 0.6f)}});
        }
}
// The direct light in nits, seen from above, averaged over the frames.
render::Image direct(const std::shared_ptr<const render::RenderScene>& scene, float ev100, std::uint32_t frames, const render::RenderCamera& camera = look({0, 14, 8}, {0, 0, 0}, 40)) {
    auto r = draw(scene, camera, {Buffer::direct}, [&](auto& q) {
        q.ev100 = ev100;
        q.frames = frames;
        q.settings.shadows = render::Shadows::rays;
    });
    return std::move(r.images[0]);
}
// Pixels of one picture that differ from the other by more than the rounding of 16-bit floats.
std::size_t differing(const render::Image& a, const render::Image& b) {
    std::size_t n = 0;
    for (std::uint32_t y = 0; y < a.height; ++y)
        for (std::uint32_t x = 0; x < a.width; ++x) {
            const double found = static_cast<double>(pixel(a, x, y).y), expected = static_cast<double>(pixel(b, x, y).y);
            if (std::fabs(found - expected) > 0.005 * expected) ++n;
        }
    return n;
}
}  // namespace

TEST_CASE("lamps that hardly show cost fewer shadow rays and give the same light on average") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    lamps_and_blocks(s, 1500);
    const auto scene = s.extract();
    // By day a lamp is far below the threshold, so its ray is rarely traced. At EV100 0 every one is.
    constexpr float kDay = 17, kAll = 0;
    constexpr std::uint32_t kFrames = 256, kBlock = 16;
    {
        const auto one = direct(scene, kDay, 1), all = direct(scene, kAll, 1);
        std::size_t lit = 0, dark = 0;
        for (std::uint32_t y = 0; y < all.height; ++y)
            for (std::uint32_t x = 0; x < all.width; ++x)
                if (pixel(all, x, y).y > 0) { ++lit; dark += pixel(one, x, y).y == 0 ? 1u : 0u; }
        MESSAGE("lit pixels without any lamp in one picture by day: ", dark, " of ", lit);
        CHECK(dark > lit / 3);
    }
    const auto found = direct(scene, kDay, kFrames), expected = direct(scene, kAll, kFrames);
    // A light of value v < t counts as t with probability v / t: its variance is v (t - v) <= v t, also with shadows, whose
    // share only lowers it. So the mean of n pictures and m pixels, all of mean v, deviates by sqrt(v t / (n m)), at most;
    // evenly spread numbers do better than that. Five of these, and 0.2 % for the rounding of small 16-bit floats.
    const double threshold = (1.0 / 8192) * 1.2 * std::exp2(static_cast<double>(kDay));  // in nits
    const auto limit = [&](double v, double pixels) { return 5 * std::sqrt(v * threshold / (kFrames * pixels)) + 0.002 * v; };
    double total = 0, total_expected = 0, worst = 0;
    for (std::uint32_t y = 0; y < found.height; y += kBlock)
        for (std::uint32_t x = 0; x < found.width; x += kBlock) {
            double a = 0, b = 0;
            for (std::uint32_t j = y; j < y + kBlock; ++j)
                for (std::uint32_t i = x; i < x + kBlock; ++i) a += static_cast<double>(pixel(found, i, j).y), b += static_cast<double>(pixel(expected, i, j).y);
            total += a, total_expected += b;
            a /= kBlock * kBlock, b /= kBlock * kBlock;
            worst = std::max(worst, std::fabs(a - b) / std::max(limit(b, kBlock * kBlock), 1e-9));
        }
    const double pixels = static_cast<double>(found.width) * found.height;
    MESSAGE("mean ", total / pixels, " nits, every ray ", total_expected / pixels, "; worst block at ", worst, " of its limit");
    CHECK(std::fabs(total - total_expected) / pixels < limit(total_expected / pixels, pixels));
    CHECK(worst < 1);
}

TEST_CASE("by night every lamp ray is traced") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    lamps_and_blocks(s, 1500);
    const auto scene = s.extract();
    CHECK(differing(direct(scene, 3, 1), direct(scene, -6, 1)) == 0);
}

TEST_CASE("what counts is how bright a lamp is on the screen, not in nits") {
    if (!device().has(rhi::Capability::ray_query)) return;
    // Lamps of millionths of a nit at an exposure that shows them as bright as the night above: the same picture, a
    // million times fainter in nits.
    constexpr float kStops = 20;
    Stage night, faint;
    lamps_and_blocks(night, 1500);
    lamps_and_blocks(faint, 1500 * std::exp2(-kStops));
    auto seen = direct(faint.extract(), 3 - kStops, 1);
    for (float& v : seen.values) v *= std::exp2(kStops);
    CHECK(differing(seen, direct(night.extract(), 3, 1)) == 0);
}

TEST_CASE("the first sun is asked for its shadow in every picture, however faint it is") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    s.add({{"SkyLight", R"({"intensity":0})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[20,1,20]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,1,0],"scale":[2,0.1,2]})"}});
    s.add({{"DirectionalLight", R"({"lux":0.01,"angular_diameter":0})"}, {"Transform", R"({"rotation":{"deg":[-90,0,0]}})"}});
    const auto r = draw(s.extract(), look({4, 0.6f, 0}, {0, 0, 0}, 20), {Buffer::shadow}, [](auto& q) { q.ev100 = 15; q.settings.shadows = render::Shadows::rays; });
    CHECK(static_cast<double>(mean(r.images[0], 128, 128, 4).x) == 0);
}

TEST_CASE("a few pixels side by side see all of a lamp, so that the soft edge of its shadow does not boil") {
    if (!device().has(rhi::Capability::ray_query)) return;
    // Half of the floor lies under a plate with a straight edge, so the picture is one soft edge about 0.5 m wide. The camera does not see the plate: its
    // edge would lie a little elsewhere in every picture.
    Stage s;
    s.add({{"SkyLight", R"({"intensity":0})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[20,1,20]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":0.8})"}});
    s.add({{"PointLight", R"({"lumens":1500,"range":25,"source_radius":0.5})"}, {"Transform", R"({"position":[0,3,0]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box","camera_visible":false})"}, {"Transform", R"({"position":[-5,1,0],"scale":[10,0.02,20]})"}});
    const auto scene = s.extract();
    const auto camera = look({0, 2.5f, 1.2f}, {0, 0, 0}, 40);
    const auto one = direct(scene, 3, 1, camera), right = direct(scene, 3, 256, camera);
    // How far blocks of 4 x 4 pixels are off in a single picture, against what its pixels would give if each were off for itself.
    constexpr std::uint32_t kBlock = 4;
    double blocks = 0, alone = 0;
    std::size_t soft = 0;
    for (std::uint32_t y = 0; y + kBlock <= one.height; y += kBlock)
        for (std::uint32_t x = 0; x + kBlock <= one.width; x += kBlock) {
            double off = 0, squares = 0;
            for (std::uint32_t j = y; j < y + kBlock; ++j)
                for (std::uint32_t i = x; i < x + kBlock; ++i) {
                    const double d = static_cast<double>(pixel(one, i, j).y) - static_cast<double>(pixel(right, i, j).y);
                    off += d, squares += d * d;
                }
            soft += squares > 0 ? 1u : 0u;
            blocks += off * off, alone += squares;
        }
    // By arithmetic the masks of blue_noise.slang give 0.66 for such an edge, and independent numbers 1.
    MESSAGE(soft, " blocks; off by ", std::sqrt(blocks / alone), " of what independent numbers give");
    CHECK(soft > 500);
    CHECK(std::sqrt(blocks / alone) < 0.75);
}
