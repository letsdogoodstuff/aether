// Renderer::make_all_pipelines and DeviceDesc::ready: a game whose pipelines were compiled for it compiles none.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <set>
#include <sstream>

#include "aether/shader/package.h"
#include "aether/shader/pipelines.h"
#include "aether/ui/overlay.h"
#include "export_platform.h"
#include "gpu.h"
#include "system.h"

using namespace test;
namespace fs = std::filesystem;

namespace {

// Something of everything that has a pipeline of its own.
std::shared_ptr<const render::RenderScene> everything(Stage& s) {
    shapes_outdoors(s);
    s.add({{"SkyLight", "{}"}});  // with clouds
    s.add({{"PointLight", R"({"lumens":800,"range":8})"}, {"Transform", R"({"position":[-1.9,1.5,2.9]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"position":[0,0.2,4],"scale":[6,1,3]})"}, {"Material", R"({"base_color":[0.1,0.3,0.4],"roughness":0.05,"clear_depth":4,"wave_height":0.05})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[1.5,1.2,4]})"}, {"Material", R"({"base_color":[0.9,0.9,0.9],"roughness":0.1,"opacity":0.3,"alpha_mode":"blend"})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-3,0.5,4]})"}, {"Material", R"({"base_color":[0.2,0.6,0.2],"opacity":0.8,"alpha_mode":"mask"})"}});
    s.add({{"Particles", R"({"rate":900,"emissive_nits":3000})"}, {"Transform", R"({"position":[0,0.5,3]})"}});
    s.add({{"Particles", R"({"rate":900,"emissive_nits":0,"color":[0.5,0.5,0.5]})"}, {"Transform", R"({"position":[-1,0.5,3]})"}});
    s.add({{"FogVolume", R"({"visual_range":20})"}, {"Transform", R"({"position":[2,1,1],"scale":[4,2,4]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:cylinder","light_visible":false})"}, {"Transform", R"({"position":[0,0.02,2],"scale":[1,0.04,1]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[3,1,4],"scale":[1,1,0.1]})"}, {"Material", R"({"base_color":[0.9,0.5,0.1],"unlit":true})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[3,2,4],"scale":[1,1,0.1]})"}, {"Material", R"({"base_color":[0.1,0.5,0.9],"unlit":true,"alpha_mode":"blend","opacity":0.5})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere","backdrop":true})"}, {"Material", R"({"base_color":[0.3,0.4,0.6],"alpha_mode":"blend","opacity":0.5})"}});
    return s.running(120);
}

// Nothing that one can see through and nothing in the air, for what is only used then, such as `combine_lit`.
std::shared_ptr<const render::RenderScene> plain(Stage& s) {
    shapes_outdoors(s);
    return s.running(120);
}

}  // namespace

