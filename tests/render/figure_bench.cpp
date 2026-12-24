// What twenty figures cost in all, moving against standing still: playing, extraction, skinning, refits and the whole picture.
// AETHER_FIGURE_GLB names a model with a skin and at least two clips, AETHER_FIGURE_CLIPS some of its clips (a,b,c). Release build.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
#include <sstream>

#include "../assets/gltf_builder.h"
#include "aether/animation/player.h"
#include "aether/assets/database.h"
#include "aether/assets/scene.h"
#include "aether/render/asset_source.h"
#include "gpu.h"
#include "shape_watch.h"

using namespace test;

namespace {

double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::ranges::sort(v);
    return v[v.size() / 2];
}
double since(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }

constexpr int kFigures = 20, kFrames = 120, kSkip = 20;
constexpr std::uint32_t kWidth = 1920, kHeight = 1080;

}  // namespace

TEST_CASE("twenty figures") {
    const char *file = std::getenv("AETHER_FIGURE_GLB"), *names = std::getenv("AETHER_FIGURE_CLIPS");
    REQUIRE_MESSAGE((file != nullptr && names != nullptr), "set AETHER_FIGURE_GLB and AETHER_FIGURE_CLIPS");
    std::vector<std::string> clips;
    for (std::stringstream in{std::string(names)}; in.good();) std::getline(in, clips.emplace_back(), ',');

    TempDir dir;
    Logger logger;
    JobSystem jobs{4};
    std::ostringstream bytes;
    bytes << std::ifstream(file, std::ios::binary).rdbuf();
    dir.write("figure.glb", bytes.str());
    auto db = ok(assets::AssetDatabase::open({.root = dir.path, .cache_dir = {}, .settings = {.compression = assets::TextureCompression::none}}, jobs, &logger));
    ok(db->import_now("figure.glb"));
    animation::Library library{[&] { return db.get(); }};
    library.refresh(1);
    animation::Player player{library};
    render::AssetSource source{[&] { return db.get(); }};

    Stage s;
    s.extractor = render::Extractor(&source);
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.5,0],"scale":[40,1,40]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":0.7})"}});
    s.add({{"DirectionalLight", R"({"lux":60000})"}, {"Transform", R"({"rotation":[-0.35,0.35,0.1,0.86]})"}});
    const auto model = db->model(*db->find("figure.glb"));
    std::vector<EntityId> figures;
    for (int i = 0; i < kFigures; ++i) {
        const EntityId id = ok(assets::instantiate(s.world, *model, "figure.glb", std::format("figure{}", i)));
        s.patch(id, "Transform", std::format(R"({{"position":[{},0,{}]}})", (i % 5 - 2) * 2.2, (i / 5 - 1.5) * 2.2));
        figures.push_back(id);
    }
    const auto play = [&](float speed) {
        for (std::size_t i = 0; i < figures.size(); ++i)
            ok(s.world.set(figures[i], scene::Animator{.clip = "figure.glb#animation/" + clips[i % clips.size()], .speed = speed, .time = 0.13f * static_cast<float>(i)}));
    };
    // What ShapeWatch says of the first figure in the middle of each clip, if its tree was built for the file's pose or for the last clip's.
    {
        const auto boxes = [&](const std::string& clip) {
            float seconds = 0;
            if (!clip.empty()) {
                const auto& found = library.clip("figure.glb#animation/" + clip, library.rig("figure.glb"));
                REQUIRE_MESSAGE(found.clip, found.problem);
                seconds = found.clip->seconds() / 2;
            }
            ok(s.world.set(figures[0], scene::Animator{.clip = clip.empty() ? "" : "figure.glb#animation/" + clip, .time = seconds}));
            const auto scene = s.extractor.extract(s.world, s.world.revision(), 0, &player);
            const auto& f = *std::ranges::find(scene->figures, figures[0], &render::RenderFigure::entity);
            std::vector<render::Bounds> out;
            for (const auto& p : f.parts)
                for (const auto& j : scene->meshes[p.mesh]->joint_bounds()) out.push_back(render::transform_bounds(f.joints[p.first_joint + j.joint], j.bounds));
            return out;
        };
        render::ShapeWatch rest, standing;
        rest.look(boxes(""), true);
        standing.look(boxes(clips.back()), true);
        for (const std::string& clip : clips) {
            const auto now = boxes(clip);
            rest.look(now, false);
            standing.look(now, false);
            std::printf("wear in %s: %.3f from the file's pose, %.3f from %s\n", clip.c_str(), static_cast<double>(rest.wear()), static_cast<double>(standing.wear()), clips.back().c_str());
        }
    }
    const auto camera = look({7, 5, 11}, {0, 0.8f, 0}, 40);
    std::uint64_t tick = 0;

    for (const render::Mode mode : {render::Mode::radiance, render::Mode::fast}) {
        render::Settings settings{.mode = mode};
        const auto drawn = render::drawn_size(settings, {kWidth, kHeight});
        std::printf("\n%s, %u x %u for %u x %u\n", std::string(render::to_string(mode)).c_str(), drawn.width, drawn.height, kWidth, kHeight);
        for (const float speed : {0.0f, 1.0f}) {
            play(speed);
            player.forget();
            std::vector<double> advance, extract, live;
            std::map<std::string, std::vector<double>> passes;
            std::size_t triangles = 0, issues = 0;
            for (int frame = 0; frame < kFrames; ++frame) {
                ++tick;
                auto t = std::chrono::steady_clock::now();
                player.advance(s.world, 1.0 / 60);
                const double a = since(t);
                t = std::chrono::steady_clock::now();
                const auto scene = s.extractor.extract(s.world, s.world.revision(), tick, &player);
                const double e = since(t);
                issues = scene->issue_count;
                triangles = 0;
                for (const auto& f : scene->figures)
                    for (const auto& p : f.parts) triangles += scene->meshes[p.mesh]->data().indices.size() / 3;
                // Every picture alone on the GPU, so that its time has no waiting in it.
                const auto shown = ok(renderer().live({.scene = scene, .camera = camera, .width = kWidth, .height = kHeight, .ev100 = 14.0f, .settings = settings}));
                ok(device().wait_idle());
                if (frame < kSkip) continue;
                advance.push_back(a);
                extract.push_back(e);
                live.insert(live.end(), shown.gpu_ms.begin(), shown.gpu_ms.end());
            }
            // The passes one by one, from pictures that are drawn once.
            for (int frame = 0; frame < kFrames / 2; ++frame) {
                ++tick;
                player.advance(s.world, 1.0 / 60);
                const auto r = ok(renderer().render({.scene = s.extractor.extract(s.world, s.world.revision(), tick, &player), .camera = camera, .width = kWidth, .height = kHeight, .frames = 1,
                                                     .frames_before = 0, .ev100 = 14.0f, .settings = settings, .buffers = {Buffer::final}}));
                if (frame >= kSkip / 2)
                    for (const auto& p : r.passes) passes[p.name].push_back(p.ms);
            }
            std::printf("  %s: %zu triangles in figures, %zu issues; CPU playing %.3f ms, extraction %.3f ms; GPU picture %.2f ms\n", speed == 0 ? "still" : "moving", triangles, issues,
                        median(advance), median(extract), median(live));
            for (const auto& [name, ms] : passes) std::printf("    %-28s %.3f ms\n", name.c_str(), median(ms));
        }
    }
}
