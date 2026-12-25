// Acceleration structures and the trace helpers.
#include <cmath>

#include "rays.h"

using namespace test;
namespace {

std::array<float, 12> at(float x, float y, float z, float scale = 1) { return {scale, 0, 0, x, 0, scale, 0, y, 0, 0, scale, z}; }

struct Quad {
    // Two triangles over [0,1]^2 at depth z.
    static std::vector<float> positions(float z) { return {0, 0, z, 1, 0, z, 0, 1, z, 1, 1, z}; }
    Buffer vertices = upload(positions(0)), indices = upload(std::vector<std::uint16_t>{0, 1, 2, 2, 1, 3});
    rhi::BlasDesc desc(bool refit) const {
        return {.triangles = {{.vertices = vertices, .vertex_count = 4, .indices = indices, .index_type = rhi::IndexType::u16, .triangle_count = 2}}, .allow_refit = refit, .label = "quad"};
    }
};
// Rays along +z from z = -1, one per point.
std::vector<Ray> down_z(const std::vector<std::array<float, 2>>& points) {
    std::vector<Ray> rays;
    for (const auto& p : points) rays.push_back({.origin = {p[0], p[1], -1}, .direction = {0, 0, 1}, .t_max = 1e6f});
    return rays;
}
void build(const Accel& blas, const Accel& tlas, std::span<const rhi::TlasInstance> instances) {
    run([&](rhi::CommandList& c) {
        c.build_blas(blas);
        c.barrier(Use::accel_write, Use::accel_read);
        c.build_tlas(tlas, instances);
        c.barrier(Use::accel_write, Use::accel_read);
    });
}

}  // namespace

TEST_CASE("refits follow moved vertices and moved instances") {
    const Quad quad;
    const Accel blas = ok(device().create_blas(quad.desc(true)));
    const Accel tlas = ok(device().create_tlas({.max_instances = 4, .allow_refit = true}));
    std::vector<rhi::TlasInstance> instances{{.transform = at(0, 0, 0), .blas = blas, .id = 5}, {.transform = at(2, 0, 3), .blas = blas, .id = 6}};
    const Tracer tracer(down_z({{0.4f, 0.4f}, {2.4f, 0.4f}, {1.5f, 0.5f}}));
    build(blas, tlas, instances);
    auto r = tracer.trace("closest", tlas);
    CHECK(r[0].t == doctest::Approx(1));
    CHECK(r[1].t == doctest::Approx(4));
    CHECK(r[0].instance == 5);
    CHECK(r[1].instance == 6);
    CHECK(r[2].valid == 0);

    std::memcpy(mapped<std::byte>(quad.vertices).data(), Quad::positions(0.5f).data(), 48);
    instances[1].transform = at(1.2f, 0, 10);
    run([&](rhi::CommandList& c) {
        c.refit_blas(blas);
        c.barrier(Use::accel_write, Use::accel_read);
        c.refit_tlas(tlas, instances);
        c.barrier(Use::accel_write, Use::accel_read);
    });
    r = tracer.trace("closest", tlas);
    CHECK(r[0].t == doctest::Approx(1.5));
    CHECK(r[1].valid == 0);
    CHECK(r[2].t == doctest::Approx(11.5));
    CHECK(r[2].instance == 6);

    instances.push_back(instances[0]);
    CHECK(rejected([&](rhi::CommandList& c) { c.refit_tlas(tlas, instances); }).front().message.contains("count and BLASes of the last build"));
    const Accel fixed = ok(device().create_blas(quad.desc(false)));
    CHECK(rejected([&](rhi::CommandList& c) { c.refit_blas(fixed); }).front().code == aether::ErrorCode::conflict);
    instances[0].blas = fixed;
    CHECK(rejected([&](rhi::CommandList& c) { c.build_tlas(tlas, instances); }).front().message.contains("never built"));
}

