// A resource goes on to a second stage while the first one it was meant for had nothing to do: the last reader still has
// to wait for the writer. Metal's own barriers do not do that; those of D3D12 and Vulkan do.
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <thread>

#include "rays.h"

using namespace test;
namespace {

constexpr std::uint32_t kSize = 1024, kValue = 5;
struct Params { rhi::Descriptor data, source; std::uint32_t count = 0, iterations = 0, value = kValue, pad = 0; };
const rhi::TextureDesc kImage{.format = rhi::Format::r32_float, .width = kSize, .height = kSize, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::attachment, .label = "image"};

struct Kit {
    rhi::ShaderProgram program = compile("chain.slang");
    Pipeline write = compute_pipeline(program, "write");
    Pipeline fill = graphics("cover", "fill"), show = graphics("cover", "show"), miss = graphics("miss", "fill");
    Buffer other = gpu_buffer(256), empty = gpu_buffer(256);

    Pipeline graphics(std::string vertex, std::string fragment) const {
        return ok(device().create_graphics_pipeline(program, {.vertex = std::move(vertex), .fragment = std::move(fragment), .colors = {{kImage.format}}, .cull = rhi::CullMode::none, .label = "chain"}));
    }
};
const Kit& kit() {
    static const Kit k;
    return k;
}

void render(rhi::CommandList& c, const Texture& onto, const std::function<void()>& draws = {}) {
    c.begin_rendering({.colors = {{.texture = onto}}});
    if (draws) draws();
    c.end_rendering();
}
Texture cleared() {
    Texture t = texture(kImage);
    run([&](rhi::CommandList& c) {
        c.barrier(t, Use::none, Use::color_target);
        render(c, t);
    });
    return t;
}
void slow_draw(rhi::CommandList& c, const Texture& t) {
    render(c, t, [&] {
        c.bind_pipeline(kit().fill);
        c.bind_block(0, Params{.iterations = 300});
        c.draw({.vertex_count = 3});
    });
}
std::ptrdiff_t wrong(const Buffer& image) {
    return std::ranges::count_if(mapped<float>(image), [](float v) { return v != static_cast<float>(kValue); });
}

}  // namespace

TEST_CASE("drawn, meant for a compute pass that is switched off, then copied") {
    for (const bool same_list : {true, false}) {
        const Texture t = cleared();
        const Buffer out = readback(kSize * kSize * 4);
        const auto first = [&](rhi::CommandList& c) {
            const auto pass = c.pass("draw");
            slow_draw(c, t);
            c.barrier(t, Use::color_target, Use::compute_read);
        };
        const auto second = [&](rhi::CommandList& c) {
            {
                const auto pass = c.pass("other");
                c.fill_buffer(kit().other, 0, 256, 0);
            }
            c.barrier(t, Use::compute_read, Use::copy_read);
            c.copy_texture_to_buffer(t, 0, 0, out, 0);
        };
        if (!same_list) submit(first);
        run([&](rhi::CommandList& c) {
            if (same_list) first(c);
            second(c);
        });
        INFO("in the same list: ", same_list);
        CHECK(wrong(out) == 0);
    }
}

TEST_CASE("a chain over several stages without work") {
    const Texture t = cleared(), u = cleared();
    const Buffer out = readback(kSize * kSize * 4);
    run([&](rhi::CommandList& c) {
        slow_draw(c, t);
        c.barrier(t, Use::color_target, Use::compute_read);
        c.fill_buffer(kit().other, 0, 256, 0);
        c.barrier(t, Use::compute_read, Use::copy_read);
        render(c, u);
        c.barrier(t, Use::copy_read, Use::vertex_read);
        c.fill_buffer(kit().other, 0, 256, 0);
        c.barrier(t, Use::vertex_read, Use::copy_read);
        c.copy_texture_to_buffer(t, 0, 0, out, 0);
    });
    CHECK(wrong(out) == 0);
}

