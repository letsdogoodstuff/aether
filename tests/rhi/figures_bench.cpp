// What rays cost with skinned figures: refit against rebuild, one BLAS per figure against one per mesh, and how much slower a
// tree becomes that was refitted far from the pose it was built for. AETHER_FIGURE names a file made by poses.py. Release build.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>

#include "rays.h"

using namespace test;
namespace {

std::vector<double> gpu_ms(int frames, const std::function<void(rhi::CommandList&, int)>& record) {
    std::vector<std::vector<double>> samples;
    std::vector<rhi::Submission> all;
    const auto collect = [&](rhi::Submission s) {
        ok(device().wait(s));
        const auto t = ok(device().timings(s));
        samples.resize(t.size());
        for (std::size_t i = 0; i < t.size(); ++i) samples[i].push_back(t[i].duration_ms);
    };
    for (int i = 0; i < frames; ++i) {
        all.push_back(submit([&](rhi::CommandList& c) { record(c, i); }));
        if (all.size() > 3) collect(all[all.size() - 4]);
    }
    for (std::size_t i = all.size() - 3; i < all.size(); ++i) collect(all[i]);
    std::vector<double> out;
    for (auto& s : samples) out.push_back(median({s.begin() + frames / 4, s.end()}));
    return out;
}

struct Figure {
    struct Part { std::uint32_t vertices, triangles, first_vertex, first_index; };
    std::vector<Part> parts;
    std::vector<std::uint32_t> indices;           // of each part, counted from its first vertex
    std::vector<std::vector<float>> poses;
    std::uint32_t vertices = 0, triangles = 0;
};
Figure read(const char* path) {
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in);
    Figure f;
    std::uint32_t head[2];
    in.read(reinterpret_cast<char*>(head), 8);
    for (std::uint32_t i = 0; i < head[0]; ++i) {
        std::uint32_t n[2];
        in.read(reinterpret_cast<char*>(n), 8);
        f.parts.push_back({n[0], n[1], f.vertices, f.triangles * 3});
        f.vertices += n[0];
        f.triangles += n[1];
    }
    f.indices.resize(f.triangles * 3);
    in.read(reinterpret_cast<char*>(f.indices.data()), static_cast<std::streamsize>(f.indices.size() * 4));
    f.poses.assign(head[1], std::vector<float>(f.vertices * 3));
    for (auto& p : f.poses) in.read(reinterpret_cast<char*>(p.data()), static_cast<std::streamsize>(p.size() * 4));
    REQUIRE(in);
    return f;
}

constexpr rhi::Use kNext = Use::accel_write | Use::accel_read;

}  // namespace

