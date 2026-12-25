#pragma once

// Shared by the commands that render.

#include "aether/render/asset_source.h"
#include "aether/render/camera_path.h"
#include "aether/render/live_scene.h"
#include "aether/ui/ui.h"
#include "aether/render/service.h"
#include "internal.h"
#include "terrain_system.h"

namespace aether::nexus {

// Everything rendering needs to remember between commands. Made by the first of them, on the engine's thread.
// The run's made meshes first, then the assets.
class MeshesAndAssets final : public render::MeshSource {
public:
    explicit MeshesAndAssets(Engine::Impl& engine) : engine_(engine), assets_([&engine] { return engine.asset_database(); }) {}
    std::shared_ptr<const render::Mesh> find_mesh(std::string_view reference) override {
        if (!reference.starts_with(kMadePrefix)) return assets_.find_mesh(reference);
        const auto it = engine_.sim.meshes.find(reference);
        return it != engine_.sim.meshes.end() ? it->second.mesh : nullptr;
    }
    std::vector<render::TerrainMesh> terrain(const scene::World& world, EntityId id) override {
        std::vector<render::TerrainMesh> out;
        const TerrainState* state = engine_.terrain->of(world, id);
        if (!state || !state->now || !state->now->field) return out;
        const std::span<const terrain::Material> materials = state->now->field->materials();
        for (const auto& [number, piece] : state->now->pieces) {
            if (!piece.mesh) continue;
            render::TerrainMesh one{.piece = number, .mesh = piece.mesh, .materials = {}};
            if (!piece.layers.empty()) {
                render::SurfaceMaterial ground{.base_color = {1, 1, 1}};
                for (const int i : piece.layers) {
                    const terrain::Material& m = materials[static_cast<std::size_t>(i)];
                    terrain::GroundLayer layer = m.pattern.value_or(terrain::GroundLayer{.grain = 0, .bump = 0});
                    layer.color = m.color, layer.second = m.color2, layer.roughness = m.roughness, layer.emissive = m.emissive;
                    layer.id = static_cast<std::uint32_t>(i);
                    ground.layers.push_back(layer);
                }
                one.materials.push_back(std::move(ground));
                out.push_back(std::move(one));
                continue;
            }
            for (const int i : piece.materials) {
                const terrain::Material& m = materials[static_cast<std::size_t>(i)];
                // The vertices carry the colour.
                one.materials.push_back({.base_color = {1, 1, 1}, .emissive = {m.emissive[0], m.emissive[1], m.emissive[2]}, .roughness = m.roughness});
            }
            out.push_back(std::move(one));
        }
        return out;
    }
    std::vector<render::SurfaceMaterial> materials_of(std::string_view mesh) override {
        if (!mesh.starts_with(kMadePrefix)) return assets_.materials_of(mesh);
        std::vector<render::SurfaceMaterial> out;
        if (const auto it = engine_.sim.meshes.find(mesh); it != engine_.sim.meshes.end())
            for (const std::string& name : it->second.materials) out.push_back(name.empty() ? render::SurfaceMaterial{} : assets_.find_material(name).value_or(render::SurfaceMaterial{}));
        return out;
    }
    std::optional<render::SurfaceMaterial> find_material(std::string_view reference) override { return assets_.find_material(reference); }
    render::SurfaceTexture find_texture(std::string_view reference) override { return assets_.find_texture(reference); }
    std::shared_ptr<const assets::Model> find_model(std::uint64_t model) override { return assets_.find_model(model); }
    bool expects(std::string_view reference) override { return !reference.starts_with(kMadePrefix) && assets_.expects(reference); }

private:
    Engine::Impl& engine_;
    render::AssetSource assets_;
};

struct RenderState {
    explicit RenderState(Engine::Impl& engine) : source(engine), painter(&engine.logger), service({.shaders = AETHER_SHADER_DIR, .logger = &engine.logger}) {}

    render::Settings settings;
    MeshesAndAssets source;
    render::Extractor authored{&source}, running{&source};
    std::optional<std::uint64_t> worlds;  // Engine::Impl::worlds when the extractors were last told; they show one world
    std::uint64_t levels = 0;             // Engine::Impl::levels, likewise
    // What the authored world looks like now. The same object while nothing changes.
    const std::shared_ptr<const render::RenderScene>& authored_scene(const Engine::Impl& engine);
    std::shared_ptr<const render::RenderScene> last_authored;
    std::uint64_t last_assets = 0, last_meshes = 0;
    std::uint64_t captures = 0;

