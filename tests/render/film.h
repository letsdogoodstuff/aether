#pragma once

#include <memory>
#include <numeric>

#include "gpu.h"

namespace test {

// The green light of live pictures, as a running simulation shows them: every picture has a scene of its own, so that none is
// averaged with more than a few before it. The first `before` are not kept.
struct Film {
    std::uint32_t size = 160, before = 120, count = 40;
    float ev100 = 5.5f;
    bool mirrors = true;
    render::Mode mode = render::Mode::radiance;
    bool alone = false;     // each picture by itself: nothing is averaged over time
    bool standing = false;  // the same scene goes on, and what stands still in it converges
};
inline double from_srgb(double c) { return std::pow((c + 0.055) / 1.055, 2.4); }
template <class SceneAt, class CameraAt>
std::vector<std::vector<double>> film(const Film& f, SceneAt&& scene_at, CameraAt&& camera_at) {
    std::vector<std::vector<double>> out(f.count);
    std::uint32_t arrived = 0;  // they come in order; each cut numbers them anew
    const auto keep = [&](const render::LiveResult& r) {
        for (const auto& p : r.pictures) {
            const std::uint32_t number = arrived++;
            if (number < f.before || number - f.before >= f.count) continue;
            auto& to = out[number - f.before];
            for (std::size_t i = 0; i < std::size_t{f.size} * f.size; ++i) to.push_back(from_srgb(std::to_integer<int>(p.rgba[i / f.size * p.pitch + i % f.size * 4 + 1]) / 255.0));
        }
    };
    render::Settings settings{.mode = f.mode};
    settings.reflections = f.mirrors;
    settings.tone_curve = render::ToneCurve::linear;
    settings.bloom = settings.local_exposure = settings.vignette = 0;
    std::shared_ptr<const render::RenderScene> scene;
    for (std::uint32_t i = 0; i < f.before + f.count; ++i) {
        if (!f.standing || i == 0) scene = std::make_shared<const render::RenderScene>(*scene_at(i));
        keep(ok(renderer().live({.scene = scene, .camera = camera_at(i), .width = f.size, .height = f.size,
                                 .ev100 = f.ev100, .settings = settings, .cut = i == 0 || f.alone, .read_back = true})));
    }
    keep(ok(renderer().finish_live()));
    for (const auto& picture : out) REQUIRE(picture.size() == std::size_t{f.size} * f.size);
    return out;
}
inline double middle_of(const std::vector<double>& v) { return std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size()); }

}  // namespace test
