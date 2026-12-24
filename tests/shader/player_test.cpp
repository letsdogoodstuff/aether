// The shipped Player's path: a package built with the engine, no Slang in the process.
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <windows.h>
#endif

#include "aether/rhi/device.h"
#include "aether/shader/package.h"
#include "support.h"

using namespace aether;

namespace {
bool has_slang() {
#if defined(__APPLE__)
    for (std::uint32_t i = 0; i < _dyld_image_count(); ++i)
        if (std::string_view(_dyld_get_image_name(i)).contains("libslang")) return true;
    return false;
#else
    return GetModuleHandleA("slang-compiler.dll") != nullptr;
#endif
}
}  // namespace

TEST_CASE("a prebuilt package loads and runs without Slang") {
    const rhi::ShaderProgram program = test::ok(shader::load_package(AETHER_TEST_PACKAGE));
#if defined(__APPLE__)
    CHECK(program.format == rhi::ShaderFormat::metallib);
#else
    CHECK(program.format == rhi::ShaderFormat::dxil);
#endif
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

    CHECK_FALSE(has_slang());
    CHECK(test::errors(shader::load_package("/nonexistent.shader")).front().code == ErrorCode::not_found);
}