TEST_CASE("figures") {
    const char* path = std::getenv("AETHER_FIGURE");
    REQUIRE_MESSAGE(path != nullptr, "set AETHER_FIGURE");
    const Figure f = read(path);
    std::printf("%s: %zu meshes, %u vertices, %u triangles\n", std::filesystem::path(path).stem().string().c_str(), f.parts.size(), f.vertices, f.triangles);
    const std::uint64_t bytes = std::uint64_t{f.vertices} * 12;
    std::vector<std::uint32_t> whole = f.indices;  // counted from the figure's first vertex
    for (const auto& p : f.parts)
        for (std::uint32_t i = 0; i < p.triangles * 3; ++i) whole[p.first_index + i] += p.first_vertex;
    const Buffer local = upload(f.indices, "indices"), global = upload(whole, "indices of the whole");
    std::vector<Buffer> poses;
    for (const auto& p : f.poses) poses.push_back(upload(p, "pose"));

    // One geometry for the whole, one for each part, or a single part.
    const auto one = [&](rhi::BufferHandle v) { return rhi::TriangleGeometry{.vertices = v, .vertex_count = f.vertices, .indices = global, .triangle_count = f.triangles}; };
    const auto part = [&](rhi::BufferHandle v, const Figure::Part& p) {
        return rhi::TriangleGeometry{.vertices = v, .vertex_offset = std::uint64_t{p.first_vertex} * 12, .vertex_count = p.vertices, .indices = local, .index_offset = std::uint64_t{p.first_index} * 4, .triangle_count = p.triangles};
    };
    for (const int figures : {5, 20, 40}) {
        std::vector<Buffer> vertices;
        std::vector<Accel> single, split, fast, pieces;
        for (int i = 0; i < figures; ++i) {
            const Buffer& v = vertices.emplace_back(gpu_buffer(bytes));
            single.push_back(ok(device().create_blas({.triangles = {one(v)}, .allow_refit = true})));
            fast.push_back(ok(device().create_blas({.triangles = {one(v)}, .allow_refit = true, .fast_build = true})));
            rhi::BlasDesc all{.allow_refit = true};
            for (const auto& p : f.parts) {
                all.triangles.push_back(part(v, p));
                pieces.push_back(ok(device().create_blas({.triangles = {part(v, p)}, .allow_refit = true})));
            }
            split.push_back(ok(device().create_blas(all)));
        }
        const Accel tlas = ok(device().create_tlas({.max_instances = 1000}));
        std::vector<rhi::TlasInstance> instances;
        for (std::uint32_t i = 0; i < 1000; ++i)
            instances.push_back({.transform = {1, 0, 0, static_cast<float>(i % 32) * 1.5f, 0, 1, 0, 0, 0, 0, 1, static_cast<float>(i / 32) * 1.5f}, .blas = single[i % single.size()], .id = i});
        const auto pose = [&](rhi::CommandList& c, int k) {
            // Neighbouring figures stand differently, and every frame changes all of them.
            for (int i = 0; i < figures; ++i) c.copy_buffer(poses[static_cast<std::size_t>(1 + (i + k) % static_cast<int>(poses.size() - 1))], 0, vertices[static_cast<std::size_t>(i)], 0, bytes);
            c.barrier(Use::copy_write, Use::accel_input);
        };
        run([&](rhi::CommandList& c) {
            pose(c, 0);
            for (const auto* list : {&single, &split, &fast, &pieces})
                for (const Accel& a : *list) c.build_blas(a);
            c.barrier(Use::accel_write, kNext);
        });
        const auto t = gpu_ms(80, [&](rhi::CommandList& c, int k) {
            c.barrier(kNext | Use::accel_input, Use::copy_write);
            { const auto p = c.pass("poses"); pose(c, k); }
            const auto all = [&](std::string_view name, const std::vector<Accel>& list, bool refit) {
                const auto p = c.pass(name);
                for (const Accel& a : list) refit ? c.refit_blas(a) : c.build_blas(a);
                c.barrier(Use::accel_write, kNext);
            };
            all("refit whole", single, true);
            all("refit parts", split, true);
            all("refit pieces", pieces, true);
            all("build whole", single, false);
            all("build parts", split, false);
            all("build pieces", pieces, false);
            all("build fast", fast, false);
            { const auto p = c.pass("tlas 20"); c.build_tlas(tlas, std::span(instances).first(20)); c.barrier(Use::accel_write, kNext); }
            { const auto p = c.pass("tlas 1000"); c.build_tlas(tlas, instances); c.barrier(Use::accel_write, kNext); }
        });
        std::printf("%2d figures, %6u triangles | refit: one geometry %.3f ms, one per mesh %.3f, a BLAS per mesh %.3f | build: %.3f, %.3f, %.3f, fast %.3f | TLAS of 20 %.3f, of 1000 %.3f\n", figures,
                    f.triangles * static_cast<std::uint32_t>(figures), t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9]);
    }

    // Rays. 20 figures in the same pose, 1.5 m apart, seen by a camera (coherent) and by random rays from near their surfaces.
    std::vector<Ray> seen(1 << 20), random(1 << 20);
    for (std::uint32_t i = 0; i < seen.size(); ++i) {
        const float x = (static_cast<float>(i % 1024) + 0.5f) / 512 - 1, y = 1 - (static_cast<float>(i / 1024) + 0.5f) / 512;
        const float d = std::sqrt(x * x * 0.45f * 0.45f + (y * 0.45f - 0.35f) * (y * 0.45f - 0.35f) + 1);
        seen[i] = {.origin = {3.0f, 4.2f, 11.0f}, .direction = {x * 0.45f / d, (y * 0.45f - 0.35f) / d, -1 / d}};
    }
    std::mt19937 dice(7);
    std::uniform_real_distribution<float> u(0, 1);
    for (Ray& r : random) {
        const float z = 2 * u(dice) - 1, a = 6.2831853f * u(dice), s = std::sqrt(1 - z * z);
        r = {.origin = {u(dice) * 7 - 0.5f, u(dice) * 2.2f, u(dice) * 5.5f - 0.5f}, .direction = {s * std::cos(a), z, s * std::sin(a)}};
    }
    const Tracer camera(seen), light(random);
    const Pipeline closest = camera.pipeline("closest");
    const Buffer out = gpu_buffer(camera.count * sizeof(Result));
    for (std::size_t p = 0; p < f.poses.size(); ++p) {
        // Built for the bind pose, for the first pose (standing), for this one; all refitted to this one.
        std::vector<Buffer> v;
        std::vector<Accel> blas, tlas;
        const std::array<std::size_t, 3> built{0, 1, p};
        for (std::size_t k = 0; k < built.size(); ++k) {
            v.push_back(gpu_buffer(bytes));
            blas.push_back(ok(device().create_blas({.triangles = {one(v.back())}, .allow_refit = true})));
            tlas.push_back(ok(device().create_tlas({.max_instances = 20})));
        }
        run([&](rhi::CommandList& c) {
            for (std::size_t k = 0; k < 3; ++k) c.copy_buffer(poses[built[k]], 0, v[k], 0, bytes);
            c.barrier(Use::copy_write, Use::accel_input);
            for (const Accel& a : blas) c.build_blas(a);
            c.barrier(Use::accel_write | Use::accel_input, kNext | Use::copy_write);
            for (std::size_t k = 0; k < 3; ++k) c.copy_buffer(poses[p], 0, v[k], 0, bytes);
            c.barrier(Use::copy_write, Use::accel_input);
            for (std::size_t k = 0; k < 2; ++k) c.refit_blas(blas[k]);
            c.barrier(Use::accel_write, Use::accel_read);
            for (std::size_t k = 0; k < 3; ++k) {
                std::vector<rhi::TlasInstance> list;
                for (std::uint32_t i = 0; i < 20; ++i) list.push_back({.transform = {1, 0, 0, static_cast<float>(i % 5) * 1.5f, 0, 1, 0, 0, 0, 0, 1, static_cast<float>(i / 5) * 1.5f}, .blas = blas[k], .id = i});
                c.build_tlas(tlas[k], list);
            }
            c.barrier(Use::accel_write, Use::accel_read);
        });
        const auto t = gpu_ms(48, [&](rhi::CommandList& c, int) {
            for (const Tracer* rays : {&camera, &light})
                for (const Accel& a : tlas) {
                    const auto pass = c.pass("trace");
                    rays->dispatch(c, closest, false, a, out);
                    c.barrier(Use::compute_write, Use::compute_write);
                }
        });
        std::printf("pose %zu: camera %.3f ms with a new tree, built for the bind pose %+.1f %%, for standing %+.1f %% | random %.3f ms, %+.1f %%, %+.1f %%\n", p, t[2], (t[0] / t[2] - 1) * 100, (t[1] / t[2] - 1) * 100,
                    t[5], (t[3] / t[5] - 1) * 100, (t[4] / t[5] - 1) * 100);
    }
}
