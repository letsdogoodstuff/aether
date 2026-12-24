// The language and binding cases of spikes/slang-rhi, now through engine/shader and engine/rhi.
#include <algorithm>
#include <cmath>

#include "aether/core/math.h"
#include "gpu.h"

using namespace test;
namespace {

using Float4 = std::array<float, 4>;
constexpr Float4 splat(float v) { return {v, v, v, v}; }

Texture solid(float value) {
    const rhi::TextureDesc desc{.format = rhi::Format::rgba32_float, .width = 2, .height = 2, .label = "solid"};
    Texture t = texture(desc);
    const std::array<Float4, 4> texels{splat(value), splat(value), splat(value), splat(value)};
    run([&](rhi::CommandList& c) {
        c.barrier(t, Use::none, Use::copy_write);
        c.upload_texture(t, 0, 0, std::as_bytes(std::span(texels)));
        c.barrier(t, Use::copy_write, Use::compute_read | Use::fragment_read);
    });
    return t;
}

void check_groupshared(const char* file) {
    struct { std::uint32_t count = 256, bias = 1000; } params;
    std::vector<std::uint32_t> in(256);
    for (std::uint32_t i = 0; i < 256; ++i) in[i] = i * 3 + 1;
    const Buffer input = upload(in), output = readback(260 * 4), counters = readback(8);
    const Pipeline p = compute_pipeline(file);
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(p);
        c.bind_block(0, params);
        c.bind_buffer(1, input);
        c.bind_buffer(2, output);
        c.bind_buffer(3, counters);
        c.dispatch(4);
    });
    const auto o = mapped<std::uint32_t>(output), n = mapped<std::uint32_t>(counters);
    int wrong = 0;
    for (std::size_t g = 0; g < 4; ++g) {
        std::uint32_t sum = 0;
        for (std::size_t i = 0; i < 64; ++i) {
            sum += in[g * 64 + i];
            wrong += o[g * 64 + i] != in[g * 64 + 63 - i] + 1000;
        }
        wrong += o[256 + g] != sum;
    }
    CHECK(wrong == 0);
    CHECK(n[0] == 256);
    CHECK(n[1] == 255);
}

struct BindlessHeap {
    std::vector<Texture> textures;
    std::vector<Buffer> buffers;
    explicit BindlessHeap(int count) {
        for (int i = 0; i < count; ++i) {
            textures.push_back(solid(static_cast<float>(i + 1)));
            buffers.push_back(upload(std::vector{splat(1000.0f * static_cast<float>(i))}));
        }
    }
};
int bindless_mismatches(const Buffer& output, const std::vector<std::uint32_t>& index) {
    const auto o = mapped<Float4>(output);
    int wrong = 0;
    for (std::size_t i = 0; i < 64; ++i) wrong += o[i][0] != static_cast<float>(index[i] + 1) + 1000.0f * static_cast<float>(index[i]);
    return wrong;
}

}  // namespace

TEST_CASE("compute: groupshared memory, barriers and buffer atomics") {
    check_groupshared("compute.slang");
    check_groupshared("compute_portable.slang");
}

TEST_CASE("parameter blocks hold constants, resources and nested structs") {
    struct Inner { Float4 tint; rhi::Descriptor extra; std::uint64_t pad = 0; };
    struct Material { Float4 color; rhi::Descriptor tex, smp, data; std::uint64_t pad = 0; Inner inner; };
    const rhi::ShaderProgram program = compile("paramblock.slang");
    ok(rhi::check_block(*program.binding("matA"), sizeof(Material),
                        {AETHER_HOST_FIELD(Material, color), AETHER_HOST_FIELD(Material, tex), AETHER_HOST_FIELD(Material, smp),
                         AETHER_HOST_FIELD(Material, data), AETHER_HOST_FIELD(Material, inner)}));
    const auto sampler = ok(device().create_sampler({}));
    std::vector<Texture> textures;
    std::vector<Buffer> buffers;
    const auto material = [&](float k) {
        textures.push_back(solid(k * 2));
        buffers.push_back(upload(std::vector{splat(k * 3)}));
        buffers.push_back(upload(std::vector{splat(k * 5)}));
        return Material{.color = splat(k), .tex = ok(device().texture_descriptor(textures.back())), .smp = ok(device().sampler_descriptor(sampler)),
                        .data = ok(device().buffer_descriptor(buffers[buffers.size() - 2])),
                        .inner = {.tint = splat(k * 4), .extra = ok(device().buffer_descriptor(buffers.back()))}};
    };
    const Material a = material(1), b = material(100);
    const Buffer output = readback(32);
    const Pipeline p = compute_pipeline(program, "computeMain");
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(p);
        c.bind_block(0, a);
        c.bind_block(1, b);
        c.bind_buffer(2, output);
        c.dispatch(1);
    });
    CHECK(mapped<float>(output)[0] == 15);
    CHECK(mapped<float>(output)[4] == 1500);
}

