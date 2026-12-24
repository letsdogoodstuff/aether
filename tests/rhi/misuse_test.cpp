// Mistakes that Metal accepts, that end the process, or that only D3D12 would refuse: each has to be a reported error.
#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <format>
#include <limits>
#include <thread>

#include "rays.h"

using namespace test;
using aether::ErrorCode;

namespace {

const rhi::TextureDesc kColor{.format = rhi::Format::rgba8_unorm, .width = 64, .height = 64, .usage = rhi::TextureUsage::attachment | rhi::TextureUsage::sampled, .label = "color"};
const rhi::TextureDesc kDepth{.format = rhi::Format::d32_float, .width = 64, .height = 64, .usage = rhi::TextureUsage::attachment | rhi::TextureUsage::sampled, .label = "depth"};

ErrorCode code(const aether::Errors& e) { return e.front().code; }
bool says(const aether::Errors& e, std::string_view text) {
    if (std::ranges::any_of(e, [&](const aether::Error& x) { return x.message.contains(text); })) return true;
    for (const auto& x : e) MESSAGE(x.message);
    return false;
}
aether::Errors rejected_on_compute(const std::function<void(rhi::CommandList&)>& record) {
    auto list = ok(device().begin_commands(rhi::QueueType::compute, "bad"));
    record(list);
    return errors(device().submit(std::move(list)));
}
rhi::GraphicsPipelineDesc quads() {
    return {.vertex = "vertexMain", .fragment = "fragmentMain", .vertex_attributes = {{rhi::Format::rg32_float, 0}, {rhi::Format::rg32_float, 8}}, .vertex_stride = 16,
            .colors = {{rhi::Format::rgba8_unorm}}};
}

}  // namespace

TEST_CASE("offsets that wrap around are outside") {
    constexpr std::uint64_t top = std::numeric_limits<std::uint64_t>::max();
    const auto fp = ok(device().footprint(kColor));
    const auto heap = ok(device().create_heap({.size = fp.size * 4}));
    CHECK(device().create_placed_texture(kColor, heap, fp.alignment).has_value());
    CHECK_FALSE(device().create_placed_texture(kColor, heap, top - fp.alignment + 1).has_value());
    const Buffer v = random_triangles(16, 0.1f);
    CHECK_FALSE(device().create_blas({.triangles = {{.vertices = v, .vertex_offset = top - 15, .vertex_count = 48, .triangle_count = 16}}}).has_value());
    CHECK_FALSE(device().create_blas({.triangles = {{.vertices = v, .vertex_offset = top - 3, .vertex_count = 48, .triangle_count = 16}}}).has_value());
    CHECK(says(errors(device().create_blas({.boxes = {{.boxes = v, .offset = 4, .count = 1}}})), "a multiple of 8"));
    CHECK(says(errors(device().create_blas({.boxes = {{.boxes = v, .stride = 28, .count = 1}}})), "a multiple of 8"));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.fill_buffer(v, top - 3, 8, 0); }), "cannot write upload"));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.copy_buffer(v, top - 3, gpu_buffer(64), 0, 8); }), "is outside buffer"));
}

TEST_CASE("copies within one buffer must not overlap") {
    const Buffer b = gpu_buffer(65536);
    CHECK(says(rejected([&](rhi::CommandList& c) { c.copy_buffer(b, 0, b, 4096, 32768); }), "overlap"));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.copy_buffer(b, 4096, b, 0, 4100); }), "overlap"));
    run([&](rhi::CommandList& c) { c.copy_buffer(b, 0, b, 4096, 4096); });  // side by side
}

TEST_CASE("one image cannot be attached twice") {
    const Texture t = texture(kColor);
    CHECK(says(rejected([&](rhi::CommandList& c) {
        c.barrier(t, Use::none, Use::color_target);
        c.begin_rendering({.colors = {{.texture = t}, {.texture = t}}});
        c.end_rendering();
    }), "attached twice"));
    auto layers = kColor;
    layers.depth_or_layers = 2;
    layers.kind = rhi::TextureKind::d2_array;
    const Texture two = texture(layers);
    run([&](rhi::CommandList& c) {
        c.barrier(two, Use::none, Use::color_target);
        c.begin_rendering({.colors = {{.texture = two}, {.texture = two, .layer = 1}}});
        c.end_rendering();
    });
}

