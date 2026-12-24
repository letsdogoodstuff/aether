// The tracer against itself: ways of sampling, bounces, convergence, and interrupted images.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <tuple>

#include "scenes.h"

using namespace test;
namespace {

using Sampling = ReferenceSettings::Sampling;

// Differences between two images over 8 x 8 blocks, in standard errors. For two estimates of the same image their
// mean square is 1.
double block_chi2(const ReferenceImage& a, const ReferenceImage& b) {
    double sum = 0, count = 0;
    for (std::uint32_t y = 0; y < a.height; y += 8)
        for (std::uint32_t x = 0; x < a.width; x += 8) {
            const Mean p = mean(a, x, y, x + 8, y + 8), q = mean(b, x, y, x + 8, y + 8);
            const double sigma2 = p.error * p.error + q.error * q.error;
            if (sigma2 <= 0) continue;
            sum += (p.value - q.value) * (p.value - q.value) / sigma2;
            ++count;
        }
    return sum / count;
}
void compare_images(const std::string& what, const ReferenceImage& a, const ReferenceImage& b) {
    const Mean p = mean(a), q = mean(b);
    const double sigma = std::hypot(p.error, q.error), chi2 = block_chi2(a, b);
    std::printf("  %-46s %9.4f, %9.4f: %+.4f%% (1 sigma %.4f%%), chi2 per block %.2f\n", what.c_str(), p.value, q.value, (q.value / p.value - 1) * 100, sigma / p.value * 100, chi2);
    CHECK(std::fabs(p.value - q.value) < 4 * sigma);
    CHECK(chi2 < 1.5);
}

}  // namespace

TEST_CASE("sampling lights, surfaces or both gives the same image") {
    SceneData data = mixed_room();
    const RtScene scene = make_scene(data);
    ReferenceTracer tracer = make_tracer(scene);
    const auto image = [&](Sampling way, std::uint32_t samples, std::uint32_t first, std::uint32_t last) {
        return render(tracer, {.settings = {.width = 192, .height = 128, .first_bounce = first, .last_bounce = last, .sampling = way, .seed = 7 + static_cast<std::uint32_t>(way)}, .camera = kView, .samples = samples});
    };
    // Direct light needs more surface samples: with 2048, one dark block that they seldom light has an error estimated from
    // the few that did, and alone brings chi2 to 7. The median is right at any count.
    for (const auto& [name, first, last] : {std::tuple{"direct", 1u, 1u}, {"first bounce", 2u, 2u}, {"full", 0u, kMaxBounces}}) {
        const ReferenceImage both = image(Sampling::combined, 1024, first, last), lights = image(Sampling::lights_only, 2048, first, last), surfaces = image(Sampling::surfaces_only, last == 1 ? 8192 : 2048, first, last);
        compare_images(std::string(name) + ": combined, lights only", both, lights);
        compare_images(std::string(name) + ": combined, surfaces only", both, surfaces);
        if (last == kMaxBounces) write_image("mixed_room", both, 0.06f);
    }
}

TEST_CASE("bounces and layers add up, and early endings change nothing") {
    SceneData data = mixed_room();
    const RtScene scene = make_scene(data);
    ReferenceTracer tracer = make_tracer(scene);
    const auto image = [&](std::uint32_t first, std::uint32_t last, std::uint32_t seed, std::uint32_t roulette = 4) {
        return render(tracer, {.settings = {.width = 96, .height = 64, .first_bounce = first, .last_bounce = last, .seed = seed, .roulette_from = roulette}, .camera = kView, .samples = 1024});
    };
    const ReferenceImage full = image(0, kMaxBounces, 1);
    Mean sum;
    for (const auto& part : {image(0, 0, 2), image(1, 1, 3), image(2, 2, 4), image(3, kMaxBounces, 5)}) {
        const Mean m = mean(part);
        sum.value += m.value;
        sum.error = std::hypot(sum.error, m.error);
    }
    const Mean whole = mean(full);
    check_mean("0 + 1 + 2 + the rest", sum, whole.value, 4 * whole.error / whole.value);
    compare_images("roulette from bounce 1 against none", image(0, 40, 6, 1), image(0, 40, 7, kMaxBounces + 1));
    // The layers know the bounces too.
    const ReferenceImage direct = image(1, 1, 8);
    double layered = 0, all_direct = 0;
    for (std::size_t i = 0; i < full.albedo.size(); ++i) {
        layered += luminance(full.direct_diffuse[i]) + luminance(full.direct_specular[i]);
        all_direct += luminance(direct.total(i));
    }
    CHECK(close(layered / all_direct, 1, 0.01));
}

