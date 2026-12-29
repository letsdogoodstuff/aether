// The GPU building blocks against known answers.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <set>
#include <vector>

#include "gi_gpu.h"
#include "gpu_types.h"

using namespace test;
namespace {

constexpr double kPi = std::numbers::pi;

std::vector<float4> evaluate(const std::string& entry, std::uint32_t count, std::uint32_t seed = 1) {
    static const rhi::ShaderProgram program = compile_gi(shader_path("blocks.slang"));
    const Pipeline p = compute_pipeline(program, entry);
    const Buffer out = readback(std::uint64_t{count} * sizeof(float4));
    struct { rhi::Descriptor result; std::uint32_t count, seed; } block{ok(device().buffer_descriptor(out)), count, seed};
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(p);
        c.bind_block(0, block);
        c.dispatch((count + 63) / 64);
    });
    const auto r = mapped<float4>(out);
    return {r.begin(), r.end()};
}

// Irradiance / pi at a normal with cosine `z` to the axis of a zonal environment, by brute force.
double exact_irradiance(double z, double (*radiance)(double)) {
    const double s = std::sqrt(std::max(0.0, 1 - z * z));
    double sum = 0;
    constexpr int steps = 600;
    for (int i = 0; i < steps; ++i) {
        const double c = -1 + (i + 0.5) * 2 / steps, r = std::sqrt(1 - c * c);
        for (int j = 0; j < steps; ++j) sum += radiance(c) * std::max(0.0, c * z + r * s * std::cos((j + 0.5) * 2 * kPi / steps));
    }
    return sum * (2.0 / steps) * (2 * kPi / steps) / kPi;
}

}  // namespace

// C++ makes the buffers and the shaders say where in them things lie, each with constants of its own.
TEST_CASE("the shaders and the buffers go by the same number of probes, rays and places") {
    namespace gpu = aether::radiance::gpu;
    const auto sizes = evaluate("sizes", 64);
    CHECK(sizes[0] == float4{gpu::kSpacing, gpu::kRays, gpu::kTileSlots, gpu::kAimed});
    CHECK(sizes[1] == float4{gpu::kWideSpacing, gpu::kTileWords, 0, 0});
}

TEST_CASE("the octahedral map is exact both ways and covers equal areas") {
    constexpr std::uint32_t count = 1 << 18;
    const auto r = evaluate("octahedral", count);
    float worst = 0, outside = -1;
    std::array<int, 64> bins{};
    for (std::size_t i = 0; i < r.size(); ++i) {
        worst = std::max(worst, r[i][0]);
        outside = std::max(outside, r[i][1]);
        if (i >= 14) ++bins[static_cast<std::size_t>(std::min(7.0f, r[i][2] * 8)) + 8 * static_cast<std::size_t>(std::min(7.0f, r[i][3] * 8))];
    }
    MESSAGE("largest round-trip error ", worst);
    CHECK(worst < 2e-3);  // half of a texel of a 1000x1000 map
    CHECK(outside <= 1e-6f);
    // Uniform directions fall into each texel equally often: 5 standard deviations of a binomial count.
    const double expected = (count - 14) / 64.0;
    for (const int n : bins) CHECK(std::abs(n - expected) < 5 * std::sqrt(expected));

    const auto texels = evaluate("octahedral_texels", 64);
    std::array<double, 3> mean{};
    double zz = 0;
    for (const float4& d : texels) {
        for (std::size_t k = 0; k < 3; ++k) mean[k] += static_cast<double>(d[k]) / 64;
        zz += static_cast<double>(d[2] * d[2]) / 64;
        CHECK(dot(xyz(d), xyz(d)) == doctest::Approx(1).epsilon(1e-5));
    }
    for (const double m : mean) CHECK(std::abs(m) < 1e-6);
    CHECK(zz == doctest::Approx(1.0 / 3).epsilon(0.02));
}

TEST_CASE("octahedral texels continue across the edges") {
    for (const float4& r : evaluate("octahedral_edges", 64)) {
        CHECK(r[0] < 1e-3f);
        CHECK(std::min({r[1], r[2], 15 - r[1], 15 - r[2]}) == 0);  // the neighbour lies on an edge too
    }
}

TEST_CASE("packed normals and colors keep their precision") {
    float normal = 0, half = 0, shared = 0;
    for (const float4& r : evaluate("normals", 1 << 16)) normal = std::max(normal, r[0]);
    for (const float4& r : evaluate("packing", 1 << 16)) {
        half = std::max(half, r[0]);
        shared = std::max(shared, r[1]);
        CHECK(r[2] == 1);
    }
    CHECK(normal < 1e-4f);
#ifdef _WIN32
    CHECK(half < 1.0f / 1024);  // f32tof16 cuts off there: a whole step instead of half of one
#else
    CHECK(half < 1.0f / 2048);
#endif
    CHECK(shared < 1.0f / 500);
}

