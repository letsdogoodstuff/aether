#include "gpu.h"

#include <objc/runtime.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>

#include "aether/platform/files.h"

namespace test {
namespace {

// While the GPU is being traced, MetalFX (macOS 26.6.1) asks its encoder for this number. The encoder of Metal's validation
// layer does not have it, so every upscale would fail, on a machine where tracing happens to be on. Only the tests add it,
// and only if it is missing: the engine reports the failure instead. The class exists only under MTL_DEBUG_LAYER.
void complete_validation_layer() {
    const Class encoder = objc_getClass("MTL4DebugComputeCommandEncoder");
    const SEL asked = sel_registerName("globalTraceObjectID");
    if (encoder == nullptr || class_getInstanceMethod(encoder, asked) != nullptr) return;
    class_addMethod(encoder, asked, reinterpret_cast<IMP>(+[](id self, SEL) { return reinterpret_cast<std::uint64_t>(self); }), "Q@:");
}

struct Context {
    Context() { complete_validation_layer(); }  // after the device, which loads that layer
    aether::Logger logger;
    aether::shader::Compiler compiler{{.cache_dir = std::filesystem::path(AETHER_TEST_BUILD_DIR) / "shader-cache", .module_dir = {}, .logger = &logger}};
    rhi::Device device = ok(rhi::Device::create({.logger = &logger}));
    struct Output {
        rhi::BufferHandle buffer;
        std::uint64_t size = 0;
        Buffer copy;
    };
    std::map<std::uint32_t, Output> outputs;  // of readback(), by the index of the handle, which is used again
};
Context& context() {
    static Context c;
    return c;
}

std::uint32_t crc32(std::string_view data) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) != 0 ? 0xEDB88320u ^ c >> 1 : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t c = ~0u;
    for (const char ch : data) c = table[(c ^ static_cast<unsigned char>(ch)) & 0xFF] ^ c >> 8;
    return ~c;
}
void big_endian(std::string& out, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(v >> shift);
}
void chunk(std::string& out, std::string_view type, std::string_view data) {
    big_endian(out, static_cast<std::uint32_t>(data.size()));
    const std::string body = std::string(type) + std::string(data);
    out += body;
    big_endian(out, crc32(body));
}

}  // namespace

rhi::Device& device() { return context().device; }
aether::Logger& logger() { return context().logger; }
aether::shader::Compiler& compiler() { return context().compiler; }
std::filesystem::path shader_path(std::string_view file) { return std::filesystem::path(AETHER_TEST_SHADER_DIR) / file; }

rhi::ShaderProgram compile(std::string_view file, std::vector<std::pair<std::string, std::string>> defines) {
    auto out = compiler().compile({.source = shader_path(file), .defines = std::move(defines)});
    for (const auto& d : out.diagnostics) MESSAGE(d.file, ":", d.line, ": ", d.message);
    REQUIRE(out.program.has_value());
    return std::move(*out.program);
}
Pipeline compute_pipeline(const rhi::ShaderProgram& program, std::string entry, rhi::IntersectionDesc intersection) {
    return ok(device().create_compute_pipeline(program, {.entry = entry, .intersection = std::move(intersection), .label = program.name + "." + entry}));
}
Pipeline compute_pipeline(std::string_view file, std::string entry) { return compute_pipeline(compile(file), std::move(entry)); }

Buffer upload(std::span<const std::byte> data, std::string label) {
    Buffer b = ok(device().create_buffer({.size = data.size(), .memory = rhi::MemoryType::upload, .label = std::move(label)}));
    std::memcpy(ok(device().map(b)).data(), data.data(), data.size());
    return b;
}
Buffer gpu_buffer(std::uint64_t size, std::string label) { return ok(device().create_buffer({.size = size, .label = std::move(label)})); }
Buffer readback(std::uint64_t size, std::string label) {
    Buffer b = gpu_buffer(size, std::move(label));
    run([&](rhi::CommandList& c) { c.fill_buffer(b, 0, (size + 3) / 4 * 4, 0); });
    context().outputs.insert_or_assign(b.get().index, Context::Output{b.get(), size, {}});
    return b;
}
std::span<std::byte> contents(const Buffer& buffer) {
    const auto it = context().outputs.find(buffer.get().index);
    if (it == context().outputs.end() || it->second.buffer != buffer.get()) return ok(device().map(buffer));
    Context::Output& out = it->second;
    if (!out.copy) out.copy = ok(device().create_buffer({.size = out.size, .memory = rhi::MemoryType::readback, .label = "copy of an output"}));
    run([&](rhi::CommandList& c) {
        c.barrier(Use::none, Use::copy_read);
        c.copy_buffer(buffer, 0, out.copy, 0, out.size);
    });
    return ok(device().map(out.copy));
}
Texture texture(rhi::TextureDesc desc) { return ok(device().create_texture(desc)); }
std::uint64_t address(rhi::BufferHandle buffer, std::uint64_t offset) { return ok(device().buffer_descriptor(buffer, offset)).value; }