TEST_CASE("commands that turn out to be empty pass on what they waited for") {
    // The middle one runs in the stage that the buffer went to, but does nothing.
    struct Middle { std::string name; Use use; std::function<void(rhi::CommandList&, const Texture&)> record; };
    const Kit& k = kit();
    run([&](rhi::CommandList& c) { c.fill_buffer(k.empty, 0, 256, 0); });
    const std::vector<Middle> all{
        {"a fill, in another stage", Use::compute_read, [&](auto& c, auto&) { c.fill_buffer(k.other, 0, 256, 0); }},
        {"a rendering without draws", Use::fragment_read, [&](auto& c, auto& t) { render(c, t); }},
        {"a draw that covers nothing, for fragments", Use::fragment_read, [&](auto& c, auto& t) { render(c, t, [&] { c.bind_pipeline(k.miss); c.bind_block(0, Params{}); c.draw({.vertex_count = 3}); }); }},
        {"a draw that covers nothing, for vertices", Use::vertex_read, [&](auto& c, auto& t) { render(c, t, [&] { c.bind_pipeline(k.miss); c.bind_block(0, Params{}); c.draw({.vertex_count = 3}); }); }},
        {"an indirect draw of nothing", Use::vertex_read, [&](auto& c, auto& t) { render(c, t, [&] { c.bind_pipeline(k.fill); c.bind_block(0, Params{}); c.draw_indirect(k.empty, 0, 1); }); }},
        {"an indirect draw of nothing, for fragments", Use::fragment_read, [&](auto& c, auto& t) { render(c, t, [&] { c.bind_pipeline(k.fill); c.bind_block(0, Params{}); c.draw_indirect(k.empty, 0, 1); }); }},
        {"an indirect dispatch of nothing", Use::compute_read, [&](auto& c, auto&) { c.bind_pipeline(k.write); c.bind_block(0, Params{}); c.dispatch_indirect(k.empty, 0); }},
        {"a dispatch of something else", Use::compute_read, [&](auto& c, auto&) { c.bind_pipeline(k.write); c.bind_block(0, Params{.data = ok(device().buffer_descriptor(k.other)), .count = 64}); c.dispatch(1); }},
        {"a draw of something else", Use::fragment_read, [&](auto& c, auto& t) { render(c, t, [&] { c.bind_pipeline(k.fill); c.bind_block(0, Params{}); c.draw({.vertex_count = 3}); }); }},
    };
    for (const Middle& m : all) {
        const Texture t = cleared(), u = cleared();
        const Buffer out = readback(kSize * kSize * 4);
        run([&](rhi::CommandList& c) {
            {
                const auto pass = c.pass("draw");
                slow_draw(c, t);
                c.barrier(t, Use::color_target, m.use);
            }
            {
                const auto pass = c.pass("middle");
                m.record(c, u);
            }
            c.barrier(t, m.use, Use::copy_read);
            c.copy_texture_to_buffer(t, 0, 0, out, 0);
        });
        INFO(m.name);
        CHECK(wrong(out) == 0);
    }
}

TEST_CASE("lists may be dropped or rejected while others run") {
    // Metal once crashed here, because an allocator was used again before Metal had reported the end of its list.
    const auto seconds = std::getenv("AETHER_TEST_SECONDS") != nullptr ? std::atoi(std::getenv("AETHER_TEST_SECONDS")) : 2;
    // With GPU validation on, all later work of the process fails after 5,000 to 10,000 lists that were never submitted.
    const char* const validation = std::getenv("MTL_SHADER_VALIDATION");
    const long most = validation != nullptr && std::string_view(validation) != "0" ? 1000 : std::numeric_limits<long>::max();
    for (const std::size_t threads : {1u, 6u}) {
        rhi::Device d = ok(rhi::Device::create());
        const Buffer b = ok(d.create_buffer({.size = 65536}));
        std::atomic<bool> stop = false;
        std::atomic<long> lists = 0, failed = 0;
        const auto loop = [&] {
            for (int i = 0; !stop && lists < most; ++i) {
                auto c = d.begin_commands(), dropped = d.begin_commands();
                if (!c || !dropped) return void(++failed);
                c->fill_buffer(b, 0, 1024, 1);
                dropped->fill_buffer(b, 0, 1024, 1);
                if (i % 2 == 0) {
                    dropped->fill_buffer({}, 0, 4, 0);
                    if (d.submit(std::move(*dropped))) ++failed;
                }
                const auto s = d.submit(std::move(*c));
                if (!s) return void(++failed);
                ++lists;
                if (s->value > 3) while (!d.finished({s->queue, s->value - 3})) std::this_thread::yield();
            }
        };
        std::vector<std::thread> all;
        for (std::size_t i = 0; i < threads; ++i) all.emplace_back(loop);
        std::this_thread::sleep_for(std::chrono::seconds(seconds));
        stop = true;
        for (auto& t : all) t.join();
        CHECK(failed == 0);
        CHECK(lists > 100);
        // And the device goes away while the last ones run.
    }
}

