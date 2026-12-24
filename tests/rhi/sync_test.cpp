// Barriers, queues, indirect commands, timers and recording errors.
#include <format>
#include <map>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <numeric>
#include <thread>

#include "gpu.h"

using namespace test;
namespace {

constexpr std::uint32_t kCount = 65536;

struct Chain {
    struct Params { rhi::Descriptor from, to; std::uint32_t count = kCount, pad = 0; };
    Pipeline step = compute_pipeline("sync.slang", "step");
    std::array<Buffer, 2> data{gpu_buffer(kCount * 4, "chain a"), gpu_buffer(kCount * 4, "chain b")};
    Buffer out = readback(kCount * 4);

    void start(rhi::CommandList& c) const {
        c.fill_buffer(data[0], 0, kCount * 4, 0);
        c.barrier(Use::copy_write, Use::compute_read);
    }
    void dispatch(rhi::CommandList& c, std::size_t i) const {
        c.bind_pipeline(step);
        c.bind_block(0, Params{ok(device().buffer_descriptor(data[i % 2])), ok(device().buffer_descriptor(data[(i + 1) % 2]))});
        c.dispatch(kCount / 64);
    }
    void finish(rhi::CommandList& c, std::size_t steps) const {
        c.barrier(Use::compute_write, Use::copy_read);
        c.copy_buffer(data[steps % 2], 0, out, 0, kCount * 4);
    }
    std::ptrdiff_t wrong(std::uint32_t steps) const {
        return std::ranges::count_if(mapped<std::uint32_t>(out), [&](std::uint32_t v) { return v != steps; });
    }
};
constexpr Use kStep = Use::compute_write;

struct TextureParams { rhi::Descriptor source, target, sampler; std::uint64_t pad = 0; std::array<float, 4> value{}; };

bool mentions(const aether::Errors& errors, std::string_view text) {
    return std::ranges::any_of(errors, [&](const aether::Error& e) { return e.message.contains(text); });
}

}  // namespace

TEST_CASE("barriers order dependent dispatches within one encoder") {
    const Chain chain;
    run([&](rhi::CommandList& c) {
        chain.start(c);
        for (std::size_t i = 0; i < 32; ++i) {
            chain.dispatch(c, i);
            if (i < 31) c.barrier(kStep, Use::compute_read);
        }
        chain.finish(c, 32);
    });
    CHECK(chain.wrong(32) == 0);
}

TEST_CASE("control: the same chain without barriers races") {
    // Shows that the barrier tests can fail. Only a warning, as nothing guarantees that a race is visible. With AETHER_FULL_BARRIERS=1
    // there is none.
    const Chain chain;
    run([&](rhi::CommandList& c) {
        chain.start(c);
        for (std::size_t i = 0; i < 32; ++i) chain.dispatch(c, i);
        chain.finish(c, 32);
    });
    MESSAGE("without barriers: ", chain.wrong(32), " of ", kCount, " values wrong");
    if (std::getenv("AETHER_FULL_BARRIERS") != nullptr) CHECK(chain.wrong(32) == 0);
    else WARN(chain.wrong(32) > 0);
}

TEST_CASE("barriers order passes, submissions and queues") {
    const Chain chain;
    SUBCASE("passes, each with its own encoder") {
        run([&](rhi::CommandList& c) {
            chain.start(c);
            for (std::size_t i = 0; i < 32; ++i) {
                const auto pass = c.pass("step");
                chain.dispatch(c, i);
                c.barrier(kStep, Use::compute_read);
            }
            chain.finish(c, 32);
        });
    }
    SUBCASE("submissions to one queue, without waits") {
        submit([&](rhi::CommandList& c) { chain.start(c); });
        for (std::size_t i = 0; i < 32; ++i)
            submit([&](rhi::CommandList& c) {
                chain.dispatch(c, i);
                c.barrier(kStep, Use::compute_read);
            });
        run([&](rhi::CommandList& c) { chain.finish(c, 32); });
    }
    SUBCASE("submissions to one queue, with waits instead of barriers") {
        rhi::Submission last = submit([&](rhi::CommandList& c) { chain.start(c); });
        for (std::size_t i = 0; i < 32; ++i) {
            auto list = ok(device().begin_commands());
            chain.dispatch(list, i);
            last = ok(device().submit(std::move(list), std::array{last}));
        }
        run([&](rhi::CommandList& c) { chain.finish(c, 32); });
    }
    SUBCASE("alternating queues, with waits") {
        rhi::Submission last = submit([&](rhi::CommandList& c) { chain.start(c); });
        for (std::size_t i = 0; i < 32; ++i) {
            auto list = ok(device().begin_commands(i % 2 == 0 ? rhi::QueueType::compute : rhi::QueueType::graphics, "alternate"));
            chain.dispatch(list, i);
            last = ok(device().submit(std::move(list), std::array{last}));
        }
        auto list = ok(device().begin_commands());
        chain.finish(list, 32);
        ok(device().wait(ok(device().submit(std::move(list), std::array{last}))));
    }
    CHECK(chain.wrong(32) == 0);
}