TEST_CASE("a large structure brings the scratch memory of its first build") {
    if (kD3D12) return skip("Metal's residency sets");
    constexpr std::uint32_t kTriangles = 300000;
    const auto staging = [] { return device().memory()[rhi::MemoryCategory::staging].bytes; };
    const Buffer triangles = random_triangles(kTriangles, 0.02f);
    const auto desc = rhi::BlasDesc{.triangles = {{.vertices = triangles, .vertex_count = kTriangles * 3, .triangle_count = kTriangles}}, .label = "soup"};
    ok(device().wait_idle());
    const std::uint64_t before = staging();
    Accel blas = ok(device().create_blas(desc));
    const std::uint64_t scratch = staging() - before;
    MESSAGE(kTriangles, " triangles: ", device().memory()[rhi::MemoryCategory::acceleration_structure].bytes, " bytes of structures, ", scratch, " of scratch memory");
    CHECK(scratch > 8 << 20);
    const Accel tlas = ok(device().create_tlas({.max_instances = 1}));
    const Tracer tracer(random_rays(20000));
    const Pipeline closest = tracer.pipeline("closest");  // makes what it needs
    const auto traced = [&] {
        run([&](rhi::CommandList& c) {
            const std::uint64_t now = staging();
            c.build_blas(blas);
            if (now >= before + scratch) CHECK(staging() == now);  // the first time
            c.barrier(Use::accel_write, Use::accel_read);
            c.build_tlas(tlas, std::array{rhi::TlasInstance{.blas = blas}});
            c.barrier(Use::accel_write, Use::accel_read);
        });
        return tracer.trace("closest", tlas);
    };
    const auto first = traced();
    ok(device().wait_idle());
    CHECK(staging() < before + scratch);  // it went with the list
    const Comparison c = compare(traced(), first);  // with scratch memory of the list
    CHECK(c.hits > 1000);
    CHECK(c.different == 0);
    // A structure that is never built gives it back, too.
    ok(device().wait_idle());
    const std::uint64_t settled = staging();
    Accel unused = ok(device().create_blas(desc));
    CHECK(staging() >= settled + scratch);
    unused.reset();
    CHECK(staging() <= settled);
}

TEST_CASE("a compacted BLAS is smaller and gives the same hits") {
    Buffer triangles = random_triangles(20000, 0.05f);
    const auto desc = rhi::BlasDesc{.triangles = {{.vertices = triangles, .vertex_count = 60000, .triangle_count = 20000}}, .label = "soup"};
    Accel blas = ok(device().create_blas(desc));
    const Accel tlas = ok(device().create_tlas({.max_instances = 1}));
    CHECK(errors(device().compacted_size(blas)).front().code == aether::ErrorCode::not_found);
    run([&](rhi::CommandList& c) {
        c.build_blas(blas);
        c.barrier(Use::accel_write, Use::accel_read);
        c.query_compacted_size(blas);
        c.build_tlas(tlas, std::array{rhi::TlasInstance{.blas = blas}});
        c.barrier(Use::accel_write, Use::accel_read);
    });
    const Tracer tracer(random_rays(20000));
    const auto before = tracer.trace("closest", tlas);
    const std::uint64_t full = device().memory()[rhi::MemoryCategory::acceleration_structure].bytes;
    Accel compact = ok(device().create_compacted_blas(blas));
    run([&](rhi::CommandList& c) {
        c.compact_blas(blas, compact);
        c.barrier(Use::accel_write, Use::accel_read);
        c.build_tlas(tlas, std::array{rhi::TlasInstance{.blas = compact}});
        c.barrier(Use::accel_write, Use::accel_read);
    });
    blas.reset();
    ok(device().wait_idle());
    const std::uint64_t reduced = device().memory()[rhi::MemoryCategory::acceleration_structure].bytes;
    MESSAGE("acceleration structures: ", full, " bytes, ", reduced, " after compaction");
    CHECK(reduced < full);
    const std::uint64_t with_vertices = device().memory().total;
    triangles.reset();  // the compacted BLAS cannot be refitted, so it does not hold them
    CHECK(device().memory().total + 60000 * 12 <= with_vertices);
    const Comparison c = compare(tracer.trace("closest", tlas), before);
    CHECK(c.hits > 1000);
    CHECK(c.different == 0);
}