TEST_CASE("an aether::Mat4 is mul(vector, matrix) in blocks, buffers and through pointers") {
    aether::Mat4 m;
    for (std::size_t i = 0; i < 16; ++i) m.m[i] = static_cast<float>(i * i + 1);
    const Buffer matrices = upload(std::vector{aether::Mat4{}, m}), output = readback(48);
    struct { aether::Mat4 direct; std::uint64_t buffer, pointer, result, pad = 0; Float4 v{1, 2, 3, 4}; } block{.direct = m, .buffer = address(matrices), .pointer = address(matrices), .result = address(output)};
    const Pipeline p = compute_pipeline("matrix.slang", "transform");
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(p);
        c.bind_block(0, block);
        c.dispatch(1);
    });
    Float4 expected{};
    for (std::size_t column = 0; column < 4; ++column)
        for (std::size_t row = 0; row < 4; ++row) expected[row] += m.m[column * 4 + row] * block.v[column];
    for (std::size_t i = 0; i < 3; ++i) CHECK(mapped<Float4>(output)[i] == expected);
}

TEST_CASE("bindless: resource arrays in a block") {
    const BindlessHeap heap(128);
    struct { std::array<rhi::Descriptor, 128> textures, buffers; } args;
    std::vector<std::uint32_t> index(64);
    for (std::size_t i = 0; i < 128; ++i) {
        args.textures[i] = ok(device().texture_descriptor(heap.textures[i]));
        args.buffers[i] = ok(device().buffer_descriptor(heap.buffers[i]));
    }
    for (std::uint32_t i = 0; i < 64; ++i) index[i] = i * 37 % 128;
    const Buffer indices = upload(index), output = readback(64 * 16);
    const Pipeline p = compute_pipeline("bindless_array.slang");
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(p);
        c.bind_block(0, args);
        c.bind_buffer(1, indices);
        c.bind_buffer(2, output);
        c.dispatch(1);
    });
    CHECK(bindless_mismatches(output, index) == 0);
}

TEST_CASE("bindless: descriptors stored in a buffer") {
    const BindlessHeap heap(8);
    std::vector<rhi::Descriptor> table;
    std::vector<std::uint32_t> index(64);
    for (std::size_t i = 0; i < 8; ++i) {
        table.push_back(ok(device().texture_descriptor(heap.textures[i])));
        table.push_back(ok(device().buffer_descriptor(heap.buffers[i], 0, sizeof(Float4))));
    }
    for (std::uint32_t i = 0; i < 64; ++i) index[i] = i % 8;
    const Buffer entries = upload(table), output = readback(64 * 16);
    const Pipeline p = compute_pipeline("bindless_handle.slang");
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(p);
        c.bind_buffer(0, entries);
        c.bind_buffer(1, output);
        c.dispatch(1);
    });
    CHECK(bindless_mismatches(output, index) == 0);
}

TEST_CASE("bindless: raw pointers") {
    if (kD3D12) return skip("pointers in shaders");
    std::vector<Buffer> keep;
    std::vector<std::uint64_t> table;
    for (std::uint32_t i = 0; i < 8; ++i) {
        std::vector<Float4> positions;
        for (std::uint32_t j = 0; j < 4; ++j) positions.push_back(splat(static_cast<float>(i * 10 + j)));
        keep.push_back(upload(positions));
        table.push_back(address(keep.back()));
        keep.push_back(upload(std::vector<std::uint32_t>{0, i % 4, 0}));
        table.push_back(address(keep.back()));
    }
    const Buffer meshes = upload(table), output = readback(64 * 16);
    const Pipeline p = compute_pipeline("pointers.slang");
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(p);
        c.bind_buffer(0, meshes);
        c.bind_buffer(1, output);
        c.dispatch(1);
    });
    int wrong = 0;
    for (std::size_t i = 0; i < 64; ++i) wrong += mapped<Float4>(output)[i][0] != static_cast<float>(i % 8 * 10 + i % 8 % 4);
    CHECK(wrong == 0);
}

