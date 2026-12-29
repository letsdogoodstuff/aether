#pragma once

// Imported models as GPU resources: buffers, textures with mips and bindless descriptors, within a memory
// budget and a per-frame upload limit. One copy serves rasteriser and shaders; ray tracing shares the
// textures and takes compact CPU spans of the full detail.
//
// AssetGpu is single-threaded and belongs to whichever thread records the frame; it never touches the
// AssetDatabase. The database's thread hands it snapshots (resolve()), which hold immutable models.
// Once per frame call update() with the command list of that frame, then read models and descriptors
// again: a reloaded model has new ones.
// Old resources are destroyed through the device, which keeps them until the GPU is done with every
// list begun before. Lists submitted after update()'s, to the same queue, may use what it uploaded.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "aether/assets/database.h"
#include "aether/radiance/rt_scene.h"
#include "aether/rhi/device.h"

namespace aether::asset_gpu {

struct Config {
    std::uint64_t max_bytes = std::uint64_t{1} << 30;  // buffer and texel bytes, old and new versions together
    // Recorded per update(). A texture mip cannot be split: a larger one goes alone in its frame.
    std::uint64_t upload_bytes_per_frame = std::uint64_t{32} << 20;
    // False: textures only, for a renderer that builds its own meshes and materials. Model::meshes is
    // empty, there is no material buffer, append_rt gives textures only, and stats count textures.
    bool geometry = true;
};

// Vertex layout: positions are float3 (stride 12); attributes are 9 floats per vertex: normal, uv0,
// tangent (w: bitangent sign). Indices are u32 and hold every LOD of every submesh.
inline constexpr std::uint32_t kPositionStride = 12, kAttributeStride = 36;
// The state uploaded textures are left in; the device checks what a barrier says came before.
inline constexpr rhi::Use kTextureUses = rhi::Use::vertex_read | rhi::Use::fragment_read | rhi::Use::compute_read;

// Every RtScene id given out here (meshes, materials, textures) has this bit set: whoever adds meshes,
// materials or textures of their own to the same RtScene keeps below it.
inline constexpr std::uint64_t kRtIdBase = std::uint64_t{1} << 48;

// A model to draw, as the database's thread saw it.
struct Wanted {
    assets::AssetHandle model{};                   // of the model itself, not of a part of it
    std::shared_ptr<const assets::Model> content;  // null: there is none (any more), and it is let go
    // Texture assets of this model that something names directly, with their index in content->textures.
    std::vector<std::pair<assets::AssetHandle, std::uint32_t>> textures{};
};
// Call on the database's thread. `handles` are models or their parts (mesh, material, texture).
std::vector<Wanted> resolve(const assets::AssetDatabase& database, std::span<const assets::AssetHandle> handles);

// One element of a model's material buffer, 160 bytes, the same in Slang.
struct GpuMaterial {
    std::array<float, 4> base_color{1, 1, 1, 1};  // a: opacity
    std::array<float, 4> emissive{0, 0, 0, -1};   // rgb: nits; a: alpha cutoff, -1 unless masked
    float metallic = 1, roughness = 1, normal_scale = 1, occlusion_strength = 1;
    std::array<float, 6> uv_transform{1, 0, 0, 0, 1, 0};  // of the base colour texture, used for all
    std::uint32_t flags = 0;                              // MaterialFlag
    std::uint32_t pad = 0;
    // Zero where the matching flag is clear.
    rhi::Descriptor base_color_texture, metallic_roughness_texture, normal_texture, emissive_texture, occlusion_texture;
    rhi::Descriptor base_color_sampler, metallic_roughness_sampler, normal_sampler, emissive_sampler, occlusion_sampler;
};
static_assert(sizeof(GpuMaterial) == 160);
enum MaterialFlag : std::uint32_t {
    kBaseColorTexture = 1, kMetallicRoughnessTexture = 2, kNormalTexture = 4, kEmissiveTexture = 8,
    kOcclusionTexture = 16, kDoubleSided = 32, kUnlit = 64, kMasked = 128, kBlended = 256,
};

struct Range {
    std::uint32_t first_index = 0, index_count = 0;
};
struct Submesh {
    std::vector<Range> lods;  // [0] is full detail
    std::uint32_t material = 0;  // into the material buffer; the last element is the default material
};

// The full detail as a mesh of its own for rays: only the vertices it uses.
struct RayMesh {
    std::vector<Vec3> positions, normals;
    std::vector<std::array<float, 2>> uvs;
    std::vector<std::array<float, 4>> colors;  // linear; empty without
    std::vector<std::uint32_t> indices;
    std::vector<radiance::RtGeometry> geometries;  // one per submesh
};

struct Mesh {
    std::string name;
    rhi::BufferHandle positions, attributes, indices;
    rhi::Descriptor positions_descriptor, attributes_descriptor, indices_descriptor;
    std::uint32_t vertex_count = 0, index_count = 0;
    assets::Bounds bounds{};
    std::vector<Submesh> submeshes;
    // For RtScene: RtInstance{.mesh = rt_id, .materials = rt_materials}. Stable while the content is.
    std::uint64_t rt_id = 0, rt_version = 0;
    std::vector<std::uint64_t> rt_materials;
    const RayMesh* ray = nullptr;
};

struct Texture {
    rhi::TextureHandle handle;
    rhi::Descriptor descriptor, sampler;
    rhi::Format format = rhi::Format::undefined;
    std::uint32_t width = 0, height = 0, mips = 0;
    rhi::AddressModes address{};  // as in `sampler`
    // The RtTexture that append_rt gives for it. rt_version is handle.generation << 32 | handle.index.
    std::uint64_t rt_id = 0, rt_version = 0;
};

struct Model {
    bool placeholder = true;  // the unit cube, until the model has been uploaded
    std::vector<Mesh> meshes;       // as in assets::Model
    std::vector<Texture> textures;  // as in assets::Model
    rhi::BufferHandle materials;    // GpuMaterial[material_count]
    rhi::Descriptor materials_descriptor;
    std::uint32_t material_count = 0;
    std::uint64_t bytes = 0;
};

struct Stats {
    std::uint64_t resident_bytes = 0;  // of buffers and textures, placeholder included
    std::uint64_t pending_bytes = 0;   // still to be uploaded
    std::uint64_t uploaded_bytes = 0;  // by the last update
    std::uint32_t resident_models = 0, loading_models = 0;
    std::uint32_t over_budget = 0;  // wanted models that do not fit; they keep the placeholder or the old version
    std::uint32_t decoded_textures = 0;  // BC turned back into RGBA8 because the device has no BC
    std::uint32_t reading = 0;  // models whose texel bytes are on their way from the cache (assets/pixels.h)
    std::vector<std::string> problems;   // of the models the last update() was asked for; at most 20
};

class AssetGpu {
public:
    // The device must outlive this.
    static Result<std::unique_ptr<AssetGpu>> create(rhi::Device& device, const Config& config = {});
    ~AssetGpu();
    AssetGpu(const AssetGpu&) = delete;
    AssetGpu& operator=(const AssetGpu&) = delete;