namespace {

// A grid that a compute shader moves from depth 2 to depth 5, and everything built from it. Each step waits only because
// of the barrier before it. While the work before it runs, the old contents are complete, so without that barrier the
// rays find the old depth, or nothing.
struct Moving {
    static constexpr std::uint32_t kVertices = 64 * 64 * 6;
    static constexpr std::uint64_t kBytes = kVertices * 12;
    static constexpr float kOld = 2, kNew = 5;

    Moving() {
        for (const auto& [buffer, z] : {std::pair(vertices.get(), 2u), {old_vertices.get(), 2u}, {new_vertices.get(), 5u}})
            run([&](rhi::CommandList& c) { lift(c, buffer, z, 0); });
        run([&](rhi::CommandList& c) {
            c.build_blas(blas);
            c.barrier(Use::accel_write, Use::accel_read);
            c.build_tlas(tlas, instances());
        });
    }
    std::array<rhi::TlasInstance, 1> instances() const { return {rhi::TlasInstance{.blas = blas}}; }
    void lift(rhi::CommandList& c, rhi::BufferHandle to, std::uint32_t z, std::uint32_t iterations) const {
        c.bind_pipeline(lifting);
        c.bind_block(0, Params{.data = ok(device().buffer_descriptor(to)), .count = kVertices, .iterations = iterations, .value = z});
        c.dispatch((kVertices + 63) / 64);
    }
    void slow_lift(rhi::CommandList& c, rhi::BufferHandle to) const { lift(c, to, 5, 100000); }
    void trace(rhi::CommandList& c) const { tracer.dispatch(c, closest, false, tlas, hits); }
    std::ptrdiff_t wrong(float z) const { return std::ranges::count_if(mapped<Result>(hits), [z](const Result& r) { return std::abs(r.t - (z + 1)) > 0.001f; }); }

    static std::vector<Ray> rays() {
        std::vector<Ray> out;
        for (int i = 0; i < 4096; ++i) out.push_back({.origin = {(static_cast<float>(i % 64) + 0.3f) / 64, (static_cast<float>(i / 64) + 0.3f) / 64, -1}, .direction = {0, 0, 1}});
        return out;
    }
    Pipeline lifting = compute_pipeline(kit().program, "lift");
    Tracer tracer{rays()};
    Pipeline closest = tracer.pipeline("closest");
    Buffer vertices = gpu_buffer(kBytes), old_vertices = gpu_buffer(kBytes), new_vertices = gpu_buffer(kBytes), hits = readback(4096 * sizeof(Result));
    Accel blas = ok(device().create_blas({.triangles = {{.vertices = vertices, .vertex_count = kVertices, .triangle_count = kVertices / 3}}, .allow_refit = true}));
    Accel tlas = ok(device().create_tlas({.max_instances = 1, .allow_refit = true}));
};

}  // namespace

