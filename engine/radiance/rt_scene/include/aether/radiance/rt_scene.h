#pragma once

// The scene as rays see it: acceleration structures, and tables that turn a hit into a surface and a material.
// Shaders use it through shaders/radiance/rt_scene/rt_scene.slang.

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "aether/core/math.h"
#include "aether/rhi/device.h"

namespace aether::radiance {

// ---- Input. Plain structures over the caller's memory, which is only read during RtScene::update. `id` is the caller's
// own stable number for a thing, unique among things of its kind; 0 means none.

// A range of a mesh's triangles that shares one material.
struct RtGeometry {
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
};
// Vertices that the caller has written on the GPU, for meshes that bend. All places are in 4-byte words of one buffer.
struct RtPosedGeometry {
    std::uint32_t positions = 0;     // 3 floats per vertex
    std::uint32_t previous = 0;      // the same, where they were at the previous update; `positions` if they do not move
    std::uint32_t attributes = 0;    // per vertex: normal as pack_normal() in common.slang has it, and uv, 2 floats
    std::uint32_t vertex_count = 0;
    std::uint32_t indices = 0, index_count = 0;  // counted from this geometry's first vertex
    // For what glows and hangs on one bone as a whole: the corners of its triangles without a pose, three each in the order of the
    // indices, and the bone's matrix, from there to the space of the mesh. The vertices above must be the same thing. Rays are then
    // sent to it as to any mesh that glows; its size may change. Left empty, its light is found only by rays that meet it by chance.
    std::span<const Vec3> rest{};
    Mat4 bone{};
    // Of the places alone: another pose does not make another mesh.
    friend bool operator==(const RtPosedGeometry& a, const RtPosedGeometry& b) {
        return a.positions == b.positions && a.previous == b.previous && a.attributes == b.attributes && a.vertex_count == b.vertex_count && a.indices == b.indices && a.index_count == b.index_count;
    }
};
struct RtPosed {
    // Stays the caller's, who writes it before update() is recorded and ends with a barrier to accel_input and compute_read, and
    // keeps it as long as an update names it and submissions made meanwhile run.
    rhi::BufferHandle buffer{};
    std::span<const RtPosedGeometry> geometries{};
    Vec3 min{}, max{};               // around all vertices in this pose
    std::uint64_t shape = 0;         // another number: the pose is too far from what the BLAS was built for, so it is built again
};
// Object space, counter-clockwise seen from the front.
struct RtMesh {
    std::uint64_t id = 0;
    std::uint64_t version = 0;  // raise it when anything but the pose changes: a new BLAS is built
    std::uint64_t pose = 0;     // raise it when only positions, normals and RtPosedGeometry::bone change (`deforming` meshes): the BLAS is refitted
    bool deforming = false;
    std::span<const Vec3> positions{};
    std::span<const Vec3> normals{};                 // one per position
    std::span<const std::array<float, 2>> uvs{};     // one per position, or empty
    // Vertex colours, or empty: linear, as glTF has COLOR_0, within 0 to 1. They multiply the base colour, and the alpha
    // multiplies the opacity where the material reads alpha. One per position; of a posed mesh, one per vertex of each
    // geometry, geometry after geometry. Another set of colours is another `version`.
    std::span<const std::array<float, 4>> colors{};
    std::span<const std::uint32_t> indices{};
    std::span<const RtGeometry> geometries{};        // empty: one that covers all indices
    // In place of the spans above but `colors`, if it has a buffer; `deforming` is implied. Raise `version` when the buffer or a place in
    // it is another. Nothing here waits for the budget, as the vertices have changed already.
    RtPosed posed{};
    bool wanted = false;  // build it although no instance shows it yet, so that it can appear for rays the moment it is shown
};

struct RtMip {
    std::uint32_t width = 0, height = 0;
    std::span<const std::byte> texels{};  // tightly packed rows, top to bottom
};
struct RtTexture {
    std::uint64_t id = 0;
    std::uint64_t version = 0;       // raise it when the content changes
    rhi::TextureHandle handle{};     // shared with the renderer: must stay alive and readable by compute. Or else:
    rhi::Format format = rhi::Format::rgba8_unorm;
    std::vector<RtMip> mips{};       // uploaded into a texture of our own
    rhi::AddressModes address{};
};

// The constant-cost hit material. Every value is the factor times its texture.
struct RtMaterial {
    std::uint64_t id = 0;
    Vec3 base_color{0.8f, 0.8f, 0.8f};
    float opacity = 1;       // below 1 without a cutoff, that share of the rays is stopped
    Vec3 emissive{};         // nits, from both sides, of what is there: at opacity 0.5 half of it is seen and lights others
    // false: seen, also in reflections, but it lights nothing. It stands for a light of its own, the lamp inside, which
    // shines through it if the instance casts no shadow.
    bool emissive_lights = true;
    float roughness = 0.5f;  // perceptual
    float metallic = 0;
    float specular = 1;      // scales the dielectric reflection; 0 is a Lambert surface
    float alpha_cutoff = -1;  // 0 or more: opaque where opacity reaches it, else absent
    bool reads_alpha = false;  // with a cutoff: what decides is not this opacity alone, but vertex colours or a texture
    // Metres, as scene::Material::clear_depth; 0: no water. Above it this is the top of clear water, met only by rays that ask for it
    // (kRtMaskWater), and base_color is its colour where it is deep. All other materials of such an instance are water too, or opacity 0.
    float clear_depth = 0;
    std::uint64_t base_color_texture = 0;  // RGB, A opacity
    std::uint64_t surface_texture = 0;     // G roughness, B metallic (glTF)
    std::uint64_t emissive_texture = 0;    // RGB
    float emissive_texture_mean = 1;       // mean luminance of that texture, 0 to 1; only steers sampling
    std::array<float, 6> uv_transform{1, 0, 0, 0, 1, 0};  // two rows: u' = [0] u + [1] v + [2]
    bool emission_tint = false;  // multiply emissive by interpolated vertex RGB, independent of opacity
    friend bool operator==(const RtMaterial&, const RtMaterial&) = default;
};

// Appends vertex colours to `words` as shaders read them: 4 x 8 bits each if every value is a step of those, else 4 x 16.
// Returns where they are: the first word times two, plus one for 16 bits. `words` must not be empty, so that 0 means none.
std::uint32_t pack_colors(std::span<const std::array<float, 4>> colors, std::vector<std::uint32_t>& words);

struct RtInstance {
    std::uint64_t id = 0;
    std::uint64_t mesh = 0;
    std::span<const std::uint64_t> materials{};  // one per geometry of the mesh, or one for all
    Mat4 transform{};                            // object to world
    bool cast_shadows = true;
    bool camera_visible = true;                  // false: primary rays pass through it, all others meet it
};

enum class RtLightType : std::uint32_t { directional, point, spot, rect };
struct RtLight {  // the same units and meaning as render::RenderLight
    std::uint64_t id = 0;
    RtLightType type{};
    bool cast_shadows = true;
    bool two_sided = false;
    bool camera_visible = false;  // the light itself seen by primary rays
    Vec3 position{};
    Vec3 direction{0, 0, -1};     // the way it shines, unit length
    Vec3 right{1, 0, 0}, up{0, 1, 0};
    Vec3 color{1, 1, 1};
    float intensity = 0;          // lux, candela (point, spot) or nits (rect)
    float range = 0;              // light fades out before this distance; 0: never
    float radius = 0;             // metres; directional: half the angular diameter in radians
    float cos_inner = 1, cos_outer = 0;
    float half_width = 0, half_height = 0;
    std::uint64_t pattern = 0;    // point and spot: id of the RtTexture that it throws, laid out by right and up
    friend bool operator==(const RtLight&, const RtLight&) = default;
};

struct RtSky {
    enum class Kind : std::uint32_t { none, uniform, panorama };
    Kind kind = Kind::none;
    Vec3 radiance{1, 1, 1};  // nits of a uniform sky, or the factor for the panorama
    float diffuse = 1;       // factor on what falls on surfaces that scatter it; mirrors and gloss show the sky without it
    // Longitude and latitude, row 0 at the zenith: u = 0.5 + atan2(x, -z) / 2 pi, v = acos(y) / pi. Linear RGB, A unused.
    std::uint64_t version = 0;  // raise it when the texels change, also those of a handle
    std::uint32_t width = 0, height = 0;             // also with a handle
    std::span<const std::array<float, 4>> texels{};  // copied. Or else:
    // A texture that holds the same: rgba32_float, width x height, one mip, laid out as above. It stays the caller's, who keeps
    // it alive and readable by compute for as long as an update names it and submissions made meanwhile run, and who records the
    // barrier from writing to Use::compute_read before anything traces. Rays then see what it holds, without a copy. But there is
    // no table to pick directions by its light: the view has kRtNoSkyTable set, the reference path tracer refuses the scene, and
    // rt_sample_sky and rt_sky_density return NaN. Whoever needs those gives texels.
    rhi::TextureHandle handle{};
};

// Everything that exists this frame. What is no longer listed is removed.
struct RtSceneInput {
    std::span<const RtMesh> meshes{};
    std::span<const RtTexture> textures{};
    std::span<const RtMaterial> materials{};
    std::span<const RtInstance> instances{};
    std::span<const RtLight> lights{};
    RtSky sky{};
    bool reset_history = false;  // camera cut or teleport: previous transforms equal the current ones, all_changed is set
};

// ---- Output

// Where light may have changed since the previous update, as traced: a mesh still waiting for its BLAS reports `added` when
// it can first be hit.
enum class RtChangeKind : std::uint32_t { added, removed, moved, deformed, material, light };
struct RtChange {
    RtChangeKind kind{};
    std::uint32_t slot = 0;    // of the instance, or index of the light
    std::uint64_t id = 0;      // the caller's
    Vec3 min{}, max{};         // world space, covering before and after. A light: its range, or its position if endless
    // A light that changes is listed twice, with its bounds before and after; if it moved, they tell how far.
    // strength: |new - old| / the larger one, of a light's colour times intensity, or of what an instance sends out: emission times
    // opacity, summed over its geometries. 1 if the light, or an instance that glows, is new, removed, or shows another picture as
    // its light, and for a light of another type, shape or range. 0 for an instance that only moved, or got another colour. Whether
    // its materials have other ids or were edited in place makes no difference.
    float strength = 1;
    float turned = 0;          // the angle between its directions before and after, in radians
    // The share of the rays that an instance stops, before and after, in the geometry where that changed most. A texture's alpha
    // is not looked at.
    float opacity_before = 1, opacity_after = 1;
    // How far its glowing triangles moved that rays are sent to, in metres: the one that moved most. That is no change of strength.
    float glow_moved = 0;
};

struct RtStats {
    std::uint32_t instances = 0, meshes = 0, materials = 0, textures = 0, lights = 0, emissive_triangles = 0;
    std::uint32_t built = 0, refitted = 0, compacted = 0;  // BLASes, in this update
    std::uint64_t triangles_built = 0, triangles_refitted = 0;
    std::uint32_t waiting_meshes = 0;     // builds that did not fit the budget; their instances are missing or show the old mesh
    std::uint32_t rebuilt = 0;            // of the refitted, those built again for RtPosed::shape
    std::uint32_t waiting_poses = 0;      // refits that did not fit; they show an earlier pose
    std::uint64_t unique_triangles = 0;   // in resident BLASes
    std::uint64_t instanced_triangles = 0;
};

struct RtFrame {
    std::uint64_t number = 0;                    // counts updates, from 1
    std::span<const RtChange> changes{};         // valid until the next update. Empty if all_changed
    bool all_changed = false;                    // caches must start over
    bool distant_light_changed = false;          // sky or a directional light
    RtStats stats{};
    // How much, if distant_light_changed. Strength as in RtChange; of several directional lights the largest change.
    // The sky is compared over 32 x 16 directions, which also sees a panorama that turns. 1 if the content of a handle changed:
    // how much, only the GPU knows.
    float sky_strength = 0;
    float sun_strength = 0, sun_turned = 0;
};

// In RtSceneView::flags: the sky is a panorama given as a texture, so its light cannot be sampled by a table.
inline constexpr std::uint32_t kRtNoSkyTable = 8;
// There as well: some material has a clear_depth. Without it, passes can run programs that were compiled with NO_WATER.
inline constexpr std::uint32_t kRtHasWater = 32;

// What a shader block holds: `RtScene` of rt_scene.slang, field for field. Changes with every update.
struct RtSceneView {
    rhi::Descriptor tlas, table;
    rhi::Descriptor instances, geometries, materials, lights, emissive, changes;
    rhi::Descriptor sky, sky_sampler, sky_table;
    rhi::Descriptor colors;  // per geometry where its vertex colours are, then those
    std::array<float, 4> sky_radiance{};  // w: mean luminance times 4 pi of the panorama, before the factor
    std::uint32_t sky_kind = 0, sky_width = 0, sky_height = 0, frame = 0;
    std::uint32_t instance_slots = 0, light_count = 0, emissive_count = 0, change_count = 0;
    float emissive_power = 0;             // sum of area times mean luminance over the emissive list
    std::uint32_t flags = 0;              // 1: all_changed, 2: distant_light_changed, 4: some geometry needs alpha tests, 8: kRtNoSkyTable, 16: has vertex colours, 32: kRtHasWater
    float sky_diffuse = 1;
    std::uint32_t pad = 0;
};

struct RtSceneDesc {
    // Triangles that may be built per update; a refitted triangle counts as a quarter. One mesh larger than this is built
    // alone. The M4 builds about 50 million per second.
    std::uint32_t build_triangles_per_frame = 250'000;
    bool compact = true;
};

// Ray masks. All rays but the shadow rays of analytic lights use `visible`.
// `camera` is for primary rays: it leaves out what the camera looks through. `water` is for clear water, which has no other bit:
// rt_closest_wet asks for it by itself.
inline constexpr std::uint8_t kRtMaskShadow = 1, kRtMaskVisible = 2, kRtMaskCamera = 8, kRtMaskWater = 16;

// Owns the acceleration structures and tables of one scene. Single-threaded; its Device must outlive it.
class RtScene {
public:
    static Result<RtScene> create(rhi::Device& device, const RtSceneDesc& desc = {});
    RtScene(RtScene&&) noexcept;
    RtScene& operator=(RtScene&&) noexcept;
    ~RtScene();

