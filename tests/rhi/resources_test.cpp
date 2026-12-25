// Handles, lifetime, memory, copies and capabilities.
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#include "gpu.h"

using namespace test;
using aether::ErrorCode;
namespace {

constexpr rhi::TextureUsage kAll = rhi::TextureUsage::sampled | rhi::TextureUsage::storage | rhi::TextureUsage::attachment;
struct TextureParams { rhi::Descriptor source, target, sampler; std::uint64_t pad = 0; std::array<float, 4> value{}; };

ErrorCode code(const aether::Errors& e) { return e.front().code; }

// Keeps the GPU busy for some milliseconds, then copies `from` to `to`.
void slow_copy(rhi::CommandList& c, rhi::PipelineHandle busy, rhi::BufferHandle sink, rhi::BufferHandle from, rhi::BufferHandle to, std::uint64_t size) {
    c.bind_pipeline(busy);
    c.bind_block(0, BusyParams{.iterations = 20000, .result = address(sink)});
    c.dispatch(1024);
    c.barrier(Use::compute_write, Use::copy_read | Use::copy_write);
    c.copy_buffer(from, 0, to, 0, size);
}

}  // namespace

TEST_CASE("stale handles of every kind are reported errors") {
    rhi::Device& d = device();
    Buffer buffer = gpu_buffer(256);
    Texture tex = texture({.format = rhi::Format::rgba8_unorm, .width = 4, .height = 4, .label = "t"});
    auto heap = ok(d.create_heap({.size = 1 << 20}));
    auto sampler = ok(d.create_sampler({}));
    Pipeline pipeline = compute_pipeline("sync.slang", "step");
    const rhi::BufferHandle b = buffer;
    const rhi::TextureHandle t = tex;
    const rhi::HeapHandle h = heap;
    const rhi::SamplerHandle s = sampler;
    const rhi::PipelineHandle p = pipeline;
    buffer.reset();
    tex.reset();
    heap.reset();
    sampler.reset();
    pipeline.reset();
    CHECK_FALSE(buffer);
    // New objects take the same slots; the old handles must not reach them.
    const Buffer other = gpu_buffer(256);
    CHECK(other.get().index == b.index);
    CHECK(other.get() != b);

    CHECK(code(errors(d.map(b))) == ErrorCode::not_found);
    CHECK(code(errors(d.buffer_descriptor(b))) == ErrorCode::not_found);
    CHECK(code(errors(d.texture_descriptor(t))) == ErrorCode::not_found);
    CHECK(code(errors(d.sampler_descriptor(s))) == ErrorCode::not_found);
    CHECK(code(errors(d.intersection_table(p))) == ErrorCode::not_found);
    CHECK(code(errors(d.create_placed_texture({.format = rhi::Format::rgba8_unorm, .width = 4, .height = 4}, h, 0))) == ErrorCode::not_found);
    CHECK(code(errors(d.set_resident(b, false))) == ErrorCode::not_found);
    CHECK(code(rejected([&](rhi::CommandList& c) { c.fill_buffer(b, 0, 16, 1); })) == ErrorCode::not_found);
    CHECK(code(rejected([&](rhi::CommandList& c) { c.barrier(t, Use::none, Use::copy_write); })) == ErrorCode::not_found);
    CHECK(code(rejected([&](rhi::CommandList& c) { c.bind_pipeline(p); })) == ErrorCode::not_found);
    CHECK(code(rejected([&](rhi::CommandList& c) { c.fill_buffer({}, 0, 16, 1); })) == ErrorCode::not_found);
    CHECK(code(rejected([&](rhi::CommandList& c) { c.fill_buffer({.index = 1u << 30, .generation = 1}, 0, 16, 1); })) == ErrorCode::not_found);
}