TEST_CASE("a rebuilt BLAS has no compacted size until it is asked for again") {
    const Buffer triangles = random_triangles(2000, 0.05f);
    const Accel blas = ok(device().create_blas({.triangles = {{.vertices = triangles, .vertex_count = 6000, .triangle_count = 2000}}}));
    const auto measure = [&](rhi::CommandList& c) {
        c.build_blas(blas);
        c.barrier(Use::accel_write, Use::accel_read);
        c.query_compacted_size(blas);
    };
    run(measure);
    CHECK(ok(device().compacted_size(blas)) > 0);
    run([&](rhi::CommandList& c) { c.build_blas(blas); });
    CHECK(errors(device().compacted_size(blas)).front().code == aether::ErrorCode::not_found);
    CHECK(errors(device().create_compacted_blas(blas)).front().code == aether::ErrorCode::not_found);
    run(measure);
    CHECK(ok(device().compacted_size(blas)) > 0);
    // Nor does a target fit that was made for an earlier build.
    const Accel compact = ok(device().create_compacted_blas(blas));
    run([&](rhi::CommandList& c) { c.build_blas(blas); });
    CHECK(rejected([&](rhi::CommandList& c) { c.compact_blas(blas, compact); }).front().message.contains("was built again"));
}

TEST_CASE("compaction follows the order of submission, not of recording") {
    // Degenerate triangles, which compact well, then a soup in the same buffer that needs far more.
    constexpr std::uint32_t kTriangles = 20000;
    const Buffer vertices = upload(std::vector<float>(kTriangles * 9, 0.0f)), soup = random_triangles(kTriangles, 0.05f);
    const Accel blas = ok(device().create_blas({.triangles = {{.vertices = vertices, .vertex_count = kTriangles * 3, .triangle_count = kTriangles}}, .label = "changing"}));
    run([&](rhi::CommandList& c) { c.build_blas(blas); });
    auto rebuild = ok(device().begin_commands());  // recorded first, submitted last, as another thread might
    rebuild.build_blas(blas);
    run([&](rhi::CommandList& c) { c.query_compacted_size(blas); });
    const std::uint64_t small = ok(device().compacted_size(blas));
    const Accel target = ok(device().create_compacted_blas(blas)), fitting = ok(device().create_compacted_blas(blas));
    run([&](rhi::CommandList& c) { c.compact_blas(blas, fitting); });

    auto early = ok(device().begin_commands());  // recorded while the target still fits
    early.compact_blas(blas, target);
    std::memcpy(mapped<std::byte>(vertices).data(), mapped<std::byte>(soup).data(), kTriangles * 36);
    ok(device().wait(ok(device().submit(std::move(rebuild)))));
    CHECK(errors(device().compacted_size(blas)).front().code == aether::ErrorCode::not_found);
    CHECK(errors(device().submit(std::move(early))).front().message.contains("was built again"));
    CHECK(rejected([&](rhi::CommandList& c) { c.compact_blas(blas, target); }).front().message.contains("was built again"));
    run([&](rhi::CommandList& c) { c.query_compacted_size(blas); });
    CHECK(ok(device().compacted_size(blas)) > 100 * small);
}

