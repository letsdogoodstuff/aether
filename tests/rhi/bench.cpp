// Costs quoted in docs/architecture/rhi.md. Release build, no validation. The GPU is kept busy, because isolated short
// work runs at a lower clock.
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>

#include "rays.h"

using namespace test;
namespace {

using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point begin) { return std::chrono::duration<double, std::milli>(Clock::now() - begin).count(); }

// Median duration of each pass over `frames` submissions, three of them in flight.
std::vector<double> gpu_ms(int frames, const std::function<void(rhi::CommandList&)>& record) {
    std::vector<std::vector<double>> samples;
    std::vector<rhi::Submission> all;
    const auto collect = [&](rhi::Submission s) {
        ok(device().wait(s));
        const auto t = ok(device().timings(s));
        samples.resize(t.size());
        for (std::size_t i = 0; i < t.size(); ++i) samples[i].push_back(t[i].duration_ms);
    };
    for (int i = 0; i < frames; ++i) {
        all.push_back(submit(record));
        if (all.size() > 3) collect(all[all.size() - 4]);
    }
    for (std::size_t i = all.size() - 3; i < all.size(); ++i) collect(all[i]);
    std::vector<double> out;
    for (auto& s : samples) out.push_back(median({s.begin() + frames / 4, s.end()}));  // skip the warm-up
    return out;
}

}  // namespace

TEST_CASE("commands, barriers and timers") {
    const Pipeline step = compute_pipeline("sync.slang", "step");
    const Buffer a = gpu_buffer(65536), b = gpu_buffer(65536);
    struct { rhi::Descriptor from, to; std::uint32_t count = 64, pad = 0; } block{ok(device().buffer_descriptor(a)), ok(device().buffer_descriptor(b))};
    constexpr int n = 1000;
    double cpu[2] = {};
    const auto small = [&](rhi::CommandList& c, bool barriers) {
        const auto begin = Clock::now();
        c.bind_pipeline(step);
        for (int i = 0; i < n; ++i) {
            c.bind_block(0, block);
            c.dispatch(1);
            if (barriers) c.barrier(Use::compute_write, Use::compute_read | Use::compute_write);
        }
        cpu[barriers] = ms_since(begin);
    };
    const double without = gpu_ms(40, [&](rhi::CommandList& c) { const auto p = c.pass("p"); small(c, false); })[0];
    const double with = gpu_ms(40, [&](rhi::CommandList& c) { const auto p = c.pass("p"); small(c, true); })[0];
    std::printf("dispatch of one group: %.3f us GPU; with a barrier after each: %.3f us\n", without * 1000 / n, with * 1000 / n);
    std::printf("recording bind_block + dispatch: %.0f ns CPU; with barrier: %.0f ns\n", cpu[0] * 1e6 / n, cpu[1] * 1e6 / n);

    // The same 200 dispatches in 200 passes, with and without timers.
    rhi::Device plain = ok(rhi::Device::create({.gpu_timers = false}));
    const Buffer pa = ok(plain.create_buffer({.size = 65536})), pb = ok(plain.create_buffer({.size = 65536}));
    const Pipeline plain_step = ok(plain.create_compute_pipeline(compile("sync.slang"), {.entry = "step"}));
    const auto frame = [&](rhi::Device& d, rhi::PipelineHandle pipeline, rhi::BufferHandle from, rhi::BufferHandle to, bool passes) {
        struct { rhi::Descriptor from, to; std::uint32_t count = 16384, pad = 0; } params{ok(d.buffer_descriptor(from)), ok(d.buffer_descriptor(to))};
        std::vector<double> wall;
        for (int i = 0; i < 40; ++i) {
            auto c = ok(d.begin_commands());
            for (int p = 0; p < 200; ++p) {
                if (passes) c.begin_pass("pass");
                c.bind_pipeline(pipeline);
                c.bind_block(0, params);
                c.dispatch(256);
                c.barrier(Use::compute_write, Use::compute_read);
                if (passes) c.end_pass();
            }
            const auto s = ok(d.submit(std::move(c)));
            const auto begin = Clock::now();
            ok(d.wait(s));
            wall.push_back(ms_since(begin));
        }
        return median(wall);
    };
    const double timed = frame(device(), step, a, b, true), untimed = frame(plain, plain_step, pa, pb, true), one_encoder = frame(plain, plain_step, pa, pb, false);
    std::printf("200 passes: %.3f ms with timers, %.3f ms without, %.3f ms as one encoder -> timer %.2f us, encoder %.2f us per pass\n", timed, untimed, one_encoder,
                (timed - untimed) * 5, (untimed - one_encoder) * 5);

    std::vector<double> round, record;
    for (int i = 0; i < 200; ++i) {
        const auto begin = Clock::now();
        auto c = ok(device().begin_commands());
        c.fill_buffer(a, 0, 4, 0);
        const auto s = ok(device().submit(std::move(c)));
        record.push_back(ms_since(begin));
        ok(device().wait(s));
        round.push_back(ms_since(begin));
    }
    std::printf("smallest command list: %.1f us to begin, record and submit; %.1f us until finished\n", median(record) * 1000, median(round) * 1000);
}

