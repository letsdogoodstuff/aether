// Every parameter block that C++ fills is laid out as the compiled shader reads it: for each shader package that the build
// makes, against the struct that the engine binds. No GPU. The engine checks the same when it loads a shader, but only then.
// What the buffers hold (instances, materials) is not compared: a package does not say how their elements are laid out.
#include <algorithm>
#include <filesystem>
#include <format>
#include <sstream>
#include <string>
#include <vector>

#include "../../engine/radiance/realtime/src/gpu_types.h"
#include "../../engine/radiance/reference/src/block.h"
#include "../../engine/radiance/reflections/src/gpu_types.h"
#include "../../engine/render/src/blocks.h"
#include "aether/shader/package.h"
#include "support.h"

using namespace aether;
namespace fs = std::filesystem;
namespace {

struct Known {
    std::string_view shader, block;  // the package, or if it ends with a star the start of its name; the C++ struct
    Result<void> (*check)(const rhi::ShaderProgram&);
};
template <class Block>
Result<void> only(const rhi::ShaderProgram& program) {
    for (const rhi::ShaderBinding& b : program.bindings)
        if (auto same = Block::check(b); !same) return same;
    return {};
}
#define BLOCK(shader, name) {shader, #name, &only<render::blocks::name>}
constexpr Known kKnown[] = {
    BLOCK("aerial", Aerial), BLOCK("ambient", Ambient), BLOCK("bloom", Bloom), BLOCK("bounced", Bounced), BLOCK("brdf_table", BrdfTable),
    BLOCK("cloud_noise", CloudNoise), BLOCK("cloud_sky", CloudSky), BLOCK("clouds", Clouds),
    BLOCK("direct_maps", DirectMaps), BLOCK("direct_rays", DirectRays), BLOCK("direct_maps_plain", DirectMaps), BLOCK("direct_rays_plain", DirectRays), BLOCK("display", Display), BLOCK("gbuffer", GBuffer),
    BLOCK("glass_gather", GlassGather), BLOCK("glass_maps", GlassMaps), BLOCK("glass_rays", GlassRays),
    BLOCK("inspect", Inspect), BLOCK("local_air_grid", LocalAirGrid), BLOCK("local_exposure", LocalExposure), BLOCK("occlusion", Occlusion), BLOCK("openness", Openness),
    BLOCK("present", Present), BLOCK("overlay", Overlay), BLOCK("painted", Painted), BLOCK("resolve", Combine), BLOCK("rt_sky", RtSky), BLOCK("shadow_map", ShadowMap), BLOCK("skin", Skin),
    BLOCK("sky_blend", SkyBlend), BLOCK("sky_light", SkyLight), BLOCK("sky_tables", SkyTables),
    BLOCK("specks_draw", SpecksDraw), BLOCK("specks_light", SpecksLight), BLOCK("temporal", Temporal), BLOCK("unlit", Unlit), BLOCK("unlit_layer", UnlitLayer), BLOCK("upscale", Upscale),
    {"gi_cache_manage", "gpu::Manage", &radiance::gpu::check_layout},
    {"gi_*", "gpu::Gi", &radiance::gpu::check_layout},
    {"refl_*", "gpu_refl::Refl", &radiance::gpu_refl::check_layout},
    {"path_trace", "reference::Block", &radiance::reference::check_layout},
    BLOCK("openness_crowd", Openness), BLOCK("plain_display", Display), BLOCK("specks_flight", SpecksLight),  // of tests/render
};
#undef BLOCK

const Known* known(std::string_view shader) {
    const auto it = std::ranges::find_if(kKnown, [&](const Known& k) { return k.shader.ends_with('*') ? shader.starts_with(k.shader.substr(0, k.shader.size() - 1)) : shader == k.shader; });
    return it == std::end(kKnown) ? nullptr : &*it;
}

// What is wrong with a package, one line for each thing, or nothing.
std::vector<std::string> problems(const rhi::ShaderProgram& program, const Known& k) {
    std::vector<std::string> out;
    if (program.bindings.empty()) out.push_back(std::format("{}.slang has no block, but {} is bound", program.name, k.block));
    if (auto same = k.check(program); !same)
        for (const Error& e : same.error()) out.push_back(std::format("{}.slang and struct {}, {}: {}", program.name, k.block, e.path, e.message));
    return out;
}

std::vector<fs::path> packages() {
    std::vector<fs::path> out;
    for (std::stringstream in{std::string(AETHER_PACKAGES)}; in.good();) {
        std::string path;
        std::getline(in, path, '|');
        if (!path.empty()) out.emplace_back(path);
    }
    return out;
}

}  // namespace

TEST_CASE("the block of every shader is laid out as its C++ struct") {
    const std::vector<fs::path> files = packages();
    REQUIRE(files.size() > 40);
    std::vector<bool> used(std::size(kKnown));
    std::size_t compared = 0;
    for (const fs::path& file : files) {
        const std::string name = file.stem().string();
        const Known* k = known(name);
        if (k == nullptr) {
            FAIL_CHECK(name << ".slang: no C++ struct is known for its block. Add the one that the engine binds to kKnown in tests/shader/blocks_test.cpp");
            continue;
        }
        used[static_cast<std::size_t>(k - kKnown)] = true;
        for (const std::string& problem : problems(test::ok(shader::load_package(file)), *k)) FAIL_CHECK(problem);
        ++compared;
    }
    for (std::size_t i = 0; i < used.size(); ++i)
        if (!used[i]) FAIL_CHECK("kKnown names " << kKnown[i].shader << ", which the build does not make any more");
    MESSAGE(compared, " shaders compared");
}

TEST_CASE("a difference is told with the block, the field and both sizes") {
    const auto files = packages();
    const auto file = std::ranges::find(files, "gbuffer", [](const fs::path& p) { return p.stem().string(); });
    REQUIRE(file != files.end());
    const rhi::ShaderProgram good = test::ok(shader::load_package(*file));
    const Known& k = *known("gbuffer");
    CHECK(problems(good, k).empty());
    const std::uint32_t size = good.bindings[0].size;
    const rhi::ShaderField last = *std::ranges::max_element(good.bindings[0].fields, {}, &rhi::ShaderField::offset);

    // Only the end is missing, as when a block grows to a multiple of 16 bytes.
    rhi::ShaderProgram longer = good;
    longer.bindings[0].size += 8;
    auto told = problems(longer, k);
    REQUIRE(told.size() == 1);
    CAPTURE(told[0]);
    CHECK(told[0].starts_with("gbuffer.slang and struct GBuffer, params: "));
    CHECK(told[0].contains(std::format("the C++ struct has {} bytes, the shader block {}", size, size + 8)));
    CHECK(told[0].contains(std::format("'{}', ends at {}, so C++ needs 8 bytes", last.name, last.offset + last.size)));

    // A field starts elsewhere, as after a float3.
    rhi::ShaderProgram moved = good;
    std::ranges::find(moved.bindings[0].fields, last.name, &rhi::ShaderField::name)->offset += 4;
    told = problems(moved, k);
    REQUIRE(told.size() == 1);
    CHECK(told[0] == std::format("gbuffer.slang and struct GBuffer, params.{}: C++ offset {} size {}, shader offset {} size {}", last.name, last.offset, last.size, last.offset + 4, last.size));
}
