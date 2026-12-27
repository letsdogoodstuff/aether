#pragma once

// An immutable picture of what a World looks like at one tick boundary. Safe to read from any thread. Everything the
// renderer needs is here; it never touches the World.

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "aether/core/id.h"
#include "aether/core/math.h"
#include "aether/render/mesh.h"
#include "aether/scene/world.h"

namespace aether::animation { class Player; }

namespace aether::render {

inline constexpr std::uint32_t kNoFigure = ~0u;

// One part of an entity's mesh.
struct RenderInstance {
    EntityId entity{};
    std::uint32_t mesh = 0;      // into RenderScene::meshes
    std::uint32_t part = 0;      // into MeshData::parts
    std::uint32_t material = 0;  // into RenderScene::materials
    bool cast_shadows = true;
    bool camera_visible = true;  // false: only light meets it
    bool light_visible = true;   // false: only the camera meets it
    bool backdrop = false;       // infinitely far away around the camera; then the material is unlit, no light meets it, and `bounds` say only how large it is
    std::uint32_t figure = kNoFigure;  // into RenderScene::figures, which places the vertices; `transform` is the figure's then
    std::uint32_t piece = 0;     // of a Terrain, counted from 1, 0 elsewhere; an entity has each (part, piece) once
    Mat4 transform{};            // object to world
    Mat4 previous_transform{};   // at the previous tick that was extracted; equal if the entity is new
    Bounds bounds{};             // world space
};

// An entity with an Animator, and all that joints bend below it.
struct RenderFigure {
    EntityId entity{};
    std::uint64_t pose = 0;      // the same number: the same parts, joints and meshes. No other figure ever has it
    Mat4 transform{}, previous_transform{};  // figure to world, as of RenderInstance
    struct Part {
        EntityId entity{};
        std::uint32_t mesh = 0;         // into RenderScene::meshes; it has MeshData::skin
        std::uint32_t first_joint = 0;  // what the mesh calls joint 0, in `joints`
        bool visible = true;            // false: no instance shows it
        bool cast_shadows = true, camera_visible = true, light_visible = true;  // as of RenderInstance, also while it is hidden
        friend bool operator==(const Part&, const Part&) = default;
    };
    std::vector<Part> parts;     // ascending by entity
    std::vector<Mat4> joints;    // from the space of the mesh to that of the figure
    std::vector<Mat4> previous_joints;  // as many; at the previous tick that was extracted
};

enum class LightType : std::uint8_t { directional, point, spot, rect };
struct RenderLight {
    EntityId entity{};
    LightType type{};
    bool cast_shadows = true;
    bool two_sided = false;
    Vec3 position{};
    Vec3 direction{0, 0, -1};  // the way it shines, unit length
    Vec3 right{1, 0, 0}, up{0, 1, 0};
    Vec3 color{1, 1, 1};
    float intensity = 0;  // lux, candela (point, spot) or nits (rect)
    float range = 0;
    float radius = 0;     // metres; directional: half the angular diameter in radians
    float cos_inner = 1, cos_outer = 0;
    float half_width = 0, half_height = 0;
    SurfaceTexture pattern{};
    // A sun with drifting cloud shadows (strength > 0): `pattern` is then the map of where clouds are.
    float shade_strength = 0, shade_size = 20, shade_cover = 0;  // point and spot: the picture it throws; right and up then lay it out
    friend bool operator==(const RenderLight&, const RenderLight&) = default;
};

// A viewpoint, from an entity or given explicitly.
struct RenderCamera {
    EntityId entity{};  // 0 if explicit
    Mat4 transform{};           // camera to world: right, up, back, position; rigid
    Mat4 previous_transform{};
    bool orthographic = false;
    float fov_y = 1.0471976f;
    float ortho_height = 10;
    float near_plane = 0.1f;
    float far_plane = 1000;
    std::optional<float> ev100{};  // empty: automatic exposure
    float night_darkness = -1;     // for that: how much darker than day night is shown, 0 to 1. Below 0: 1 with a computed sky, 0 without
    bool active = false;
};

// What the shaders need of a sun's cloud shadows: where the map of clouds lies now (xy, in map widths, drifted), one over
// its width in metres, and the strength. The patches drift with the sky's wind by a patch width in 84 s.
inline std::array<float, 4> cloud_drift(const RenderLight& l, double seconds) {
    const double widths = seconds / 840;  // the map is ten patches wide
    return {static_cast<float>(std::fmod(widths * 0.928, 1.0)), static_cast<float>(std::fmod(widths * 0.371, 1.0)), 1 / (10 * l.shade_size), l.shade_strength};
}

// A sky that a host made. Another one is another object.
struct SkyPicture {
    static constexpr std::uint32_t kWidth = 512, kHeight = 256;
    // Half floats, RGBA, times RenderSky::color and nits. Rows from straight up to straight down; the middle of a row is -z, and to its right is +x.
    std::vector<std::uint16_t> texels;
    std::uint32_t number = 1;  // unlike that of any other in the process
};

struct RenderSky {
    enum class Kind : std::uint8_t { none, uniform, atmosphere, picture };
    Kind kind = Kind::none;
    Vec3 color{1, 1, 1};
    float nits = 0;      // uniform and picture, before the colour; an atmosphere follows from the sunlight, times the colour
    // Atmosphere only: its sun, RenderScene::sun(), in lux on a facing surface.
    Vec3 above_air{};  // before the air takes its part; lights the sky
    Vec3 disk{};       // at the ground, from the whole disk. The light itself has what is above the horizon
    float haze = 0;    // its extinction per km at the ground, at 550 nm
    float clouds = 0;  // their level, see cloud_cover.h: 0 none
    float diffuse = 1; // factor on what falls on surfaces that scatter it, see SkyLight
    std::shared_ptr<const SkyPicture> picture{};  // picture only: light alone, the background too
    friend bool operator==(const RenderSky&, const RenderSky&) = default;
};

struct RenderFog {  // lengths in kilometres
    Vec3 color{1, 1, 1};
    float extinction = 0;  // at its base
    float falloff = 0.5f, base = 0, start = 0;
    friend bool operator==(const RenderFog&, const RenderFog&) = default;
};

// An entity with FogVolume.
struct RenderMist {
    EntityId entity{};
    Mat4 transform{}, previous_transform{};  // as of RenderInstance
    scene::FogVolume look;
};

// An entity with Particles.
struct RenderSpecks {
    EntityId entity{};
    Mat4 transform{}, previous_transform{};  // as of RenderInstance, but rigid
    scene::Particles look;  // as authored, except that `rate` is less where a scene would have more than kMaxSpecks
};
inline constexpr std::uint32_t kMaxSpecks = 16384;  // that live at once, on average

// For caches of lighting: where something changed since the previous extraction.
struct ChangedRegion {
    enum class Kind : std::uint8_t { added, removed, moved, surface, light };
    Kind kind{};
    EntityId entity{};
    Bounds bounds{};  // covers the state before and after
};

// Holds the pixels of the textures that materials name, until the renderer has them.
struct TextureModel {
    std::uint64_t handle = 0;  // SurfaceTexture::model
    std::shared_ptr<const assets::Model> content;
};

struct RenderScene {
    std::uint64_t world = 0;     // another number: another world, which has nothing to do with this one, not even its light
    std::uint64_t revision = 0;  // of the world, as the caller counts it
    std::uint64_t tick = 0;
    double seconds = 0;           // of the simulation: clouds, specks and water move with it
    double previous_seconds = 0;  // at the previous tick that was extracted
    std::vector<std::shared_ptr<const Mesh>> meshes;
    std::vector<SurfaceMaterial> materials;
    std::vector<RenderInstance> instances;  // ascending by mesh, part, entity
    std::vector<RenderFigure> figures;      // ascending by entity
    std::vector<TextureModel> textures;     // ascending by handle
    std::vector<RenderLight> lights;        // directional ones first, the brightest leading
    std::vector<RenderCamera> cameras;      // ascending by entity
    std::vector<RenderMist> mists;          // ascending by entity. Rays do not know them
    std::vector<RenderSpecks> specks;       // ascending by entity. Rays do not know them
    RenderSky sky;
    std::optional<RenderFog> fog;  // rays do not know it: neither reflections nor bounced light have it