TEST_CASE("only a submitted query changes the compacted size") {
    const Buffer triangles = random_triangles(2000, 0.05f);
    const Accel blas = ok(device().create_blas({.triangles = {{.vertices = triangles, .vertex_count = 6000, .triangle_count = 2000}}, .allow_refit = true}));
    const auto build = [&](rhi::CommandList& c) { c.build_blas(blas); c.barrier(Use::accel_write, Use::accel_read); };
    run([&](rhi::CommandList& c) { build(c); c.query_compacted_size(blas); });
    const std::uint64_t size = ok(device().compacted_size(blas));
    {
        auto dropped = ok(device().begin_commands());
        dropped.query_compacted_size(blas);
        build(dropped);
    }
    CHECK(rejected([&](rhi::CommandList& c) { build(c); c.query_compacted_size(blas); c.dispatch(1); }).size() == 1);
    CHECK(ok(device().compacted_size(blas)) == size);
    // A size measured before a build in the same list is not that of the build.
    run([&](rhi::CommandList& c) { build(c); c.query_compacted_size(blas); c.barrier(Use::accel_read, Use::accel_write); build(c); });
    CHECK(errors(device().compacted_size(blas)).front().code == aether::ErrorCode::not_found);
    // A refit moves boxes but adds none, so the size stays good.
    run([&](rhi::CommandList& c) { build(c); c.query_compacted_size(blas); });
    CHECK(ok(device().compacted_size(blas)) == size);
    const Buffer other = random_triangles(2000, 1.0f, 7);
    std::memcpy(mapped<std::byte>(triangles).data(), mapped<std::byte>(other).data(), 2000 * 36);
    run([&](rhi::CommandList& c) { c.refit_blas(blas); c.barrier(Use::accel_write, Use::accel_read); c.query_compacted_size(blas); });
    CHECK(ok(device().compacted_size(blas)) == size);
}

TEST_CASE("GPU timers include the building of structures") {
    constexpr std::uint32_t kTriangles = 100000, kInstances = 50000;
    const Buffer triangles = random_triangles(kTriangles, 0.05f);
    const rhi::BlasDesc desc{.triangles = {{.vertices = triangles, .vertex_count = kTriangles * 3, .triangle_count = kTriangles}}, .allow_refit = true};
    const Accel blas = ok(device().create_blas(desc)), other = ok(device().create_blas(desc));
    const Accel tlas = ok(device().create_tlas({.max_instances = kInstances, .allow_refit = true}));
    const std::vector<rhi::TlasInstance> instances(kInstances, {.blas = blas});
    const auto wait = [](rhi::CommandList& c) { c.barrier(Use::accel_write, Use::accel_write | Use::accel_read); };
    run([&](rhi::CommandList& c) { c.build_blas(blas); wait(c); c.build_tlas(tlas, instances); wait(c); });
    const std::pair<std::string, std::function<void(rhi::CommandList&)>> kinds[] = {
        {"build BLAS", [&](rhi::CommandList& c) { c.build_blas(blas); }},
        {"refit BLAS", [&](rhi::CommandList& c) { c.refit_blas(blas); }},
        {"build TLAS", [&](rhi::CommandList& c) { c.build_tlas(tlas, instances); }},
        {"refit TLAS", [&](rhi::CommandList& c) { c.refit_tlas(tlas, instances); }}};
    const auto neighbour = [&](rhi::CommandList& c) { wait(c); c.build_blas(other); };
    // Each step runs between two builds of 2 ms: all three in lists of their own, timed by Metal, and as the passes of one
    // list. A timer that does not wait for a build reads next to nothing for the first pass and then the time of the pass
    // before. One that takes in a neighbour reads 2 ms too much. Between the two there is room, since the same step of
    // 0.15 ms does not always take the same time.
    for (const auto& [name, record] : kinds) {
        const std::function<void(rhi::CommandList&)> steps[] = {neighbour, [&](rhi::CommandList& c) { wait(c); record(c); }, neighbour};
        const std::string labels[] = {"before", name, "after"};
        std::array<double, 3> alone, passes;
        alone.fill(1e9);
        passes.fill(1e9);
        for (int i = 0; i < 20; ++i) {
            std::array<rhi::Submission, 3> lists;
            for (std::size_t n = 0; n < 3; ++n) lists[n] = submit(steps[n]);
            const rhi::Submission together = submit([&](rhi::CommandList& c) {
                for (std::size_t n = 0; n < 3; ++n) {
                    const auto p = c.pass(labels[n]);
                    steps[n](c);
                }
            });
            ok(device().wait(together));
            const auto t = ok(device().timings(together));
            for (std::size_t n = 0; n < 3; ++n) {
                alone[n] = std::min(alone[n], ok(device().gpu_time(lists[n])));
                CHECK(t[n].measured);
                if (t[n].measured) passes[n] = std::min(passes[n], t[n].duration_ms);
            }
        }
        for (std::size_t n = 0; n < 3; ++n) {
            INFO(name, ", pass '", labels[n], "'");
            MESSAGE(name, ", pass '", labels[n], "': at least ", passes[n], " ms, alone in a list ", alone[n], " ms");
            CHECK(passes[n] > alone[n] * 0.5);
            CHECK(passes[n] < alone[n] * 1.5 + 0.3);
        }
    }
}