TEST_CASE("a texture's uses fit together and fit its usage flags") {
    const Texture t = texture(kColor), d = texture(kDepth);
    const Texture sampled = texture({.format = rhi::Format::rgba8_unorm, .width = 64, .height = 64, .usage = rhi::TextureUsage::sampled, .label = "sampled only"});
    const Texture stored = texture({.format = rhi::Format::r32_float, .width = 64, .height = 64, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage, .label = "stored"});
    const auto to = [](const Texture& texture, Use use) { return rejected([&](rhi::CommandList& c) { c.barrier(texture, Use::none, use); }); };
    CHECK(says(to(stored, Use::compute_write | Use::color_target), "cannot be combined"));
    CHECK(says(to(stored, Use::compute_write | Use::compute_read), "cannot be combined"));
    CHECK(says(to(sampled, Use::color_target), "needs the usage attachment"));
    CHECK(says(to(sampled, Use::compute_write), "needs the usage storage"));
    CHECK(says(to(t, Use::depth_target), "needs a depth format"));
    CHECK(says(to(d, Use::color_target), "needs a color format"));
    CHECK(says(to(t, Use::accel_input), "not a use of a texture"));
    run([&](rhi::CommandList& c) {
        c.barrier(stored, Use::none, Use::compute_write | Use::fragment_write);
        c.barrier(stored, Use::compute_write | Use::fragment_write, Use::compute_read | Use::fragment_read | Use::copy_read);
        c.barrier(d, Use::none, Use::depth_read | Use::compute_read);
    });
}

TEST_CASE("memory of a depth target is not taken over") {
    const auto heap = ok(device().create_heap({.size = ok(device().footprint(kColor)).size, .label = "shared"}));
    const Texture t = ok(device().create_placed_texture(kColor, heap, 0));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.activate(t, Use::depth_target, Use::color_target); }), "the memory of a depth target"));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.activate(t, Use::depth_target | Use::compute_write, Use::color_target); }), "the memory of a depth target"));
    run([&](rhi::CommandList& c) { c.activate(t, Use::color_target, Use::color_target); });
}

TEST_CASE("pipelines are checked before Metal ends the process") {
    const auto program = compile("raster.slang");
    const auto refused = [&](const rhi::GraphicsPipelineDesc& desc) { return errors(device().create_graphics_pipeline(program, desc)); };
    auto many = quads();
    many.vertex_attributes.assign(32, {.format = rhi::Format::r32_float});
    CHECK(says(refused(many), "at most 31"));
    auto far = quads();
    far.vertex_attributes[1].offset = 0xFFFFFFFC;
    CHECK(says(refused(far), "outside the stride"));
    auto odd = quads();
    odd.vertex_attributes[1].offset = 6;
    CHECK(says(refused(odd), "multiple of 4"));
    auto blend = quads();
    blend.colors = {{rhi::Format::r32_uint, rhi::BlendMode::alpha}};
    CHECK(says(refused(blend), "cannot be blended"));
    auto blocks = quads();
    blocks.colors = {{rhi::Format::bc1_unorm}};
    CHECK(says(refused(blocks), "not a color format"));
    if (device().has(rhi::Capability::temporal_upscaler)) CHECK(says(errors(device().create_upscaler({.color = rhi::Format::r32_uint, .input_width = 64, .input_height = 64, .output_width = 128, .output_height = 128})), "cannot scale"));
    if (device().has(rhi::Capability::intersection_functions)) {
        const Buffer args = upload(std::vector<std::uint32_t>(16, 1u));
        CHECK(says(errors(device().create_compute_pipeline(compile("trace.slang"), {.entry = "closest_alpha", .intersection = {.function = "aether_alpha_intersection", .arguments = args, .arguments_offset = 2}})),
                   "unaligned"));
    }
}