TEST_CASE("destruction waits for the GPU") {
    ok(device().wait_idle());
    const std::uint64_t before = device().memory().total;
    const Pipeline busy = compute_pipeline("busy.slang", "busy");
    const Buffer sink = gpu_buffer(65536 * 4);
    constexpr std::uint64_t size = 8 << 20;
    Buffer source = gpu_buffer(size, "short-lived");
    const Buffer out = readback(size);
    run([&](rhi::CommandList& c) { c.fill_buffer(source, 0, size, 0x5A); });
    const rhi::Submission s = submit([&](rhi::CommandList& c) { slow_copy(c, busy, sink, source, out, size); });
    source.reset();
    const bool still_running = !device().finished(s);
    const rhi::MemoryReport during = device().memory();
    if (still_running) CHECK(during.awaiting_release >= size);
    WARN(still_running);
    // Memory that was reused too early would be overwritten here.
    const Buffer other = gpu_buffer(size);
    submit([&](rhi::CommandList& c) { c.fill_buffer(other, 0, size, 0xFF); }, rhi::QueueType::compute);
    ok(device().wait_idle());
    CHECK(std::ranges::all_of(mapped<std::uint8_t>(out), [](std::uint8_t v) { return v == 0x5A; }));
    CHECK(device().memory().awaiting_release == 0);
    CHECK(device().memory().total >= before);
}

TEST_CASE("an unsubmitted list keeps what it could use, and dropping it releases that") {
    ok(device().wait_idle());
    Buffer b = gpu_buffer(1 << 20);
    {
        auto list = ok(device().begin_commands());
        list.fill_buffer(b, 0, 1 << 20, 1);
        b.reset();
        CHECK(device().memory().awaiting_release >= 1 << 20);
        ok(device().wait(ok(device().submit(std::move(list)))));  // the recorded command still works
    }
    Buffer b2 = gpu_buffer(1 << 20);
    {
        auto list = ok(device().begin_commands());
        list.fill_buffer(b2, 0, 1 << 20, 1);
        b2.reset();
        CHECK(device().memory().awaiting_release >= 1 << 20);
    }
    CHECK(device().memory().awaiting_release == 0);
}

TEST_CASE("objects may outlive their device") {
    Buffer b;
    {
        rhi::Device d = ok(rhi::Device::create());
        b = ok(d.create_buffer({.size = 64}));
        CHECK(b);
        CHECK(d.memory()[rhi::MemoryCategory::general].count == 1);
    }
    b.reset();
    CHECK_FALSE(b);
}

TEST_CASE("placed textures share memory") {
    const rhi::TextureDesc desc{.format = rhi::Format::rgba16_float, .width = 512, .height = 512, .usage = kAll, .label = "alias"};
    const rhi::Footprint size = ok(device().footprint(desc));
    CHECK(size.size >= 512 * 512 * 8);
    const std::uint64_t before = device().memory()[rhi::MemoryCategory::transient].bytes;
    const auto heap = ok(device().create_heap({.size = size.size, .label = "transient"}));
    const Texture a = ok(device().create_placed_texture(desc, heap, 0)), b = ok(device().create_placed_texture(desc, heap, 0));
    const std::uint64_t used = device().memory()[rhi::MemoryCategory::transient].bytes - before;
    CHECK(used >= size.size);
    CHECK(used < size.size * 3 / 2);  // one allocation for two textures
    const rhi::ShaderProgram program = compile("textures.slang");
    const Pipeline fill = compute_pipeline(program, "fill"), add = compute_pipeline(program, "add");
    const Texture result = texture(desc);
    const auto smp = ok(device().create_sampler({}));
    const auto params = [&](rhi::TextureHandle from, rhi::TextureHandle to, float value) {
        return TextureParams{.source = ok(device().texture_descriptor(from)), .target = ok(device().storage_descriptor(to)),
                             .sampler = ok(device().sampler_descriptor(smp)), .value = {value, value, value, value}};
    };
    const auto pass = [&](rhi::CommandList& c, const Pipeline& p, const TextureParams& block) {
        c.bind_pipeline(p);
        c.bind_block(0, block);
        c.dispatch(64, 64);
    };
    // Each round: write A, add it into the result, write B over the same memory, add that.
    run([&](rhi::CommandList& c) {
        const Texture other = texture(desc);
        c.barrier(result, Use::none, Use::compute_write);
        c.barrier(other, Use::none, Use::compute_write);
        for (int round = 0; round < 8; ++round) {
            c.activate(a, Use::compute_read, Use::compute_write);
            pass(c, fill, params(b, a, static_cast<float>(round)));
            c.barrier(a, Use::compute_write, Use::compute_read);
            pass(c, add, params(a, other, 1));
            c.activate(b, Use::compute_read, Use::compute_write);
            pass(c, fill, params(a, b, 100));
            c.barrier(b, Use::compute_write, Use::compute_read);
            c.barrier(other, Use::compute_write, Use::compute_read);
            pass(c, add, params(other, result, static_cast<float>(-round)));
            c.barrier(other, Use::compute_read, Use::compute_write);
            c.barrier(Use::compute_write, Use::compute_write);
        }
        pass(c, add, params(b, other, 0));
        c.barrier(other, Use::compute_write, Use::copy_read);
        c.barrier(result, Use::compute_write, Use::copy_write);
        c.copy_texture(other, result);
    });
    for (const _Float16 v : read_texture_as<_Float16>(result, desc, Use::copy_write))
        if (static_cast<float>(v) != 100) FAIL_CHECK("aliased memory was mixed up: ", static_cast<float>(v));
    CHECK(code(errors(device().create_placed_texture(desc, heap, size.alignment))) == ErrorCode::invalid_value);
}