TEST_CASE("wave operations") {
    const Buffer output = readback(32 * 8 * 4);
    const Pipeline p = compute_pipeline("wave.slang");
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(p);
        c.bind_buffer(0, output);
        c.dispatch(1);
    });
    const auto o = mapped<std::uint32_t>(output);
    int wrong = 0;
    for (std::size_t i = 0; i < 32; ++i) {
        const auto r = o.subspan(i * 8, 8);
        wrong += r[0] != 32 || r[2] != 32 || r[3] != r[1] || r[4] != 31 || r[6] != 32 || r[7] != 1;
    }
    CHECK(wrong == 0);
}

TEST_CASE("16-bit types") {
    struct S { _Float16 a, b; std::int16_t c; std::uint16_t d; };
    std::vector<S> in;
    for (int i = 0; i < 4; ++i) in.push_back({static_cast<_Float16>(static_cast<float>(i) + 0.5f), static_cast<_Float16>(2), static_cast<std::int16_t>(-i), 100});
    const Buffer input = upload(in), floats = readback(16), ints = readback(8);
    const Pipeline p = compute_pipeline("types16.slang");
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(p);
        c.bind_buffer(0, input);
        c.bind_buffer(1, floats);
        c.bind_buffer(2, ints);
        c.dispatch(1);
    });
    for (std::size_t i = 0; i < 4; ++i) {
        const float x = static_cast<float>(i) + 0.5f;
        CHECK(static_cast<float>(mapped<_Float16>(floats)[i * 2]) == x * 2);
        CHECK(static_cast<float>(mapped<_Float16>(floats)[i * 2 + 1]) == x + 2);
        CHECK(mapped<std::uint16_t>(ints)[i] == 100 - i);
    }
}

TEST_CASE("texture reads, writes and atomics") {
    const auto storage = rhi::TextureUsage::storage;
    const rhi::TextureDesc accum_desc{.format = rhi::Format::r32_float, .width = 8, .height = 8, .usage = storage, .label = "accum"};
    const rhi::TextureDesc color_desc{.format = rhi::Format::rgba16_float, .width = 8, .height = 8, .usage = storage, .label = "color"};
    const rhi::TextureDesc counter_desc{.format = rhi::Format::r32_uint, .width = 8, .height = 8, .usage = rhi::TextureUsage::storage_atomic, .label = "counter"};
    const Texture accum = texture(accum_desc), color = texture(color_desc), counter = texture(counter_desc), src = solid(0.25f);
    const Texture source = texture({.format = rhi::Format::rgba32_float, .width = 8, .height = 8, .label = "src"});
    struct { rhi::Descriptor accum, color, counter, src; } params{ok(device().storage_descriptor(accum)), ok(device().storage_descriptor(color)),
                                                                 ok(device().storage_descriptor(counter)), ok(device().texture_descriptor(source))};
    const std::vector<float> forty_one(64, 41), quarter(256, 0.25f);
    const std::vector<std::uint32_t> zero(64, 0);
    const Pipeline p = compute_pipeline("texrw.slang");
    run([&](rhi::CommandList& c) {
        for (const rhi::TextureHandle t : {accum.get(), counter.get(), source.get()}) c.barrier(t, Use::none, Use::copy_write);
        c.barrier(color, Use::none, Use::compute_write);
        c.upload_texture(accum, 0, 0, std::as_bytes(std::span(forty_one)));
        c.upload_texture(counter, 0, 0, std::as_bytes(std::span(zero)));
        c.upload_texture(source, 0, 0, std::as_bytes(std::span(quarter)));
        c.barrier(accum, Use::copy_write, Use::compute_write);
        c.barrier(counter, Use::copy_write, Use::compute_write);
        c.barrier(source, Use::copy_write, Use::compute_read);
        c.bind_pipeline(p);
        c.bind_block(0, params);
        c.dispatch(1);
    });
    for (const float v : read_texture_as<float>(accum, accum_desc, Use::compute_write)) CHECK(v == 42);
    CHECK(static_cast<float>(read_texture_as<_Float16>(color, color_desc, Use::compute_write)[27 * 4]) == 0.5f);
    CHECK(read_texture_as<std::uint32_t>(counter, counter_desc, Use::compute_write)[0] == 64);
}

