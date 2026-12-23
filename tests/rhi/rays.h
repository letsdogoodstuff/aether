#pragma once

#include <random>

#include "gpu.h"

// A triangle soup, rays through it, and the pipelines of shaders/trace.slang. Shared by the tests and the benchmark.
namespace test {

struct Ray {
    std::array<float, 3> origin;
    float t_min = 0;
    std::array<float, 3> direction;
    float t_max = 100;
};
struct Result {
    float t;
    std::uint32_t instance, geometry, primitive;
    std::array<float, 2> barycentrics;
    std::uint32_t valid, pad;
};

inline Buffer random_triangles(std::uint32_t count, float size, unsigned seed = 1) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> at(-1, 1);
    std::vector<float> v;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::array<float, 3> center{at(random), at(random), at(random)};
        for (int corner = 0; corner < 3; ++corner)
            for (const float c : center) v.push_back(c + at(random) * size);
    }
    return upload(v, "triangles");
}
inline std::vector<Ray> random_rays(std::uint32_t count, unsigned seed = 2) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> at(-1, 1);
    std::vector<Ray> rays(count);
    for (Ray& r : rays) {
        r.origin = {at(random), at(random), at(random)};
        r.direction = {at(random), at(random), at(random) + 0.001f};
    }
    return rays;
}

class Tracer {
public:
    explicit Tracer(std::vector<Ray> rays, std::vector<std::pair<std::string, std::string>> defines = {})
        : count(static_cast<std::uint32_t>(rays.size())), program_(compile("trace.slang", std::move(defines))), rays_(upload(rays, "rays")) {}

    // `entry` may name a *_alpha kernel, which gets the intersection function.
    Pipeline pipeline(const std::string& entry) const {
        rhi::IntersectionDesc functions;
        if (entry.ends_with("_alpha")) functions = {.function = "aether_alpha_intersection", .arguments = alpha_, .call_depth = call_depth};
        return compute_pipeline(program_, entry, std::move(functions));
    }
    void dispatch(rhi::CommandList& c, rhi::PipelineHandle pipeline, bool alpha, rhi::AccelHandle tlas, rhi::BufferHandle out, std::uint32_t mask = 0xFF) const {
        struct { rhi::Descriptor scene, rays, result, table; std::uint64_t alpha; std::uint32_t count, mask; } block{
            ok(device().tlas_descriptor(tlas)), ok(device().buffer_descriptor(rays_)), ok(device().buffer_descriptor(out)),
            alpha ? ok(device().intersection_table(pipeline)) : rhi::Descriptor{}, address(alpha_), count, mask};
        c.bind_pipeline(pipeline);
        c.bind_block(0, block);
        c.dispatch(128, (count + 8191) / 8192);
    }
    std::vector<Result> trace(const std::string& entry, rhi::AccelHandle tlas, std::uint32_t mask = 0xFF) const {
        const Pipeline p = pipeline(entry);
        const Buffer out = readback(count * sizeof(Result));
        run([&](rhi::CommandList& c) { dispatch(c, p, entry.ends_with("_alpha"), tlas, out, mask); });
        const auto r = mapped<Result>(out);
        return {r.begin(), r.end()};
    }
    const rhi::ShaderProgram& program() const { return program_; }

    std::uint32_t count;
    std::uint32_t call_depth = rhi::IntersectionDesc{}.call_depth;

private:
    rhi::ShaderProgram program_;
    Buffer rays_;
    Buffer alpha_ = upload(std::vector<std::uint32_t>{1, 0}, "alpha arguments");
};

struct Comparison {
    std::size_t hits = 0, different = 0, ties = 0;
};
// Both traversals may pick either of two triangles at the same distance, so those are counted apart.
inline Comparison compare(const std::vector<Result>& a, const std::vector<Result>& b) {
    Comparison c;
    for (std::size_t i = 0; i < a.size(); ++i) {
        c.hits += b[i].valid;
        if (a[i].valid != b[i].valid || a[i].t != b[i].t) ++c.different;
        else if (a[i].primitive != b[i].primitive || a[i].instance != b[i].instance || a[i].geometry != b[i].geometry) ++c.ties;
        else if (a[i].barycentrics != b[i].barycentrics) ++c.different;
    }
    return c;
}

}  // namespace test