TEST_CASE("a draw must not read beyond the vertex buffer") {
    const Texture target = texture(kColor), image = texture(kColor);
    const Buffer v = upload(std::vector<float>(16 + 1));  // four vertices after an offset of 4 bytes
    const Pipeline p = ok(device().create_graphics_pipeline(compile("raster.slang"), quads()));
    const auto sampler = ok(device().create_sampler({}));
    struct { std::array<float, 4> tint; rhi::Descriptor image, sampler; } block{{1, 1, 1, 1}, ok(device().texture_descriptor(image)), ok(device().sampler_descriptor(sampler))};
    const auto draw = [&](const rhi::DrawArgs& args) {
        return [&, args](rhi::CommandList& c) {
            c.barrier(image, Use::none, Use::fragment_read);
            c.barrier(target, Use::none, Use::color_target);
            c.begin_rendering({.colors = {{.texture = target}}});
            c.bind_pipeline(p);
            c.bind_block(0, block);
            c.set_vertex_buffer(v, 4);
            c.draw(args);
            c.end_rendering();
        };
    };
    run(draw({.vertex_count = 4}));
    CHECK(says(rejected(draw({.vertex_count = 5})), "the vertex buffer has 64"));
    CHECK(says(rejected(draw({.vertex_count = 3, .first_vertex = 2})), "the vertex buffer has 64"));
}

TEST_CASE("read-only depth from an earlier list") {
    const Texture d = texture(kDepth);
    run([&](rhi::CommandList& c) {
        c.barrier(d, Use::none, Use::depth_target);
        c.begin_rendering({.depth = {.texture = d}});
        c.end_rendering();
        c.barrier(d, Use::depth_target, Use::depth_read | Use::fragment_read);
    });
    const auto test_only = [&](rhi::LoadOp load) {
        return [&, load](rhi::CommandList& c) {
            c.begin_rendering({.depth = {.texture = d, .load = load, .read_only = true}});
            c.end_rendering();
        };
    };
    run(test_only(rhi::LoadOp::load));
    CHECK(says(rejected(test_only(rhi::LoadOp::clear)), "must be loaded"));
    // Nothing says so here, so it is taken for a target.
    CHECK(code(rejected([&](rhi::CommandList& c) { c.begin_rendering({.depth = {.texture = d, .load = rhi::LoadOp::load}}); c.end_rendering(); })) == ErrorCode::conflict);
}

TEST_CASE("the compute queue has no graphics stages") {
    const Texture t = texture(kColor), d = texture(kDepth);
    CHECK(says(rejected_on_compute([&](rhi::CommandList& c) { c.barrier(t, Use::none, Use::color_target); }), "does not know color_target"));
    CHECK(says(rejected_on_compute([&](rhi::CommandList& c) { c.barrier(t, Use::fragment_read, Use::compute_read); }), "does not know fragment_read"));
    CHECK(says(rejected_on_compute([&](rhi::CommandList& c) { c.barrier(d, Use::none, Use::depth_read); }), "does not know depth_read"));
    CHECK(says(rejected_on_compute([&](rhi::CommandList& c) { c.barrier(Use::compute_write, Use::vertex_input | Use::indirect_args); }), "does not know vertex_input"));
    auto list = ok(device().begin_commands(rhi::QueueType::compute, "good"));
    list.barrier(t, Use::none, Use::copy_write);
    list.barrier(t, Use::copy_write, Use::compute_read);
    list.barrier(Use::compute_write, Use::indirect_args | Use::accel_input);
    ok(device().wait(ok(device().submit(std::move(list)))));
}