TEST_CASE("whether a structure was built is decided by the order of submission") {
    const Quad quad;
    const Accel blas = ok(device().create_blas(quad.desc(false))), tlas = ok(device().create_tlas({.max_instances = 1, .label = "late"}));
    const Tracer tracer(down_z({{0.4f, 0.4f}}));
    const Buffer out = readback(sizeof(Result));
    const Pipeline p = compute_pipeline("rayquery.slang");
    const auto bind = [&](rhi::CommandList& c) { c.bind_pipeline(p); c.bind_acceleration_structure(0, tlas); };
    CHECK(rejected(bind).front().message.contains("'late' was never built"));
    // Two threads could record these at the same time.
    auto first = ok(device().begin_commands()), second = ok(device().begin_commands()), third = ok(device().begin_commands());
    third.barrier(Use::accel_write, Use::accel_read);
    bind(third);
    second.barrier(Use::accel_write, Use::accel_read);
    second.build_tlas(tlas, std::array{rhi::TlasInstance{.blas = blas}});
    first.build_blas(blas);
    ok(device().submit(std::move(first)));
    ok(device().submit(std::move(second)));
    ok(device().wait(ok(device().submit(std::move(third)))));
    CHECK(tracer.trace("closest", tlas)[0].t == doctest::Approx(1));

    ok(device().set_resident(quad.indices, false));
    CHECK(rejected([&](rhi::CommandList& c) { c.build_blas(blas); }).front().code == aether::ErrorCode::conflict);
    ok(device().set_resident(quad.indices, true));
}

TEST_CASE("a TLAS keeps its BLASes alive") {
    const Quad quad;
    Accel blas = ok(device().create_blas(quad.desc(false)));
    const Accel tlas = ok(device().create_tlas({.max_instances = 1}));
    build(blas, tlas, std::array{rhi::TlasInstance{.blas = blas}});
    blas.reset();
    ok(device().wait_idle());
    const Buffer other = gpu_buffer(1 << 20);  // would reuse the memory
    run([&](rhi::CommandList& c) { c.fill_buffer(other, 0, 1 << 20, 0xFF); });
    CHECK(Tracer(down_z({{0.4f, 0.4f}})).trace("closest", tlas)[0].t == doctest::Approx(1));
}

TEST_CASE("10,000 instances: every one is hit where it stands") {
    const Quad quad;
    const Accel blas = ok(device().create_blas(quad.desc(false)));
    const Accel tlas = ok(device().create_tlas({.max_instances = 10000, .allow_refit = true, .label = "10k"}));
    std::vector<rhi::TlasInstance> instances;
    std::vector<std::array<float, 2>> points;
    for (std::uint32_t i = 0; i < 10000; ++i) {
        const float x = static_cast<float>(i % 100) * 2, y = static_cast<float>(i / 100) * 2;
        instances.push_back({.transform = at(x, y, static_cast<float>(i % 7)), .blas = blas, .id = i * 3, .mask = static_cast<std::uint8_t>(i % 2 == 0 ? 1 : 2)});
        points.push_back({x + 0.3f, y + 0.3f});
    }
    build(blas, tlas, instances);
    const Tracer tracer(down_z(points));
    const auto all = tracer.trace("closest", tlas), even = tracer.trace("closest", tlas, 1);
    int wrong = 0;
    for (std::uint32_t i = 0; i < 10000; ++i) {
        wrong += !all[i].valid || all[i].instance != i * 3 || std::fabs(all[i].t - static_cast<float>(i % 7 + 1)) > 1e-4f;
        wrong += even[i].valid != (i % 2 == 0 ? 1u : 0u);
    }
    CHECK(wrong == 0);
}