    std::shared_ptr<render::LiveScene> live = std::make_shared<render::LiveScene>();
    ui::Painter painter;  // of captures
    render::Extractor for_live{&source};  // of whichever world is shown
    struct Shown {
        std::uint64_t revision = 0, assets = 0, tick = 0, meshes = 0;
        bool running = false;
        render::Settings settings;
        friend bool operator==(const Shown&, const Shown&) = default;
    };
    std::optional<Shown> shown;  // what `live` holds

    render::CaptureService service;  // last, so that it stops first
};

RenderState& render_state(Engine::Impl& engine);

// What a picture has of it, in words. `sees_sky`: as the result says it was drawn; before that, as the settings ask.
std::string_view indirect_light(const render::Settings& settings, std::optional<bool> sees_sky = {});
// Sets `settings` and `indirect_light` of a result to what the renderer did, which can differ from what was asked for.
void note_what_was_used(Json& result, const render::Settings& asked, render::Shadows shadows, bool sees_sky);

std::string text_of(const Json& object, std::string_view key);
std::optional<double> number_in(const Json& object, std::string_view key);
Json vector(Vec3 v);
Vec3 vector(const Json& v);
bool apart(Vec3 a, Vec3 b);  // far enough for a direction from one to the other
Json warning(std::string_view code, std::string message);

Json to_json(const render::Settings& s);
// internal_size and output_size, of a picture of this size
void set_sizes(Json& out, const render::Settings& s, std::uint32_t width, std::uint32_t height);
// Adds that our own upscaler stands in for MetalFX, if there is a `problem` with it.
void upscaler_warning(const std::string& problem, Json::Array& out);
Shape settings_shape(std::string doc);
Shape view_shape();
Shape point_shape(std::string doc);
// `s` with the given arguments changed.
Result<render::Settings> changed(render::Settings s, const Json& args, const std::string& prefix);

struct View {
    render::RenderCamera camera;
    std::string source;  // camera, view or automatic
    std::optional<Vec3> center;  // of what it was made to look at
};
// From the arguments `camera` and `view`.
Result<View> viewpoint(const Json& args, const World& world, const render::RenderScene& scene, float aspect);
Result<float> angle(const Json& value, const std::string& path);
Json describe(const View& view);

struct Exposure {
    std::string source;          // camera, auto or given
    std::optional<float> ev100;  // empty: automatic
};
Result<Exposure> exposure(const Json& args, const View& view);

// How a video's camera moves: the arguments `path` and `orbit`.
struct Movement {
    std::vector<render::PathKey> path;
    std::optional<std::pair<Vec3, float>> turn;  // center, radians in all
    // `base` is where the camera is without it.
    render::RenderCamera at(render::RenderCamera base, double time, double seconds) const;
    // The `seconds` argument, or the length of the path, or 5.
    double seconds(const Json& args) const;
};
inline constexpr double kMaxVideoSeconds = 60;
Result<Movement> movement(const Json& args, const View& view, const render::RenderScene& scene);
std::vector<Field> movement_shape();  // path, orbit and seconds

// The `name` argument, or one made of time and number.
Result<std::string> capture_name(const Json& args, RenderState& state);
Result<std::filesystem::path> capture_directory(const Engine::Impl& engine);
// What keeps the picture from being what the author expects.
void scene_warnings(const render::RenderScene& scene, Json::Array& out);

// wait_for_assets and wait_limit_s, the arguments of commands that take pictures.
std::vector<Field> wait_shape(bool waits_by_default);
// Whether the call should be put off: it asks to wait, and `world` names assets that are not final.
bool waits_for_assets(const Call& call, const World& world, bool by_default);
// Answers later: runs `handler` again, without waiting, once they are final or the limit has passed.
Reply after_assets(Call& call, Result<Reply> (*handler)(Call&));
// The textures_incomplete warning, if `paths` has any. `until`: seconds into a recording.
void incomplete_warning(const std::vector<std::string>& paths, Json::Array& out, std::optional<double> until = {});

void register_video_commands(Registry& registry);
void register_window_commands(Registry& registry);

}  // namespace aether::nexus