TEST_CASE("what a format cannot hold is rounded") {
    const auto usage = rhi::TextureUsage::storage | rhi::TextureUsage::attachment;
    const rhi::TextureDesc halves{.format = rhi::Format::rgba16_float, .width = 64, .height = 1, .usage = usage, .label = "halves"};
    const rhi::TextureDesc bytes{.format = rhi::Format::rgba8_unorm, .width = 64, .height = 1, .usage = usage, .label = "bytes"};
    const Texture stored = texture(halves), drawn = texture(halves), stored_bytes = texture(bytes), drawn_bytes = texture(bytes);
    const Buffer packed = readback(64 * 4);
    struct { rhi::Descriptor halves, bytes, packed; } params{ok(device().storage_descriptor(stored)), ok(device().storage_descriptor(stored_bytes)), ok(device().buffer_descriptor(packed))};
    const rhi::ShaderProgram program = compile("rounding.slang");
    const Pipeline p = compute_pipeline(program, "computeMain");
    const Pipeline draws = ok(device().create_graphics_pipeline(program, {.vertex = "cover", .fragment = "fragmentMain", .colors = {{halves.format}, {bytes.format}}, .cull = rhi::CullMode::none, .label = "rounding"}));
    run([&](rhi::CommandList& c) {
        for (const auto& [t, use] : {std::pair{stored.get(), Use::compute_write}, std::pair{stored_bytes.get(), Use::compute_write}, std::pair{drawn.get(), Use::color_target}, std::pair{drawn_bytes.get(), Use::color_target}}) c.barrier(t, Use::none, use);
        c.bind_pipeline(p);
        c.bind_block(0, params);
        c.dispatch(1);
        c.begin_rendering({.colors = {{.texture = drawn}, {.texture = drawn_bytes}}});
        c.bind_pipeline(draws);
        c.bind_block(0, params);  // which its program names, too
        c.draw({.vertex_count = 3});
        c.end_rendering();
    });
    // Of 64 values between two steps, how many go to the upper one, and that no lower one does after a higher one stayed.
    const auto up = [](std::string_view what, const std::vector<std::uint32_t>& got, std::uint32_t below) {
        const auto count = std::ranges::count(got, below + 1);
        CHECK(count + std::ranges::count(got, below) == 64);
        CHECK(std::ranges::is_sorted(got));
        MESSAGE(std::string(what), ": ", count, " of 64 values between two steps go up");
        return count;
    };
    const auto of_halves = [&](const Texture& t, Use use) {
        std::vector<std::uint32_t> out;
        const auto raw = read_texture_as<std::uint16_t>(t, halves, use);
        for (std::size_t i = 0; i < 64; ++i) out.push_back(raw[i * 4]);
        return out;
    };
    const auto of_bytes = [&](const Texture& t, Use use) {
        std::vector<std::uint32_t> out;
        const auto raw = read_texture_as<std::uint8_t>(t, bytes, use);
        for (std::size_t i = 0; i < 64; ++i) out.push_back(raw[i * 4]);
        return out;
    };
    const auto words = mapped<std::uint32_t>(packed);
    // Half floats are cut off by D3D12 (the same, 3.2.2: "round-to-zero must be used"), so on average half a step is lost each time. The M4
    // cuts off in textures, too, but its f32tof16 rounds to the nearest: 32 of 64. Metal promises neither. Whoever adds up what it has
    // stored rounds by itself before it stores, see round_to_half in gi_math.slang.
    for (const auto count : {up("rgba16_float, written by compute", of_halves(stored, Use::compute_write), 0x3C00), up("rgba16_float, drawn", of_halves(drawn, Use::color_target), 0x3C00),
                             up("f32tof16", {words.begin(), words.end()}, 0x3C00)}) {
        if (kD3D12) CHECK(count == 0);
    }
    // To the nearest. D3D12 lets a system be off by 0.1 of a step there: 7 of these 64
    // (https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm, 3.2.3.6).
    CHECK(std::abs(up("rgba8_unorm, written by compute", of_bytes(stored_bytes, Use::compute_write), 100) - 32) <= 7);
    CHECK(std::abs(up("rgba8_unorm, drawn", of_bytes(drawn_bytes, Use::color_target), 100) - 32) <= 7);
}