TEST_CASE("trace_closest and trace_any agree with RayQuery") {
    const Buffer triangles = random_triangles(5000, 0.1f);
    const Accel blas = ok(device().create_blas({.triangles = {{.vertices = triangles, .vertex_count = 7500, .triangle_count = 2500, .opaque = false},
                                                              {.vertices = triangles, .vertex_offset = 7500 * 12, .vertex_count = 7500, .triangle_count = 2500}}}));
    const Accel tlas = ok(device().create_tlas({.max_instances = 2}));
    build(blas, tlas, std::array{rhi::TlasInstance{.blas = blas, .id = 11}, rhi::TlasInstance{.transform = at(0.5f, 0, 0, 0.5f), .blas = blas, .id = 12}});
    const Tracer tracer(random_rays(65536));

    const auto expected = tracer.trace("closest_query", tlas);
    const Comparison opaque = compare(tracer.trace("closest", tlas), expected);
    CHECK(opaque.hits > 30000);
    CHECK(opaque.hits < 65536);
    CHECK(opaque.different == 0);
    CHECK(opaque.ties < 10);
    std::size_t different = 0;
    const auto any = tracer.trace("any", tlas), any_query = tracer.trace("any_query", tlas);
    for (std::size_t i = 0; i < any.size(); ++i) different += (any[i].t != 0) != (expected[i].valid != 0) || (any_query[i].t != 0) != (expected[i].valid != 0);
    CHECK(different == 0);
}

TEST_CASE("an alpha test may call functions") {
    if (!device().has(rhi::Capability::intersection_functions)) return;
    const Buffer soup = random_triangles(5000, 0.1f);
    const Accel blas = ok(device().create_blas({.triangles = {{.vertices = soup, .vertex_count = 15000, .triangle_count = 5000, .opaque = false}}})), tlas = ok(device().create_tlas({.max_instances = 1}));
    build(blas, tlas, std::array{rhi::TlasInstance{.blas = blas, .id = 1}});
    const Tracer tracer(random_rays(8192), {{"NESTED", "1"}});
    const Comparison c = compare(tracer.trace("closest_alpha", tlas), tracer.trace("closest_alpha_query", tlas));
    MESSAGE(c.hits, " hits, ", c.different, " different");
    CHECK(c.hits > 1000);
    CHECK(c.different == 0);
}

TEST_CASE("alpha-tested traces agree with a RayQuery candidate loop") {
    if (!device().has(rhi::Capability::intersection_functions)) return;
    const Buffer triangles = random_triangles(5000, 0.1f);
    // Half of the triangles are opaque, so both paths through the traversal are used.
    const Accel blas = ok(device().create_blas({.triangles = {{.vertices = triangles, .vertex_count = 7500, .triangle_count = 2500, .opaque = false},
                                                              {.vertices = triangles, .vertex_offset = 7500 * 12, .vertex_count = 7500, .triangle_count = 2500}}}));
    const Accel tlas = ok(device().create_tlas({.max_instances = 1}));
    build(blas, tlas, std::array{rhi::TlasInstance{.blas = blas, .id = 1}});
    const Tracer tracer(random_rays(65536));
    const auto expected = tracer.trace("closest_alpha_query", tlas);
    const Comparison c = compare(tracer.trace("closest_alpha", tlas), expected);
    CHECK(c.hits > 20000);
    CHECK(c.different == 0);
    CHECK(c.ties < 10);
    CHECK(compare(tracer.trace("closest", tlas), expected).different > 1000);  // the alpha test does reject hits
    std::size_t different = 0;
    const auto any = tracer.trace("any_alpha", tlas), any_query = tracer.trace("any_alpha_query", tlas);
    for (std::size_t i = 0; i < any.size(); ++i) different += (any[i].t != 0) != (expected[i].valid != 0) || (any_query[i].t != 0) != (expected[i].valid != 0);
    CHECK(different == 0);
}