    // Compares `input` with the last update and records what differs: uploads, BLAS builds within the budget, and the TLAS.
    // Everything recorded later in `commands`, or submitted later to the same queue, may trace the new scene without a
    // barrier. Call it once per frame and submit every list it was given, in order. Invalid input is an error that
    // changes nothing.
    Result<RtFrame> update(rhi::CommandList& commands, const RtSceneInput& input);
    // Whether the mesh of this id has a structure that the next list can trace.
    bool built(std::uint64_t mesh) const;

    // For every pipeline that traces with rt_closest or rt_any. Stays valid for the life of the scene. Empty with D3D12.
    rhi::IntersectionDesc intersection() const;
    // RtSceneView::table of such a pipeline; view() puts it in by itself.
    Result<rhi::Descriptor> table(rhi::PipelineHandle pipeline) const;
    // For blocks of pipelines created with intersection(). Without a pipeline, only the rt_*_opaque functions may be used.
    Result<RtSceneView> view(rhi::PipelineHandle pipeline = {}) const;

    // The number that shaders see for an instance (RtHit.instance). It stays the same while the instance exists, and is not
    // given to another one for at least 64 updates after it is gone. ~0u if the instance is unknown.
    std::uint32_t slot(std::uint64_t instance_id) const;

private:
    struct State;
    explicit RtScene(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

}  // namespace aether::radiance