TEST_CASE("vertex and fragment stages with a vertex buffer and a block") {
    const rhi::ShaderProgram program = compile("raster.slang");
    const Pipeline p = ok(device().create_graphics_pipeline(program, {.vertex = "vertexMain", .fragment = "fragmentMain",
        .vertex_attributes = {{rhi::Format::rg32_float, 0}, {rhi::Format::rg32_float, 8}}, .vertex_stride = 16,
        .colors = {{rhi::Format::rgba32_float}}, .cull = rhi::CullMode::none, .label = "raster"}));
    const Buffer vertices = upload(std::vector<float>{-1, -1, 0, 0, 3, -1, 2, 0, -1, 3, 0, 2});
    const Texture tex = solid(2);
    const auto sampler = ok(device().create_sampler({}));
    struct { Float4 tint{0.5f, 1, 2, 1}; rhi::Descriptor tex, smp; } globals{.tex = ok(device().texture_descriptor(tex)), .smp = ok(device().sampler_descriptor(sampler))};
    const rhi::TextureDesc desc{.format = rhi::Format::rgba32_float, .width = 8, .height = 8, .usage = rhi::TextureUsage::attachment, .label = "target"};
    const Texture target = texture(desc);
    run([&](rhi::CommandList& c) {
        c.barrier(target, Use::none, Use::color_target);
        c.begin_rendering({.colors = {{.texture = target}}});
        c.bind_pipeline(p);
        c.bind_block(0, globals);
        c.set_vertex_buffer(vertices);
        c.draw({.vertex_count = 3});
        c.end_rendering();
    });
    CHECK(read_texture_as<Float4>(target, desc, Use::color_target)[36] == Float4{1, 2, 4, 2});
}

TEST_CASE("viewport, scissor, blending and depth that is read while attached") {
    const rhi::ShaderProgram program = compile("state.slang");
    const rhi::TextureDesc color{.format = rhi::Format::rgba32_float, .width = 16, .height = 16, .usage = rhi::TextureUsage::attachment, .label = "color"};
    const rhi::TextureDesc depth{.format = rhi::Format::d32_float, .width = 16, .height = 16, .usage = rhi::TextureUsage::attachment | rhi::TextureUsage::sampled, .label = "depth"};
    const Texture target = texture(color), z = texture(depth);
    const auto compare = ok(device().create_sampler({.address = rhi::AddressMode::clamp, .compare = rhi::CompareOp::greater}));
    const auto pipeline = [&](std::string fragment, rhi::BlendMode blend, bool write) {
        return ok(device().create_graphics_pipeline(program, {.vertex = "full_quad", .fragment = fragment, .colors = {{color.format, blend}}, .depth = depth.format, .depth_write = write, .cull = rhi::CullMode::none, .label = fragment}));
    };
    const Pipeline opaque = pipeline("solid", rhi::BlendMode::opaque, true), alpha = pipeline("solid", rhi::BlendMode::alpha, false), reads = pipeline("lit", rhi::BlendMode::additive, false);
    struct Block { Float4 color; float depth; std::uint32_t pad = 0; rhi::Descriptor map, compare; std::uint64_t pad2 = 0; };
    const auto block = [&](Float4 value, float at) { return Block{.color = value, .depth = at, .map = ok(device().texture_descriptor(z)), .compare = ok(device().sampler_descriptor(compare))}; };
    const auto draw = [&](rhi::CommandList& c, rhi::PipelineHandle p, const Block& b) { c.bind_pipeline(p); c.bind_block(0, b); c.draw({.vertex_count = 6}); };
    run([&](rhi::CommandList& c) {
        c.barrier(target, Use::none, Use::color_target);
        c.barrier(z, Use::none, Use::depth_target);
        c.begin_rendering({.colors = {{.texture = target}}, .depth = {.texture = z}});
        c.set_viewport({.x = 0, .y = 0, .width = 8, .height = 16});  // left half
        draw(c, opaque, block({1, 0, 0, 1}, 0.5f));
        draw(c, opaque, block({9, 9, 9, 9}, 0.25f));  // farther, so hidden
        c.set_viewport({.width = 16, .height = 16});
        c.set_scissor({.x = 0, .y = 8, .width = 16, .height = 8});  // lower half
        draw(c, alpha, block({0, 1, 0, 0.25f}, 0.75f));
        c.end_rendering();
        c.barrier(z, Use::depth_target, Use::depth_read | Use::fragment_read);
        c.begin_rendering({.colors = {{.texture = target, .load = rhi::LoadOp::load}}, .depth = {.texture = z, .load = rhi::LoadOp::load}});
        draw(c, reads, block({0, 0, 1, 0}, 0.9f));  // blue where 0.4 > stored depth
        c.end_rendering();
    });
    const auto pixels = read_texture_as<Float4>(target, color, Use::color_target);
    const auto at = [&](std::size_t x, std::size_t y) { return pixels[y * 16 + x]; };
    CHECK(at(2, 2) == Float4{1, 0, 0, 1});
    CHECK(at(12, 2) == Float4{0, 0, 1, 0});
    CHECK(at(2, 12) == Float4{0.75f, 0.25f, 0, 1});
    CHECK(at(12, 12) == Float4{0, 0.25f, 1, 0.25f});
    CHECK(rejected([&](rhi::CommandList& c) {
        c.begin_rendering({.colors = {{.texture = target}}, .depth = {.texture = z, .load = rhi::LoadOp::load}});
        c.end_rendering();
    }).front().message.contains("depth_target was expected"));
}