// Whoever multiplies what each surface lets through counts one that is told twice as two.
TEST_CASE("a ray is told of each triangle once") {
    constexpr std::uint32_t kRays = 4096;
    const rhi::ShaderProgram program = compile("candidates.slang");
    const Pipeline p = compute_pipeline(program, "computeMain");
    const Buffer rays = upload(random_rays(kRays), "rays");
    // Large ones across each other, small ones, and long thin ones, which a builder may put into several boxes.
    for (const auto& [name, count, size] : {std::tuple{"large", 500u, 1.0f}, std::tuple{"small", 20000u, 0.05f}, std::tuple{"long and thin", 2000u, 0.0f}}) {
        Buffer triangles = random_triangles(count, size);
        if (size == 0) {
            std::mt19937 random(5);
            std::uniform_real_distribution<float> at(-1, 1);
            std::vector<float> v;
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::array<float, 3> a{at(random), at(random), at(random)}, b{at(random), at(random), at(random)};
                for (const float c : a) v.push_back(c);
                for (const float c : b) v.push_back(c);
                for (const float c : b) v.push_back(c + 0.05f);
            }
            triangles = upload(v, "triangles");
        }
        const Accel blas = ok(device().create_blas({.triangles = {{.vertices = triangles, .vertex_count = count * 3, .triangle_count = count, .opaque = false}}, .label = "soup"}));
        const Accel tlas = ok(device().create_tlas({.max_instances = 1}));
        const std::vector<rhi::TlasInstance> instances{{.transform = at(0, 0, 0), .blas = blas}};
        build(blas, tlas, instances);
        const Buffer out = readback(kRays * 32);
        struct { rhi::Descriptor scene, rays, output; } params{ok(device().tlas_descriptor(tlas)), ok(device().buffer_descriptor(rays)), ok(device().buffer_descriptor(out))};
        run([&](rhi::CommandList& c) {
            c.bind_pipeline(p);
            c.bind_block(0, params);
            c.dispatch(kRays / 64);
        });
        std::uint64_t met = 0, again = 0, left_out = 0, elsewhere = 0;
        std::uint32_t apart = 0;
        for (const auto& r : mapped<std::array<std::uint32_t, 8>>(out)) met += r[0], again += r[1], left_out += r[2], elsewhere += r[4], apart = std::max(apart, r[5]);
        MESSAGE(std::string(name), ": ", met, " triangles met by ", kRays, " rays, told again ", again, " times, ", elsewhere, " of them at other barycentrics, at most ", apart, " others in between");
        CHECK(met > kRays);
        CHECK(left_out == 0);
        CHECK(again == 0);
    }
}