TEST_CASE("acceleration structures and traces") {
    constexpr std::uint32_t triangles = 200000;
    const Buffer vertices = random_triangles(triangles, 0.02f);
    const auto desc = [&](bool opaque, bool refit) {
        return rhi::BlasDesc{.triangles = {{.vertices = vertices, .vertex_count = triangles * 3, .triangle_count = triangles, .opaque = opaque}}, .allow_refit = refit};
    };
    const Accel refit = ok(device().create_blas(desc(true, true)));
    const auto t = gpu_ms(24, [&](rhi::CommandList& c) {
        { const auto p = c.pass("build"); c.build_blas(refit); c.barrier(Use::accel_write, Use::accel_write | Use::accel_read); }
        { const auto p = c.pass("refit"); c.refit_blas(refit); c.barrier(Use::accel_write, Use::accel_write | Use::accel_read); }
    });
    std::printf("BLAS of %u triangles: build %.2f ms, refit %.2f ms\n", triangles, t[0], t[1]);

    const Buffer few = random_triangles(500, 0.3f);
    const Accel small = ok(device().create_blas({.triangles = {{.vertices = few, .vertex_count = 1500, .triangle_count = 500}}}));
    const Accel many = ok(device().create_tlas({.max_instances = 10000, .allow_refit = true}));
    std::vector<rhi::TlasInstance> instances;
    for (std::uint32_t i = 0; i < 10000; ++i)
        instances.push_back({.transform = {1, 0, 0, static_cast<float>(i % 100) * 2, 0, 1, 0, 0, 0, 0, 1, static_cast<float>(i / 100) * 2}, .blas = small, .id = i});
    run([&](rhi::CommandList& c) { c.build_blas(small); c.barrier(Use::accel_write, Use::accel_read); });
    double cpu = 0;
    const auto u = gpu_ms(24, [&](rhi::CommandList& c) {
        const auto begin = Clock::now();
        { const auto p = c.pass("build"); c.build_tlas(many, instances); cpu = ms_since(begin); c.barrier(Use::accel_write, Use::accel_write | Use::accel_read); }
        { const auto p = c.pass("refit"); c.refit_tlas(many, instances); c.barrier(Use::accel_write, Use::accel_write | Use::accel_read); }
    });
    std::printf("TLAS of 10000 instances: build %.2f ms, refit %.2f ms, recording the build %.2f ms CPU\n", u[0], u[1], cpu);

    // 1M incoherent rays. Alternating passes, so both kernels see the same clock.
    const Tracer tracer(random_rays(1 << 20));
    const Buffer out = gpu_buffer(tracer.count * sizeof(Result));
    for (const bool alpha : {false, true}) {
        const Accel blas = ok(device().create_blas(desc(!alpha, false))), tlas = ok(device().create_tlas({.max_instances = 1}));
        run([&](rhi::CommandList& c) {
            c.build_blas(blas);
            c.barrier(Use::accel_write, Use::accel_read);
            c.build_tlas(tlas, std::array{rhi::TlasInstance{.blas = blas}});
            c.barrier(Use::accel_write, Use::accel_read);
        });
        for (const std::string kind : {"closest", "any"}) {
            const std::string name = kind + (alpha ? "_alpha" : "");
            const Pipeline helper = tracer.pipeline(name), query = tracer.pipeline(name + "_query");
            const auto v = gpu_ms(24, [&](rhi::CommandList& c) {
                { const auto p = c.pass("helper"); tracer.dispatch(c, helper, alpha, tlas, out); c.barrier(Use::compute_write, Use::compute_write); }
                { const auto p = c.pass("query"); tracer.dispatch(c, query, false, tlas, out); c.barrier(Use::compute_write, Use::compute_write); }
            });
            std::printf("trace_%s, 1M rays, %u %s triangles: %.2f ms; RayQuery %.2f ms (%.2fx)\n", name.c_str(), triangles, alpha ? "non-opaque" : "opaque", v[0], v[1], v[1] / v[0]);
        }
    }
}

TEST_CASE("shader compiles") {
    namespace fs = std::filesystem;
    const fs::path folder = fs::path(AETHER_TEST_BUILD_DIR) / "bench";
    fs::remove_all(folder);
    fs::create_directories(folder);
    const auto time = [&](std::string_view file, std::string_view entry) {
        std::ifstream in(shader_path(file));
        const std::string text{std::istreambuf_iterator<char>(in), {}};
        aether::shader::Compiler compiler({.cache_dir = folder / "cache"});
        std::vector<double> slang, metal, hit;
        double first = 0;
        for (int i = 0; i < 11; ++i) {
            // Metal has a disk cache of its own, so every run needs new code: change the group size of an extra kernel.
            const auto salt = static_cast<unsigned long long>(Clock::now().time_since_epoch().count() % 1000000007);
            std::ofstream(folder / file, std::ios::binary) << text << "\n[shader(\"compute\")][numthreads(1,1,1)] void salt(uint3 id : SV_DispatchThreadID) { params.result[id.x] = params.result[id.x + " << salt << "]; }\n";
            const auto compiled = compiler.compile({.source = folder / file});
            REQUIRE(compiled.program);
            const auto begin = Clock::now();
            const Pipeline p = ok(device().create_compute_pipeline(*compiled.program, {.entry = std::string(entry)}));
            if (i == 0) { first = compiled.milliseconds; continue; }
            metal.push_back(ms_since(begin));
            slang.push_back(compiled.milliseconds);
            const auto again = compiler.compile({.source = folder / file});
            CHECK(again.from_cache);
            hit.push_back(again.milliseconds);
        }
        std::printf("%s: Slang %.1f ms (first in process %.1f), Metal library and pipeline %.1f ms, cache hit %.2f ms\n", std::string(file).c_str(), median(slang), first, median(metal), median(hit));
    };
    time("trace.slang", "closest");
    fs::remove_all(folder);
}