TEST_CASE("copies, compute and updates of one buffer are ordered") {
    const Chain chain;
    run([&](rhi::CommandList& c) {
        chain.start(c);
        for (std::size_t i = 0; i < 16; ++i) {
            chain.dispatch(c, i * 2);
            c.barrier(kStep, Use::copy_read);  // then overwrite the source with the result
            c.copy_buffer(chain.data[1], 0, chain.data[0], 0, kCount * 4);
            c.barrier(Use::copy_write | Use::copy_read, Use::compute_read | Use::compute_write);
        }
        chain.finish(c, 0);
    });
    CHECK(chain.wrong(16) == 0);

    const Buffer out = readback(16);
    run([&](rhi::CommandList& c) {
        for (std::uint32_t i = 0; i < 4; ++i) {
            c.update_buffer(out, 0, std::as_bytes(std::span(&i, 1)));
            c.barrier(Use::copy_write, Use::copy_write);
        }
    });
    CHECK(mapped<std::uint32_t>(out)[0] == 3);
}

TEST_CASE("render targets, storage and sampled textures alternate") {
    const rhi::TextureDesc desc{.format = rhi::Format::rgba16_float, .width = 256, .height = 256,
                                .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage | rhi::TextureUsage::attachment, .label = "ping"};
    const std::array<Texture, 2> t{texture(desc), texture(desc)};
    const rhi::ShaderProgram program = compile("textures.slang");
    const Pipeline add = compute_pipeline(program, "add");
    const Pipeline draw = ok(device().create_graphics_pipeline(program, {.vertex = "whole_target", .fragment = "copy_plus", .colors = {{desc.format}}, .label = "copy_plus"}));
    const auto sampled = [&](std::size_t i) { return ok(device().texture_descriptor(t[i])); };
    const auto storage = [&](std::size_t i) { return ok(device().storage_descriptor(t[i])); };
    const auto smp = ok(device().create_sampler({}));
    const auto smp_descriptor = ok(device().sampler_descriptor(smp));
    run([&](rhi::CommandList& c) {
        c.barrier(t[0], Use::none, Use::color_target);
        c.begin_rendering({.colors = {{.texture = t[0], .clear = {1, 2, 3, 4}}}});
        c.end_rendering();
        for (int i = 0; i < 16; ++i) {
            c.barrier(t[0], Use::color_target, Use::compute_read);
            c.barrier(t[1], i == 0 ? Use::none : Use::fragment_read, Use::compute_write);
            c.bind_pipeline(add);
            c.bind_block(0, TextureParams{.source = sampled(0), .target = storage(1), .sampler = smp_descriptor, .value = {1, 1, 1, 1}});
            c.dispatch(32, 32);
            c.barrier(t[1], Use::compute_write, Use::fragment_read);
            c.barrier(t[0], Use::compute_read, Use::color_target);
            c.begin_rendering({.colors = {{.texture = t[0], .load = rhi::LoadOp::discard}}});
            c.bind_pipeline(draw);
            c.bind_block(0, TextureParams{.source = sampled(1), .target = storage(1), .sampler = smp_descriptor, .value = {1, 1, 1, 1}});
            c.draw({.vertex_count = 3});
            c.end_rendering();
        }
    });
    int wrong = 0;
    const auto pixels = read_texture_as<_Float16>(t[0], desc, Use::color_target);
    for (std::size_t i = 0; i < pixels.size(); ++i) wrong += static_cast<float>(pixels[i]) != static_cast<float>(i % 4 + 1 + 32);
    CHECK(wrong == 0);
}

TEST_CASE("a mip chain is built with a barrier per mip") {
    const rhi::TextureDesc desc{.format = rhi::Format::rgba32_float, .width = 256, .height = 256, .mips = 9,
                                .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage, .label = "mips"};
    const Texture t = texture(desc);
    const Pipeline p = compute_pipeline("textures.slang", "downsample");
    const auto smp = ok(device().create_sampler({}));
    std::vector<float> base(256 * 256 * 4);
    for (std::size_t i = 0; i < base.size(); ++i) base[i] = static_cast<float>(i / 4 % 256 + i % 4 * 1000);
    run([&](rhi::CommandList& c) {
        c.barrier(t, Use::none, Use::copy_write, 0, 1);
        c.upload_texture(t, 0, 0, std::as_bytes(std::span(base)));
        c.barrier(t, Use::copy_write, Use::compute_read, 0, 1);
        c.bind_pipeline(p);
        for (std::uint32_t mip = 1; mip < 9; ++mip) {
            c.barrier(t, Use::none, Use::compute_write, mip, 1);
            c.bind_block(0, TextureParams{.source = ok(device().texture_descriptor(t, mip - 1, 1)), .target = ok(device().storage_descriptor(t, mip)), .sampler = ok(device().sampler_descriptor(smp))});
            const std::uint32_t groups = std::max(1u, (256u >> mip) / 8);
            c.dispatch(groups, groups);
            c.barrier(t, Use::compute_write, Use::compute_read, mip, 1);
        }
    });
    const auto last = read_texture_as<float>(t, desc, Use::compute_read, 8);
    REQUIRE(last.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) CHECK(last[i] == doctest::Approx(127.5 + 1000.0 * static_cast<double>(i)));
}

