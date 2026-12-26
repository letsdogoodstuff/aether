// MeshRenderer.light_visible: what only the camera sees takes nothing from the light and gives it nothing.
#include <algorithm>
#include <array>
#include <cmath>
#include <format>

#include "gpu.h"
#include "shadow_views.h"

using namespace test;

namespace {

constexpr std::uint32_t kWidth = 320, kHeight = 200;
const render::RenderCamera kCamera = look({2.6f, 2.2f, 4.4f}, {-0.2f, 0.5f, -0.4f}, 45);
enum class Box { none, only_seen, ordinary };

// A corner of a yard with a mirror and a lamp. The box would stand on the floor before the wall, where it shades both, hides the sky from
// them and shows in the mirror.
std::shared_ptr<const render::RenderScene> yard(Box box, std::string_view material) {
    Stage s;
    const auto put = [&](std::string_view transform, std::string_view look) { s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", transform}, {"Material", look}}); };
    put(R"({"position":[0,-0.5,0],"scale":[14,1,14]})", R"({"base_color":[0.6,0.6,0.6],"roughness":0.9})");
    put(R"({"position":[0,1.5,-2],"scale":[8,3,0.2]})", R"({"base_color":[0.7,0.5,0.4],"roughness":0.9})");
    put(R"({"position":[-1.9,0.7,-0.6],"scale":[0.1,1.4,1.6]})", R"({"base_color":[0.9,0.9,0.9],"metallic":1,"roughness":0.05})");
    s.add({{"DirectionalLight", R"({"lux":60000})"}, {"Transform", R"({"rotation":{"deg":[-42,-55,0]}})"}});
    s.add({{"PointLight", R"({"lumens":60000,"range":12})"}, {"Transform", R"({"position":[1.6,2.2,0.6]})"}});
    if (box != Box::none)
        s.add({{"MeshRenderer", box == Box::ordinary ? R"({"mesh":"asset:box"})" : R"({"mesh":"asset:box","light_visible":false})"},
               {"Transform", R"({"position":[-0.3,0.45,-0.7],"scale":[0.9,0.9,0.9]})"}, {"Material", material}});
    return s.extract();
}

// Where a picture shows the box, and two pixels around it, which its edge may touch.
std::vector<bool> outline(const render::Image& with, const render::Image& without) {
    std::vector<bool> out(with.values.size());
    const int w = static_cast<int>(with.width), h = static_cast<int>(with.height);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const auto at = static_cast<std::size_t>(y * w + x);
            if (with.values[at] == without.values[at]) continue;
            for (int j = std::max(y - 2, 0); j <= std::min(y + 2, h - 1); ++j)
                for (int i = std::max(x - 2, 0); i <= std::min(x + 2, w - 1); ++i) out[static_cast<std::size_t>(j * w + i)] = true;
        }
    return out;
}

// The mean of each block of 8 x 8 pixels, whose noise is small, without what is skipped; `by`: how many pixels of the image one of `skipped` is
// wide. Below 0 where too little is left.
std::vector<double> blocks_of(const render::Image& image, const std::vector<bool>& skipped, std::uint32_t by = 1) {
    std::vector<double> out;
    for (std::uint32_t y = 0; y + 8 <= kHeight; y += 8)
        for (std::uint32_t x = 0; x + 8 <= kWidth; x += 8) {
            double sum = 0;
            int n = 0;
            for (std::uint32_t j = y; j < y + 8; ++j)
                for (std::uint32_t i = x; i < x + 8; ++i) {
                    if (skipped[std::size_t{j} * kWidth + i]) continue;
                    for (std::uint32_t k = 0; k < by * by; ++k) sum += static_cast<double>(pixel(image, i * by + k % by, j * by + k / by).y);
                    ++n;
                }
            out.push_back(n >= 32 ? sum / n / (by * by) : -1);
        }
    return out;
}
// As a share of the picture's mean: the largest difference, that among blocks that the outline does not touch, and the mean one.
struct Apart { double worst = 0, away = 0, mean = 0; };
Apart apart(const std::vector<double>& a, const std::vector<double>& b, const std::vector<bool>& skipped) {
    Apart out;
    double level = 0;
    int n = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i] < 0) continue;
        const double off = std::fabs(a[i] - b[i]);
        const std::size_t x = i % (kWidth / 8) * 8, y = i / (kWidth / 8) * 8;
        bool beside = false;
        for (std::size_t j = y; j < y + 8; ++j)
            for (std::size_t k = x; k < x + 8; ++k) beside |= skipped[j * kWidth + k];
        out.worst = std::max(out.worst, off);
        if (!beside) out.away = std::max(out.away, off);
        out.mean += off;
        level += b[i];
        ++n;
    }
    return {out.worst / level * n, out.away / level * n, out.mean / level};
}

}  // namespace

