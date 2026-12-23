// Hot reload on the GPU.
#include <chrono>
#include <fstream>
#include <thread>

#include "../rhi/gpu.h"
#include "aether/shader/reload.h"

using namespace test;
namespace fs = std::filesystem;
namespace {

constexpr std::uint32_t kSize = 256;
const rhi::TextureDesc kImage{.format = rhi::Format::rgba8_unorm, .width = kSize, .height = kSize, .usage = rhi::TextureUsage::storage, .label = "image"};

std::string picture(std::string_view expression) {
    return std::string("import palette;\nstruct P { RWTexture2D<float4> image; }\nParameterBlock<P> p;\n[shader(\"compute\")][numthreads(8, 8, 1)]\nvoid draw(uint3 id : SV_DispatchThreadID)\n{\n"
                       "    float2 uv = float2(id.xy) / 256;\n    p.image[id.xy] = float4(") + std::string(expression) + ", 1);\n}\n";
}
void write(const fs::path& path, std::string_view text) { std::ofstream(path, std::ios::binary) << text; }

}  // namespace

TEST_CASE("a broken shader keeps the old image, and a fixed one replaces it") {
    const fs::path folder = fs::path(AETHER_TEST_BUILD_DIR) / "reload";
    fs::remove_all(folder);
    fs::create_directories(folder);
    const fs::path source = folder / "picture.slang", palette = folder / "palette.slang";
    write(palette, "module palette;\npublic float3 tint(float2 uv) { return float3(uv, 0.25); }\n");
    write(source, picture("tint(uv)"));

    aether::JobSystem jobs(2);
    aether::shader::Compiler compiler;  // no cache, so timings are real
    aether::shader::PipelineSet pipelines(compiler, jobs);
    const auto id = pipelines.add("picture", {.source = source}, [](const rhi::ShaderProgram& program) {
        return device().create_compute_pipeline(program, {.entry = "draw", .label = "picture"});
    });
    const auto reload = [&] {
        pipelines.wait();
        const auto events = pipelines.apply();
        REQUIRE(events.size() == 1);
        return events.front();
    };
    const auto edited = [&] {
        REQUIRE(pipelines.check_files() == 1);
        return reload();
    };
    const auto draw = [&] {
        const Texture image = texture(kImage);
        struct { rhi::Descriptor image; } block{ok(device().storage_descriptor(image))};
        run([&](rhi::CommandList& c) {
            c.barrier(image, Use::none, Use::compute_write);
            c.bind_pipeline(pipelines.get(id));
            c.bind_block(0, block);
            c.dispatch(kSize / 8, kSize / 8);
        });
        return read_texture_as<std::uint8_t>(image, kImage, Use::compute_write);
    };

    CHECK_FALSE(pipelines.get(id));
    const auto first = reload();
    REQUIRE(first.replaced);
    const rhi::PipelineHandle working = pipelines.get(id);
    const auto before = draw();
    write_png("reload_1_before", kSize, kSize, before);
    CHECK(pipelines.check_files() == 0);

    // Rejected by Slang.
    write(source, picture("tint(uvw)"));
    auto event = edited();
    CHECK_FALSE(event.replaced);
    REQUIRE_FALSE(event.diagnostics.empty());
    const auto& d = event.diagnostics.front();
    CHECK(d.file == source.string());
    CHECK(d.line == 8);
    CHECK(d.message.contains("uvw"));
    MESSAGE(d.file, ":", d.line, ":", d.column, ": ", d.message);
    CHECK(pipelines.get(id) == working);
    const auto broken = draw();
    CHECK(broken == before);
    write_png("reload_2_broken_keeps_old", kSize, kSize, broken);
    CHECK(pipelines.check_files() == 0);  // a failure is not retried until something changes

    // Accepted by Slang, rejected by Metal: the native text is wrong. The position is that of the Slang file.
    write(source, picture("tint(uv) * bad(uv.x)") + "float bad(float x) { __target_switch { case metal: __intrinsic_asm \"no_such_function($0)\"; } }\n");
    event = edited();
    CHECK_FALSE(event.replaced);
    REQUIRE_FALSE(event.diagnostics.empty());
    CHECK(event.diagnostics.front().message.contains("no_such_function"));
    CHECK(event.diagnostics.front().file == source.string());
    CHECK(event.diagnostics.front().line == 8);
    CHECK(draw() == before);

    write(source, picture("1 - tint(uv)"));
    event = edited();
    CHECK(event.replaced);
    CHECK(pipelines.get(id) != working);
    const auto fixed = draw();
    write_png("reload_3_fixed", kSize, kSize, fixed);
    CHECK(fixed != before);
    CHECK(fixed[2] == 255 - before[2]);

    // An imported module is watched too.
    write(palette, "module palette;\npublic float3 tint(float2 uv) { return float3(1, 0, 1); }\n");
    event = edited();
    CHECK(event.replaced);
    CHECK(draw()[1] == 255);
    MESSAGE("reload took ", event.milliseconds, " ms");

    // Touching a file without changing it does nothing.
    fs::last_write_time(source, fs::file_time_type::clock::now());
    CHECK(pipelines.check_files() == 0);
    fs::remove_all(folder);
}

TEST_CASE("compiles leave the calling thread free") {
    const fs::path folder = fs::path(AETHER_TEST_BUILD_DIR) / "reload-async";
    fs::remove_all(folder);
    fs::create_directories(folder);
    aether::JobSystem jobs(2);
    aether::shader::Compiler compiler;
    aether::shader::PipelineSet pipelines(compiler, jobs);
    write(folder / "palette.slang", "module palette;\npublic float3 tint(float2 uv) { return float3(uv, 0); }\n");
    const auto begin = std::chrono::steady_clock::now();
    const auto ms = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count(); };
    for (int i = 0; i < 8; ++i) {
        const fs::path source = folder / ("p" + std::to_string(i) + ".slang");
        write(source, picture("tint(uv) * " + std::to_string(i) + ".5"));
        pipelines.add("p", {.source = source}, [](const rhi::ShaderProgram& program) { return device().create_compute_pipeline(program, {.entry = "draw"}); });
    }
    const double queued = ms();
    std::size_t done = 0;
    double longest = 0;
    while (done < 8 && ms() < 30000) {
        const double at = ms();
        for (const auto& event : pipelines.apply()) done += event.replaced;
        pipelines.check_files();
        longest = std::max(longest, ms() - at);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    MESSAGE("queued in ", queued, " ms, all ready after ", ms(), " ms, longest poll ", longest, " ms");
    CHECK(done == 8);
    CHECK(queued < ms() / 4);
    fs::remove_all(folder);
}