TEST_CASE("amplification, mesh and fragment stages") {
    if (!device().has(rhi::Capability::mesh_shaders)) return;
    // D3D12 wants the same struct on both sides, which Slang cannot do for Metal.
    const Pipeline p = ok(device().create_graphics_pipeline(compile(kD3D12 ? "mesh_shared_struct.slang" : "mesh.slang"),
        {.amplification = "taskMain", .mesh = "meshMain", .fragment = "fragmentMain", .colors = {{rhi::Format::rgba32_float}}, .cull = rhi::CullMode::none, .label = "mesh"}));
    const rhi::TextureDesc desc{.format = rhi::Format::rgba32_float, .width = 16, .height = 16, .usage = rhi::TextureUsage::attachment, .label = "target"};
    const Texture target = texture(desc);
    const Buffer args = upload(std::vector<rhi::DispatchArgs>{{1, 1, 1}});
    for (const bool indirect : {false, true}) {
        run([&](rhi::CommandList& c) {
            c.barrier(target, Use::none, Use::color_target);
            c.begin_rendering({.colors = {{.texture = target}}});
            c.bind_pipeline(p);
            if (indirect) c.draw_mesh_indirect(args);
            else c.draw_mesh(1);
            c.end_rendering();
        });
        const auto pixels = read_texture_as<Float4>(target, desc, Use::color_target);
        CHECK(pixels[8 * 16 + 8] == Float4{0, 1, 0, 1});
        CHECK(pixels[0] == splat(0));
    }
    CHECK(rejected([&](rhi::CommandList& c) {
        c.barrier(target, Use::color_target, Use::color_target);
        c.begin_rendering({.colors = {{.texture = target}}});
        c.bind_pipeline(p);
        c.draw_mesh(2048, 2049);
        c.end_rendering();
    }).front().message.contains("4194304 in total"));
}

TEST_CASE("a slice of a volume mip is a render target") {
    const rhi::TextureDesc desc{.kind = rhi::TextureKind::d3, .format = rhi::Format::r32_float, .width = 8, .height = 8, .depth_or_layers = 4, .mips = 2, .usage = rhi::TextureUsage::attachment, .label = "volume"};
    const Texture volume = texture(desc);
    const auto clear = [&](std::uint32_t mip, std::uint32_t slice) {
        return [&volume, mip, slice](rhi::CommandList& c) {
            c.begin_rendering({.colors = {{.texture = volume, .clear = {3, 0, 0, 0}, .mip = mip, .layer = slice}}});
            c.end_rendering();
        };
    };
    run([&](rhi::CommandList& c) { c.barrier(volume, Use::none, Use::color_target); clear(1, 1)(c); });
    CHECK(read_texture_as<float>(volume, desc, Use::color_target, 1, 1) == std::vector<float>(16, 3.0f));
    CHECK(rejected(clear(1, 2)).front().code == aether::ErrorCode::invalid_value);  // mip 1 is two deep
    CHECK(rejected(clear(2, 0)).front().code == aether::ErrorCode::invalid_value);
}