TEST_CASE("indirect dispatch and draws use arguments the GPU wrote") {
    const rhi::ShaderProgram program = compile("indirect.slang");
    const Pipeline write = compute_pipeline(program, "write_args"), count = compute_pipeline(program, "count");
    const rhi::GraphicsPipelineDesc draw_desc{.vertex = "half_quad", .fragment = "white", .colors = {{rhi::Format::rgba8_unorm, rhi::BlendMode::additive}}, .cull = rhi::CullMode::none, .label = "half"};
    const Pipeline draw = ok(device().create_graphics_pipeline(program, draw_desc));
    const Buffer dispatch_args = gpu_buffer(64), draw_args = gpu_buffer(256), counter = readback(16);
    const Buffer indices = upload(std::vector<std::uint16_t>{0, 1, 2, 3, 4, 5});
    struct { rhi::Descriptor dispatch, draw, counter; std::uint32_t groups = 77, pad = 0; } params{
        ok(device().buffer_descriptor(dispatch_args, 16)), ok(device().buffer_descriptor(draw_args)), ok(device().buffer_descriptor(counter))};
    const rhi::TextureDesc desc{.format = rhi::Format::rgba8_unorm, .width = 32, .height = 32, .usage = rhi::TextureUsage::attachment, .label = "target"};
    for (const bool indexed : {false, true}) {
        const Texture target = texture(desc);
        run([&](rhi::CommandList& c) {
            c.fill_buffer(counter, 0, 16, 0);
            c.barrier(Use::copy_write, Use::compute_write);
            c.bind_pipeline(write);
            c.bind_block(0, params);
            c.dispatch(1);
            c.barrier(Use::compute_write, Use::indirect_args);
            c.bind_pipeline(count);
            c.bind_block(0, params);
            c.dispatch_indirect(dispatch_args, 16);
            c.barrier(target, Use::none, Use::color_target);
            c.begin_rendering({.colors = {{.texture = target}}});
            c.bind_pipeline(draw);
            c.bind_block(0, params);
            if (indexed) {
                c.set_index_buffer(indices, 0, rhi::IndexType::u16);
                c.draw_indexed_indirect(draw_args, 32, 2);
            } else {
                c.draw_indirect(draw_args, 0, 2);
            }
            c.end_rendering();
        });
        CHECK(mapped<std::uint32_t>(counter)[0] == 77);
        const auto pixels = read_texture_as<std::uint8_t>(target, desc, Use::color_target);
        CHECK(std::ranges::all_of(pixels, [](std::uint8_t v) { return v == 255; }));
    }
}

TEST_CASE("GPU timers follow the work of each named pass") {
    const Pipeline busy = compute_pipeline("busy.slang", "busy");
    const Buffer out = gpu_buffer(65536 * 4);
    const rhi::TextureDesc desc{.format = rhi::Format::rgba8_unorm, .width = 64, .height = 64, .usage = rhi::TextureUsage::attachment, .label = "target"};
    const Texture target = texture(desc);
    const auto work = [&](rhi::CommandList& c, std::uint32_t iterations) {
        c.bind_pipeline(busy);
        c.bind_block(0, BusyParams{.iterations = iterations, .result = address(out)});
        c.dispatch(1024);
        c.barrier(Use::compute_write, Use::compute_write);
    };
    std::vector<rhi::PassTiming> t;
    const auto ratio = [&](std::size_t pass) { return t[pass].duration_ms / t[1].duration_ms; };
    const auto fits = [&] { return ratio(2) == doctest::Approx(2).epsilon(0.35) && ratio(3) == doctest::Approx(4).epsilon(0.35); };
    // The first runs raise the GPU clock, and another process may use the GPU in between.
    for (int attempt = 0; attempt < 3 || (attempt < 10 && !fits()); ++attempt) {
        submit([&](rhi::CommandList& c) { work(c, 6000); });
        const rhi::Submission s = submit([&](rhi::CommandList& c) {
            const auto frame = c.pass("frame");
            for (const std::uint32_t scale : {1u, 2u, 4u}) {
                const auto pass = c.pass("work " + std::to_string(scale));
                work(c, 1500 * scale);
            }
            { const auto empty = c.pass("empty"); }
            const auto render = c.pass("render");
            c.barrier(target, Use::none, Use::color_target);
            c.begin_rendering({.colors = {{.texture = target}}});
            c.end_rendering();
        });
        ok(device().wait(s));
        t = ok(device().timings(s));
    }
    REQUIRE(t.size() == 6);
    const std::array<std::string, 6> names{"frame", "work 1", "work 2", "work 4", "empty", "render"};
    for (std::size_t i = 0; i < 6; ++i) {
        CHECK(t[i].name == names[i]);
        CHECK(t[i].depth == (i == 0 ? 0 : 1));
        CHECK(t[i].measured == (names[i] != "empty"));
        MESSAGE(t[i].name, ": start ", t[i].start_ms, " ms, ", t[i].duration_ms, " ms");
    }
    // Wide limits: this runs under validation and beside other processes.
    CHECK(t[1].duration_ms > 0.01);
    CHECK(ratio(2) == doctest::Approx(2).epsilon(0.35));
    CHECK(ratio(3) == doctest::Approx(4).epsilon(0.35));
    CHECK(t[4].duration_ms < t[1].duration_ms);
    CHECK(t[0].duration_ms >= t[1].duration_ms + t[2].duration_ms + t[3].duration_ms - 0.001);
    for (std::size_t i = 2; i < 6; ++i) CHECK(t[i].start_ms >= t[i - 1].start_ms + t[i - 1].duration_ms - 0.001);
}

