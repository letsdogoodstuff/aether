// Pipelines that are compiled before a program starts: DeviceDesc::ready.
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "aether/shader/pipelines.h"
#include "gpu.h"
#include "system.h"

using namespace test;
namespace fs = std::filesystem;

namespace {

std::string contents_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}
void put(const fs::path& file, std::string_view bytes) { std::ofstream(file, std::ios::binary) << bytes; }

// As a build makes them.
rhi::ShaderProgram metallib(std::string_view file) {
    auto out = compiler().compile({.source = shader_path(file), .format = rhi::ShaderFormat::metallib});
    for (const auto& d : out.diagnostics) MESSAGE(d.file, ":", d.line, ": ", d.message);
    REQUIRE(out.program.has_value());
    return std::move(*out.program);
}

// Two for compute, of which one has an intersection function, and one that draws. The labels are their entry points.
struct Programs {
    rhi::ShaderProgram compute = metallib("compute.slang"), raster = metallib("raster.slang"), trace = metallib("trace.slang");

    std::vector<Pipeline> make(rhi::Device& on, bool with_trace = true) const {
        std::vector<Pipeline> out;
        out.push_back(ok(on.create_compute_pipeline(compute, {.entry = "computeMain", .label = "computeMain"})));
        out.push_back(ok(on.create_graphics_pipeline(raster, {.vertex = "vertexMain", .fragment = "fragmentMain",
            .vertex_attributes = {{rhi::Format::rg32_float, 0}, {rhi::Format::rg32_float, 8}}, .vertex_stride = 16,
            .colors = {{rhi::Format::rgba32_float}}, .cull = rhi::CullMode::none, .label = "raster"})));
        if (with_trace) out.push_back(ok(on.create_compute_pipeline(trace, {.entry = "closest_alpha", .intersection = {.function = "aether_alpha_intersection"}, .label = "closest_alpha"})));
        return out;
    }
};

// What a new device takes of what is ready, and what it logs about it.
struct Start {
    rhi::PipelineReport made;
    std::string said;
};
Start start(const Programs& programs, const fs::path& folder, const fs::path& cache) {
    aether::Logger log;
    rhi::Device device = ok(rhi::Device::create({.logger = &log, .label = "game", .ready = {.folder = folder, .cache = cache}}));
    programs.make(device);
    Start out{.made = device.pipelines()};
    for (const auto& record : log.query()) out.said += record.message + "\n";
    return out;
}

}  // namespace