TEST_CASE("known Slang defect: a struct shared by mesh output and fragment input fails to link") {
    if (kD3D12) return skip("Metal");
    // Fails with a clear error here. When this test breaks, Slang fixed it and the rule in rhi.md can go.
    const auto e = errors(device().create_graphics_pipeline(compile("mesh_shared_struct.slang"),
        {.amplification = "taskMain", .mesh = "meshMain", .fragment = "fragmentMain", .colors = {{rhi::Format::rgba32_float}}, .label = "shared"}));
    CHECK(e.front().code == aether::ErrorCode::compile_failed);
    CHECK(e.front().message.contains("mismatching"));
}

// ---- ray queries: a triangle instanced twice, the second rotated by 90 degrees, and a procedural box

namespace {
struct Instance { float x, y, z; bool rotated; std::uint32_t id; bool box; };
constexpr std::array<Instance, 3> kInstances{{{-0.5f, -0.5f, 0, false, 2, false}, {0.5f, 0.5f, 1, true, 1, false}, {0.5f, -0.5f, 2, false, 3, true}}};
const std::vector<float> kTriangle{-0.45f, -0.45f, 0, 0.45f, -0.45f, 0, 0, 0.45f, 0};

struct RayScene {
    Buffer triangle = upload(kTriangle), box = upload(std::vector<float>{-0.3f, -0.3f, -0.1f, 0.3f, 0.3f, 0.1f});
    Accel triangle_blas = ok(device().create_blas({.triangles = {{.vertices = triangle, .vertex_count = 3, .triangle_count = 1, .opaque = false}}, .label = "triangle"}));
    Accel box_blas = ok(device().create_blas({.boxes = {{.boxes = box, .count = 1}}, .label = "box"}));
    Accel tlas = ok(device().create_tlas({.max_instances = 3, .label = "scene"}));
    RayScene() {
        std::vector<rhi::TlasInstance> instances;
        for (const Instance& i : kInstances) {
            const float c = i.rotated ? 0 : 1, s = i.rotated ? 1 : 0;
            instances.push_back({.transform = {c, -s, 0, i.x, s, c, 0, i.y, 0, 0, 1, i.z}, .blas = i.box ? box_blas : triangle_blas, .id = i.id});
        }
        run([&](rhi::CommandList& c) {
            c.build_blas(triangle_blas);
            c.build_blas(box_blas);
            c.barrier(Use::accel_write, Use::accel_read);
            c.build_tlas(tlas, instances);
            c.barrier(Use::accel_write, Use::accel_read | Use::fragment_read);
        });
    }
};

struct Expected { int instance = -1; float t = -1, u = 0, v = 0, x = 0, y = 0; };
Expected reference(float px, float py, const float* threshold, bool boxes) {
    Expected best;
    for (int n = 0; n < 3; ++n) {
        const Instance& i = kInstances[static_cast<std::size_t>(n)];
        const float dx = px - i.x, dy = py - i.y;
        Expected h{.instance = n, .t = i.z + 1, .x = i.rotated ? dy : dx, .y = i.rotated ? -dx : dy};
        if (!i.box) {
            const auto& t = kTriangle;
            const float e1x = t[3] - t[0], e1y = t[4] - t[1], e2x = t[6] - t[0], e2y = t[7] - t[1], det = e1x * e2y - e1y * e2x;
            h.u = ((h.x - t[0]) * e2y - (h.y - t[1]) * e2x) / det;
            h.v = (e1x * (h.y - t[1]) - e1y * (h.x - t[0])) / det;
            if (h.u < 0 || h.v < 0 || h.u + h.v > 1 || (threshold != nullptr && h.u >= threshold[i.id])) continue;
        } else if (!boxes || std::fabs(h.x) > 0.3f || std::fabs(h.y) > 0.3f) {
            continue;
        }
        if (best.instance < 0 || h.t < best.t) best = h;
    }
    return best;
}
bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }
std::array<float, 2> grid(std::size_t i) { return {(static_cast<float>(i % 8) + 0.5f) / 4 - 1, (static_cast<float>(i / 8) + 0.5f) / 4 - 1}; }
}  // namespace