// Rule 5 of docs/architecture/rhi.md. What it forbids runs too, to see whether this system still has the fault; it never does under shader validation.
TEST_CASE("what its rays find reaches the whole group") {
    constexpr std::uint32_t kAcross = 16, kGroups = kAcross * kAcross, kThreads = 64;
    std::mt19937 random(7);
    std::vector<float> v;  // a floor of small squares, every other one missing
    for (int y = 0; y < 100; ++y)
        for (int x = 0; x < 100; ++x)
            if (random() % 2 == 0) {
                const float a = static_cast<float>(x) * 0.2f, b = static_cast<float>(y) * 0.2f, c = a + 0.2f, d = b + 0.2f;
                for (const float f : {a, b, 0.0f, c, b, 0.0f, c, d, 0.0f, a, b, 0.0f, c, d, 0.0f, a, d, 0.0f}) v.push_back(f);
            }
    const auto corners = static_cast<std::uint32_t>(v.size() / 3);
    const Buffer triangles = upload(v, "floor");
    const Accel blas = ok(device().create_blas({.triangles = {{.vertices = triangles, .vertex_count = corners, .triangle_count = corners / 3}}, .label = "floor"}));
    const Accel tlas = ok(device().create_tlas({.max_instances = 1}));
    build(blas, tlas, std::array{rhi::TlasInstance{.transform = at(0, 0, 0), .blas = blas}});
    const rhi::ShaderProgram program = compile("group_bits.slang");
    for (const std::string entry : {"by_slots", "by_ones", "by_buffer", "by_atomic"}) {
        CAPTURE(entry);
        const Pipeline p = compute_pipeline(program, entry);
        const Buffer own = readback(kGroups * kThreads * 4), result = readback(kGroups * 4);
        const struct { rhi::Descriptor scene, own, result; std::uint32_t across, pad = 0; } block{ok(device().tlas_descriptor(tlas)), ok(device().buffer_descriptor(own)), ok(device().buffer_descriptor(result)), kAcross};
        run([&](rhi::CommandList& c) {
            c.fill_buffer(result, 0, kGroups * 4, 0);
            c.barrier(Use::copy_write, Use::compute_read | Use::compute_write);
            c.bind_pipeline(p);
            c.bind_block(0, block);
            c.dispatch(kAcross, kAcross);
        });
        const auto bits = mapped<std::uint32_t>(own), found = mapped<std::uint32_t>(result);
        int wrong = 0, telling = 0;
        for (std::uint32_t g = 0; g < kGroups; ++g) {
            std::uint32_t all = 0;
            for (std::uint32_t t = 0; t < kThreads; ++t) all |= bits[g * kThreads + t];
            wrong += found[g] != all;
            telling += (bits[g * kThreads] | bits[g * kThreads + 32]) != all;  // the fault would show here, with 32 threads together
        }
        CHECK(telling > 100);
        if (entry == "by_slots" || entry == "by_ones") CHECK(wrong == 0);
        else MESSAGE(entry, ": wrong in ", wrong, " of ", kGroups, " groups", std::string(wrong == 0 ? ", so the fault of rule 5 does not show here" : ""));
    }
}

TEST_CASE("the generated any-hit trace stops at the first hit") {
    // ADR 0002: Slang's RayQuery drops this on Metal, which is why the helper exists.
    if (kD3D12) return skip("Metal");
    const std::string& code = compile("trace.slang").code;
    CHECK(code.contains("accept_any_intersection(true)"));
    CHECK(code.contains("aether_trace_any("));
}

TEST_CASE("wrong geometry descriptions are errors") {
    const Quad quad;
    auto desc = quad.desc(false);
    desc.triangles[0].triangle_count = 3;  // more indices than the buffer has
    CHECK(has_path(errors(device().create_blas(desc)), "triangles[0].indices"));
    desc = quad.desc(false);
    desc.triangles[0].vertex_count = 5;
    CHECK(has_path(errors(device().create_blas(desc)), "triangles[0].vertices"));
    CHECK(errors(device().create_blas({})).front().code == aether::ErrorCode::invalid_value);
    const Accel blas = ok(device().create_blas(quad.desc(false))), tlas = ok(device().create_tlas({.max_instances = 1}));
    CHECK(rejected([&](rhi::CommandList& c) { c.build_blas(tlas); }).front().message.contains("bottom-level"));
    CHECK(rejected([&](rhi::CommandList& c) { c.build_blas(blas); c.build_tlas(tlas, std::array{rhi::TlasInstance{.blas = blas, .id = 1u << 24}}); }).front().code == aether::ErrorCode::limit_exceeded);
}