TEST_CASE("textures of every kind round-trip through upload, copy and readback") {
    const std::vector<rhi::TextureDesc> descs{
        {.format = rhi::Format::rgba8_unorm, .width = 33, .height = 17, .mips = 6, .usage = kAll, .label = "2d"},
        {.format = rhi::Format::r8_unorm, .width = 5, .height = 3, .label = "narrow"},
        {.kind = rhi::TextureKind::d2_array, .format = rhi::Format::rg16_float, .width = 16, .height = 8, .depth_or_layers = 5, .mips = 3, .label = "array"},
        {.kind = rhi::TextureKind::cube, .format = rhi::Format::rgb10a2_unorm, .width = 16, .height = 16, .depth_or_layers = 6, .mips = 5, .label = "cube"},
        {.kind = rhi::TextureKind::d3, .format = rhi::Format::r32_float, .width = 12, .height = 9, .depth_or_layers = 7, .mips = 2, .label = "volume"}};
    for (const rhi::TextureDesc& desc : descs) {
        CAPTURE(desc.label);
        const Texture a = texture(desc), b = texture(desc);
        const auto data = [&](std::uint32_t mip, std::uint32_t slice) {
            std::vector<std::byte> bytes(std::size_t{std::max(1u, desc.width >> mip)} * std::max(1u, desc.height >> mip) * rhi::bytes_per_pixel(desc.format));
            for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::byte>((i * 7 + mip * 31 + slice * 101) % 120);
            return bytes;
        };
        const auto slices = [&](std::uint32_t mip) { return desc.kind == rhi::TextureKind::d3 ? std::max(1u, desc.depth_or_layers >> mip) : desc.depth_or_layers; };
        run([&](rhi::CommandList& c) {
            c.barrier(a, Use::none, Use::copy_write);
            c.barrier(b, Use::none, Use::copy_write);
            for (std::uint32_t mip = 0; mip < desc.mips; ++mip)
                for (std::uint32_t slice = 0; slice < slices(mip); ++slice) c.upload_texture(a, mip, slice, data(mip, slice));
            c.barrier(a, Use::copy_write, Use::copy_read);
            c.copy_texture(a, b);
        });
        int wrong = 0;
        for (std::uint32_t mip = 0; mip < desc.mips; ++mip)
            for (std::uint32_t slice = 0; slice < slices(mip); ++slice) wrong += read_texture(b, desc, Use::copy_write, mip, slice) != data(mip, slice);
        CHECK(wrong == 0);
    }
}