TEST_CASE("spherical harmonics reproduce known irradiance") {
    const auto r = evaluate("harmonics", 5 * 64);
    const auto worst = [&](std::size_t kind, auto exact) {
        double error = 0;
        for (std::size_t i = kind * 64; i < (kind + 1) * 64; ++i) error = std::max(error, std::abs(static_cast<double>(r[i][3]) - exact(r[i])));
        return error;
    };
    // Bands 0 to 2 represent these exactly, so only the error of the 64x64 quadrature is left.
    CHECK(worst(0, [](const float4&) { return 1.0; }) < 1e-3);
    CHECK(worst(1, [](const float4& n) { return 1 + 0.5 * 2 / 3 * static_cast<double>(n[2]); }) < 1e-3);
    CHECK(worst(4, [](const float4& n) { return 0.25 + 0.25 * static_cast<double>(n[1] * n[1]); }) < 2e-3);  // y^2 = 1/3 + (y^2 - 1/3)
    CHECK(worst(2, [](const float4& n) { return (1 + static_cast<double>(n[2])) / 2; }) < 5e-3);  // a hemisphere has no band 2
    // A clamped cosine has higher bands, which are cut off.
    const double cosine = worst(3, [](const float4& n) { return exact_irradiance(static_cast<double>(n[2]), [](double c) { return std::max(c, 0.0); }); });
    MESSAGE("largest error for a clamped cosine environment, whose peak is 2/3: ", cosine);
    CHECK(cosine < 0.02);
}

TEST_CASE("the Sobol points are a scrambled (0,2)-sequence") {
    for (const std::uint32_t seed : {1u, 2u, 991u}) {
        const auto r = evaluate("noise", 256, seed);
        for (const std::size_t start : {0uz, 64uz, 192uz})  // aligned runs of 64 points
            for (std::uint32_t bits = 0; bits <= 6; ++bits) {
                std::set<std::uint32_t> cells;
                for (std::size_t i = start; i < start + 64; ++i) {
                    const auto x = static_cast<std::uint32_t>(r[i][0] * static_cast<float>(1u << bits));
                    const auto y = static_cast<std::uint32_t>(r[i][1] * static_cast<float>(1u << (6 - bits)));
                    cells.insert(x << (6 - bits) | y);
                }
                CHECK(cells.size() == 64);  // one point in every elementary interval
            }
    }
    CHECK(evaluate("noise", 64, 1) != evaluate("noise", 64, 5));
}

TEST_CASE("both sequences integrate better than independent samples") {
    // Error of the area of the disk x^2 + y^2 < 1 after 256 points; independent samples have 0.0257.
    double sobol = 0, r2 = 0;
    constexpr int seeds = 16;
    for (std::uint32_t seed = 0; seed < seeds; ++seed) {
        double a = 0, b = 0;
        for (const float4& p : evaluate("noise", 256, seed * 31 + 7)) {
            a += p[0] * p[0] + p[1] * p[1] < 1 ? 1.0 / 256 : 0;
            b += p[2] * p[2] + p[3] * p[3] < 1 ? 1.0 / 256 : 0;
        }
        sobol += (a - kPi / 4) * (a - kPi / 4) / seeds;
        r2 += (b - kPi / 4) * (b - kPi / 4) / seeds;
    }
    MESSAGE("root mean square error: Sobol ", std::sqrt(sobol), ", R2 ", std::sqrt(r2), ", independent 0.0257");
    CHECK(std::sqrt(sobol) < 0.0257 / 2);
    CHECK(std::sqrt(r2) < 0.0257 / 2);
}

TEST_CASE("cosine sampling has the right mean and stays above the surface") {
    const auto r = evaluate("hemisphere", 64 * 1024);
    for (std::size_t set = 0; set < 64; ++set) {
        double mean = 0;
        for (std::size_t i = 0; i < 1024; ++i) {
            const float4& d = r[set * 1024 + i];
            CHECK_MESSAGE(d[3] >= -1e-4f, "below the surface");
            CHECK(dot(xyz(d), xyz(d)) == doctest::Approx(1).epsilon(1e-4));
            mean += static_cast<double>(d[3]) / 1024;
        }
        CHECK(mean == doctest::Approx(2.0 / 3).epsilon(0.01));  // of cos theta under the density cos / pi
    }
}

TEST_CASE("a long average in half floats reaches its goal") {
    double worst = 0, plain = 0;
    for (const float4& r : evaluate("averages", 64)) {
        worst = std::max(worst, std::abs(static_cast<double>(r[1] / r[0]) - 1));
        plain = std::max(plain, std::abs(static_cast<double>(r[2] / r[0]) - 1));
    }
    MESSAGE("largest relative error ", worst, "; with plain rounding ", plain);
    CHECK(worst < 0.002);
    CHECK(plain > 0.005);  // or the effort would be pointless
}

TEST_CASE("full emission stays full when it is rounded for a link") {
    const auto r = evaluate("glow", 64);
    for (std::size_t i = 0; i < r.size(); ++i) CHECK(r[i] == float4{31, 63, 31, static_cast<float>(i + 1)});
}