TEST_CASE("a view of a buffer has the elements that the buffer was declared with") {
    const Buffer records = ok(device().create_buffer({.size = 480, .element_size = 48, .label = "records"})), any = gpu_buffer(480);
    const auto view = [&](rhi::BufferHandle b, std::uint64_t offset, std::uint32_t stride) { return device().buffer_descriptor(b, offset, stride); };
    const std::uint64_t start = ok(view(records, 0, 0)).value;
    CHECK(ok(view(records, 0, 48)).value == start);
    CHECK(ok(view(records, 96, 48)).value == ok(view(records, 96, 0)).value);
    CHECK(says(errors(view(records, 0, 32)), "declared with elements of 48 bytes, and this view has 32"));
    CHECK(says(errors(view(records, 32, 48)), "not a multiple of its element"));
    CHECK(says(errors(view(records, 32, 0)), "not a multiple of its element"));
    // One that says nothing of its elements takes any that a structured buffer can have.
    for (const std::uint32_t stride : {4u, 12u, 48u, 480u}) CHECK(view(any, 0, stride).has_value());
    CHECK(says(errors(view(any, 0, 6)), "a multiple of 4 up to 2048"));
    CHECK(says(errors(view(any, 0, 2052)), "a multiple of 4 up to 2048"));
    CHECK(says(errors(view(any, 0, 512)), "no whole element"));
    CHECK(says(errors(view(any, 480, 4)), "outside buffer"));
}

TEST_CASE("copies from a texture begin at a multiple of 512 bytes, with rows at multiples of 256") {
    const Texture t = ok(device().create_texture({.format = rhi::Format::rgba8_unorm, .width = 65, .height = 3, .usage = rhi::TextureUsage::sampled}));
    const Buffer out = ok(device().create_buffer({.size = 4096, .memory = rhi::MemoryType::readback}));
    std::vector<std::uint32_t> texels(65 * 3);
    for (std::uint32_t i = 0; i < texels.size(); ++i) texels[i] = i * 0x01010101u;
    const auto copy = [&](std::uint64_t offset) { return [&, offset](rhi::CommandList& c) { c.barrier(t, Use::none, Use::copy_read); c.copy_texture_to_buffer(t, 0, 0, out, offset); }; };
    CHECK(says(rejected(copy(256)), "multiple of 512"));
    CHECK(rhi::copy_row_pitch(rhi::Format::rgba8_unorm, 65) == 512);
    run([&](rhi::CommandList& c) {
        c.barrier(t, Use::none, Use::copy_write);
        c.upload_texture(t, 0, 0, std::as_bytes(std::span(texels)));
        c.barrier(t, Use::copy_write, Use::copy_read);
        c.copy_texture_to_buffer(t, 0, 0, out, 512);
    });
    const std::span<const std::byte> bytes = ok(device().map(out));
    for (std::size_t row = 0; row < 3; ++row) CHECK(std::memcmp(bytes.data() + 512 + row * 512, &texels[row * 65], 65 * 4) == 0);
}

TEST_CASE("readback memory is only written by copies, and upload memory only read") {
    const Buffer back = ok(device().create_buffer({.size = 4096, .memory = rhi::MemoryType::readback, .label = "back"})), up = upload(std::vector<std::uint32_t>(1024));
    const Buffer gpu = gpu_buffer(4096);
    CHECK(says(errors(device().buffer_descriptor(back)), "shaders cannot use readback buffer"));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.fill_buffer(back, 0, 4096, 1); }), "only be the target of a copy"));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.copy_buffer(back, 0, gpu, 0, 4096); }), "only be the target of a copy"));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.dispatch_indirect(back); }), "only be the target of a copy"));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.copy_buffer(gpu, 0, up, 0, 4096); }), "cannot write upload buffer"));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.fill_buffer(up, 0, 4096, 1); }), "cannot write upload buffer"));
    CHECK(says(rejected([&](rhi::CommandList& c) { c.update_buffer(up, 0, std::as_bytes(std::span("12345678", 8))); }), "cannot write upload buffer"));
    CHECK_FALSE(device().create_blas({.triangles = {{.vertices = back, .vertex_count = 3, .triangle_count = 1}}}).has_value());
    run([&](rhi::CommandList& c) { c.copy_buffer(up, 0, back, 0, 4096); });
}

