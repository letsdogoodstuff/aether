// A resource goes on to a second stage while the first one it was meant for had nothing to do: the last reader still has
// to wait for the writer. Metal's own barriers do not do that; those of D3D12 and Vulkan do.
#include <atomic>
#include <thread>

#include "gpu.h"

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
        c.barrier(t, Use::copy_read, Use::accel_input);
        c.fill_buffer(kit().other, 0, 256, 0);
        c.barrier(t, Use::accel_input, Use::copy_read);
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
    for (const std::size_t threads : {1u, 6u}) {
        rhi::Device d = ok(rhi::Device::create());
        const Buffer b = ok(d.create_buffer({.size = 65536}));
        std::atomic<bool> stop = false;
        std::atomic<long> lists = 0, failed = 0;
        const auto loop = [&] {
            for (int i = 0; !stop; ++i) {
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