rhi::Submission submit(const std::function<void(rhi::CommandList&)>& record, rhi::QueueType queue) {
    auto list = ok(device().begin_commands(queue, "test"));
    record(list);
    return ok(device().submit(std::move(list)));
}
void run(const std::function<void(rhi::CommandList&)>& record) { ok(device().wait(submit(record))); }
aether::Errors rejected(const std::function<void(rhi::CommandList&)>& record) {
    auto list = ok(device().begin_commands(rhi::QueueType::graphics, "bad"));
    record(list);
    return errors(device().submit(std::move(list)));
}

std::vector<std::byte> read_texture(rhi::TextureHandle handle, const rhi::TextureDesc& desc, Use use, std::uint32_t mip, std::uint32_t slice) {
    const std::uint32_t width = std::max(1u, desc.width >> mip), rows = rhi::row_count(desc.format, std::max(1u, desc.height >> mip));
    const std::uint32_t pitch = rhi::copy_row_pitch(desc.format, width), row = rhi::row_bytes(desc.format, width);
    const Buffer staging = ok(device().create_buffer({.size = std::uint64_t{pitch} * rows, .memory = rhi::MemoryType::readback, .label = "texture readback"}));
    run([&](rhi::CommandList& c) {
        c.barrier(handle, use, Use::copy_read, mip, 1);
        c.copy_texture_to_buffer(handle, mip, slice, staging, 0);
        c.barrier(handle, Use::copy_read, use, mip, 1);
    });
    const auto from = mapped<std::byte>(staging);
    std::vector<std::byte> out(std::size_t{row} * rows);
    for (std::size_t y = 0; y < rows; ++y) std::memcpy(out.data() + y * row, from.data() + y * pitch, row);
    return out;
}

void write_png(std::string_view name, std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba) {
    REQUIRE(rgba.size() == std::size_t{width} * height * 4);
    std::string rows;
    for (std::size_t y = 0; y < height; ++y) {
        rows += '\0';  // no filter
        rows.append(reinterpret_cast<const char*>(rgba.data()) + y * width * 4, std::size_t{width} * 4);
    }
    // zlib with stored blocks: large, but needs no compressor.
    std::string data = "\x78\x01";
    std::uint32_t a = 1, b = 0;
    for (const char ch : rows) {
        a = (a + static_cast<unsigned char>(ch)) % 65521;
        b = (b + a) % 65521;
    }
    for (std::size_t at = 0; at < rows.size(); at += 65535) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(65535, rows.size() - at));
        data += at + n == rows.size() ? '\1' : '\0';
        for (const std::uint32_t v : {n & 0xFF, n >> 8, ~n & 0xFF, ~n >> 8 & 0xFF}) data += static_cast<char>(v);
        data.append(rows, at, n);
    }
    big_endian(data, b << 16 | a);
    std::string header;
    big_endian(header, width);
    big_endian(header, height);
    header += std::string("\x08\x06\x00\x00\x00", 5);
    std::string png = "\x89PNG\r\n\x1a\n";
    chunk(png, "IHDR", header);
    chunk(png, "sRGB", std::string_view("\0", 1));
    chunk(png, "IDAT", data);
    chunk(png, "IEND", "");
    const std::filesystem::path folder = AETHER_TEST_OUTPUT_DIR;
    std::filesystem::create_directories(folder);
    ok(aether::platform::write_file_atomic(folder / (std::string(name) + ".png"), png));
}

double median(std::vector<double> values) {
    if (values.empty()) return 0;
    std::ranges::sort(values);
    return values[values.size() / 2];
}

}  // namespace test