TEST_CASE("a box that only the camera sees changes nothing outside its own outline, in either mode") {
    // It would shade, and as a lamp it would light the corner.
    const std::string plain = R"({"base_color":[0.1,0.2,0.8],"roughness":0.8})", glows = R"({"base_color":[0.1,0.2,0.8],"roughness":0.8,"emissive_color":[1,0.6,0.3],"emissive_nits":30000})",
                      glass = R"({"base_color":[0.1,0.2,0.8],"roughness":0.2,"alpha_mode":"blend","opacity":0.6})";
    struct How { const char* name; render::Mode mode; render::Shadows shadows; };
    const auto draw_it = [](Box box, const std::string& material, const How& how, std::uint32_t frames, std::uint32_t before = 64, std::uint32_t by = 1) {
        return draw(yard(box, material), kCamera, {Buffer::depth, Buffer::direct, Buffer::indirect, Buffer::hdr}, [&](render::RenderRequest& q) {
            q.width = kWidth * by, q.height = kHeight * by, q.frames = frames, q.frames_before = before, q.ev100 = 13, q.settings.mode = how.mode, q.settings.shadows = how.shadows;
        });
    };
    const How maps{"fast, shadow maps", render::Mode::fast, render::Shadows::maps};
    const auto without_depth = draw_it(Box::none, plain, maps, 1), with_depth = draw_it(Box::ordinary, plain, maps, 1);
    const std::vector<bool> skipped = outline(with_depth.images[0], without_depth.images[0]);
    CHECK(std::ranges::count(skipped, true) > 1500);
    for (const How& how : {maps, How{"fast, traced shadows", render::Mode::fast, render::Shadows::rays}, How{"radiance", render::Mode::radiance, render::Shadows::rays}}) {
        const std::string name = how.name;
        CAPTURE(name);
        const bool radiant = how.mode == render::Mode::radiance;
        const auto without = draw_it(Box::none, plain, how, 64);
        const std::array scene{blocks_of(without.images[2], skipped), blocks_of(without.images[3], skipped)};
        // How far the same scene is from itself, over other pictures: nothing may be asked beyond that.
        std::array<Apart, 2> noise{};
        for (const auto& [frames, before] : {std::pair{61u, 64u}, std::pair{64u, 65u}, std::pair{64u, 67u}, std::pair{67u, 71u}}) {
            const auto again = draw_it(Box::none, plain, how, frames, before);
            for (std::size_t i = 0; i < 2; ++i) {
                const Apart one = apart(blocks_of(again.images[2 + i], skipped), scene[i], skipped);
                noise[i] = {std::max(noise[i].worst, one.worst), std::max(noise[i].away, one.away), std::max(noise[i].mean, one.mean)};
            }
        }
        MESSAGE(name, ", noise: bounced and sky light, mean ", noise[0].mean, ", worst block ", noise[0].worst, "; picture ", noise[1].worst);
        for (const auto& [what, material] : {std::pair<std::string, std::string>{"plain", plain}, {"glowing", glows}, {"glass", glass}}) {
            const auto seen = draw_it(Box::only_seen, material, how, 64), ordinary = draw_it(Box::ordinary, material, how, 64);
            std::size_t differ = 0;
            for (std::uint32_t y = 0; y < kHeight; ++y)
                for (std::uint32_t x = 0; x < kWidth; ++x) differ += !skipped[std::size_t{y} * kWidth + x] && pixel(seen.images[1], x, y).y != pixel(without.images[1], x, y).y ? 1 : 0;
            const auto light = blocks_of(seen.images[2], skipped);
            const Apart indirect = apart(light, scene[0], skipped), shown = apart(blocks_of(seen.images[3], skipped), scene[1], skipped);
            const Apart other = apart(blocks_of(ordinary.images[2], skipped), scene[0], skipped), other_shown = apart(blocks_of(ordinary.images[3], skipped), scene[1], skipped);
            MESSAGE(name, ", ", what, ", only seen: pixels with other direct light ", differ, "; bounced and sky light, mean ", indirect.mean, ", worst block ", indirect.worst, ", worst away from the outline ", indirect.away,
                    "; picture ", shown.worst, "; an ordinary box: bounced and sky light, mean ", other.mean, ", worst block ", other.worst, ", away ", other.away, "; picture ", other_shown.worst);
            CHECK(differ == 0);
            if (what == "glass" && !radiant) {  // which hides nothing from what looks for dark corners
                CHECK(indirect.worst <= noise[0].worst);
                CHECK(shown.worst <= noise[1].worst);
            } else {
                // These limits are in docs/architecture/overview.md. Fast: occlusion looks around on the screen, and there nothing is known of what stands behind
                // the box. Radiance: it finds light at points on the screen, and beside the box it has fewer of them.
                CHECK(indirect.mean < 0.002);
                CHECK(indirect.worst < 0.11);
                CHECK(shown.worst < 0.03);
            }
            CHECK(other.away > 0.3);  // so the check would find it
            CHECK(other_shown.worst > 0.5);
        }
        if (radiant) {
            // With four times the pixels, and so points that lie closer, five times less is left of that: it is from the distance of the points, and the box
            // takes no light and gives none. The limit is from noise alone: of 45 pairs of pictures without a box the largest was 0.032, and a quarter more.
            const auto fine = blocks_of(draw_it(Box::none, plain, how, 64, 64, 4).images[2], skipped, 4), fine_seen = blocks_of(draw_it(Box::only_seen, plain, how, 64, 64, 4).images[2], skipped, 4);
            const Apart left = apart(fine_seen, fine, skipped);
            MESSAGE(name, ", plain, with four times the pixels each way: bounced and sky light, mean ", left.mean, ", worst block ", left.worst);
            CHECK(left.worst <= 0.04);
        }
        // The box itself is there, and light falls on it.
        const auto seen = draw_it(Box::only_seen, plain, how, 16);
        std::size_t there = 0;
        for (std::size_t i = 0; i < skipped.size(); ++i) there += skipped[i] && seen.images[0].values[i] == with_depth.images[0].values[i] ? 1 : 0;
        CHECK(static_cast<double>(there) > 0.98 * static_cast<double>(std::ranges::count(skipped, true)));
        save(seen.images[3], std::format("light_visible_box_{}", static_cast<int>(how.mode)), 15);
    }
}