TEST_CASE("GPU timers include the fragment work of a render pass") {
    const Pipeline p = ok(device().create_graphics_pipeline(compile("slow_fill.slang"),
        {.vertex = "triangle_over_all", .fragment = "slow", .colors = {{rhi::Format::rgba16_float}}, .cull = rhi::CullMode::none, .label = "slow"}));
    const Texture target = texture({.format = rhi::Format::rgba16_float, .width = 1024, .height = 1024, .usage = rhi::TextureUsage::attachment, .label = "target"});
    const Buffer out = gpu_buffer(256);
    run([&](rhi::CommandList& c) { c.barrier(target, Use::none, Use::color_target); });
    std::vector<rhi::PassTiming> t;
    double half = 0, end = 0;
    const auto fits = [&] { return half / end > 0.23 && half / end < 0.43 && t[1].duration_ms / end > 0.57; };
    for (int attempt = 0; attempt < 8 && (t.empty() || !fits()); ++attempt) {  // another process may use the GPU in between
        const rhi::Submission s = submit([&](rhi::CommandList& c) {
            for (const std::uint32_t iterations : {200u, 400u}) {
                const auto pass = c.pass("render");
                c.begin_rendering({.colors = {{.texture = target}}});
                c.bind_pipeline(p);
                c.bind_block(0, std::array{iterations, 0u});
                c.draw({.vertex_count = 3});
                c.end_rendering();
                c.barrier(Use::color_target, Use::color_target | Use::copy_write);
            }
            const auto next = c.pass("next");
            c.fill_buffer(out, 0, 4, 0);
        });
        ok(device().wait(s));
        t = ok(device().timings(s));
        half = t[0].duration_ms;
        end = t[2].start_ms + t[2].duration_ms;
    }
    MESSAGE("200 iterations: ", half, " ms, 400: ", t[1].duration_ms, " ms, the next pass ends at ", end, " ms");
    CHECK(fits());

    // The vertices of a render pass may run while earlier passes and lists still do. Their time must not count twice.
    const Pipeline busy = compute_pipeline("busy.slang", "busy");
    const Buffer sink = gpu_buffer(65536 * 4);
    const auto frame = [&] {
        return submit([&](rhi::CommandList& c) {
            {
                const auto pass = c.pass("compute");
                c.bind_pipeline(busy);
                c.bind_block(0, BusyParams{.iterations = 4000, .result = address(sink)});
                c.dispatch(1024);
                c.barrier(Use::compute_write, Use::color_target);
            }
            const auto pass = c.pass("render");
            c.begin_rendering({.colors = {{.texture = target}}});
            c.bind_pipeline(p);
            c.bind_block(0, std::array{5u, 0u});
            c.draw({.vertex_count = 3});
            c.end_rendering();
            c.barrier(Use::color_target, Use::color_target | Use::compute_write);
        });
    };
    std::vector<rhi::Submission> frames;
    for (int i = 0; i < 12; ++i) {
        frames.push_back(frame());
        if (frames.size() >= 3) ok(device().wait(frames[frames.size() - 3]));
    }
    ok(device().wait(frames.back()));
    double worst = 0;
    for (std::size_t i = 4; i < frames.size(); ++i) {
        const auto f = ok(device().timings(frames[i]));
        worst = std::max(worst, (f[0].duration_ms + f[1].duration_ms) / (f[1].start_ms + f[1].duration_ms));
    }
    MESSAGE("passes add up to at most ", worst * 100, "% of their frame");
    CHECK(worst < 1.02);
}