TEST_CASE("each barrier around an acceleration structure holds back what follows") {
    if (!device().has(rhi::Capability::ray_query)) return;
    struct Chain {
        std::string name;
        int barriers;
        float expected;
        std::function<void(const Moving&, rhi::CommandList&, const std::function<void(int, Use, Use)>&)> record;
    };
    const std::vector<Chain> all{
        {"moved by a shader, rebuilt, traced", 3, Moving::kNew, [](const Moving& m, rhi::CommandList& c, const auto& barrier) {
             m.slow_lift(c, m.vertices);
             barrier(0, Use::compute_write, Use::accel_input);
             c.build_blas(m.blas);
             barrier(1, Use::accel_write, Use::accel_read);
             c.build_tlas(m.tlas, m.instances());
             barrier(2, Use::accel_write, Use::accel_read);
             m.trace(c);
         }},
        {"moved by a shader, refitted, traced", 3, Moving::kNew, [](const Moving& m, rhi::CommandList& c, const auto& barrier) {
             m.slow_lift(c, m.vertices);
             barrier(0, Use::compute_write, Use::accel_input);
             c.refit_blas(m.blas);
             barrier(1, Use::accel_write, Use::accel_read);
             c.refit_tlas(m.tlas, m.instances());
             barrier(2, Use::accel_write, Use::accel_read);
             m.trace(c);
         }},
        {"moved by a copy, rebuilt, traced", 4, Moving::kNew, [](const Moving& m, rhi::CommandList& c, const auto& barrier) {
             m.slow_lift(c, m.new_vertices);
             barrier(3, Use::compute_write, Use::copy_read);
             c.copy_buffer(m.new_vertices, 0, m.vertices, 0, Moving::kBytes);
             barrier(0, Use::copy_write, Use::accel_input);
             c.build_blas(m.blas);
             barrier(1, Use::accel_write, Use::accel_read);
             c.build_tlas(m.tlas, m.instances());
             barrier(2, Use::accel_write, Use::accel_read);
             m.trace(c);
         }},
        {"traced late, then rebuilt", 1, Moving::kOld, [](const Moving& m, rhi::CommandList& c, const auto& barrier) {
             c.copy_buffer(m.new_vertices, 0, m.vertices, 0, Moving::kBytes);
             c.barrier(Use::copy_write, Use::accel_input);
             m.slow_lift(c, m.old_vertices);
             c.barrier(Use::compute_write, Use::compute_read);
             m.trace(c);
             barrier(0, Use::accel_read, Use::accel_write);
             c.build_blas(m.blas);
             c.barrier(Use::accel_write, Use::accel_read);
             c.build_tlas(m.tlas, m.instances());
         }},
        {"built late, then the geometry is overwritten", 1, Moving::kOld, [](const Moving& m, rhi::CommandList& c, const auto& barrier) {
             m.slow_lift(c, m.old_vertices);
             c.barrier(Use::compute_write, Use::accel_input | Use::accel_write);
             c.build_blas(m.blas);
             barrier(0, Use::accel_input, Use::copy_write);
             c.copy_buffer(m.new_vertices, 0, m.vertices, 0, Moving::kBytes);
             c.barrier(Use::accel_write | Use::copy_write, Use::accel_read);
             c.build_tlas(m.tlas, m.instances());
             c.barrier(Use::accel_write, Use::accel_read);
             m.trace(c);
         }},
    };
    // Leaving out the barrier between two builds may show the second an unfinished structure, so that is only done on demand.
    const bool risky = std::getenv("AETHER_TEST_MISSING_BARRIERS") != nullptr;
    for (const Chain& chain : all) {
        for (int without = -1; without < chain.barriers; ++without) {
            const bool between_builds = chain.barriers >= 3 && without == 1;
            if (between_builds && !risky) continue;
            // In one encoder, and with one for each step: the GPU overlaps different things then. The timer at the end of a
            // pass waits for structures that were built in it, so only the first form can miss a barrier after a build.
            std::array<std::ptrdiff_t, 2> wrong{};
            std::array<double, 2> ms{};
            for (const bool apart : {false, true}) {
                const Moving m;
                const auto s = submit([&](rhi::CommandList& c) {
                    if (apart) c.begin_pass("before");
                    chain.record(m, c, [&](int index, Use before, Use after) {
                        if (apart) c.end_pass();
                        if (index != without) c.barrier(before, after);
                        if (apart) c.begin_pass("after " + std::to_string(index));
                    });
                    if (apart) c.end_pass();
                });
                ok(device().wait(s));
                ms[apart] = ok(device().gpu_time(s));
                wrong[apart] = m.wrong(chain.expected);
            }
            if (without < 0) {
                CHECK_MESSAGE(wrong[0] == 0, chain.name);
                CHECK_MESSAGE(wrong[1] == 0, chain.name);
            } else {
                // This is what makes the checks above worth something. It is no error of the RHI if the GPU was in no hurry.
                WARN_MESSAGE(wrong[0] + wrong[1] > 0, chain.name, " still gives the right hits without barrier ", without);
            }
            MESSAGE(chain.name, without < 0 ? std::string() : ", without barrier " + std::to_string(without), ": ", wrong[0], " of 4096 hits wrong in one encoder, ", wrong[1], " in several; ", ms[0], " and ", ms[1], " ms");
        }
    }
}