TEST_CASE("light from analytic lights has layers of its own") {
    SceneData data = mixed_room();
    const ReferenceSettings settings{.width = 96, .height = 64, .last_bounce = 1};
    const auto sums = [&](const SceneData& scene_data, std::uint32_t seed) {
        SceneData copy = scene_data;
        const RtScene scene = make_scene(copy);
        ReferenceTracer tracer = make_tracer(scene);
        ReferenceSettings s = settings;
        s.seed = seed;
        const ReferenceImage image = render(tracer, {.settings = s, .camera = kView, .samples = 4096});
        std::array<double, 4> sum{};
        for (std::size_t i = 0; i < image.albedo.size(); ++i) {
            sum[0] += luminance(image.direct_diffuse[i]), sum[1] += luminance(image.direct_specular[i]);
            sum[2] += luminance(image.analytic_diffuse[i]), sum[3] += luminance(image.analytic_specular[i]);
        }
        return sum;
    };
    const auto all = sums(data, 1);
    SceneData only = data;
    only.sky = {};
    for (RtMaterial& m : only.materials) m.emissive = {};
    const auto alone = sums(only, 2);
    CHECK(close(alone[0] / alone[2], 1, 1e-6));  // added in another order
    CHECK(close(alone[1] / alone[3], 1, 1e-6));
    CHECK(all[2] < 0.95 * all[0]);
    CHECK(close(all[2] / alone[2], 1, 0.01));
    CHECK(close(all[3] / alone[3], 1, 0.03));  // highlights are noisier
}

TEST_CASE("the error falls with the square root of the samples, as predicted") {
    SceneData data = mixed_room();
    const RtScene scene = make_scene(data);
    ReferenceTracer tracer = make_tracer(scene);
    // Sums over the pixels, without the 5% that vary most: 90% of a plain RMSE comes from about ten pixels, the sun's
    // highlight on the metal, which makes it random by 20%. A mean of per-pixel ratios would not do either, since pixels
    // whose rare bright paths the longer image missed count far too much.
    for (const std::uint32_t last : {1u, kMaxBounces}) {
        const auto image = [&](std::uint32_t seed, std::uint32_t samples) { return render(tracer, {.settings = {.width = 192, .height = 128, .last_bounce = last, .seed = seed}, .camera = kView, .samples = samples}); };
        const auto square = [](float e) { return static_cast<double>(e) * static_cast<double>(e); };
        const ReferenceImage longer = image(1, 8192);
        std::vector<float> sorted = longer.error;
        std::ranges::sort(sorted);
        const float limit = sorted[sorted.size() * 95 / 100];
        for (const std::uint32_t samples : {16u, 64u, 256u, 1024u}) {
            const ReferenceImage a = image(samples + 1, samples), b = image(samples + 2, samples);
            double measured = 0, predicted = 0, claimed = 0;
            for (std::size_t i = 0; i < a.error.size(); ++i) {
                if (longer.error[i] > limit) continue;
                const double d = luminance(a.total(i)) - luminance(b.total(i));
                measured += d * d / 2;
                predicted += square(longer.error[i]) * 8192 / samples;
                claimed += (square(a.error[i]) + square(b.error[i])) / 2;
            }
            std::printf("  %-6s %4u samples: error / (error at 8192 samples, scaled by the root) %.3f, error / the error the images claim %.3f\n", last == 1 ? "direct" : "full", samples, std::sqrt(measured / predicted),
                        std::sqrt(measured / claimed));
            CHECK(close(std::sqrt(measured / predicted), 1, 0.08));  // the longer image misses rare paths too
            CHECK(close(std::sqrt(measured / claimed), 1, 0.04));
        }
    }
}

TEST_CASE("an interrupted image continues exactly") {
    SceneData data = mixed_room();
    const RtScene scene = make_scene(data);
    const Render r{.settings = {.width = 96, .height = 64}, .camera = kView, .samples = 48};
    ReferenceTracer first = make_tracer(scene);
    const ReferenceImage whole = render(first, r);
    ok(first.start(r.settings, r.camera));
    ok(first.advance(17));
    const std::string state = ok(first.save("room"));
    ReferenceTracer second = make_tracer(scene);
    ok(second.start(r.settings, r.camera));
    CHECK(errors(second.load(state, "another room")).front().code == ErrorCode::conflict);
    CHECK(errors(second.load(std::string_view(state).substr(0, 5000), "room")).front().code == ErrorCode::invalid_value);
    ok(second.load(state, "room"));
    CHECK(ok(second.advance(48)).samples == 48);
    const ReferenceImage resumed = ok(second.image());
    double worst = 0;
    for (std::size_t i = 0; i < whole.albedo.size(); ++i) worst = std::max(worst, std::fabs(luminance(whole.total(i)) - luminance(resumed.total(i))) / std::max(luminance(whole.total(i)), 1e-3));
    CHECK(worst < 1e-5);  // the order of the sums differs, so not bit for bit
}

TEST_CASE("no submission holds the GPU for long") {
    SceneData data = mixed_room();
    const RtScene scene = make_scene(data);
    ReferenceTracer tracer = make_tracer(scene);
    ok(tracer.start({.width = 1280, .height = 720}, kView));
    const ReferenceProgress p = ok(tracer.advance(40));
    CHECK(p.gpu_ms > 0);
    std::printf("  1280x720, 40 samples: %.0f ms, longest submission %.1f ms\n", p.gpu_ms, p.longest_submission_ms);
    CHECK(p.longest_submission_ms < 100);
}