TEST_CASE("no pass reads shorter than it was by the clock") {
    // Timestamps before the work were taken late in some lists, up to when the work was nearly over.
    const Pipeline busy = compute_pipeline("busy.slang", "busy");
    const Buffer sink = gpu_buffer(65536 * 4);
    const auto work = [&](rhi::CommandList& c, std::uint32_t iterations) {
        c.bind_pipeline(busy);
        c.bind_block(0, BusyParams{.iterations = iterations, .result = address(sink)});
        c.dispatch(1024);
        c.barrier(Use::compute_write, Use::compute_write);
    };
    constexpr std::uint32_t kMemory = 32u << 20;
    const Buffer from = gpu_buffer(kMemory), to = gpu_buffer(kMemory);
    const rhi::TextureDesc image{.format = rhi::Format::rgba16_float, .width = 2048, .height = 2048, .usage = rhi::TextureUsage::sampled};
    const Texture source = texture(image), target = texture(image);
    run([&](rhi::CommandList& c) {
        c.barrier(source, Use::none, Use::copy_read);
        c.barrier(target, Use::none, Use::copy_write);
    });
    // Copies and fills run in a stage of their own, for which a timestamp does not wait by itself.
    const auto fill = [&](rhi::CommandList& c) {
        for (int i = 0; i < 6; ++i) {
            c.fill_buffer(to, 0, kMemory, 0);
            c.barrier(Use::copy_write, Use::copy_write);
        }
    };
    const auto copy = [&](rhi::CommandList& c) {
        for (int i = 0; i < 6; ++i) {
            c.copy_buffer(from, 0, to, 0, kMemory);
            c.barrier(Use::copy_write, Use::copy_write);
        }
    };
    const auto copy_image = [&](rhi::CommandList& c) {
        for (int i = 0; i < 24; ++i) {
            c.copy_texture(source, target);
            c.barrier(target, Use::copy_write, Use::copy_write);
        }
    };
    struct Shape {
        std::string name;
        std::size_t pass;     // the one that is judged
        std::string work;     // what it does, which is timed alone as well
        std::function<void(rhi::CommandList&)> record;
    };
    constexpr std::uint32_t kLong = 6000;
    const std::vector<Shape> shapes{
        {"compute", 0, "compute", [&](auto& c) { const auto p = c.pass("p"); work(c, kLong); }},
        {"nested", 1, "compute", [&](auto& c) { const auto o = c.pass("outer"); const auto p = c.pass("p"); work(c, kLong); }},
        {"after a pass", 1, "compute", [&](auto& c) { { const auto o = c.pass("first"); work(c, kLong); } const auto p = c.pass("p"); work(c, kLong); }},
        {"after work without a name", 0, "compute", [&](auto& c) { work(c, kLong); const auto p = c.pass("p"); work(c, kLong); }},
        {"before work without a name", 0, "compute", [&](auto& c) { { const auto p = c.pass("p"); work(c, kLong); } work(c, kLong); }},
        {"after a pass and work without a name", 1, "compute", [&](auto& c) { { const auto o = c.pass("first"); work(c, kLong); } work(c, kLong); const auto p = c.pass("p"); work(c, kLong); }},
        {"fill", 0, "fill", [&](auto& c) { const auto p = c.pass("p"); fill(c); }},
        {"copy", 0, "copy", [&](auto& c) { const auto p = c.pass("p"); copy(c); }},
        {"copy of a texture", 0, "copy of a texture", [&](auto& c) { const auto p = c.pass("p"); copy_image(c); }},
        {"a fill after a fill", 1, "fill", [&](auto& c) { { const auto o = c.pass("first"); fill(c); } const auto p = c.pass("p"); fill(c); }},
        {"a fill after a fill without a name", 0, "fill", [&](auto& c) { fill(c); const auto p = c.pass("p"); fill(c); }},
    };
    // Other programs on the GPU can make any of these times longer, but none shorter. So the fastest ones are compared, and
    // no pass may take less than the fastest list that has only its work. The shapes take turns, to meet the same load.
    struct Reading { std::string name, work; std::size_t in_flight; std::vector<rhi::Submission> lists; std::vector<double> passes, wall; int unmeasured = 0; };
    std::map<std::size_t, std::map<std::string, double>> alone;  // by the number of lists in flight
    std::vector<Reading> readings;
    for (const std::size_t in_flight : {1u, 3u}) {
        const std::size_t first = readings.size();
        for (const Shape& shape : shapes) readings.emplace_back(std::format("{}, {} in flight", shape.name, in_flight), shape.work, in_flight);
        std::vector<rhi::Submission> all;
        auto start = std::chrono::steady_clock::now();
        double sum = 0;
        for (int round = 0; round < 55; ++round) {
            if (round == 1) {  // the first raises the GPU's clock
                ok(device().wait(all.back()));
                start = std::chrono::steady_clock::now();
            }
            ok(device().wait(submit([&](rhi::CommandList& c) { work(c, kLong); })));  // raises the clock again, which fell in between
            for (std::size_t i = 0; i < shapes.size(); ++i) {
                Reading& r = readings[first + i];
                const auto begin = std::chrono::steady_clock::now();
                all.push_back(submit([&](rhi::CommandList& c) {
                    c.barrier(Use::compute_write | Use::copy_write, Use::compute_write | Use::copy_write);  // no overlap with the list before
                    shapes[i].record(c);
                }));
                if (all.size() >= in_flight) ok(device().wait(all[all.size() - in_flight]));
                r.wall.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
                r.lists.push_back(all.back());
            }
            ok(device().wait(all.back()));  // only the last 64 are kept
            for (std::size_t i = 0; i < shapes.size() && round > 0; ++i) {
                Reading& r = readings[first + i];
                const double list = ok(device().gpu_time(r.lists.back()));
                const rhi::PassTiming pass = ok(device().timings(r.lists.back()))[shapes[i].pass];
                sum += list;
                if (shapes[i].name == shapes[i].work) {
                    double& least = alone[in_flight].try_emplace(shapes[i].work, list).first->second;
                    least = std::min(least, list);
                }
                if (!pass.measured) { ++r.unmeasured; continue; }
                r.passes.push_back(pass.duration_ms);
                CHECK(pass.start_ms + pass.duration_ms <= list + 0.01);
            }
        }
        const double whole = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        CHECK(sum <= whole);
        if (in_flight == 1)
            for (std::size_t i = 0; i < shapes.size(); ++i)
                if (shapes[i].name == shapes[i].work) CHECK(alone.at(1).at(shapes[i].work) > std::ranges::min(readings[first + i].wall) * 0.6);
    }
    for (const Reading& r : readings) {
        const double now = alone.at(r.in_flight).at(r.work), least = std::min(alone.at(1).at(r.work), alone.at(3).at(r.work));
        INFO(r.name);
        REQUIRE(!r.passes.empty());
        MESSAGE(r.name, ": the pass took ", std::ranges::min(r.passes), " to ", std::ranges::max(r.passes), " ms, its work alone ", now, " ms; ", r.unmeasured, " unmeasured");
        // Compute work that is all of a list takes up to 16% longer than with more work behind it, by Metal's times as well.
        CHECK(std::ranges::count_if(r.passes, [&](double ms) { return ms < least * 0.75; }) == 0);
        CHECK(std::ranges::min(r.passes) < now * 1.5);  // twice as long, if it counted the work next to it
        CHECK(r.unmeasured == 0);
    }
}