TEST_CASE("evicted resources come back, and using them meanwhile is an error") {
    const Buffer b = gpu_buffer(4096), out = readback(4096);
    run([&](rhi::CommandList& c) { c.fill_buffer(b, 0, 4096, 9); });
    ok(device().set_resident(b, false));
    CHECK(code(rejected([&](rhi::CommandList& c) { c.copy_buffer(b, 0, out, 0, 4096); })) == ErrorCode::conflict);
    ok(device().set_resident(b, true));
    run([&](rhi::CommandList& c) { c.copy_buffer(b, 0, out, 0, 4096); });
    CHECK(mapped<std::uint8_t>(out)[4095] == 9);
}

TEST_CASE("an eviction waits for uses recorded after an earlier one was undone") {
    const Pipeline busy = compute_pipeline("busy.slang", "busy");
    const Buffer sink = gpu_buffer(65536 * 4);
    constexpr std::uint64_t size = 64 << 20;
    const Buffer b = gpu_buffer(size, "evicted twice"), out = readback(size);
    run([&](rhi::CommandList& c) { c.fill_buffer(b, 0, size, 0x5A); });
    const auto spin = [&](rhi::CommandList& c) {
        c.bind_pipeline(busy);
        c.bind_block(0, BusyParams{.iterations = 10000, .result = address(sink)});
        c.dispatch(1024);
        c.barrier(Use::compute_write, Use::compute_write);
    };
    const rhi::Submission first = submit(spin);
    ok(device().set_resident(b, false));
    ok(device().set_resident(b, true));
    const rhi::Submission second = submit([&](rhi::CommandList& c) { 
        for (int i = 0; i < 8; ++i) spin(c);
        c.barrier(Use::compute_write, Use::copy_read);
        c.copy_buffer(b, 0, out, 0, size);
    });
    ok(device().set_resident(b, false));
    ok(device().wait(first));
    const std::uint64_t resident = device().memory().resident;
    WARN_FALSE(device().finished(second));
    if (!device().finished(second)) CHECK(resident >= size * 2);
    ok(device().wait(second));
    CHECK(device().memory().resident < resident);
    CHECK(std::ranges::all_of(mapped<std::uint8_t>(out), [](std::uint8_t v) { return v == 0x5A; }));
}

TEST_CASE("memory goes back to the system without another submit") {
    ok(device().wait_idle());
    const std::uint64_t before = device().memory().driver_allocated;
    Buffer b = gpu_buffer(256 << 20);
    run([&](rhi::CommandList& c) { c.fill_buffer(b, 0, 256 << 20, 1); });
    CHECK(device().memory().driver_allocated >= before + (256 << 20));
    b.reset();
    CHECK(device().memory().driver_allocated < before + (64 << 20));
}

TEST_CASE("who makes memory waits until it is resident, not who submits next") {
    if (kD3D12) return skip("Metal's residency sets");
    using Clock = std::chrono::steady_clock;
    const auto ms_since = [](Clock::time_point begin) { return std::chrono::duration<double, std::milli>(Clock::now() - begin).count(); };
    constexpr std::uint64_t size = 256 << 20;
    const Buffer out = readback(256);
    std::vector<double> making, submitting;
    for (int round = 0; round < 5; ++round) {
        Buffer made;
        std::thread([&] {
            const auto begin = Clock::now();
            made = gpu_buffer(size, "from another thread");
            making.push_back(ms_since(begin));
        }).join();
        auto list = ok(device().begin_commands());
        const std::uint8_t value = static_cast<std::uint8_t>(17 + round);
        list.fill_buffer(made, size - 256, 256, value);
        list.barrier(Use::copy_write, Use::copy_read);
        list.copy_buffer(made, size - 256, out, 0, 256);
        const auto begin = Clock::now();
        const rhi::Submission first_use = ok(device().submit(std::move(list)));
        submitting.push_back(ms_since(begin));
        ok(device().wait(first_use));
        CHECK(std::ranges::all_of(mapped<std::uint8_t>(out), [&](std::uint8_t v) { return v == value; }));
    }
    MESSAGE("256 MB: ", median(making), " ms where it is made, ", median(submitting), " ms where it is first used");
    CHECK(median(submitting) < median(making) / 4);
}