    // `wanted`: what is to be drawn (resolve()), each model once. Models not
    // wanted stay until the budget needs their room, least recently wanted first. A changed model
    // is uploaded beside the old one, which is shown until the new one is complete; meshes and
    // textures that did not change are kept.
    Result<void> update(rhi::CommandList& commands, std::span<const Wanted> wanted);

    // A texture asset that the last update() was told of (Wanted::textures): its handle, descriptor,
    // sampler and RtTexture id. Null until its model is resident. Valid until the next update().
    const Texture* texture(assets::AssetHandle handle) const;

    // Blocks until the reads that stats().reading counts have ended, well or not. For captures.
    void wait_for_reads();
    // The model's resources, or the placeholder's. The reference and everything in it are valid until
    // the next update().
    const Model& model(assets::AssetHandle handle) const;
    const Model& placeholder() const;

    // Appends what RtScene needs of every resident model and of the placeholder: meshes (spans valid until the next
    // update()), textures (shared handles) and materials.
    void append_rt(std::vector<radiance::RtMesh>& meshes, std::vector<radiance::RtTexture>& textures,
                   std::vector<radiance::RtMaterial>& materials) const;

    const Stats& stats() const;
    // Lookup keys retained for unique textures, including the placeholder and uploads in progress.
    std::size_t texture_cache_entries() const;

private:
    struct Impl;
    explicit AssetGpu(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::asset_gpu