TEST_CASE("the time of a list leaves out a GPU at rest before it") {
    const Pipeline busy = compute_pipeline("busy.slang", "busy");
    const Buffer sink = gpu_buffer(65536 * 4);
    std::vector<double> lists, passes, wall;
    for (int i = 0; i < 20; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const auto begin = std::chrono::steady_clock::now();
        const rhi::Submission s = submit([&](rhi::CommandList& c) {
            const auto pass = c.pass("p");
            c.bind_pipeline(busy);
            c.bind_block(0, BusyParams{.iterations = 1000, .result = address(sink)});
            c.dispatch(1024);
        });
        ok(device().wait(s));
        wall.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
        lists.push_back(ok(device().gpu_time(s)));
        passes.push_back(ok(device().timings(s))[0].duration_ms);
        CHECK(lists.back() <= wall.back() + 0.1);
        CHECK(passes.back() <= lists.back() + 0.001);
    }
    MESSAGE("after 20 ms of rest: pass ", median(passes), " ms, list ", median(lists), " ms, wall ", median(wall), " ms");
}

TEST_CASE("the time of a pass leaves out waiting for the other queue") {
    if (!device().has(rhi::Capability::compute_queue)) return;
    const Pipeline busy = compute_pipeline("busy.slang", "busy");
    const Buffer sink = gpu_buffer(65536 * 4);
    const auto work = [&](rhi::CommandList& c, std::uint32_t iterations) {
        const auto pass = c.pass("p");
        c.bind_pipeline(busy);
        c.bind_block(0, BusyParams{.iterations = iterations, .result = address(sink)});
        c.dispatch(1024);
    };
    std::vector<double> alone, waiting;
    for (int i = 0; i < 20; ++i) {
        const rhi::Submission s = submit([&](rhi::CommandList& c) { work(c, 1000); });
        ok(device().wait(s));
        alone.push_back(ok(device().timings(s))[0].duration_ms);
        const rhi::Submission other = submit([&](rhi::CommandList& c) { work(c, 10000); }, rhi::QueueType::compute);
        auto list = ok(device().begin_commands());
        work(list, 1000);
        const rhi::Submission after = ok(device().submit(std::move(list), std::array{other}));
        ok(device().wait(after));
        waiting.push_back(ok(device().timings(after))[0].duration_ms);
    }
    MESSAGE("alone ", median(alone), " ms, after ten times as much on the compute queue ", median(waiting), " ms");
    CHECK(median(waiting) < median(alone) * 3);
}

TEST_CASE("many command lists in flight, more than the driver has timestamp heaps") {
    const Pipeline busy = compute_pipeline("busy.slang", "busy");
    const Buffer out = gpu_buffer(65536 * 4);
    std::vector<rhi::Submission> all;
    for (int i = 0; i < 100; ++i)
        all.push_back(submit([&](rhi::CommandList& c) {
            const auto pass = c.pass("work");
            c.bind_pipeline(busy);
            c.bind_block(0, BusyParams{.iterations = 200, .result = address(out)});
            c.dispatch(1024);
            c.barrier(Use::compute_write, Use::compute_write);
        }));
    ok(device().wait_idle());
    int measured = 0;
    for (const rhi::Submission s : std::span(all).last(60)) {
        const auto t = ok(device().timings(s));
        REQUIRE(t.size() == 1);
        measured += t[0].measured;
        if (t[0].measured) CHECK(t[0].duration_ms > 0);
    }
    MESSAGE(measured, " of 60 lists were timed");  // the rest found no free timestamps
    const rhi::Submission after = submit([&](rhi::CommandList& c) { const auto pass = c.pass("fill"); c.fill_buffer(out, 0, 65536, 0); });
    ok(device().wait(after));
    CHECK(ok(device().timings(after))[0].measured);
}