TEST_CASE("no picture needs a pipeline that is not in the list") {
    if (const auto can = shader::can_compile_pipelines(); !can) return skip(can.error().front().message);
    // As an export makes them, with the player that lists them in a process of its own.
    const TempDir dir;
    const fs::path shaders = dir.path / "shaders";
    fs::create_directories(shaders);
    for (const auto& entry : fs::directory_iterator(AETHER_SHADER_DIR))
        if (entry.path().extension() == ".shader") fs::copy_file(entry.path(), shaders / entry.path().filename());
    const bool precompiled = ok(nexus::precompile_shaders(shaders, fs::path(AETHER_TEST_SHADER_DIR) / "precompiled"));
    CHECK(precompiled);
    const char* const other = std::getenv("AETHER_TEST_PLAYER");  // a copy, for a first start that the system has cached nothing for
    const nexus::ReadyPipelines pipelines = nexus::ready_pipelines(other != nullptr ? other : AETHER_PLAYER, shaders, dir.path / "packed", dir.path / "work", false);
    REQUIRE_MESSAGE(pipelines.made, pipelines.said);
    rhi::Device game = ok(rhi::Device::create({.ready = {.folder = dir.path / "packed", .cache = dir.path / "cache"}}));
    const auto drawing = ok(render::Renderer::create(game, {.shaders = shaders}));
    const auto camera = look({5, 3.2f, 9}, {0, 0.9f, 1}, 38);
    auto overlay = std::make_shared<ui::Overlay>();
    overlay->width = 320;
    overlay->height = 180;
    overlay->quads.push_back({.x = 10, .y = 10, .width = 60, .height = 20, .clip_right = 320, .clip_bottom = 180, .color = 0xff00a0ff});
    const auto window = ok(game.create_texture({.format = rhi::Format::bgra8_unorm, .width = 320, .height = 180, .usage = rhi::TextureUsage::attachment | rhi::TextureUsage::sampled, .label = "window"}));
    const auto shoot = [&](const char* name, const std::shared_ptr<const render::RenderScene>& scene, const render::Settings& settings, const std::shared_ptr<const ui::Overlay>& over) {
        CAPTURE(name);
        CAPTURE(render::to_string(settings.mode));
        CAPTURE(static_cast<int>(settings.shadows));
        CAPTURE(settings.resolution_scale);
        CAPTURE(settings.reflections);
        const render::RenderRequest request{.scene = scene, .camera = camera, .width = 320, .height = 180, .frames = 2, .frames_before = 4, .ev100 = 12.0f, .settings = settings, .buffers = {Buffer::final, Buffer::hdr}, .overlay = over};
        const auto ready = ok(drawing->render(request)), usual = ok(renderer().render(request));
        if (settings.resolution_scale == 1) save(ready.images[1], std::format("ready_{}_{}_{}", name, render::to_string(settings.mode), static_cast<int>(settings.shadows)));
        // The same program from another file gives the same picture; in radiance mode as far as two runs do.
        const auto a = mean(ready.images[1], 90, 90, 89), b = mean(usual.images[1], 90, 90, 89);
        CHECK(relative(static_cast<double>(a.y), static_cast<double>(b.y)) < 0.01);
        for (int i = 0; i < 3; ++i) ok(drawing->live({.scene = scene, .camera = camera, .width = 320, .height = 180, .ev100 = 12.0f, .settings = settings, .target = window, .overlay = over}));
        ok(drawing->finish_live());
    };
    // The plain one first: what is made for the other stays.
    Stage bare, full;
    const auto nothing_special = plain(bare), all_of_it = everything(full);
    for (const render::Mode mode : {render::Mode::fast, render::Mode::radiance})
        for (const render::Shadows shadows : {render::Shadows::maps, render::Shadows::rays})
            for (const float scale : {1.0f, 0.67f})
                for (const bool reflections : {true, false}) {
                    if (!reflections && mode == render::Mode::fast) continue;  // it has none
                    shoot("plain", nothing_special, {.mode = mode, .resolution_scale = scale, .shadows = shadows, .reflections = reflections}, nullptr);
                }
    for (const render::Mode mode : {render::Mode::fast, render::Mode::radiance})
        for (const render::Shadows shadows : {render::Shadows::maps, render::Shadows::rays})
            for (const float scale : {1.0f, 0.67f}) shoot("everything", all_of_it, {.mode = mode, .resolution_scale = scale, .shadows = shadows}, overlay);
    const rhi::PipelineReport made = game.pipelines();
    MESSAGE(made.ready, " pipelines were ready");
    for (const std::string& missing : made.missing) FAIL_CHECK("compiled, as it was not in the list: ", missing);
    CHECK(made.ready > 90);
}

// Scenes find only what they need. This finds every shader that no pipeline of the list runs, whatever would need it.
TEST_CASE("every shader of the engine is in a pipeline of the list") {
    rhi::Device maker = ok(rhi::Device::create({}));
    const auto all = ok(render::Renderer::create(maker, {.shaders = AETHER_SHADER_DIR}));
    ok(all->make_all_pipelines());
    const std::set<std::string> made = maker.pipelines().shaders;
    std::size_t entries = 0;
    for (std::stringstream in{std::string(AETHER_PACKAGES)}; in.good();) {
        std::string file;
        std::getline(in, file, '|');
        const rhi::ShaderProgram program = ok(shader::load_package(file));
        for (const rhi::ShaderEntryPoint& entry : program.entry_points) {
            ++entries;
            const std::string name = program.name + "." + entry.name;
            CHECK_MESSAGE(made.contains(name), "no pipeline of Renderer::make_all_pipelines runs ", name);
        }
    }
    CHECK(entries > 90);
}