    bool awaits = false;  // of what this world named when it was first taken, some models or textures are still being loaded

    std::vector<ChangedRegion> changes;
    bool all_changed = true;          // nothing is known about the time before; `changes` is empty
    bool distant_light_changed = false;  // sun or sky

    struct Issue {
        EntityId entity{};
        std::string message;
    };
    std::vector<Issue> issues;  // what could not be shown as authored; at most 20
    std::size_t issue_count = 0;

    // The strongest directional light, which shapes the atmosphere. Under an atmosphere its colour already includes what the
    // air takes: a white sun has luminance 1 and a warm tint overhead, less and redder light below, and is black once it has set.
    const RenderLight* sun() const { return !lights.empty() && lights.front().type == LightType::directional ? &lights.front() : nullptr; }
    const RenderCamera* camera(EntityId entity) const;
    // The active camera with the lowest ID, or else the first one; null if there is none.
    const RenderCamera* default_camera() const;
};

// A number that no world has had yet, for RenderScene::world.
std::uint64_t new_world();

// The scene with what moved since the previous extraction only `part` of the way there (0 the old places, 1 the scene
// itself), for pictures drawn more often than the simulation ticks. `seconds` goes along. The same object if nothing moved or part is 1.
// Vertices of figures go straight from one place to the other.
std::shared_ptr<const RenderScene> between(const std::shared_ptr<const RenderScene>& scene, float part);

// Builds snapshots of one world and remembers the last one, for motion and changes. Lives on the world's thread.
class Extractor {
public:
    explicit Extractor(MeshSource* meshes = nullptr) : meshes_(meshes) {}
    // `tick` must not go back; reset() starts a new history. Motion is reported from the last extraction of an earlier
    // tick, so extracting the same tick again does not lose it. `player` has the poses of the world's Animators. Without
    // one, everything is drawn as it is in its file. `seconds`: of the simulation.
    std::shared_ptr<const RenderScene> extract(const scene::World& world, std::uint64_t revision, std::uint64_t tick, animation::Player* player = nullptr, double seconds = 0);
    void reset() { last_ = nullptr; earlier_ = nullptr; before_.clear(); }
    // From now on it is another world, as after loading a scene: whoever draws it forgets the light of the one before.
    void replace(std::uint64_t world = new_world()) { reset(); world_ = world; begun_ = false; asked_.clear(); }

private:
    MeshSource* meshes_;
    std::uint64_t world_ = new_world();
    std::shared_ptr<const RenderScene> last_, earlier_;  // the latest, and the latest of an earlier tick
    std::unordered_map<EntityId, Mat4> before_;  // transforms at the latest earlier tick
    bool begun_ = false;            // this world has been extracted before
    std::set<std::string> asked_;   // what RenderScene::awaits is about
};

}  // namespace aether::render