TEST_CASE("a texture in several read uses may be used as one of them") {
    const rhi::TextureDesc desc{.format = rhi::Format::r32_float, .width = 16, .height = 16, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::attachment, .label = "read"};
    const Texture t = texture(desc), other = texture(desc), third = texture(desc);
    constexpr Use both = Use::compute_read | Use::copy_read;
    run([&](rhi::CommandList& c) {
        c.barrier(t, Use::none, both);
        for (const rhi::TextureHandle to : {other.get(), third.get()}) c.barrier(to, Use::none, Use::copy_write);
    });
    run([&](rhi::CommandList& c) { c.copy_texture(t, other); });  // knows only of copy_read
    run([&](rhi::CommandList& c) {
        c.copy_texture(t, third);
        c.barrier(t, both, Use::color_target);
        c.barrier(t, Use::color_target, both);
    });
    CHECK(mentions(rejected([&](rhi::CommandList& c) {
        c.copy_texture(t, other);
        c.barrier(t, Use::copy_read, Use::color_target);  // leaves out compute_read
    }), "compute_read|copy_read, but copy_read was expected"));
    CHECK(mentions(rejected([&](rhi::CommandList& c) {
        c.copy_texture(t, other);
        c.barrier(t, Use::compute_read, Use::color_target);
    }), "copy_read, but compute_read was expected"));
}

TEST_CASE("a barrier reaches past commands of other stages") {
    // The dispatch writes late, the fill between it and the copy neither waits nor is waited for.
    const Pipeline busy = compute_pipeline("busy.slang", "busy");
    const Buffer data = gpu_buffer(65536 * 4), unrelated = gpu_buffer(256), out = readback(65536 * 4);
    const rhi::TextureDesc desc{.format = rhi::Format::r8_unorm, .width = 8, .height = 8, .usage = rhi::TextureUsage::attachment, .label = "unrelated"};
    const Texture target = texture(desc);
    run([&](rhi::CommandList& c) {
        c.fill_buffer(data, 0, 65536 * 4, 0);
        c.barrier(target, Use::none, Use::color_target);
        c.barrier(Use::copy_write, Use::compute_write);
        {
            const auto pass = c.pass("write");
            c.bind_pipeline(busy);
            c.bind_block(0, BusyParams{.iterations = 3000, .result = address(data)});
            c.dispatch(1024);
        }
        c.barrier(Use::compute_write, Use::copy_read);
        c.begin_rendering({.colors = {{.texture = target}}});  // takes the barrier, but has neither stage
        c.end_rendering();
        const auto pass = c.pass("read");
        c.copy_buffer(data, 0, out, 0, 65536 * 4);
    });
    CHECK(std::ranges::count(mapped<float>(out), 0.0f) == 0);
}

// D3D12 refuses a whole list for one barrier whose stages and accesses do not go together.
TEST_CASE("every use may follow every other, also past commands of other stages") {
    const std::vector<Use> compute{Use::none, Use::indirect_args, Use::compute_read, Use::copy_read, Use::accel_input, Use::accel_read, Use::compute_write, Use::copy_write, Use::accel_write};
    std::vector<Use> graphics = compute;
    graphics.insert(graphics.end(), {Use::vertex_input, Use::vertex_read, Use::fragment_read, Use::fragment_write, Use::color_target, Use::depth_target, Use::depth_read});
    const Buffer from = upload(std::vector<std::uint32_t>(4)), to = gpu_buffer(16);
    const auto taken = [&](rhi::QueueType queue, const std::string& what, const std::function<void(rhi::CommandList&)>& record) {
        auto list = ok(device().begin_commands(queue, "uses"));
        record(list);
        const auto done = device().submit(std::move(list));
        CHECK_MESSAGE(done.has_value(), what, ": ", done ? "" : done.error().front().message);
        if (done) ok(device().wait(*done));
    };
    for (const rhi::QueueType queue : {rhi::QueueType::graphics, rhi::QueueType::compute}) {
        const std::vector<Use>& uses = queue == rhi::QueueType::graphics ? graphics : compute;
        for (const Use first : uses)
            for (const Use second : uses)
                taken(queue, rhi::to_string(first) + " to " + rhi::to_string(second), [&](rhi::CommandList& c) {
                    for (const Use third : uses) {
                        c.barrier(first, second);
                        c.copy_buffer(from, 0, to, 0, 16);  // a barrier is made for the command after it
                        c.barrier(second, third);
                        c.copy_buffer(from, 0, to, 0, 16);
                    }
                });
    }
    constexpr auto usage = rhi::TextureUsage::sampled | rhi::TextureUsage::attachment;
    const Texture color = texture({.format = rhi::Format::rgba16_float, .width = 16, .height = 16, .usage = usage | rhi::TextureUsage::storage, .label = "color"});
    const Texture depth = texture({.format = rhi::Format::d32_float, .width = 16, .height = 16, .usage = usage, .label = "depth"});
    const std::vector<Use> reads{Use::vertex_read, Use::fragment_read, Use::compute_read, Use::copy_read, Use::fragment_read | Use::compute_read};
    std::vector<Use> of_color = reads, of_depth = reads;
    of_color.insert(of_color.end(), {Use::compute_write, Use::fragment_write, Use::color_target, Use::copy_write});
    of_depth.insert(of_depth.end(), {Use::depth_target, Use::depth_read, Use::depth_read | Use::fragment_read});
    for (const auto& [t, uses] : {std::pair{&color, &of_color}, std::pair{&depth, &of_depth}})
        for (const Use first : *uses)
            for (const Use second : *uses)
                taken(rhi::QueueType::graphics, "texture from " + rhi::to_string(first) + " to " + rhi::to_string(second), [&](rhi::CommandList& c) {
                    c.barrier(*t, Use::none, first);
                    for (const Use third : graphics) {
                        c.copy_buffer(from, 0, to, 0, 16);
                        c.barrier(*t, first, second);
                        c.copy_buffer(from, 0, to, 0, 16);
                        c.barrier(second, third);  // passes on what the texture's barrier waited for
                        c.copy_buffer(from, 0, to, 0, 16);
                        c.barrier(*t, second, first);
                    }
                });
}