TEST_CASE("inline ray query finds the hits of a CPU reference") {
    const RayScene scene;
    const Buffer output = readback(64 * 16);
    const Pipeline p = compute_pipeline("rayquery.slang");
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(p);
        c.bind_acceleration_structure(0, scene.tlas);
        c.bind_buffer(1, output);
        c.dispatch(1);
    });
    int hits = 0, wrong = 0;
    for (std::size_t i = 0; i < 64; ++i) {
        const Expected h = reference(grid(i)[0], grid(i)[1], nullptr, false);
        const Float4 r = mapped<Float4>(output)[i];
        hits += h.instance >= 0;
        if (h.instance < 0) wrong += r[0] != -1;
        else wrong += !(near(r[0], h.t) && near(r[1], static_cast<float>(kInstances[static_cast<std::size_t>(h.instance)].id + 100 * static_cast<unsigned>(h.instance))) && near(r[2], h.u) && near(r[3], h.v));
    }
    CHECK(wrong == 0);
    CHECK(hits == 16);  // as counted by the reference, so the scene is not trivially empty
}

TEST_CASE("ray query with alpha rejection, boxes and transforms, from compute and fragment shaders") {
    const RayScene scene;
    const rhi::ShaderProgram program = compile("rayquery_full.slang");
    const std::array<float, 4> threshold{0, 2, 0.4f, 0};
    const Buffer materials = upload(std::vector<Float4>{splat(threshold[0]), splat(threshold[1]), splat(threshold[2]), splat(threshold[3])});
    struct { rhi::Descriptor tlas, materials; } block{ok(device().tlas_descriptor(scene.tlas)), ok(device().buffer_descriptor(materials))};
    const Buffer output = readback(64 * 48);
    const Pipeline compute = compute_pipeline(program, "computeMain");
    const Pipeline draw = ok(device().create_graphics_pipeline(program, {.vertex = "vertexMain", .fragment = "fragmentMain", .colors = {{rhi::Format::rgba32_float}}, .cull = rhi::CullMode::none, .label = "rays"}));
    const rhi::TextureDesc desc{.format = rhi::Format::rgba32_float, .width = 8, .height = 8, .usage = rhi::TextureUsage::attachment, .label = "target"};
    const Texture target = texture(desc);
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(compute);
        c.bind_block(0, block);
        c.bind_buffer(1, output);
        c.dispatch(1);
        c.barrier(target, Use::none, Use::color_target);
        c.begin_rendering({.colors = {{.texture = target}}});
        c.bind_pipeline(draw);
        c.bind_block(0, block);
        c.bind_buffer(1, output);
        c.draw({.vertex_count = 3});
        c.end_rendering();
    });
    const auto pixels = read_texture_as<Float4>(target, desc, Use::color_target);
    int hits = 0, wrong = 0, wrong_pixels = 0;
    for (std::size_t i = 0; i < 64; ++i) {
        const auto [x, y] = grid(i);
        const Expected h = reference(x, y, threshold.data(), true);
        const auto r = mapped<Float4>(output).subspan(i * 3, 3);
        const Float4 pixel = pixels[(7 - i / 8) * 8 + i % 8];  // rows go down, y goes up
        if (h.instance < 0) {
            wrong += r[0][1] != 0;
            wrong_pixels += pixel[1] != 0;
            continue;
        }
        ++hits;
        const Instance& n = kInstances[static_cast<std::size_t>(h.instance)];
        const Float4 first{h.t, n.box ? 2.0f : 1.0f, static_cast<float>(n.id), 0};
        const auto same = [&](const Float4& v) { return near(v[0], first[0]) && v[1] == first[1] && v[2] == first[2] && v[3] == first[3]; };
        wrong += !(same(r[0]) && near(r[1][0], h.x) && near(r[1][1], h.y) && near(r[1][2], 0) && near(r[2][0], x) && near(r[2][1], y) && near(r[2][2], n.z));
        wrong_pixels += !same(pixel);
    }
    CHECK(wrong == 0);
    CHECK(wrong_pixels == 0);
    CHECK(hits > 10);
}