TEST_CASE("memory from another thread can be used at once, while lists go on here") {
    constexpr std::uint32_t kRounds = 24;
    constexpr std::uint64_t size = 24 << 20;
    const Buffer out = readback(kRounds * 256);
    std::mutex mutex;
    std::vector<Buffer> ready;
    std::atomic<bool> over = false;
    std::thread maker([&] {
        for (std::uint32_t i = 0; i < kRounds; ++i) {
            Buffer made = gpu_buffer(size, "from another thread");
            const Buffer dropped = gpu_buffer(size, "never used");
            const std::lock_guard lock(mutex);
            ready.push_back(std::move(made));
        }
        over = true;
    });
    std::uint32_t used = 0;
    while (used < kRounds) {
        Buffer made;
        const bool last_look = over;
        {
            const std::lock_guard lock(mutex);
            if (!ready.empty()) {
                made = std::move(ready.back());
                ready.pop_back();
            }
        }
        if (!made && last_look) break;
        auto list = ok(device().begin_commands());
        if (made) {
            list.fill_buffer(made, size - 256, 256, static_cast<std::uint8_t>(used + 1));
            list.barrier(Use::copy_write, Use::copy_read);
            list.copy_buffer(made, size - 256, out, std::uint64_t{used++} * 256, 256);
        }
        const rhi::Submission submission = ok(device().submit(std::move(list)));
        if (!made) ok(device().wait(submission));
    }
    maker.join();
    ok(device().wait_idle());
    CHECK(used == kRounds);
    const auto got = mapped<std::uint8_t>(out);
    std::uint32_t wrong = 0;
    for (std::uint32_t i = 0; i < got.size(); ++i) wrong += got[i] != i / 256 + 1;
    CHECK(wrong == 0);
}

TEST_CASE("a large upload does not keep its staging memory") {
    ok(device().wait_idle());
    const std::uint64_t before = device().memory()[rhi::MemoryCategory::staging].bytes;
    const Buffer target = gpu_buffer(1 << 20);
    const std::vector<std::byte> data(1 << 20, std::byte{7});
    run([&](rhi::CommandList& c) {
        for (int i = 0; i < 128; ++i) {
            c.update_buffer(target, 0, data);
            c.barrier(Use::copy_write, Use::copy_write);
        }
        CHECK(device().memory()[rhi::MemoryCategory::staging].bytes >= before + (127 << 20));
    });
    CHECK(device().memory()[rhi::MemoryCategory::staging].bytes <= before + (17 << 20));
}

TEST_CASE("what loading needed for uploads goes back, and what keeps coming is not made anew") {
    rhi::Device d = ok(rhi::Device::create({}));
    const auto staging = [&] { return d.memory()[rhi::MemoryCategory::staging].bytes; };
    auto target = ok(d.create_buffer({.size = 4 << 20}));
    const std::vector<std::byte> large(4 << 20, std::byte{7}), small(256, std::byte{1});
    const auto send = [&](const std::vector<std::byte>& data, int times) {
        auto list = ok(d.begin_commands());
        for (int i = 0; i < times; ++i) {
            list.update_buffer(target, 0, data);
            list.barrier(Use::copy_write, Use::copy_write);
        }
        ok(d.wait(ok(d.submit(std::move(list)))));
    };
    // What a list needs that uploads nothing: with D3D12 the buffer that its times come back in.
    ok(d.wait(ok(d.submit(ok(d.begin_commands())))));
    ok(d.wait_idle());
    const rhi::MemoryUse empty = d.memory()[rhi::MemoryCategory::staging];
    MESSAGE("staging memory of an empty list: ", empty.bytes, " bytes in ", empty.count, " buffers");
    CHECK(empty.bytes <= 64 << 10);
    send(large, 3);  // loading
    ok(d.wait_idle());
    CHECK(staging() >= 12 << 20);
    for (int i = 0; i < 100; ++i) send(small, 1);  // frames
    ok(d.wait_idle());
    CHECK(staging() <= empty.bytes + (1 << 20));
    // Streaming: one large upload every few frames keeps its block.
    send(large, 1);
    for (int i = 0; i < 10; ++i) send(small, 1);
    ok(d.wait_idle());
    const std::uint64_t with_block = staging();
    CHECK(with_block >= 5 << 20);
    for (int round = 0; round < 10; ++round) {
        send(large, 1);
        for (int i = 0; i < 10; ++i) send(small, 1);
    }
    ok(d.wait_idle());
    CHECK(staging() == with_block);
}