TEST_CASE("a wait that is too short is a timeout that may be retried") {
    rhi::Device d = ok(rhi::Device::create());
    const Pipeline busy = ok(d.create_compute_pipeline(compile("busy.slang"), {.entry = "busy"}));
    const Buffer sink = ok(d.create_buffer({.size = 65536 * 4}));
    auto c = ok(d.begin_commands());
    c.bind_pipeline(busy);
    c.bind_block(0, BusyParams{.iterations = 60000, .result = ok(d.buffer_descriptor(sink)).value});
    c.dispatch(1024);
    const rhi::Submission slow = ok(d.submit(std::move(c)));
    const auto e = errors(d.wait(slow, std::chrono::milliseconds(0)));
    CHECK(e.front().code == aether::ErrorCode::timeout);
    CHECK(e.front().retryable);
    ok(d.wait(slow));
}

TEST_CASE("recording errors are reported on submit, and nothing runs") {
    const Pipeline step = compute_pipeline("sync.slang", "step");
    const Buffer out = readback(256);
    const Texture t = texture({.format = rhi::Format::rgba8_unorm, .width = 16, .height = 16, .mips = 2, .usage = rhi::TextureUsage::attachment, .label = "tex"});
    const std::uint32_t seven = 7;

    const auto e = rejected([&](rhi::CommandList& c) {
        c.update_buffer(out, 0, std::as_bytes(std::span(&seven, 1)));
        const auto outer = c.pass("outer");
        const auto inner = c.pass("inner");
        c.dispatch(1);  // no pipeline
        c.bind_pipeline(step);
        c.dispatch(1);                                     // slot 0 is empty
        c.bind_block(0, seven);                            // wrong size
        c.bind_buffer(1, out);                             // no such slot
        c.copy_buffer(out, 0, out, 128, 256);              // too long
        c.draw({.vertex_count = 3});                       // not in a rendering
        c.dispatch(1);
    });
    CHECK(mentions(e, "no compute pipeline is bound"));
    CHECK(mentions(e, "'chain') of pipeline 'sync.step' is not bound"));
    CHECK(mentions(e, "has 24 bytes, got 4"));
    CHECK(mentions(e, "has 1 slots, not a slot 1"));
    CHECK(mentions(e, "outside buffer 'output'"));
    CHECK(mentions(e, "not inside a rendering"));
    CHECK(e.front().path == "bad/outer/inner");
    ok(device().wait_idle());
    CHECK(mapped<std::uint32_t>(out)[0] == 0);

    CHECK(mentions(rejected([&](rhi::CommandList& c) { c.begin_pass("open"); }), "pass 'open' was not ended"));
    CHECK(mentions(rejected([&](rhi::CommandList& c) { c.dispatch(70000); }), "no compute pipeline"));
    // Texture use is checked within a list and against what was submitted before.
    CHECK(mentions(rejected([&](rhi::CommandList& c) { c.begin_rendering({.colors = {{.texture = t}}}); c.end_rendering(); }), "mip 0 is in use none, but color_target was expected"));
    CHECK(mentions(rejected([&](rhi::CommandList& c) {
        c.barrier(t, Use::none, Use::color_target);
        c.barrier(t, Use::copy_read, Use::copy_write);
    }), "is in use color_target, but copy_read was expected"));
    CHECK(mentions(rejected([&](rhi::CommandList& c) { c.barrier(t, Use::none, Use::color_target, 2, 1); }), "outside texture 'tex'"));
    run([&](rhi::CommandList& c) { c.barrier(t, Use::none, Use::color_target, 1, 1); });
    CHECK(mentions(rejected([&](rhi::CommandList& c) { c.barrier(t, Use::copy_write, Use::color_target, 1, 1); }), "color_target, but copy_write"));
    CHECK(errors(device().wait({rhi::QueueType::graphics, 1u << 30})).front().code == aether::ErrorCode::invalid_value);
}
