#pragma once

// Built-in components. Field meaning, units and ranges are declared once, in the schema registry.
// Defaults here are the schema defaults. Adding a component: add the struct, list it in
// ComponentValue and ComponentType (same order), and describe it in schema.cpp.

#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>

#include "aether/core/json_value.h"
#include "aether/core/math.h"

namespace aether::scene {

struct Name {
    std::string value{};  // one path segment, unique among siblings
    friend bool operator==(const Name&, const Name&) = default;
};

struct Transform {  // relative to the parent
    Vec3 position{};
    Quat rotation{};
    Vec3 scale{1, 1, 1};
    friend bool operator==(const Transform&, const Transform&) = default;
};

enum class Projection : std::uint8_t { perspective, orthographic };

struct Camera {
    Projection projection = Projection::perspective;
    float fov_y = 1.0471976f;
    float ortho_height = 10.0f;
    float near_plane = 0.1f;
    float far_plane = 1000.0f;
    bool manual_exposure = false;
    float exposure_ev100 = 15.0f;  // only with manual_exposure
    float night_darkness = -1.0f;  // only without: how much darker than day night is shown, 0 to 1. -1: 1 with a computed sky, 0 without
    bool active = false;
    friend bool operator==(const Camera&, const Camera&) = default;
};

struct MeshRenderer {
    std::string mesh{};
    std::string material{};
    bool visible = true;           // false: absent, for the light too
    bool camera_visible = true;    // false: the camera looks through it, but it blocks and reflects light. For cut-away rooms
    bool light_visible = true;     // false: only the camera sees it, and light passes through. For rings, outlines, guides
    bool backdrop = false;         // seen in place of the sky, around the camera and infinitely far; the sky still lights the scene
    bool cast_shadows = true;
    friend bool operator==(const MeshRenderer&, const MeshRenderer&) = default;
};

// How base-colour alpha is used: ignored, compared with alpha_cutoff, or blended.
enum class AlphaMode : std::uint8_t { opaque, mask, blend };

struct Material {
    Vec3 base_color{0.8f, 0.8f, 0.8f};
    float metallic = 0.0f;
    float roughness = 0.5f;
    Vec3 emissive_color{1, 1, 1};
    float emissive_nits = 0.0f;
    // false: looks bright but lights nothing. For the glass of a lamp that has a light of its own; with `cast_shadows` off, that
    // light shines through it, also in the path tracer, where every other surface blocks light.
    bool emissive_lights = true;
    float opacity = 1.0f;
    std::string base_color_texture{};
    std::string normal_texture{};
    std::string metallic_roughness_texture{};
    std::string emissive_texture{};  // RGB, multiplies emissive_color
    AlphaMode alpha_mode = AlphaMode::opaque;
    float alpha_cutoff = 0.5f;
    bool double_sided = false;
    bool unlit = false;        // the picture shows base_color, times vertex colors and texture, as it is, whatever the light and the exposure
    float clear_depth = 0.0f;  // metres. Above 0 the surface is the top of something clear, such as water
    float wave_height = 0.0f;  // metres, on such a surface
    float foam = 0.0f;         // 0 to 1, on such a surface only, where it is shallow
    float flow = 0.0f;         // metres per second along such a surface: towards rising V; where it is steep, down, and this at the upper edge only
    Json layers = Json::make_array();  // ground painted per pixel: up to 8 of {kind, base_color, ...}, see aether/terrain/ground.h
    float border = 0.7f;               // 0 to 1: how ragged the borders between the layers are
    friend bool operator==(const Material&, const Material&) = default;
};

struct DirectionalLight {  // shines along the entity's -Z
    Vec3 color{1, 1, 1};
    float lux = 100000.0f;
    float angular_diameter = 0.0093f;
    bool cast_shadows = true;
    float cloud_shadow_strength = 0.0f;  // of the sun that drifting clouds take where they are, 0: none
    float cloud_shadow_size = 20.0f;     // metres, the width of a patch
    friend bool operator==(const DirectionalLight&, const DirectionalLight&) = default;
};

struct PointLight {
    Vec3 color{1, 1, 1};
    float lumens = 800.0f;
    float range = 20.0f;
    float source_radius = 0.01f;
    bool cast_shadows = true;
    std::string pattern{};  // a picture that the lamp throws, times color; lumens count without it
    friend bool operator==(const PointLight&, const PointLight&) = default;
};

struct SpotLight {  // shines along -Z; angles are half-angles from the axis
    Vec3 color{1, 1, 1};
    float lumens = 800.0f;
    float range = 20.0f;
    float source_radius = 0.01f;
    float inner_angle = 0.35f;
    float outer_angle = 0.52f;
    bool cast_shadows = true;
    std::string pattern{};  // as PointLight.pattern
    friend bool operator==(const SpotLight&, const SpotLight&) = default;
};

struct RectLight {  // in the local XY plane, emitting along -Z
    Vec3 color{1, 1, 1};
    float nits = 1000.0f;
    float width = 1.0f;
    float height = 1.0f;
    float range = 20.0f;
    bool two_sided = false;
    bool cast_shadows = true;
    friend bool operator==(const RectLight&, const RectLight&) = default;
};

struct SkyLight {
    Vec3 color{1, 1, 1};
    float intensity = 1.0f;
    float nits = 0.0f;  // 0: the sky that the strongest DirectionalLight makes
    std::string environment{};
    float yaw = 0.0f;
    float visual_range = 215000.0f;  // metres at which 2 % of the contrast is left in the air of the computed sky, at the ground
    float cloud_cover = 0.16f;      // the share of the computed sky that clouds cover, 0 to 1: cloud_cover.h
    float diffuse = 1.0f;           // how much of the light of the visible computed sky falls on matte surfaces; 1 is what it really gives
    friend bool operator==(const SkyLight&, const SkyLight&) = default;
};

// Fog that is densest at the height of its entity and below, and thins upwards. It shows what the sun and the sky send into it.
// It takes the place of the light haze near the ground that a computed sky has by default.
struct HeightFog {
    Vec3 color{1, 1, 1};
    float visual_range = 20000.0f;  // metres at which 2 % of the contrast is left, at the height of the entity
    float falloff = 500.0f;         // metres upwards to 1/e of the density
    float start = 100.0f;           // metres from the eye that stay clear, so that rooms do
    float density = 1.0f;           // factor on what visual_range says; 0: neither fog nor haze
    friend bool operator==(const HeightFog&, const HeightFog&) = default;
};

enum class FogShape : std::uint8_t { box, sphere };

// Haze in a room, mist over water: fills a box or a ball as large as the entity's scale.
struct FogVolume {
    FogShape shape = FogShape::box;
    Vec3 color{1, 1, 1};          // what it scatters of the light that it meets
    float visual_range = 40.0f;   // metres, until 2 % of the contrast is left
    float softness = 0.3f;        // the part of the way to its middle over which it begins
    float noise = 0.0f;           // 0 even, 1 torn into puffs
    float noise_size = 1.0f;      // metres, of the largest puffs
    Vec3 wind{0, 0, 0};           // m/s, on which they drift
    friend bool operator==(const FogVolume&, const FogVolume&) = default;
};

// Many small things that come out of the entity: embers over a torch, drops, dust, leaves. The entity's scale does not change them.
// None is stored: where one is follows from its number, the entity's ID and the time of the simulation.
struct Particles {
    float rate = 20.0f;      // born per second
    float lifetime = 1.5f;   // seconds; each has 0.7 to 1.3 times that
    Vec3 area{0.1f, 0, 0.1f};  // of the box in which they start
    Vec3 velocity{0, 1, 0};  // m/s, in the entity's space
    float spread = 0.34906585f;  // rad, the most that one starts off that way
    float gravity = 0.0f;    // of the scene's; below 0 they rise
    float turbulence = 0.3f;  // m/s
    float size = 0.01f;      // metres across at birth; it shrinks to 0
    Vec3 color{1, 0.35f, 0.05f};
    float emissive_nits = 2000.0f;  // 0: matt, and lit as everything is
    float stretch = 0.02f;   // each is drawn as long as the way it goes in this many seconds
    friend bool operator==(const Particles&, const Particles&) = default;
};

// Physics. An entity with a Collider is solid; without a RigidBody it never moves by itself. Lengths are before the
// entity's scale, so the defaults fit the built-in meshes.
enum class ColliderShape : std::uint8_t { box, sphere, capsule, mesh };

struct Collider {
    ColliderShape shape = ColliderShape::box;
    Vec3 size{1, 1, 1};     // box: full extent
    float radius = 0.5f;    // sphere, capsule
    float height = 2.0f;    // capsule: from end to end, along Y
    Vec3 offset{};          // of the shape from the entity
    float friction = 0.5f;
    float restitution = 0.0f;
    bool sensor = false;    // nothing bumps into it; it only reports what is inside
    std::string mesh{};     // shape mesh; empty: the MeshRenderer's
    std::string layer{};    // empty: "default"
    std::string mask{};     // layers it meets, separated by spaces; empty: all
    friend bool operator==(const Collider&, const Collider&) = default;
};

struct RigidBody {
    float mass = 10.0f;      // kg
    bool kinematic = false;  // goes where its Transform is put, and pushes
    float gravity_scale = 1.0f;
    float linear_damping = 0.05f;
    float angular_damping = 0.05f;
    bool continuous = false;  // for what is fast and small: it does not pass through walls
    friend bool operator==(const RigidBody&, const RigidBody&) = default;
};

// An upright capsule that walks, centred on the entity. It needs no Collider, and takes no notice of the entity's scale.
struct CharacterController {
    float radius = 0.3f;
    float height = 1.8f;
    float speed = 4.0f;        // m/s at most
    float jump_speed = 4.5f;   // m/s upwards
    float step_height = 0.3f;  // what it climbs without jumping
    float max_slope = 0.87f;   // rad
    float push_force = 150.0f;  // N against dynamic bodies
    std::string layer{};        // as of a Collider
    std::string mask{};
    friend bool operator==(const CharacterController&, const CharacterController&) = default;
};

inline constexpr std::size_t kAnimatorLayers = 4;

// One slot of Animator.layers: a clip that moves a part of the body over what the Animator's own clip shows. What is not written
// in the list has the value given here.
struct AnimatorLayer {
    std::string clip{};        // as Animator.clip; empty: the slot shows nothing
    std::string from{};        // a joint: it and all below it are moved; empty: all
    float weight = 1.0f;       // how far it covers what lies below, or is added to it
    float speed = 1.0f;
    bool loop = true;          // false: it fades out over its last blend_out seconds and then shows nothing
    float time = 0.0f;
    float blend_in = 0.2f;     // seconds from what is shown to this clip
    float blend_out = 0.2f;    // seconds until it is gone, when it stops or ends
    float restart = 0.0f;      // as Animator.restart
    bool additive = false;     // what the clip does beyond the reference pose is added to what lies below
    std::string reference{};   // the clip of the reference pose, and the time in it; required if additive
    float reference_time = 0.0f;
};

// Plays the clips of an imported model on everything below its entity: meshes with a skin, and entities with a Socket. The engine
// never writes it, so edits reach a running simulation. Changing `clip` while it runs goes over from what is shown just then.
struct Animator {
    std::string clip{};        // "models/knight.glb#animation/Idle"; empty: the pose in the file
    float speed = 1.0f;        // backwards below 0
    bool loop = true;          // false: it stays at the end
    float time = 0.0f;         // seconds into the clip where it starts; without a simulation, what is shown
    float blend_time = 0.2f;   // seconds from the clip before to this one
    // Any change of it plays the clip again from `time`, within `blend_time`: a second stroke of the same sword. The number itself
    // means nothing, so a scene that is saved and loaded does not start anew because of it, and two runs with the same writes
    // show the same poses. animator.play counts it.
    float restart = 0.0f;
    // [{"clip": "Attack", "time": 0.45, "name": "hit"}]: on_message(name) of this entity's script, once each time playback passes `time`.
    Json events = Json::make_array();
    // Up to kAnimatorLayers slots, applied in this order over `clip`: [{"clip", "from", "weight", "speed", "loop", "time",
    // "blend_in", "blend_out", "restart", "additive", "reference": {"clip", "time"}}]. A slot without a clip is {}.
    Json layers = Json::make_array();
    friend bool operator==(const Animator&, const Animator&) = default;
};

// Whether the list has anything in it.
inline bool has_layers(const Animator& a) { return a.layers.as_array() != nullptr && !a.layers.as_array()->empty(); }
// Slot `index` of Animator.layers.
AnimatorLayer animator_layer(const Animator& a, std::size_t index);

// Goes with a joint of the nearest Animator above, which sets its Transform. What it carries hangs below it.
struct Socket {
    std::string joint{};  // name of the model's node
    friend bool operator==(const Socket&, const Socket&) = default;
};

// Plays a clip while the simulation runs, from where the entity is. The engine never writes it.
struct AudioSource {
    std::string clip{};  // project path of a wav, mp3, flac or ogg, or a built-in "asset:step"
    float volume = 1.0f;
    float pitch = 1.0f;  // and speed
    bool loop = false;
    bool autoplay = true;
    bool spatial = true;  // false: heard the same everywhere, as music
    float min_distance = 1.0f;  // full volume up to here, then the inverse law
    float max_distance = 50.0f;  // silent from here on
    float restart = 0.0f;  // any change plays the clip again, as Animator.restart
    friend bool operator==(const AudioSource&, const AudioSource&) = default;
};

// Where the sounds are heard from; without one, the camera.
struct AudioListener {
    friend bool operator==(const AudioListener&, const AudioListener&) = default;
};

// Game logic: a TypeScript file of the project, run while the simulation runs, and the values of the parameters it
// declares, for this entity.
struct Script {
    std::string file{};
    Json params = Json::make_object();  // what differs from the script's defaults
    friend bool operator==(const Script&, const Script&) = default;
};

// Voxel ground that can be dug and built at any time, also while the game runs: caves and overhangs included. The list of
// strokes is what there is; the voxels, the meshes and the colliders are made from it (terrain.add, docs/architecture/
// nexus.md). The entity's position places it; its rotation and scale do nothing.
struct Terrain {
    Vec3 min{0, -4, 0}, max{32, 12, 32};  // the bounds, from the entity's position
    float cell = 0.5f;                    // metres between samples
    float seed = 0;
    Json materials = Json::make_array();  // [{name, color, color2?, roughness?, emissive?}]; strokes name them
    Json strokes = Json::make_array();    // [{op, shape, material?, blend?, rough?, seed?, strength?, tag?}], in order
    bool collide = true;
    std::string layer = "default";        // of its collider
    friend bool operator==(const Terrain&, const Terrain&) = default;
};

using ComponentValue = std::variant<Name, Transform, Camera, MeshRenderer, Material, DirectionalLight,
                                    PointLight, SpotLight, RectLight, SkyLight, HeightFog, FogVolume, Particles,
                                    Collider, RigidBody, CharacterController, Animator, Socket, AudioSource, AudioListener, Script, Terrain>;

enum class ComponentType : std::uint8_t {
    name, transform, camera, mesh_renderer, material, directional_light, point_light, spot_light,
    rect_light, sky_light, height_fog, fog_volume, particles, collider, rigid_body, character_controller, animator, socket,
    audio_source, audio_listener, script, terrain,
};

inline constexpr std::size_t kComponentTypeCount = std::variant_size_v<ComponentValue>;
static_assert(static_cast<std::size_t>(ComponentType::terrain) + 1 == kComponentTypeCount);

inline ComponentType type_of(const ComponentValue& value) { return static_cast<ComponentType>(value.index()); }

namespace detail {
template <class T, std::size_t I = 0>
consteval std::size_t component_index() {
    static_assert(I < kComponentTypeCount, "not a component type");
    if constexpr (std::is_same_v<T, std::variant_alternative_t<I, ComponentValue>>) return I;
    else return component_index<T, I + 1>();
}
}  // namespace detail

template <class T>
inline constexpr ComponentType component_type_v = static_cast<ComponentType>(detail::component_index<T>());

}  // namespace aether::scene