TEST_CASE("a device takes the pipelines that are ready and compiles the others") {
    if (kD3D12) {
        CHECK(errors(rhi::Device::create({.record_into = "libraries"})).front().code == aether::ErrorCode::capability_missing);
        return;
    }
    if (const auto can = aether::shader::can_compile_pipelines(); !can) return skip(can.error().front().message);
    const TempDir dir;
    const Programs programs;
    const auto record = [&](bool with_trace, const fs::path& folder) {
        rhi::Device maker = ok(rhi::Device::create({.record_into = dir.path / "libraries"}));
        programs.make(maker, with_trace);
        CHECK(maker.pipelines().ready == 0);
        CHECK(maker.pipelines().compiled == (with_trace ? 3 : 2));
        CHECK(errors(maker.create_compute_pipeline(compile("compute.slang"), {.entry = "computeMain"})).front().message.contains("only a metallib"));
        ok(maker.write_pipeline_script(dir.path / "all.mtl4-json"));
        ok(aether::shader::compile_pipelines(dir.path / "all.mtl4-json", {maker.gpu_type()}, folder, dir.path));
        return maker.gpu_type();
    };
    // Metal's shader validation puts into a script what metal-tt does not know. Nothing is written then, and the reason is told.
    if (const char* const validation = std::getenv("MTL_SHADER_VALIDATION"); validation != nullptr && std::string_view(validation) != "0") {
        aether::Logger log;
        rhi::Device maker = ok(rhi::Device::create({.logger = &log, .record_into = dir.path / "libraries"}));
        programs.make(maker);
        const auto refused = errors(maker.write_pipeline_script(dir.path / "all.mtl4-json"));
        CHECK(refused.front().code == aether::ErrorCode::conflict);
        CHECK_MESSAGE(refused.front().message.contains("shader_validation_configuration"), refused.front().message);
        CHECK_FALSE(fs::exists(dir.path / "all.mtl4-json"));
        CHECK(std::ranges::any_of(log.query(), [](const auto& r) { return r.message.contains("shader_validation_configuration"); }));
        return;
    }
    const std::string type = record(true, dir.path / "all");
    CHECK(type.starts_with("applegpu_"));
    for (const char* const which : {"first", "second"}) {
        CAPTURE(which);
        const Start s = start(programs, dir.path / "all", dir.path / "cache");
        CHECK_MESSAGE(s.made.ready == 3, s.said);
        CHECK(s.made.compiled == 0);
        CHECK(s.made.missing.empty());
        CHECK(s.said.empty());
    }
    record(false, dir.path / "some");
    const Start some = start(programs, dir.path / "some", dir.path / "cache");  // which holds the other one so far
    CHECK(some.made.ready == 2);
    CHECK(some.made.missing == std::set<std::string>{"closest_alpha"});
    CHECK(some.made.shaders == std::set<std::string>{"compute.computeMain", "raster.fragmentMain", "raster.vertexMain", "trace.closest_alpha"});

    // Nothing of a file with wrong bytes reaches Metal, which would end the process or use them.
    const fs::path packed = dir.path / "all" / (type + ".pipelines"), unpacked = dir.path / "cache" / (type + ".archive");
    const std::string good = contents_of(packed);
    REQUIRE(good.size() > 1000);
    const auto refused = [&](std::string_view how, std::string_view says) {
        CAPTURE(how);
        fs::remove(unpacked);
        const Start s = start(programs, dir.path / "all", dir.path / "cache");
        CHECK(s.made.ready == 0);
        CHECK(s.made.compiled == 3);
        CHECK_MESSAGE(s.said.contains(says), s.said);
        CHECK_FALSE(fs::exists(unpacked));
    };
    std::string bad = good;
    bad[good.size() / 2] = static_cast<char>(bad[good.size() / 2] ^ 1);
    put(packed, bad);
    refused("one bit is wrong", "is damaged");
    put(packed, std::string_view(good).substr(0, good.size() / 2));
    refused("half of it", "is damaged");
    put(packed, "");
    refused("empty", "is damaged");
    bad = good;
    for (std::size_t i = 0; i < bad.size(); ++i) bad[i] = static_cast<char>(i * 7919 >> 5);
    put(packed, bad);
    refused("noise", "is damaged");
    fs::remove(packed);
    refused("for no GPU of this type", "there are none for " + type);
    put(packed, good);

    // The one in the cache is made again if it is not what it was.
    start(programs, dir.path / "all", dir.path / "cache");
    std::string kept = contents_of(unpacked);
    const std::string right = kept;
    kept[kept.size() / 3] = static_cast<char>(kept[kept.size() / 3] ^ 0x40);
    put(unpacked, kept);
    CHECK(start(programs, dir.path / "all", dir.path / "cache").made.ready == 3);
    CHECK(contents_of(unpacked) == right);

    // Sound, but not what Metal takes. (One that is cut off elsewhere may end the process.)
    put(dir.path / "cut.archive", std::string_view(right).substr(0, 100));
    ok(rhi::pack_pipelines(dir.path / "cut.archive", type, dir.path / "cut"));
    const Start cut = start(programs, dir.path / "cut", dir.path / "cache");
    CHECK(cut.made.ready == 0);
    CHECK(cut.made.compiled == 3);
    CHECK_MESSAGE(cut.said.contains("no pipelines are ready"), cut.said);

    // Where nothing can be written, all goes on as without them.
    fs::create_directories(dir.path / "locked");
    let_write(dir.path / "locked", false);
    const Start locked = start(programs, dir.path / "all", dir.path / "locked");
    let_write(dir.path / "locked", true);
    CHECK(locked.made.ready == 0);
    CHECK_MESSAGE(locked.said.contains("cannot write"), locked.said);

    CHECK(errors(device().write_pipeline_script(dir.path / "none")).front().code == aether::ErrorCode::conflict);
}
