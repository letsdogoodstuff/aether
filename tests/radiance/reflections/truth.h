// What the reference path tracer says about a stage's reflections, and how the stage compares.
#pragma once

#include "stage.h"

namespace test {

// Per pixel: the light within the lobe times the reflectance, luminance, without RtLights as the surface itself shows them.
struct Truth {
    std::vector<double> light;
    std::vector<bool> valid;  // metals
};
inline ReferenceImage reference(const Stage& s, std::uint32_t samples) {
    ReferenceTracer tracer = make_tracer(s.scene);
    return render(tracer, {.settings = {.width = s.width, .height = s.height}, .camera = s.reference_camera(), .samples = samples});
}
inline double specular_light(const ReferenceImage& image, std::size_t i) {
    return luminance(image.direct_specular[i]) + luminance(image.indirect_specular[i]) - luminance(image.analytic_specular[i]);
}
inline Truth truth(const Stage& s, std::uint32_t samples) {
    const ReferenceImage image = reference(s, samples);
    Truth t{std::vector<double>(image.depth.size()), s.metals()};
    for (std::size_t i = 0; i < t.light.size(); ++i) t.light[i] = specular_light(image, i);
    return t;
}
// The same of the stage. The color of metal() is even, so its reflectance is: 0.9 at every angle but the flattest.
inline std::vector<double> reflected(const Stage& s) {
    const auto light = s.result();
    std::vector<double> out(light.size());
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = luminance(light[i]) * 0.9;
    return out;
}
inline double block_error(const std::vector<double>& a, const Truth& b, std::uint32_t width, std::uint32_t height) {
    constexpr std::uint32_t kBlock = 8;
    double sum = 0, count = 0;
    for (std::uint32_t y = 0; y + kBlock <= height; y += kBlock)
        for (std::uint32_t x = 0; x + kBlock <= width; x += kBlock) {
            double u = 0, v = 0, seen = 0;
            for (std::uint32_t j = 0; j < kBlock * kBlock; ++j) {
                const std::size_t i = std::size_t{y + j / kBlock} * width + x + j % kBlock;
                if (b.valid[i]) u += a[i], v += b.light[i], seen += 1;
            }
            if (seen < kBlock * kBlock * 0.9) continue;
            sum += std::fabs(u - v) / std::max(v, 1e-6), count += 1;
        }
    REQUIRE(count > 0);
    return sum / count;
}
// All reflected light against that of the reference.
inline double ratio(const std::vector<double>& a, const Truth& b) {
    double sum = 0, exact = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (b.valid[i]) sum += a[i], exact += b.light[i];
    REQUIRE(exact > 0);
    return sum / exact;
}
// How far single frames lie from the average of `count` of them, relative to it. `between` runs before each frame.
template <class F>
double grain(Stage& s, int count, F&& between) {
    std::vector<std::vector<double>> frames;
    for (int f = 0; f < count; ++f) {
        between();
        s.frames(1);
        std::vector<double> v = reflected(s);
        double sum = 0;
        for (const double x : v) sum += x;
        for (double& x : v) x /= sum;  // a change of all light is no grain
        frames.push_back(std::move(v));
    }
    double off = 0, all = 0;
    for (std::size_t i = 0; i < frames[0].size(); ++i) {
        double mean = 0;
        for (const auto& f : frames) mean += f[i] / count;
        for (const auto& f : frames) off += std::fabs(f[i] - mean), all += mean;
    }
    return off / all;
}

}  // namespace test