TEST_CASE("memory is counted by category") {
    ok(device().wait_idle());
    const rhi::MemoryReport before = device().memory();
    {
        const Buffer geometry = ok(device().create_buffer({.size = 3 << 20, .category = rhi::MemoryCategory::geometry}));
        const Texture target = texture({.format = rhi::Format::rgba8_unorm, .width = 1024, .height = 1024, .category = rhi::MemoryCategory::render_target});
        const rhi::MemoryReport now = device().memory();
        CHECK(now[rhi::MemoryCategory::geometry].bytes - before[rhi::MemoryCategory::geometry].bytes >= 3 << 20);
        CHECK(now[rhi::MemoryCategory::render_target].bytes - before[rhi::MemoryCategory::render_target].bytes >= 4 << 20);
        CHECK(now[rhi::MemoryCategory::geometry].count == before[rhi::MemoryCategory::geometry].count + 1);
        std::uint64_t sum = 0;
        for (const rhi::MemoryUse& use : now.categories) sum += use.bytes;
        CHECK(sum == now.total);
        CHECK(now.driver_allocated >= now.total / 2);
        CHECK(now.budget > 0);
    }
    CHECK(device().memory().total == before.total);
}

TEST_CASE("missing capabilities are errors, not crashes") {
    using C = rhi::Capability;
    rhi::Device d = ok(rhi::Device::create({.disable = {C::ray_query, C::intersection_functions, C::mesh_shaders, C::compute_queue, C::temporal_upscaler, C::bc_textures}}));
    CHECK(d.capabilities().empty());
    const auto missing = [](const aether::Errors& e, C c) { return e.front().code == ErrorCode::capability_missing && e.front().path == to_string(c); };
    CHECK(missing(errors(d.create_tlas({.max_instances = 1})), C::ray_query));
    CHECK(missing(errors(d.create_blas({})), C::ray_query));
    CHECK(missing(errors(d.create_upscaler({.input_width = 64, .input_height = 64, .output_width = 128, .output_height = 128})), C::temporal_upscaler));
    CHECK(missing(errors(d.create_graphics_pipeline(compile("mesh.slang"), {.mesh = "meshMain", .fragment = "fragmentMain", .colors = {{rhi::Format::rgba8_unorm}}})), C::mesh_shaders));
    CHECK(missing(errors(d.create_compute_pipeline(compile("sync.slang"), {.entry = "step", .intersection = {.function = "f"}})), C::intersection_functions));
    CHECK(missing(errors(d.begin_commands(rhi::QueueType::compute)), C::compute_queue));
    CHECK(missing(errors(d.create_texture({.format = rhi::Format::bc7_unorm, .width = 4, .height = 4})), C::bc_textures));
    CHECK(missing(errors(d.footprint({.format = rhi::Format::bc1_srgb, .width = 4, .height = 4})), C::bc_textures));
}

