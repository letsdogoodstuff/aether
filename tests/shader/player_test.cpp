// The shipped Player's path: a package built with the engine, no Slang in the process.
#include <mach-o/dyld.h>

#include "aether/rhi/device.h"
#include "aether/shader/package.h"
#include "support.h"

using namespace aether;

TEST_CASE("a prebuilt metallib loads and runs without Slang") {
    const rhi::ShaderProgram program = test::ok(shader::load_package(AETHER_TEST_PACKAGE));
    CHECK(program.format == rhi::ShaderFormat::metallib);
    rhi::Device device = test::ok(rhi::Device::create());
    const auto pipeline = test::ok(device.create_compute_pipeline(program, {.entry = "multiply"}));
    const auto output = test::ok(device.create_buffer({.size = 64})), copy = test::ok(device.create_buffer({.size = 64, .memory = rhi::MemoryType::readback}));
    struct { rhi::Descriptor result; std::uint32_t factor = 7, pad = 0; } block{test::ok(device.buffer_descriptor(output))};
    auto commands = test::ok(device.begin_commands());
    commands.bind_pipeline(pipeline);
    commands.bind_block(0, block);
    commands.dispatch(1);
    commands.barrier(rhi::Use::compute_write, rhi::Use::copy_read);
    commands.copy_buffer(output, 0, copy, 0, 64);
    test::ok(device.wait(test::ok(device.submit(std::move(commands)))));
    const auto bytes = test::ok(device.map(copy));
    for (std::uint32_t i = 0; i < 16; ++i) CHECK(reinterpret_cast<const std::uint32_t*>(bytes.data())[i] == i * 7);

    for (std::uint32_t i = 0; i < _dyld_image_count(); ++i) CHECK_FALSE(std::string_view(_dyld_get_image_name(i)).contains("libslang"));
    CHECK(test::errors(shader::load_package("/nonexistent.shader")).front().code == ErrorCode::not_found);
}