TEST_CASE("light learns nothing of what only the camera sees, until it is to see it") {
    Stage s;
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}});
    const EntityId ring = s.add({{"MeshRenderer", R"({"mesh":"asset:box","light_visible":false})"}, {"Material", "{}"}});
    (void)s.extract(1);
    s.patch(ring, "Transform", R"({"position":[3,0,0]})");
    s.patch(ring, "Material", R"({"emissive_nits":500,"emissive_color":[1,1,1]})");
    CHECK(s.extract(2)->changes.empty());
    s.patch(ring, "MeshRenderer", R"({"light_visible":true})");
    const auto shown = s.extract(3);
    REQUIRE(shown->changes.size() == 1);
    CHECK(shown->changes[0].kind == render::ChangedRegion::Kind::added);
    s.patch(ring, "MeshRenderer", R"({"light_visible":false})");
    const auto gone = s.extract(4);
    REQUIRE(gone->changes.size() == 1);
    CHECK(gone->changes[0].kind == render::ChangedRegion::Kind::removed);
}

TEST_CASE("a wide grid that only the camera sees does not make the sun's shadows coarser") {
    const auto texels = [](std::string_view grid) {
        Stage s;
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"scale":[10,1,10]})"}});
        s.add({{"DirectionalLight", R"({"lux":60000})"}, {"Transform", R"({"rotation":{"deg":[-50,20,0]}})"}});
        if (!grid.empty()) s.add({{"MeshRenderer", grid}, {"Transform", R"({"position":[0,0.6,0],"scale":[1000,1,1000]})"}});
        std::vector<float> out;
        for (const render::ShadowView& v : render::sun_shadows(*s.extract(), look({0, 4, 12}, {0, 0, 0}), 1.6f)) out.push_back(v.gpu.texel);
        return out;
    };
    const auto alone = texels(""), seen = texels(R"({"mesh":"asset:plane","light_visible":false})"), ordinary = texels(R"({"mesh":"asset:plane"})");
    REQUIRE(alone.size() == render::kCascades);
    CHECK(seen == alone);
    CHECK(ordinary.back() > 2 * alone.back());
}