TEST_CASE("invalid descriptions are errors") {
    rhi::Device& d = device();
    const rhi::ShaderProgram program = compile("sync.slang");
    CHECK(code(errors(d.create_buffer({}))) == ErrorCode::invalid_value);
    CHECK(code(errors(d.create_buffer({.size = 1ull << 50}))) == ErrorCode::limit_exceeded);
    CHECK(code(errors(d.create_texture({.width = 4}))) == ErrorCode::invalid_value);
    CHECK(code(errors(d.create_texture({.format = rhi::Format::rgba8_unorm, .width = 1u << 20}))) == ErrorCode::invalid_value);
    CHECK(code(errors(d.create_texture({.format = rhi::Format::rgba8_unorm, .width = 4, .height = 4, .mips = 4}))) == ErrorCode::invalid_value);
    CHECK(code(errors(d.create_compute_pipeline(program, {.entry = "nope"}))) == ErrorCode::invalid_value);
    CHECK(code(errors(d.create_graphics_pipeline(program, {.vertex = "step"}))) == ErrorCode::invalid_value);
    CHECK(code(errors(d.create_swapchain({}))) == ErrorCode::invalid_value);
    CHECK(code(errors(d.map(gpu_buffer(64)))) == ErrorCode::invalid_value);

    struct Wrong { std::uint64_t from, to; float count; std::uint32_t extra; };
    const auto e = errors(rhi::check_block(*program.binding("chain"), sizeof(Wrong), {AETHER_HOST_FIELD(Wrong, to), AETHER_HOST_FIELD(Wrong, count), AETHER_HOST_FIELD(Wrong, extra)}));
    CHECK(has_path(e, "chain.from"));
    CHECK(has_path(e, "chain.extra"));
    CHECK(e.size() == 2);
}

TEST_CASE("several threads create, record, submit and destroy") {
    const Pipeline step = compute_pipeline("sync.slang", "step");
    std::atomic<int> wrong = 0;
    std::vector<std::thread> threads;
    for (std::uint32_t id = 0; id < 6; ++id)
        threads.emplace_back([&, id] {
            rhi::Device& d = device();
            for (std::uint32_t round = 0; round < 40; ++round) {
                auto a = d.create_buffer({.size = 4096}), b = d.create_buffer({.size = 4096}), out = d.create_buffer({.size = 4096, .memory = rhi::MemoryType::readback});
                auto list = d.begin_commands(id % 2 == 0 ? rhi::QueueType::graphics : rhi::QueueType::compute);
                if (!a || !b || !out || !list) { ++wrong; return; }
                struct { rhi::Descriptor from, to; std::uint32_t count = 1024, pad = 0; } block{d.buffer_descriptor(*a).value_or(rhi::Descriptor{}), d.buffer_descriptor(*b).value_or(rhi::Descriptor{})};
                list->fill_buffer(*a, 0, 4096, static_cast<std::uint8_t>(id + 1));
                list->barrier(Use::copy_write, Use::compute_read);
                list->bind_pipeline(step);
                list->bind_block(0, block);
                list->dispatch(16);
                list->barrier(Use::compute_write, Use::copy_read);
                list->copy_buffer(*b, 0, *out, 0, 4096);
                const auto s = d.submit(std::move(*list));
                a->reset();  // still in use
                if (!s || !d.wait(*s)) { ++wrong; return; }
                const auto data = d.map(*out);
                std::uint32_t value = 0;
                if (data) std::memcpy(&value, data->data() + 400, 4);
                wrong += value != (id + 1) * 0x01010101u + 1;
            }
        });
    for (std::thread& t : threads) t.join();
    CHECK(wrong == 0);
}

// Not part of any run: shows that the shader validation pass can fail. See CMakeLists.txt.
TEST_CASE("deliberate out-of-bounds write" * doctest::skip()) {
    const Pipeline step = compute_pipeline("sync.slang", "step");
    const Buffer small = gpu_buffer(256), from = gpu_buffer(65536);
    struct { rhi::Descriptor from, to; std::uint32_t count = 16384, pad = 0; } block{ok(device().buffer_descriptor(from)), ok(device().buffer_descriptor(small))};
    run([&](rhi::CommandList& c) {
        c.bind_pipeline(step);
        c.bind_block(0, block);
        c.dispatch(256);
    });
}