TEST_CASE("a device ends its work and its logging even while a list is open") {
    aether::Logger log;
    std::optional<rhi::Device> d = ok(rhi::Device::create({.logger = &log}));
    const auto program = compile("busy.slang");
    const auto busy = ok(d->create_compute_pipeline(program, {.entry = "busy"}));
    auto sink = ok(d->create_buffer({.size = 65536 * 4})), out = ok(d->create_buffer({.size = 4, .memory = rhi::MemoryType::readback}));
    const auto seen = ok(d->map(out));
    auto open = ok(d->begin_commands());
    auto list = ok(d->begin_commands());
    list.bind_pipeline(busy);
    list.bind_block(0, BusyParams{.iterations = 4000, .result = ok(d->buffer_descriptor(sink)).value});
    list.dispatch(1024);
    list.barrier(Use::none, Use::copy_write);
    list.fill_buffer(sink, 0, 4, 0x5A);
    list.barrier(Use::copy_write, Use::copy_read);
    list.copy_buffer(sink, 0, out, 0, 4);
    const rhi::Submission s = ok(d->submit(std::move(list)));
    const bool running = !d->finished(s);
    WARN(running);  // otherwise this shows nothing
    d.reset();
    CHECK(seen[0] == std::byte{0x5A});  // `open` keeps the memory
}

// The driver itself does not stand two at once (see compile_turn), and only programs it has never seen show it.
TEST_CASE("two threads compile new programs at the same moment") {
    if (kD3D12) return skip("Metal's programs: they are text, which this changes");
    const rhi::ShaderProgram program = compile("busy.slang");
    const std::size_t number = program.code.find("1.7");
    REQUIRE(number != std::string::npos);
    const auto salt = static_cast<std::uint64_t>(std::chrono::system_clock::now().time_since_epoch().count()) / 1000 % 1'000'000'000;
    std::array<rhi::Device, 2> devices{ok(rhi::Device::create({.logger = &logger()})), ok(rhi::Device::create({.logger = &logger()}))};
    std::array<int, 2> made{};
    constexpr int kPrograms = 24;
    std::barrier together(2);
    const auto work = [&](std::size_t who) {
        for (int i = 0; i < kPrograms; ++i) {
            rhi::ShaderProgram fresh = program;
            fresh.code.replace(number, 3, std::format("1.{:09}{:02}7", salt, i));
            together.arrive_and_wait();
            if (devices[who].create_compute_pipeline(fresh, {.entry = "busy", .label = "busy"})) ++made[who];
        }
    };
    std::thread other(work, 1);
    work(0);
    other.join();
    CHECK(made[0] == kPrograms);
    CHECK(made[1] == kPrograms);
}

TEST_CASE("memory for uploads goes back after a burst of lists") {
    rhi::Device d = ok(rhi::Device::create({}));
    const auto staging = [&] { return d.memory()[rhi::MemoryCategory::staging].bytes; };
    auto target = ok(d.create_buffer({.size = 256}));
    const std::array<std::byte, 256> data{};
    std::vector<rhi::CommandList> lists;
    for (int i = 0; i < 400; ++i) {
        lists.push_back(ok(d.begin_commands()));
        lists.back().update_buffer(target, 0, data);
    }
    const std::uint64_t most = staging();
    for (auto& list : lists) ok(d.submit(std::move(list)));
    lists.clear();
    ok(d.wait_idle());
    const std::uint64_t after = staging();
    for (int i = 0; i < 300; ++i) {
        auto list = ok(d.begin_commands());
        list.update_buffer(target, 0, data);
        ok(d.wait(ok(d.submit(std::move(list)))));
    }
    MESSAGE("MiB in 400 open lists: ", most / 1048576, ", when they had finished: ", after / 1048576, ", after 300 more: ", staging() / 1048576);
    CHECK(most >= std::uint64_t{400} << 20);
    CHECK(after <= std::uint64_t{128} << 20);
    CHECK(staging() <= std::uint64_t{8} << 20);
}
